# bare-metal-iperf2

An iperf2-compatible UDP client (max-rate TX) and server (RX) for bare-metal
targets that can only send and receive raw WiFi frames. No OS, no sockets, no IP
stack, no heap. Works against a stock `iperf` (iperf2) on a PC.

- **TX:** every frame is built once, up front, in a buffer pool. Each push writes
  only the 16-byte iperf sequence number and timestamp per datagram. The IPv4
  header is constant (Don't-Fragment set, fixed ID) and the UDP checksum is 0.
- **RX:** parses decrypted 802.11 data frames (any header variant, A-MSDU or
  single MSDU) and counts loss, out-of-order and jitter the way iperf2 does. At
  the end it sends iperf2's server report back to the client.

License: Apache-2.0 (see `LICENSE`).

## Build and test

```
make            # build/libbmiperf.a  (C23; gcc 13 falls back to -std=c2x)
make test       # host unit tests with ASan/UBSan
make template   # compile-check of port/template/port.c
make pcap       # build/bmi-pcap: writes TX frames (with an emulated 802.11 header) to a pcap
                #   build/bmi-pcap [--amsdu] [--frames N] [--len BYTES] [--batch N] out.pcap
make tidy       # clang-tidy (config in .clang-tidy); e.g. make tidy TIDY=clang-tidy-20
```

Also builds warning-free with clang (`make CC=clang-20 test`).

If the RX buffer size is known when you build, compile the library with
`-DBMI_RX_BUF_SIZE=<size>` (e.g. `make CFLAGS='-O2 -DBMI_RX_BUF_SIZE=512'`). The chain
walker then uses it as a constant: no division per MSDU (a shift and a mask for a power of
two). `bmi_cfg_defaults()` sets `rx_buf_size` to it and `bmi_init()` rejects any other value.
Only the library needs the define. `make test` runs every test both ways.

## Platform contract

You provide a `bmi_platform`:

| hook | what it must do |
|------|-----------------|
| `now_us(ctx)` | monotonic clock in microseconds |
| `tx(ctx, bufs, n, amsdu)` | send `n` (1..7) buffers; return how many were accepted, counting from the first (0 = busy) |
| `log(ctx, msg)` | optional, may be NULL |

Rules:

- Call every `bmi_*` function from the single main loop, never from an interrupt.
  `tx()` may be called from inside `bmi_rx_input()` / `bmi_rx_input_chain()`.
- When the hardware no longer needs an accepted buffer, call `bmi_tx_done(b, buf)`.
  If your driver copies the data, call it right away.
- In MSDU mode (`amsdu == false`), each buffer is one MSDU starting at LLC/SNAP
  (`AA AA 03 00 00 00 08 00`, then IPv4, UDP and the iperf payload). The hardware
  adds the 802.11 header.
- In A-MSDU mode (`amsdu == true`), the `n` buffers are the subframes of one
  A-MSDU: DA/SA/length, LLC/SNAP, IPv4, UDP, payload, padded to 4 bytes. The last
  subframe is unpadded unless `amsdu_pad_last` is set. The hardware adds the
  802.11 header.
- Pass every received 802.11 frame, decrypted and without FCS, to
  `bmi_rx_input(b, frame, len)`, or, if the hardware stores it in a chain of
  equal-size buffers, to `bmi_rx_input_chain(b, bufs, nbufs, len)` with
  `rx_buf_size` set to the buffer size (frame byte *i* is at
  `bufs[i / rx_buf_size][i % rx_buf_size]`; an A-MSDU is one chain). The chain is
  read in place; only headers that cross a buffer boundary are copied (at most
  256 bytes per MSDU, to the stack). The library keeps no pointer into the
  buffers, so they can go back to the hardware when the call returns. If your
  hardware leaves a CCMP/GCMP header or MIC in the frame, set
  `rx_skip_after_hdr` and `rx_trim_tail`.

## Configuration (`bmi_cfg`, start from `bmi_cfg_defaults`)

| field | default | meaning |
|-------|---------|---------|
| `own_mac`, `own_ip`, `peer_mac`, `peer_ip` | — | all user-provided; no ARP, no learning |
| `own_port`, `peer_port` | 5001 | UDP ports |
| `payload_len` | 1470 | UDP payload (iperf `-l`), 76..2251 |
| `duration_ms` | 10000 | TX test length |
| `amsdu` | false | A-MSDU framing (peer must support it) |
| `batch` | 7 | datagrams per `tx()` call, 1..7 |
| `amsdu_pad_last` | false | pad the last A-MSDU subframe too |
| `pool_count` | 14 | TX buffers (≥ batch); raise it if the HW holds buffers long |
| `compact_pool` | true | overlap TX buffers to save RAM (see below) |
| `interval_ms`, `on_interval` | 0 | optional per-interval stats callback |
| `rx_skip_after_hdr`, `rx_trim_tail` | 0 | leftover crypto header / MIC bytes |
| `rx_buf_size` | 512 | buffer size for `bmi_rx_input_chain()`; fixed when built with `BMI_RX_BUF_SIZE` |

`bmi_pool_bytes(&cfg)` gives the size of the pool memory you pass to `bmi_init()`.

## Compact TX pool (`compact_pool`)

A stock iperf2 server reads only the first 76 bytes of the UDP payload (sequence number,
timestamp and the client header); the rest is filler. With `compact_pool` the TX buffers
overlap: buffer *i* starts `stride` bytes after buffer *i-1* and owns only its headers
(LLC/SNAP + IPv4 + UDP + 76-byte iperf2 header = 112 bytes, 128 with the A-MSDU subframe
header). Its payload tail is the following buffers' headers, and the last buffer's
zero-filled tail. Every buffer still has the full length; only the RAM shrinks
(14 x 1470-byte buffers: ~4.5 KB instead of ~23 KB). The control buffer (FIN, server
report) stays separate.

Requirements: the HW must only read TX buffers (never write them), and the payload of a
queued buffer may change while it waits (other buffers get new sequence numbers). That is
harmless for iperf2 (UDP checksum 0, the IPv4 checksum covers only the IP header), but if
the HW reads a buffer twice with link encryption on (once for the MIC, once to send), the
MIC can mismatch and the peer drops the frame. Turn it off if the HW may read a buffer
more than once.

## Usage

```c
static bmi b;
static _Alignas(8) uint8_t pool[64 * 1024];

bmi_init(&b, &plat, &cfg, pool, sizeof pool);
bmi_tx_start(&b);                       /* or bmi_rx_start(&b) */
while (bmi_get_state(&b) != BMI_TX_DONE) {
    /* driver: bmi_rx_input[_chain]() for RX frames, bmi_tx_done() for completions */
    bmi_tx_poll(&b);
}
bmi_result r; bmi_get_result(&b, &r);  /* r.local; r.peer when r.peer_valid */
```

See `port/template/port.c` for a fuller skeleton.

## PC side

The target never answers ARP, so give the PC a static neighbour entry:

```
sudo ip neigh replace <target-ip> lladdr <target-mac> dev <wifi-if> nud permanent
iperf -s -u                              # target in TX mode
iperf -c <target-ip> -u -b 1000M -t 10   # target in RX mode
```

## Host interop tests (Linux TAP)

`port/linux-tap/bmi_tap.c` emulates the WiFi hardware on a TAP device (it also
answers ARP, which is test-harness only), so the library can run against stock
iperf2:

```
sudo tools/tap-setup.sh     # one time: bmi0, 192.168.77.1 (PC) / 192.168.77.2 (target)
tools/interop.sh            # TX/RX x MSDU/A-MSDU against iperf built from ../iperf2-code
```

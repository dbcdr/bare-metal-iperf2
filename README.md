# bare-metal-iperf2

An iperf2-compatible UDP client (max-rate TX) and server (RX) for bare-metal
targets that can only send and receive raw WiFi frames. No OS, no sockets, no IP
stack, no heap. Works against a stock `iperf` (iperf2) on a PC.

- **TX:** every frame is built once, up front, in a buffer pool. Each push writes
  only the 16-byte iperf sequence number and timestamp per datagram. The IPv4
  header is constant (Don't-Fragment set, fixed ID) and the UDP checksum is 0.
- **RX:** parses decrypted 802.11 data frames (any header variant, A-MSDU or
  single MSDU, contiguous or in a chain of fixed-size buffers) and counts loss,
  out-of-order and jitter the way iperf2 does. At the end it sends iperf2's
  server report back to the client.

License: Apache-2.0 (see `LICENSE`).

## Contents

- [Build and test](#build-and-test)
- [Porting to real hardware](#porting-to-real-hardware)
  - [What to compile](#what-to-compile)
  - [Addresses and topology](#addresses-and-topology)
  - [Platform hooks](#platform-hooks)
  - [TX: handing buffers to the hardware](#tx-handing-buffers-to-the-hardware)
  - [RX: delivering received frames](#rx-delivering-received-frames)
  - [Main loop](#main-loop)
  - [Results](#results)
  - [Bring-up checklist](#bring-up-checklist)
- [Configuration](#configuration-bmi_cfg-start-from-bmi_cfg_defaults)
- [Compact TX pool](#compact-tx-pool-compact_pool)
- [PC side](#pc-side)
- [Host interop tests (Linux TAP)](#host-interop-tests-linux-tap)

## Build and test

```
make            # build/libbmiperf.a  (C23; gcc 13 falls back to -std=c2x)
make test       # host unit tests with ASan/UBSan (twice: runtime and compile-time RX buffer size)
make template   # compile-check of port/template/port.c
make pcap       # build/bmi-pcap: writes TX frames (with an emulated 802.11 header) to a pcap
                #   build/bmi-pcap [--amsdu] [--no-compact] [--frames N] [--len BYTES] [--batch N] out.pcap
make tidy       # clang-tidy (config in .clang-tidy); e.g. make tidy TIDY=clang-tidy-20
```

Also builds warning-free with clang (`make CC=clang-20 test`). Extra flags go in
`CFLAGS` on the command line, e.g. `make CFLAGS='-O2 -DBMI_RX_BUF_SIZE=512'`.

## Porting to real hardware

`port/template/port.c` is a compile-checked skeleton with every hardware-specific spot
marked `PORT:`. This section is what you need to fill it in.

### What to compile

- Sources: `src/*.c`. Include path: `include/` (public API: `include/bmiperf.h`).
  The library sources also include each other's headers from `src/`.
- Language: C23. Tested with gcc 13.3 (`-std=c2x`), clang 20 (`-std=c23`) on x86-64,
  and clang 20 for Cortex-M0 (`--target=thumbv6m-none-eabi -ffreestanding`), all
  warning-free with `-Wall -Wextra -Werror`.
- Dependencies: `memcpy`, `memset`, `memmove`, `memcmp`, plus the compiler's runtime
  helpers for 64-bit multiply/divide (`__aeabi_lmul`, `__aeabi_uldivmod`, ... on ARM).
  No heap, no floating point, no `printf`, no OS.
- Portable: all multi-byte fields are read and written byte by byte, so any CPU
  endianness works and there are no unaligned accesses.
- Footprint (Cortex-M0, clang `-Os`): about 6.5 KB of code, no static data.
  `sizeof(bmi)` is 568 bytes on a 32-bit target. The TX pool comes from your memory,
  sized by `bmi_pool_bytes(&cfg)`: about 4.7 KB for the defaults (14 x 1470-byte
  datagrams, compact pool), about 23 KB with `compact_pool = false`. Stack: about
  700 bytes on the deepest path (RX of a chained frame that triggers the server
  report), plus whatever your `tx()` hook uses.
- Optional: if your RX buffers have a fixed size, build the library with
  `-DBMI_RX_BUF_SIZE=<size>`. The chain walker then uses it as a constant: no
  division per MSDU (on Cortex-M0 this removes the `__aeabi_uidiv` calls from it).
  `bmi_cfg_defaults()` sets `rx_buf_size` to it and `bmi_init()` rejects any other
  value. Only the library needs the define.

### Addresses and topology

All addresses are given by you; the library does no ARP and learns nothing.

- `own_mac`, `own_ip`: the target.
- `peer_mac`, `peer_ip`: the PC running iperf. IPs are in host byte order
  (`192.168.1.10` is `0xC0A8010A`).
- `peer_mac` is the PC's own MAC, not the access point's, when the PC is behind an AP
  (station mode). It goes into the A-MSDU subframe DA (and is what the hardware
  should use as DA in the 802.11 header). If the PC *is* the AP, it is the AP's MAC.

On TX, the hardware builds the 802.11 header. For a station sending through an AP
that is: QoS Data, To DS = 1, Addr1 = BSSID, Addr2 = `own_mac`, Addr3 = `peer_mac`
(for an A-MSDU, Addr3 = BSSID and the DA is in each subframe), A-MSDU Present bit
in QoS Control set in A-MSDU mode. `make pcap` produces reference frames with
exactly this header (see `port/pcap/bmi_pcap.c`), useful to compare with an air
capture.

### Platform hooks

Fill in a `bmi_platform`:

| hook | what it must do |
|------|-----------------|
| `now_us(ctx)` | monotonic microsecond clock, 64-bit, never going backwards |
| `tx(ctx, bufs, n, amsdu)` | hand `n` (1..7) buffers to the hardware; return how many it accepted, counting from the first (0 = busy) |
| `log(ctx, msg)` | optional, may be NULL (currently not called) |

`ctx` is passed back unchanged; also `on_interval` gets it.

The clock: the library stamps each datagram with it (seconds and microseconds of
`now_us`), and the PC computes jitter from those stamps, so only differences matter.
It is not wall-clock time, so the PC's latency / `--trip-times` output is
meaningless; loss, jitter and throughput are fine. It must not wrap during a test.

### TX: handing buffers to the hardware

Each `bmi_txbuf` has `data` and `len`: the bytes to send, without the 802.11 header.

- MSDU mode (`amsdu == false`): each buffer is one frame body, starting at LLC/SNAP
  (`AA AA 03 00 00 00 08 00`, then IPv4, UDP, iperf payload).
- A-MSDU mode (`amsdu == true`): the `n` buffers are the subframes of ONE A-MSDU, in
  order: DA/SA/length, LLC/SNAP, IPv4, UDP, payload, padded to 4 bytes. The last one
  is unpadded unless `amsdu_pad_last` is set. The hardware concatenates them.

A-MSDU is chosen per test by the user through `cfg.amsdu`; the `amsdu` argument of
`tx()` is always equal to it, for every frame of the test (data, FIN and, in RX mode,
the server report). If the driver takes the choice per call, pass it on; if it is a
driver or HW mode, set that mode from `cfg.amsdu` before `bmi_tx_start()` /
`bmi_rx_start()`. RX does not depend on `cfg.amsdu`: both framings are accepted.

A port for a driver call of the form `tx(void *payload[], uint32_t sizes[], int n)`:

```c
static int port_tx(void *ctx, bmi_txbuf *const bufs[], unsigned n, bool amsdu) {
    void *p[BMI_MAX_BATCH]; uint32_t sz[BMI_MAX_BATCH];
    for (unsigned i = 0; i < n; i++) { p[i] = bufs[i]->data; sz[i] = bufs[i]->len; }
    int k = wifi_tx(p, sz, (int)n);   /* amsdu == cfg.amsdu: per-call flag or preset HW mode */
    return k < 0 ? 0 : k;      /* accepted count; 0 = busy, try again later */
}
```

Rules:

- **Partial acceptance.** If `tx()` returns `k < n`, buffers `k..n-1` stay with the
  library, which offers them again on a later `bmi_tx_poll()` with the same sequence
  numbers. In A-MSDU mode a partial accept sends the first `k` subframes as one
  A-MSDU (its last subframe padded) and the rest later as another; if your driver
  can, accept an A-MSDU all or nothing (return `n` or 0).
- **Completion.** When the hardware has finished with an accepted buffer, call
  `bmi_tx_done(b, buf)` from the main loop. If the driver copies the data inside
  `tx()`, you may call it right away, even from inside `tx()`. Until then the buffer
  must not be reused; once all buffers are done, the pool memory is free.
  If your driver reports completion by data pointer, map it back:

  ```c
  static bmi_txbuf *txbuf_of(bmi *b, const void *data) {
      for (unsigned i = 0; i <= b->cfg.pool_count; i++)    /* data slots + control slot */
          if (b->bufs[i].data == data) return &b->bufs[i];
      return NULL;
  }
  ```

  `bmi_tx_done()` ignores pointers that are not in-flight buffers of this instance,
  so a stray or double completion is harmless.
- **The hardware must not write to TX buffers**, and with the default compact pool
  the bytes of a queued buffer past its first 112 (128 with A-MSDU) may change while
  it waits (see [Compact TX pool](#compact-tx-pool-compact_pool)). If the hardware
  reads a buffer more than once (e.g. once for the MIC, once to send), set
  `compact_pool = false`.
- **Memory and DMA.** Buffers are 4-byte aligned (the pool start is aligned to 8).
  If the DMA engine needs a particular RAM region, put the pool memory there; if
  the CPU has a data cache, clean `data..data+len` before handing a buffer to the
  hardware (the library writes 16 bytes per datagram before each `tx()` call).
- `tx()` is called from `bmi_tx_poll()` and, in RX mode, from inside
  `bmi_rx_input*()` (to send the server report). It must not call `bmi_tx_poll()` /
  `bmi_rx_input*()` itself.

### RX: delivering received frames

Pass every received 802.11 data frame (decrypted, FCS removed) to the library,
**from the main loop** — if your driver signals RX in an interrupt, queue the frame
there and deliver it from the main loop.

- Contiguous frame: `bmi_rx_input(b, frame, len)`.
- Frame stored in a chain of equal-size buffers: `bmi_rx_input_chain(b, bufs, nbufs,
  len)` with `cfg.rx_buf_size` (or `BMI_RX_BUF_SIZE`) set to the buffer size. Frame
  byte *i* is at `bufs[i / rx_buf_size][i % rx_buf_size]`; an A-MSDU is one chain;
  `len` is the frame length (the last buffer may be partly used). Chains too short
  for `len` are ignored.
- The frame is read in place; only header bytes that cross a buffer boundary are
  copied (at most 256 bytes per MSDU, to the stack). Nothing is kept after the call,
  so the buffers can go back to the hardware as soon as it returns.
- Deliver everything; there is no need to filter. Non-data frames, other protocols,
  other IPs/ports and IP fragments are skipped cheaply. Frames are not filtered by
  MAC address, only by IPv4 source/destination and UDP port.
- If the hardware leaves the CCMP/GCMP header after the 802.11 header, set
  `rx_skip_after_hdr` (8 for CCMP/GCMP); if it leaves the MIC at the end, set
  `rx_trim_tail` (8 for CCMP-128, 16 for CCMP-256/GCMP).
- The hardware must reassemble 802.11 fragments; the library expects whole MSDUs.

### Main loop

```c
static bmi b;
static _Alignas(8) uint8_t pool[POOL_BYTES];      /* >= bmi_pool_bytes(&cfg) */

bmi_cfg cfg; bmi_cfg_defaults(&cfg);
/* ... addresses, amsdu, duration_ms ... */
if (bmi_init(&b, &plat, &cfg, pool, sizeof pool) != BMI_OK) { /* bad cfg or pool too small */ }

bmi_tx_start(&b);                                  /* or bmi_rx_start(&b) */
for (;;) {
    /* driver: bmi_rx_input[_chain]() for each RX frame, bmi_tx_done() for each completion */
    bmi_tx_poll(&b);                               /* harmless in RX mode */
    bmi_state s = bmi_get_state(&b);
    if (s == BMI_TX_DONE || s == BMI_RX_DONE) break;
}
bmi_result r; bmi_get_result(&b, &r);
```

- **TX:** call `bmi_tx_poll()` as often as you can; each call sends up to
  `pool_count` datagrams, in `tx()` calls of up to `batch`, then returns. After
  `duration_ms` it sends the FIN and waits for the server report (retrying every
  10 ms, giving up after about 2 s), then the state is `BMI_TX_DONE`. Keep
  delivering RX frames during that time: the report arrives as a received frame.
- **RX:** the test is driven by received frames; `bmi_tx_poll()` is not needed. The
  first datagram starts the session; the client's FIN ends it (`BMI_RX_DONE`) and
  the server report is sent. Until a client sends, the library waits forever; stop
  it from your side if needed (just stop calling it). If a client vanishes without
  a FIN, a different client (another source port) takes over after 1 s of silence.
  In `BMI_RX_DONE` a repeated FIN gets the report again and a new client starts a new
  session, so you can keep delivering frames to run tests back to back.
- **Restart:** `bmi_tx_start()` / `bmi_rx_start()` work from `BMI_IDLE`,
  `BMI_TX_DONE` and `BMI_RX_DONE`, and return `BMI_ESTATE` while the hardware still
  holds buffers (call `bmi_tx_done()` for them first). `bmi_init()` again also works
  once no buffer is in the hardware.
- Errors: `BMI_EINVAL` (bad config or NULL hook), `BMI_ENOMEM` (pool too small),
  `BMI_ESTATE` (wrong state / buffers still in the hardware).
- Optional progress: set `interval_ms` and `on_interval`; the callback gets the
  stats of the last interval (called from `bmi_tx_poll()` or `bmi_rx_input*()`).

### Results

`bmi_get_result()` fills `r.local` (this side) and, in TX mode, `r.peer` with the
PC server's report when `r.peer_valid` is true.

| field | TX `local` | RX `local` / TX `peer` |
|-------|------------|------------------------|
| `bytes` | UDP payload bytes sent | UDP payload bytes received |
| `datagrams` | datagrams sent | highest sequence number seen |
| `lost` | — | lost datagrams (as iperf2 reports them) |
| `out_of_order` | — | out-of-order datagrams |
| `jitter_us` | — | jitter, microseconds |
| `duration_us` | `bmi_tx_start()` to the last datagram sent | first to last datagram received |

Throughput = `bytes * 8 / duration_us` Mbit/s.

### Bring-up checklist

1. `make test` on the host; build the library with your toolchain and flags.
2. Implement `now_us` and check it counts microseconds (compare with a stopwatch over
   10 s).
3. Generate reference frames with `make pcap` and compare one with what your driver
   sends (air capture or driver debug), header and body.
4. PC: static neighbour entry for the target (see [PC side](#pc-side)), then
   target TX against `iperf -s -u`: the PC must see the datagrams and the target must
   end with `r.peer_valid`.
5. Target RX with the PC as client; check `r.local` against the PC's numbers.
6. Raise `pool_count` if `bmi_tx_poll()` often finds all buffers in the hardware;
   repeat with `amsdu = true` to test A-MSDU (the PC side must accept it).

## Configuration (`bmi_cfg`, start from `bmi_cfg_defaults`)

| field | default | meaning |
|-------|---------|---------|
| `own_mac`, `own_ip`, `peer_mac`, `peer_ip` | — | all user-provided; no ARP, no learning (IPs in host byte order) |
| `own_port`, `peer_port` | 5001 | UDP ports (target listens on `own_port`, sends to `peer_port`) |
| `payload_len` | 1470 | TX UDP payload (iperf `-l`), 76..2251 |
| `duration_ms` | 10000 | TX test length |
| `amsdu` | false | A-MSDU framing for everything the target sends, chosen per test (peer must accept it); RX takes both |
| `batch` | 7 | datagrams per `tx()` call, 1..7 |
| `amsdu_pad_last` | false | pad the last A-MSDU subframe too |
| `pool_count` | 14 | TX buffers (batch..4096); raise it if the HW holds buffers long |
| `compact_pool` | true | overlap TX buffers to save RAM (see below) |
| `interval_ms`, `on_interval` | 0 | optional per-interval stats callback |
| `rx_skip_after_hdr`, `rx_trim_tail` | 0 | leftover crypto header / MIC bytes |
| `rx_buf_size` | 512 | buffer size for `bmi_rx_input_chain()`; fixed when built with `BMI_RX_BUF_SIZE` |

`bmi_pool_bytes(&cfg)` gives the size of the pool memory you pass to `bmi_init()`
(0 if the configuration is invalid).

## Compact TX pool (`compact_pool`)

A stock iperf2 server reads only the first 76 bytes of the UDP payload (sequence number,
timestamp and the client header); the rest is filler. With `compact_pool` the TX buffers
overlap: buffer *i* starts `stride` bytes after buffer *i-1* and owns only its headers
(LLC/SNAP + IPv4 + UDP + 76-byte iperf2 header = 112 bytes, 128 with the A-MSDU subframe
header). Its payload tail is the following buffers' headers, and the last buffer's
zero-filled tail. Every buffer still has the full length; only the RAM shrinks
(14 x 1470-byte buffers: ~4.7 KB instead of ~23 KB). The control buffer (FIN, server
report) stays separate.

Requirements: the HW must only read TX buffers (never write them), and the payload of a
queued buffer may change while it waits (other buffers get new sequence numbers). That is
harmless for iperf2 (UDP checksum 0, the IPv4 checksum covers only the IP header), but if
the HW reads a buffer twice with link encryption on (once for the MIC, once to send), the
MIC can mismatch and the peer drops the frame. Turn it off if the HW may read a buffer
more than once.

## PC side

Use iperf2 (`iperf`, not `iperf3`). Tested against iperf 2.2.3.

The target never answers ARP, so give the PC a static neighbour entry:

```
sudo ip neigh replace <target-ip> lladdr <target-mac> dev <wifi-if> nud permanent
iperf -s -u                                  # target in TX mode
iperf -c <target-ip> -u -b 1000M -t 10       # target in RX mode
```

- Ports: the PC server listens on `peer_port` (iperf `-p`, default 5001); in RX mode
  the PC client must send to `own_port`.
- Sizes: datagrams must not be IP-fragmented (the target ignores fragments and does
  not fragment). With a 1500-byte MTU keep the UDP payload at or below 1472
  (`payload_len` on the target, `-l` on the PC client; the default 1470 fits).
  For a target `payload_len` above 1470, start the PC server with `-l` at least
  that large.
- `-e` shows more statistics; ignore its latency figures (the target's timestamps
  are not wall-clock time).

## Host interop tests (Linux TAP)

`port/linux-tap/bmi_tap.c` emulates the WiFi hardware on a TAP device (it also
answers ARP, which is test-harness only, and delivers RX frames as 512-byte
chains), so the library can run against stock iperf2:

```
sudo tools/tap-setup.sh     # one time: bmi0, 192.168.77.1 (PC) / 192.168.77.2 (target)
tools/interop.sh            # TX (compact and full pool) and RX, MSDU and A-MSDU,
                            # against iperf built from ../iperf2-code
```

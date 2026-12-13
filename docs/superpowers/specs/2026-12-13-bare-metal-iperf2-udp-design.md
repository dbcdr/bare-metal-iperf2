# Bare-metal iperf2 (UDP RX/TX) — Design

Date: 2026-12-13
Status: approved (design), builder-checked

## Intent

Measure WiFi UDP throughput on a bare-metal target against a stock iperf2
running on a PC. The target has no OS, no sockets and no IP stack; it can only
send and receive frames through a vendor WiFi API. We want the target to act
as an iperf2 UDP **client** (TX, max rate) and as an iperf2 UDP **server**
(RX), interoperating with unmodified `iperf` built from `../iperf2-code`.

TX must cost as few CPU cycles per frame as possible so the measured rate
reflects the radio, not the CPU: frames are pre-built once and only the bare
minimum is patched per push.

## Goals

- UDP TX at maximum rate (no pacing), interoperable with `iperf -s -u` on the
  PC, including the end-of-test FIN exchange and parsing of the server report
  (loss, jitter, out-of-order) the PC sends back.
- UDP RX as an iperf2 server for `iperf -c <target> -u -b <rate>` on the PC:
  loss, out-of-order, jitter computed the way iperf2 does, and the server
  report sent back so the PC client prints full results.
- Two TX framing modes, user-selected per peer (depends on whether the peer
  supports A-MSDU):
  - **MSDU mode**: each buffer = LLC/SNAP + IPv4 + UDP + iperf payload.
    The HW adds the 802.11 header.
  - **A-MSDU mode**: each buffer = A-MSDU subframe header (DA/SA/length) +
    LLC/SNAP + IPv4 + UDP + iperf payload + padding to 4 bytes (none after the
    last subframe — see "Left to the builder"). Up to 7 buffers per TX call;
    the HW adds the 802.11 header.
- RX accepts full 802.11 data frames (decrypted by HW, FCS removed by HW), with
  or without A-MSDU.
- Portable C23, no heap, no OS, no libc beyond `memcpy`/`memset`.

## Non-goals

TCP; rate-limited/paced UDP; IPv6; multiple parallel streams; bidirectional
(`-d`, `--full-duplex`, `-R`) tests; IP fragmentation (payload must fit in one
frame); iperf2 enhanced (`-e`) extended stats / trip-times / histograms /
isochronous; ICMP; DHCP; ARP (neither answering nor sending) and any
address learning — all IPs and MACs are provided by the user. The PC side
needs a static neighbour entry for the target (`ip neigh add <target-ip>
lladdr <target-mac> dev <if>`).

## Anti-goals

- Per-frame work that grows with frame size (checksumming payloads, memsets,
  rebuilding headers) on the TX hot path.
- Any OS/threads/malloc dependency creeping into the library core.
- Wire format that "mostly" works but makes stock iperf2 misreport (e.g.
  wrong seqno width causing bogus loss).

## License

Apache License 2.0 (user decision). `LICENSE` holds the full Apache-2.0 text;
copyright "The bare-metal-iperf2 authors". No iperf2 code is copied, only its
wire format (needed for interoperability), so iperf2's notices are not carried.
Every source file has a short header: copyright + `SPDX-License-Identifier: Apache-2.0`.

## Constraints / known platform facts

- TX API: user provides payload; HW adds the 802.11 MAC header. For A-MSDU,
  up to 7 frames per call; we build subframe headers ourselves.
- RX: full 802.11 frame (MAC header + LLC or A-MSDU body), already decrypted,
  FCS checked and stripped.
- TX buffer ownership after the TX call is not yet known. Design assumes the
  HW may hold buffers asynchronously; the platform returns them via
  `bmi_tx_done()`. If the real API copies synchronously, the port calls
  `bmi_tx_done()` immediately and the pool can be small.
- Execution context (user-confirmed): all library entry points
  (`bmi_tx_poll`, `bmi_rx_input`, `bmi_tx_done`) are called from the single
  main loop, never from interrupts. No locking/atomics needed; `tx()` may be
  called from inside `bmi_rx_input()` (server report goes out inline).
- Topology (Claude's default, user to correct): target is a station
  associated to an AP; the PC peer is behind/through that AP. HW sends every
  frame to the AP (RA = BSSID). A-MSDU subframe DA = PC's MAC, SA = own MAC.
  On RX (FromDS frames) the real source is addr3 (addr2 = AP); 4-address
  frames use addr4. (Only relevant for filtering; nothing is learned.)
- RX crypto leftovers: if the HW leaves a CCMP/GCMP header or MIC in the
  frame, `bmi_cfg` has `rx_skip_after_hdr` / `rx_trim_tail` (default 0).

## Approaches considered

1. **New small C23 library reusing only iperf2's wire layouts and stats math**
   — *chosen*. Minimal, deterministic, no runtime deps, easy to make the TX hot
   path ~16 bytes of writes per datagram.
2. **Port/strip iperf2 sources** — rejected: C++, threads, sockets, reporter
   thread, dynamic allocation; nearly everything would be removed anyway.
3. **Put a small IP stack (e.g. lwIP) underneath and port iperf2's socket
   path** — rejected: per-packet stack overhead and copies contradict the
   "pre-built frames, minimal update" goal.

## Design

### Platform interface (user-provided)

```c
typedef struct bmi_txbuf bmi_txbuf;      // opaque pool entry: {data*, len, ...}

typedef struct {
    void     *ctx;
    uint64_t (*now_us)(void *ctx);       // monotonic microseconds
    // Submit n (1..7) buffers. amsdu=true => buffers are A-MSDU subframes of
    // one frame. Returns number accepted (0 = busy, try later).
    int      (*tx)(void *ctx, bmi_txbuf *const bufs[], unsigned n, bool amsdu);
    void     (*log)(void *ctx, const char *msg);   // optional
} bmi_platform;
```

Library entry points (names indicative):

- `bmi_init(bmi *, const bmi_platform *, const bmi_cfg *, void *pool_mem, size_t pool_size)`
- `bmi_tx_start(bmi *)` / `bmi_tx_poll(bmi *)` — call poll from the main loop.
- `bmi_rx_start(bmi *)` — enter server mode.
- `bmi_rx_input(bmi *, const uint8_t *frame, size_t len)` — every RX frame.
- `bmi_tx_done(bmi *, bmi_txbuf *)` — HW released a buffer.
- `bmi_get_stats(bmi *, bmi_stats *)`, optional interval callback in cfg.

State is all in the caller-owned `bmi` struct plus caller-provided pool memory.

### Configuration (`bmi_cfg`)

Own MAC + IPv4, peer MAC + IPv4 (all user-provided, never discovered or
learned; peer MAC is the A-MSDU subframe DA), local/remote UDP ports (default 5001),
UDP payload length (iperf `-l`, default 1470), test duration, A-MSDU on/off,
subframes per A-MSDU (1..7), pool size, report interval.

### TX path (client)

Pool build (once, at `bmi_tx_start`): every buffer is fully formed —
[A-MSDU subframe hdr] + LLC/SNAP (`AA AA 03 00 00 00 08 00`) + IPv4 + UDP +
iperf `client_udp_testhdr` + zero payload.

- IPv4: DF set, fixed IP ID (legal for atomic datagrams, RFC 6864), so the
  IP header and its checksum are constant and computed once.
- UDP checksum = 0 (legal for IPv4), so payload changes need no checksum work.
- iperf header: same content stock iperf2 puts in every UDP datagram
  (`Settings_GenerateClientHdr`, `iperf2-code/src/Settings.cpp` ~3570):
  `HEADER_SEQNO64B | HEADER_EXTEND` plus version fields etc. Written once.

Per push (`bmi_tx_poll`): take up to K free buffers (K = subframes per A-MSDU
in A-MSDU mode; in MSDU mode a batch of up to 7 separate frames), read
`now_us()` **once per batch**, and for each buffer write only
`UDP_datagram{id, tv_sec, tv_usec, id2}` (16 bytes, big-endian 64-bit seqno
split id/id2). Submit via `tx()`. Rejected/busy → keep buffers, retry next
poll.

End of test: when duration expires, send FIN datagrams (negative seqno, per
iperf2 client behaviour) and repeat at intervals until the server report
(`UDP_datagram` + `struct server_hdr`, see `write_UDP_AckFIN`,
`iperf2-code/src/Reports.c:1310`) arrives via `bmi_rx_input`, or retries are
exhausted. Parse it into `bmi_stats` (bytes, datagrams, errors/lost,
out-of-order, jitter, 64-bit extensions).

The FIN/report-carrying buffers are separate from the hot-path pool so the
hot path never branches on test phase beyond the duration check.

### RX path (server)

`bmi_rx_input` parsing:

1. 802.11 FC: data type only (ignore mgmt/ctrl, null-data). Header length:
   24, +6 if ToDS&FromDS (4-addr), +2 QoS Control if QoS subtype, +4 HT
   Control if QoS and the Order bit is set.
2. A-MSDU Present bit (QoS Control bit 7) → iterate subframes
   (DA 6 | SA 6 | len 2 | LLC+data | pad to 4); otherwise one MSDU.
3. LLC/SNAP ethertype: 0x0800 IPv4 → continue; anything else dropped.
4. IPv4: version 4, no fragments, dst = our IP, proto UDP, dst port = ours.
   (IP header checksum verification: optional, off by default — HW already
   validated FCS.)
5. iperf datagram: first packet with positive seqno starts a session
   (record peer UDP port, start time; accept only the configured peer IP, honour `HEADER_SEQNO64B` like
   `Listener.cpp` ~1193). Per packet: bytes, datagrams, loss/out-of-order by
   seqno gaps, jitter (RFC 1889 running estimator from sender timestamp vs
   local `now_us()`), matching iperf2 server semantics.
6. Negative seqno (FIN): finalize stats and send the server report
   (`UDP_datagram` + `server_hdr`, flags `HEADER_VERSION1 | HEADER_SEQNO64B`)
   back to the client. Resend once per FIN received (the iperf2 client
   retransmits FIN until it gets the report); ignore further data after FIN
   until a new session starts.

RX must not allocate or copy payloads; only headers are read.

### Results

`bmi_stats`: bytes, datagrams, lost, out-of-order, jitter (us), duration,
computed throughput; for TX also the peer-reported values. Optional interval
callback every N seconds with interval stats.

### Repository layout

```
bare-metal-iperf2/
  include/bmiperf.h          public API
  src/                       library (wire.c, tx.c, rx.c, wifi80211.c)
  port/linux-tap/            host shim emulating the WiFi API over a TAP dev
  port/template/             skeleton port for the real target
  tests/                     host unit tests
  Makefile                   builds lib, tests, shim (gcc/clang -std=c23)
  docs/
```

### Testing

- Unit tests (host): 802.11 header length variants, A-MSDU walking incl.
  padding/truncated frames, pool build byte-exact against
  known-good frames, per-push patch only touches the 16 seqno/ts bytes,
  loss/out-of-order/jitter math, server report encode/decode.
- Interop (host): `port/linux-tap` acts as the WiFi HW — on TX it strips our
  LLC/SNAP (or splits A-MSDU subframes) and writes Ethernet frames to a TAP
  device; on RX it wraps Ethernet frames from TAP into synthetic 802.11 data
  frames (QoS, optionally A-MSDU). Run against stock `iperf` built from
  `../iperf2-code`: target TX → `iperf -s -u`, and `iperf -c -u -b ...` →
  target RX, in both framing modes; PC output must show sane results and a
  received server report.

## Calls made by Claude (for review)

- Addressing (user-decided): own/peer IP and MAC are all user-provided; no
  ARP and no learning. Interop tests add a static neighbour entry on the PC.

- Fixed IP ID + DF, UDP checksum 0 → per-push update is seqno + timestamp only.
- Timestamp read once per batch (≤7 datagrams), not per datagram.
- TX buffer release via `bmi_tx_done()` callback; pool size configurable.
- C23 with `-std=c23`, Makefile build, Linux TAP shim for interop tests.
- STA-behind-AP topology default (see Constraints); the TAP shim fabricates
  FromDS QoS data frames accordingly.
- Scope stops at host interop + a template target port (`port/template/`);
  on-target cycle/throughput measurement happens when the real port exists.
- Configurable RX header skip / tail trim for HW that leaves crypto fields.

## Left to the builder

- Exact struct/func naming and file split.
- Whether the last A-MSDU subframe carries padding (802.11 says no; check what
  the HW API expects — make it a cfg flag if unsure).
- FIN retry count/interval for TX (mirror iperf2 client: ~10 tries).
- Byte-order helpers and packed-struct vs offset-based header access.

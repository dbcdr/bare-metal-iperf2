# Bare-metal iperf2 UDP Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** A portable C23 library that runs iperf2 UDP client (max-rate TX) and server (RX) over a raw WiFi frame API, interoperable with stock iperf2.

**Architecture:** Pure library (`src/`, `include/bmiperf.h`) with no OS/heap; the platform supplies `now_us()` and `tx()` hooks and feeds RX frames in. TX uses a pool of fully pre-built frames and patches only the 16-byte iperf seqno/timestamp per datagram. A Linux TAP shim (`port/linux-tap/`) emulates the WiFi HW for interop tests against stock `iperf`.

**Tech Stack:** C23 (gcc 13 needs `-std=c2x`; Makefile probes `-std=c23` first), GNU make, Linux TAP for interop, stock iperf2 from `../iperf2-code`.

**Spec:** `docs/superpowers/specs/2026-12-13-bare-metal-iperf2-udp-design.md`

## Global Constraints

- Library code (`src/`, `include/`): no malloc, no OS calls, no libc beyond `memcpy`/`memset`/`memcmp`; `<stdint.h>`, `<stdbool.h>`, `<stddef.h>` only.
- All entry points are called from one main loop; no locking. `tx()` may be called from inside `bmi_rx_input()`.
- All IPs, MACs, ports are user-provided in `bmi_cfg`; no ARP, no learning. Non-matching traffic is dropped.
- Wire values are written with explicit big-endian byte helpers (never struct overlays), so the code is endian- and alignment-independent.
- Every source file starts with a short Apache-2.0 header: `Copyright (c) 2026 The bare-metal-iperf2 authors` + `SPDX-License-Identifier: Apache-2.0`.
- Build flags: `-std=c23` (fallback `-std=c2x`) `-Wall -Wextra -Werror -O2`; tests also build with `-fsanitize=address,undefined`.
- iperf2 constants (copy values, don't include iperf2 headers): `HEADER_VERSION1 0x80000000`, `HEADER_EXTEND 0x40000000`, `HEADER_SEQNO64B 0x08000000`, `SERVER_HEADER_EXTEND 0x40000000`, `IPERF_VERSION_MAJORHEX 0x00020002`, `IPERF_VERSION_MINORHEX 0x00030003`, `kDefault_UDPRate 1048576`.

## Review Focus

1. Malformed/truncated RX frames (length shorter than MAC header, A-MSDU subframe length running past frame end, IPv4 IHL/total-length inconsistent) → dropped with no out-of-bounds read (tested in Task 4 and Task 7 under ASan).
2. Unrelated traffic in RX (mgmt/ctrl/null-data frames, IPv6, IPv4 fragments, other IPs/ports, CLIENTHDRACK-style short UDP from the server) → ignored, stats unchanged (Task 4, Task 6, Task 7).
3. `tx()` returning busy (0) or partial (k < n) → no seqno gaps or duplicates on the wire; held buffers resubmitted unchanged (Task 6).
4. Lost FINs / lost server report → TX gives up after the retry budget and finishes with `peer_valid=false`; RX resends the report on each repeated FIN without changing stats (Task 6, Task 7).
5. PC runs a second iperf test after the first finished → RX starts a fresh session with reset stats; stale negative-seqno datagrams before any data are ignored (Task 7).

---

## File Structure

```
bare-metal-iperf2/
  Makefile                 lib (build/libbmiperf.a), test, tap targets
  .gitignore               build/
  include/bmiperf.h        public API: cfg, platform, stats, entry points
  src/bytes.h              put/get be16/be32 inline helpers (internal)
  src/iperf_wire.h         iperf2 constants + offsets (internal)
  src/core.c               bmi_init, cfg validation, pool sizing, state
  src/frame.c/.h           build TX frame headers, IPv4 checksum, client hdr, seq/ts patch
  src/report.c/.h          server report encode/decode
  src/rxstats.c/.h         loss / out-of-order / jitter accounting
  src/wifi80211.c/.h       802.11 header length, MSDU/A-MSDU iteration, IPv4/UDP filter
  src/tx.c                 TX engine (pool, poll, FIN, report wait)
  src/rx.c                 RX engine (session, FIN, report send)
  tests/check.h            minimal test macros (CHECK, CHECK_EQ, CHECK_MEM)
  tests/fake_platform.c/.h fake now_us/tx capturing submitted frames
  tests/test_*.c           one executable per module
  port/linux-tap/bmi_tap.c host shim: WiFi HW emulation over TAP + CLI
  port/template/port.c     skeleton for real target
  tools/tap-setup.sh       creates TAP device + static neighbour (sudo)
  tools/interop.sh         runs 4 interop cases against stock iperf
  README.md
```

---

### Task 1: Scaffold, public API, config validation

**Files:**
- Create: `Makefile`, `.gitignore`, `include/bmiperf.h`, `src/bytes.h`, `src/iperf_wire.h`, `src/core.c`, `tests/check.h`, `tests/test_core.c`

**Interfaces:**
- Produces (in `include/bmiperf.h`, exactly):

```c
#define BMI_MAX_BATCH 7

typedef struct bmi_txbuf {
    uint8_t  *data;      // start of payload handed to HW
    uint16_t  len;       // bytes to send
    uint16_t  index;     // pool slot
} bmi_txbuf;

typedef struct bmi_stats {
    uint64_t bytes;          // UDP payload bytes
    uint64_t datagrams;      // iperf: highest seqno seen (RX) / sent count (TX)
    uint64_t lost;           // RX: lost - out_of_order, clamped >= 0
    uint64_t out_of_order;
    uint32_t jitter_us;
    uint64_t duration_us;
} bmi_stats;

typedef struct bmi_platform {
    void     *ctx;
    uint64_t (*now_us)(void *ctx);
    int      (*tx)(void *ctx, bmi_txbuf *const bufs[], unsigned n, bool amsdu); // returns accepted count 0..n (prefix)
    void     (*log)(void *ctx, const char *msg);                                 // may be NULL
} bmi_platform;

typedef struct bmi_cfg {
    uint8_t  own_mac[6], peer_mac[6];
    uint32_t own_ip, peer_ip;          // host byte order
    uint16_t own_port, peer_port;      // default 5001 each
    uint16_t payload_len;              // UDP payload, default 1470
    uint32_t duration_ms;              // TX test length, default 10000
    bool     amsdu;                    // A-MSDU framing mode
    uint8_t  batch;                    // datagrams per tx() call, 1..7, default 7
    bool     amsdu_pad_last;           // pad last subframe too, default false
    uint16_t pool_count;               // >= batch, default 2*batch
    uint32_t interval_ms;              // 0 = no interval callback
    void   (*on_interval)(void *ctx, const bmi_stats *interval);
    uint16_t rx_skip_after_hdr;        // bytes after 802.11 hdr (crypto hdr), default 0
    uint16_t rx_trim_tail;             // bytes to drop at frame end (MIC), default 0
} bmi_cfg;

typedef enum { BMI_IDLE, BMI_TX_RUNNING, BMI_TX_FIN, BMI_TX_DONE,
               BMI_RX_WAITING, BMI_RX_RUNNING, BMI_RX_DONE } bmi_state;

typedef struct bmi_result { bmi_stats local; bmi_stats peer; bool peer_valid; } bmi_result;

typedef enum { BMI_OK = 0, BMI_EINVAL = -1, BMI_ENOMEM = -2, BMI_ESTATE = -3 } bmi_err;

typedef struct bmi bmi;  // full definition also in header (caller allocates); fields are private

void     bmi_cfg_defaults(bmi_cfg *cfg);
size_t   bmi_pool_bytes(const bmi_cfg *cfg);   // 0 if cfg invalid
bmi_err  bmi_init(bmi *b, const bmi_platform *p, const bmi_cfg *cfg, void *pool_mem, size_t pool_size);
bmi_err  bmi_tx_start(bmi *b);                 // Task 6
void     bmi_tx_poll(bmi *b);                  // Task 6
void     bmi_tx_done(bmi *b, bmi_txbuf *buf);  // Task 6
bmi_err  bmi_rx_start(bmi *b);                 // Task 7
void     bmi_rx_input(bmi *b, const uint8_t *frame, size_t len); // Task 7
bmi_state bmi_get_state(const bmi *b);
void     bmi_get_result(const bmi *b, bmi_result *out);
```
- `struct bmi` is defined in the header (so callers can allocate it statically) with internal fields; later tasks add fields.
- `src/bytes.h`: `static inline void put_be16(uint8_t*,uint16_t)`, `put_be32`, `get_be16`, `get_be32`.
- `src/iperf_wire.h`: Global-Constraints constants, `#define BMI_UDP_DGRAM_LEN 16`, `#define BMI_CLIENT_HDR_LEN 76` (UDP_datagram 16 + client_hdr_v1 24 + client_hdrext 36), `#define BMI_SERVER_RPT_LEN 128` (16 + server_hdr_v1 40 + extension 60 + extension2 12), `#define BMI_SUBFRAME_HDR 14`, `#define BMI_LLC_LEN 8`, `#define BMI_IPV4_LEN 20`, `#define BMI_UDP_LEN 8`.

Validation rules for `bmi_init` (return `BMI_EINVAL`): `batch` 0 or > 7; `pool_count < batch`; `payload_len < BMI_CLIENT_HDR_LEN` (76) or `payload_len > 2304 - 14 - 8 - 20 - 8 - 3` (2251, 802.11 MSDU max minus our headers/pad); `pool_size < bmi_pool_bytes(cfg)` → `BMI_ENOMEM`; `p->now_us` or `p->tx` NULL → `BMI_EINVAL`.

Pool layout (`bmi_pool_bytes`): `pool_count + 1` slots (extra = control frame for FIN / server report), each slot `round_up4(14 + 8 + 20 + 8 + max(payload_len, BMI_SERVER_RPT_LEN) + 3)` bytes, plus `pool_count + 1` `bmi_txbuf` descriptors and a `uint16_t` free stack of `pool_count`. Pool memory is caller-provided; `bmi_init` carves it (align to 8).

- [ ] **Step 1: Write Makefile and `tests/check.h`.** Makefile: `CSTD := $(shell echo 'int main(void){}' | $(CC) -std=c23 -x c - -o /dev/null 2>/dev/null && echo c23 || echo c2x)`; targets `all` (`build/libbmiperf.a` from `src/*.c`), `test` (builds each `tests/test_*.c` + `tests/fake_platform.c` + lib with ASan/UBSan into `build/tests/`, runs all, fails on first non-zero exit), `tap` (`build/bmi-tap`), `clean`. `check.h`: `CHECK(cond)`, `CHECK_EQ(a,b)` (prints both as `long long`), `CHECK_MEM(a,b,n)` (hex dump on mismatch); each failure increments a global and `TEST_MAIN_END()` returns non-zero if any failed.
- [ ] **Step 2: Write failing tests in `tests/test_core.c`:** `test_defaults` (after `bmi_cfg_defaults`: ports 5001, payload_len 1470, duration 10000, batch 7, pool_count 14, amsdu false); `test_rejects_bad_batch` (batch 0 and 8 → `BMI_EINVAL`); `test_rejects_small_payload` (75 → `BMI_EINVAL`, 76 → `BMI_OK`); `test_rejects_big_payload` (2252 → `BMI_EINVAL`, 2251 → OK); `test_rejects_small_pool` (`pool_size = bmi_pool_bytes(&cfg) - 1` → `BMI_ENOMEM`); `test_rejects_null_hooks`; `test_state_idle_after_init` (`bmi_get_state == BMI_IDLE`).
- [ ] **Step 3: Run `make test`** — expect link/compile failure (functions missing).
- [ ] **Step 4: Implement `include/bmiperf.h`, `src/bytes.h`, `src/iperf_wire.h`, `src/core.c`** with the license header on each file; `bmi_tx_start`/`bmi_rx_start` etc. may be absent until their tasks (tests here don't call them).
- [ ] **Step 5: Run `make test`** — expect `test_core: all passed`, exit 0. Also `make` builds `build/libbmiperf.a` with no warnings.
- [ ] **Step 6: Commit** `git add Makefile .gitignore include src tests && git commit -m "Scaffold library, public API and config validation"`

---

### Task 2: TX frame builder and per-datagram patch

**Files:**
- Create: `src/frame.h`, `src/frame.c`, `tests/test_frame.c`

**Interfaces:**
- Consumes: `bmi_cfg`, `bytes.h`, `iperf_wire.h` (Task 1).
- Produces (`src/frame.h`):

```c
// Writes [A-MSDU subframe hdr if amsdu] + LLC/SNAP + IPv4 + UDP headers for a UDP payload of udp_payload_len.
// Returns offset of the UDP payload within dst.
size_t   bmi_frame_build_headers(uint8_t *dst, const bmi_cfg *cfg, bool amsdu, uint16_t udp_payload_len);
uint16_t bmi_ipv4_checksum(const uint8_t *hdr20);                // RFC 1071 over 20 bytes, checksum field treated as-is
void     bmi_frame_write_client_hdr(uint8_t *iperf, const bmi_cfg *cfg); // bytes 16..75 of iperf payload
static inline void bmi_frame_patch(uint8_t *iperf, int64_t id, uint32_t tv_sec, uint32_t tv_usec); // bytes 0..15 only
size_t   bmi_frame_amsdu_padded_len(size_t subframe_len);        // round up to 4
```

Exact header values:
- A-MSDU subframe: DA = `peer_mac`, SA = `own_mac`, length (BE16) = `8 + 20 + 8 + udp_payload_len` (excludes padding).
- LLC/SNAP: `AA AA 03 00 00 00 08 00`.
- IPv4: `45 00`, total length = `28 + udp_payload_len`, ID `00 00`, flags/frag `40 00` (DF), TTL `40`, proto `11`, checksum computed, src = `own_ip`, dst = `peer_ip`.
- UDP: sport = `own_port`, dport = `peer_port`, length = `8 + udp_payload_len`, checksum `00 00`.
- iperf client header (offsets from iperf payload start, BE32 unless noted): 16 flags = `HEADER_SEQNO64B|HEADER_EXTEND` (`0x48000000`); 20 numThreads = 1; 24 mPort = `peer_port`; 28 mBufLen = `payload_len`; 32 mWinBand = 0; 36 mAmount = `(uint32_t)-(int32_t)(duration_ms/10)`; 40 type = 0; 44 length = 0; 48 upperflags BE16 = 0; 50 lowerflags BE16 = 0; 52 version_u = `0x00020002`; 56 version_l = `0x00030003`; 60 reserved BE16 = 0; 62 tos BE16 = 0; 64 lRate = `1048576`; 68 uRate = 0; 72 TCPWritePrefetch = 0. Bytes 76..payload_len-1 are zero.
- `bmi_frame_patch`: offset 0 id = low 32 bits of `id`, 4 tv_sec, 8 tv_usec, 12 id2 = high 32 bits of `id` (two's complement, so negative ids set id2 = 0xFFFFFFFF).

- [ ] **Step 1: Write failing tests in `tests/test_frame.c`** using cfg own 02:00:00:00:00:02 / 192.168.77.2, peer 02:00:00:00:00:01 / 192.168.77.1, ports 5001/5001, payload_len 1470, duration 10000:
  - `test_msdu_headers_exact`: returned offset == 36; first 36 bytes equal the literal array `AA AA 03 00 00 00 08 00 | 45 00 05 DA 00 00 40 00 40 11 CS CS C0 A8 4D 02 C0 A8 4D 01 | 13 89 13 89 05 C6 00 00` where `CS CS` is checked separately: `bmi_ipv4_checksum` over the written header (with its checksum in place) returns 0.
  - `test_amsdu_headers_exact`: offset == 50; first 14 bytes `02 00 00 00 00 01 02 00 00 00 00 02 05 E2`, then same 36 bytes as above.
  - `test_ipv4_checksum_known`: RFC 1071 example header `45 00 00 73 00 00 40 00 40 11 00 00 C0 A8 00 01 C0 A8 00 C7` → `0xB861`.
  - `test_client_hdr_fields`: every offset listed above has the listed value; bytes 76..1469 zero.
  - `test_patch_only_touches_16_bytes`: fill a 1470-byte buffer with 0x5A, patch id=0x0000000100000002, sec=3, usec=4 → bytes 0..15 = `00 00 00 02 00 00 00 03 00 00 00 04 00 00 00 01`, bytes 16..1469 still 0x5A.
  - `test_patch_negative_id`: id = -5 → bytes 0..3 `FF FF FF FB`, 12..15 `FF FF FF FF`.
  - `test_amsdu_padded_len`: 1520→1520, 1521→1524, 1523→1524.
- [ ] **Step 2: Run `make test`** — expect `test_frame` compile failure.
- [ ] **Step 3: Implement `src/frame.c`/`frame.h`.**
- [ ] **Step 4: Run `make test`** — all pass.
- [ ] **Step 5: Commit** `git commit -m "Add TX frame builder and seqno/timestamp patch"`

---

### Task 3: Server report encode/decode

**Files:**
- Create: `src/report.h`, `src/report.c`, `tests/test_report.c`

**Interfaces:**
- Consumes: `bmi_stats`, `bytes.h`, `iperf_wire.h`.
- Produces:

```c
// Writes UDP_datagram (id = fin_id, ts 0) + full server_hdr (BMI_SERVER_RPT_LEN bytes total). Returns BMI_SERVER_RPT_LEN.
size_t bmi_report_encode(uint8_t *dst, int64_t fin_id, const bmi_stats *s);
// Accepts len >= 16 + 40 and HEADER_VERSION1 set; uses 64-bit extension2 fields if HEADER_SEQNO64B and len >= 128.
bool   bmi_report_decode(const uint8_t *udp_payload, size_t len, bmi_stats *out);
```

Field mapping (offsets from start of UDP payload; server_hdr_v1 starts at 16), mirroring `write_UDP_AckFIN` (`iperf2-code/src/Reports.c:1310`) and its reader (`Reports.c:1230-1250`):
- 16 flags = `HEADER_VERSION1|HEADER_SEQNO64B`; 20 total_len1 = bytes>>32; 24 total_len2 = bytes low; 28 stop_sec = duration_us/1e6; 32 stop_usec = duration_us%1e6; 36 error_cnt = lost low; 40 outorder_cnt = ooo low; 44 datagrams = datagrams low; 48 jitter1 = jitter_us/1e6; 52 jitter2 = jitter_us%1e6.
- 56..115 server_hdr_extension: all zero except 108 cntIPG = datagrams/seconds (0 if duration < 1 s) and 112 IPGsum = 1.
- 116 error_cnt2 = lost>>32; 120 outorder_cnt2 = ooo>>32; 124 datagrams2 = datagrams>>32.

- [ ] **Step 1: Failing tests:** `test_report_roundtrip` (stats bytes=0x1_0000_0005, datagrams=0x2_0000_0003, lost=7, ooo=2, jitter_us=1234567, duration_us=10_500_000 → encode then decode gives identical struct, encode returns 128); `test_report_flags_bytes` (bytes 16..19 == `88 00 00 00`, 28..35 == `00 00 00 0A 00 07 A1 20`); `test_decode_rejects_short` (55 bytes → false); `test_decode_rejects_no_version1` (flags 0 → false); `test_decode_32bit_only` (flags HEADER_VERSION1 only, len 56 → high halves ignored); `test_decode_stock_client_hdr_ack_ignored` (any 52-byte buffer, the CLIENTHDRACK size, → false).
- [ ] **Step 2: Run `make test`** — fails.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run `make test`** — pass.
- [ ] **Step 5: Commit** `git commit -m "Add iperf2 server report encode/decode"`

---

### Task 4: 802.11 RX parsing and IPv4/UDP filter

**Files:**
- Create: `src/wifi80211.h`, `src/wifi80211.c`, `tests/test_wifi80211.c`

**Interfaces:**
- Consumes: `bmi_cfg`, `bytes.h`.
- Produces:

```c
// Returns MAC header length (24 / +6 four-address / +2 QoS / +4 HTC when QoS and Order bit), or -1 if not a
// data frame carrying data (type != 2, or subtype with "no data" bit 0x4 set) or len too short.
int  bmi_80211_hdr_len(const uint8_t *f, size_t len, bool *amsdu);
typedef void (*bmi_msdu_fn)(void *u, const uint8_t *llc, size_t len);
// Calls fn once per MSDU (LLC onwards). Applies rx_skip_after_hdr / rx_trim_tail. Returns number of MSDUs delivered.
int  bmi_80211_for_each_msdu(const uint8_t *f, size_t len, uint16_t skip, uint16_t trim, bmi_msdu_fn fn, void *u);
// Validates LLC/SNAP (AA AA 03 00 00 00 08 00), IPv4 (ver 4, IHL >= 5, total_len <= len, no MF and frag offset 0,
// proto 17, src == peer_ip, dst == own_ip), UDP (dport == own_port, udp len consistent).
// On success returns pointer to UDP payload, sets *plen and *sport.
const uint8_t *bmi_ipv4_udp_payload(const uint8_t *llc, size_t len, const bmi_cfg *cfg, size_t *plen, uint16_t *sport);
```

FC is little-endian: byte0 bits 2-3 type, 4-7 subtype; byte1 bit0 ToDS, bit1 FromDS, bit7 Order. QoS = subtype bit 3 (0x8). A-MSDU Present = QoS control byte0 bit 7. A-MSDU subframe: 14-byte header (length BE16 at +12), then `length` bytes, then pad to 4 except after last.

Test frames built by a helper in the test file `static size_t mk_frame(uint8_t *out, uint8_t fc0, uint8_t fc1, bool amsdu, const uint8_t *body, size_t blen)`.

- [ ] **Step 1: Failing tests:** `test_hdrlen_plain_data` (FC 08 02 → 24, amsdu false); `test_hdrlen_qos` (88 02 → 26); `test_hdrlen_4addr_qos` (88 03 → 32); `test_hdrlen_qos_htc` (88 82 → 30); `test_hdrlen_nonqos_order_no_htc` (08 82 → 24); `test_hdrlen_rejects_mgmt` (80 00 → -1); `test_hdrlen_rejects_null` (48 01 and C8 01 → -1); `test_hdrlen_short` (len 25 for QoS → -1); `test_amsdu_flag` (QoS ctrl 0x80 → amsdu true); `test_single_msdu_delivered` (1 callback with correct ptr/len); `test_amsdu_three_subframes` (lengths 100, 101, 102 with pads 0,3 → 3 callbacks with those lengths, last unpadded); `test_amsdu_truncated_subframe` (second subframe length overruns frame → first delivered only, returns 1, no ASan error); `test_skip_and_trim` (skip 8, trim 8 → LLC found after 8-byte fake CCMP hdr, len reduced by 16); `test_udp_filter_accepts` (valid packet → payload ptr/len/sport); `test_udp_filter_rejects` table: wrong ethertype 0x86DD, wrong dst IP, wrong src IP, wrong dport, proto 6, MF set, frag offset 1, IHL 4, total_len > len → each NULL.
- [ ] **Step 2: Run `make test`** — fails.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run `make test`** — pass, no sanitizer reports.
- [ ] **Step 5: Commit** `git commit -m "Add 802.11/A-MSDU RX parsing and IPv4/UDP filter"`

---

### Task 5: RX statistics (loss, out-of-order, jitter)

**Files:**
- Create: `src/rxstats.h`, `src/rxstats.c`, `tests/test_rxstats.c`

**Interfaces:**
- Produces:

```c
typedef struct bmi_rxstats {
    uint64_t first_rx_us, last_rx_us;
    uint64_t bytes, lost_raw, ooo;
    int64_t  max_id;            // starts 0
    int64_t  last_transit_us;   bool have_transit;
    uint64_t jitter_q4;         // jitter * 16, microseconds
    uint64_t jitter_sum_q4, jitter_cnt;
} bmi_rxstats;
void bmi_rxstats_reset(bmi_rxstats *s);
void bmi_rxstats_packet(bmi_rxstats *s, int64_t id, uint64_t sent_us, uint64_t rx_us, uint32_t bytes); // id > 0 only
void bmi_rxstats_final(const bmi_rxstats *s, bmi_stats *out);
```

Rules (from `iperf2-code/src/Reporter.c:1483-1500`, `:935-1000`, `:2036-2050`, `Reports.c:1348`):
- if `id != max_id + 1`: if `id < max_id + 1` → `ooo++`, else `lost_raw += id - max_id - 1`. `max_id = max(max_id, id)`.
- transit = `rx_us - sent_us` (signed); from 2nd packet: `D = |transit - last_transit|`, `jitter_q4 += D - jitter_q4/16` (Q4 form of J += (D − J)/16); add `jitter_q4` to `jitter_sum_q4`, `jitter_cnt++`.
- final: `datagrams = max_id`; `lost = max(lost_raw - ooo, 0)`; `out_of_order = ooo`; `jitter_us = jitter_cnt ? jitter_sum_q4/jitter_cnt/16 : 0`; `duration_us = last_rx_us - first_rx_us`; `bytes`.

- [ ] **Step 1: Failing tests:** `test_in_order_no_loss` (ids 1..100 → datagrams 100, lost 0, ooo 0); `test_gap_counts_loss` (1,2,5,6 → lost 2); `test_reorder` (1,2,4,3,5 → lost 0 (1 raw − 1 ooo), ooo 1, datagrams 5); `test_duplicate_counts_ooo` (1,2,2,3 → ooo 1, lost 0 clamped); `test_constant_transit_zero_jitter` (sent=rx−500 every packet → jitter 0); `test_jitter_alternating` (transit alternates 1000/2000 µs for 1000 packets → jitter_us within 5% of the value a double-precision reference loop computing J+=(|D|−J)/16 and averaging gives, computed in the test); `test_bytes_and_duration`.
- [ ] **Step 2: Run** — fails. **Step 3: Implement.** **Step 4: Run** — pass.
- [ ] **Step 5: Commit** `git commit -m "Add iperf2-compatible RX loss/ooo/jitter accounting"`

---

### Task 6: TX engine

**Files:**
- Create: `src/tx.c`, `tests/fake_platform.h`, `tests/fake_platform.c`, `tests/test_tx.c`
- Modify: `include/bmiperf.h` (add TX fields to `struct bmi`), `src/core.c` (pool carving if not done)

**Interfaces:**
- Consumes: frame builder (Task 2), report decode (Task 3), wifi80211 parse/filter (Task 4, used by `bmi_rx_input` in TX states — `rx.c` from Task 7 dispatches; in this task add `void bmi_tx_handle_udp(bmi *b, const uint8_t *p, size_t len)` in `tx.c`, declared in `src/internal.h`, and a minimal `bmi_rx_input` in `tx.c` that parses and calls it while in `BMI_TX_FIN`; Task 7 moves `bmi_rx_input` to `rx.c` and keeps that dispatch).
- Produces: `bmi_tx_start`, `bmi_tx_poll`, `bmi_tx_done`, behaviour below; `tests/fake_platform.h`:

```c
typedef struct fake_plat {
    uint64_t now;               // test advances manually
    int      accept_limit;      // -1 = accept all; else max accepted per call
    bool     auto_release;      // call bmi_tx_done immediately on accept
    bmi     *b;   // tests declare fake_plat as a static global (≈9 MB capture buffer)
    uint8_t  frames[4096][2304]; size_t frame_len[4096]; bool frame_amsdu[4096]; unsigned nframes; // copies of accepted bufs
    unsigned calls;
} fake_plat;
void fake_plat_init(fake_plat *f, bmi_platform *p);
int64_t fake_frame_iperf_id(const fake_plat *f, unsigned i, bool amsdu); // decodes id/id2 from captured frame
```

Behaviour:
- `bmi_tx_start`: state IDLE→TX_RUNNING (else `BMI_ESTATE`); builds every pool slot fully once (headers + client hdr), sets `buf.len` = MSDU: `36 + payload_len`; A-MSDU: padded length; next_id = 1; records start time.
- `bmi_tx_poll` in TX_RUNNING, loop: (1) if `now - start >= duration` → enter TX_FIN; (2) if a held (rejected) batch exists, resubmit it unchanged; (3) else pop up to `batch` free slots (stop if none), read `now_us()` once, convert to sec/usec once, `bmi_frame_patch` each with consecutive ids; in A-MSDU mode set the last buffer's `len` to the unpadded length unless `amsdu_pad_last` (restore padded len for the others); call `tx()`; accepted prefix counts as sent (`stats.datagrams`, `bytes += payload_len`); remainder kept as held batch, loop exits. Exit loop when `tx` returns less than n or pool empty.
- Interval callback: if `interval_ms` and `on_interval` set, once per poll check time and report the delta since last interval.
- TX_FIN: uses the control slot (same headers, payload copied from slot 0's client header). Send FIN with id `-(next_id)`, then every 10 ms (iperf `RETRYTIMER`) while no report, send `-(++next_id)`; give up after 200 FINs (iperf `RETRYCOUNT` = 2 s) → TX_DONE with `peer_valid=false`. The control slot is only reused after `bmi_tx_done` returned it; if not yet returned, skip that retry.
- While in TX_FIN, an RX UDP payload from peer that `bmi_report_decode` accepts → store as `result.peer`, `peer_valid=true`, TX_DONE. Others ignored.
- `result.local`: datagrams sent, bytes, duration_us = time of last data batch − start.

- [ ] **Step 1: Failing tests in `tests/test_tx.c`** (cfg batch 7, pool 14, duration 1000 ms, payload 1470, fake auto_release):
  - `test_ids_consecutive_msdu`: poll with time fixed → 14 frames captured in 2 calls of 7; ids 1..14; each `amsdu=false`; frame len 1506.
  - `test_amsdu_batches`: amsdu=true → calls have n=7, `amsdu=true`, subframe lens padded to 4 except last; ids 1..7 then 8..14.
  - `test_timestamp_once_per_batch`: all 7 datagrams of a call share tv_sec/tv_usec equal to `now`.
  - `test_only_seq_ts_change`: frames 1 and 9 (same slot reused) differ only in bytes [iperf+0, iperf+16).
  - `test_busy_resubmits_same`: accept_limit=3 → after polls, captured ids strictly 1,2,3,4,... no gap/dup; held buffers resubmitted with their original ids.
  - `test_no_release_stalls`: auto_release=false → after 14 datagrams further polls send nothing; after `bmi_tx_done` on 7 bufs, 7 more go out.
  - `test_fin_after_duration`: advance now past 1000 ms → next poll sends FIN with id `-(last_id+1)`, state TX_FIN.
  - `test_fin_retries_and_gives_up`: no report; advance 10 ms per poll for 200 polls → 200 FIN frames with ids decreasing by 1; then state TX_DONE, peer_valid false.
  - `test_report_completes`: in TX_FIN feed an 802.11 QoS FromDS frame carrying a UDP packet from peer to own port with `bmi_report_encode` payload → state TX_DONE, peer matches.
  - `test_report_wrong_port_ignored`: same but dport+1 → still TX_FIN.
  - `test_interval_callback`: interval_ms 100 → callback invoked once per 100 ms of fake time with datagram deltas summing to total.
- [ ] **Step 2: Run** — fails. **Step 3: Implement `src/tx.c`, `src/internal.h`, `tests/fake_platform.*`.** **Step 4: Run `make test`** — pass.
- [ ] **Step 5: Commit** `git commit -m "Add TX engine with pre-built pool, FIN exchange and report parsing"`

---

### Task 7: RX engine (server)

**Files:**
- Create: `src/rx.c`, `tests/test_rx.c`
- Modify: `src/tx.c` (move `bmi_rx_input` out), `include/bmiperf.h` (RX fields in `struct bmi`)

**Interfaces:**
- Consumes: wifi80211 (Task 4), rxstats (Task 5), report encode (Task 3), frame builder (Task 2) for the reply, `bmi_tx_handle_udp` (Task 6).
- Produces: `bmi_rx_start`, `bmi_rx_input` (dispatches to TX FIN handling when in TX states).

Behaviour:
- `bmi_rx_start`: IDLE or RX_DONE → RX_WAITING (else `BMI_ESTATE`); pre-builds the control slot headers for a `BMI_SERVER_RPT_LEN` payload.
- Per UDP payload (len ≥ 16) from `bmi_ipv4_udp_payload`: decode id = `id | (id2<<32)` if HEADER_SEQNO64B is set in flags at offset 16 and payload ≥ 20, else sign-extended 32-bit `id`.
  - RX_WAITING / RX_DONE: id ≤ 0 → ignore (stale). id > 0 → reset `bmi_rxstats`, record peer sport, state RX_RUNNING, account packet.
  - RX_RUNNING: sport != recorded → ignore. id > 0 → `bmi_rxstats_packet(id, sent_us from tv_sec/tv_usec, now_us(), payload len)`. id < 0 → finalize into `result.local`, state RX_DONE, send report.
  - RX_DONE, same sport, id < 0 → resend the same report (stats unchanged).
- Report send: control slot, UDP dport = recorded sport, sport = own_port, `bmi_report_encode(fin_id = id)`; IPv4 total length/checksum recomputed for the report length (control slot only — not the hot path); one `tx()` call with n=1 and `amsdu=cfg.amsdu`. If control slot not yet released, skip (client will retransmit FIN).
- Interval callback as TX (checked in `bmi_rx_input` using the `now_us()` already read).

- [ ] **Step 1: Failing tests in `tests/test_rx.c`** (helper builds 802.11 QoS FromDS frames, optional A-MSDU of k datagrams, from peer to own IP/port with given ids and timestamps):
  - `test_session_starts_on_first_positive`: ids -3, -2 (stale) then 1..10 → state RX_RUNNING, then FIN -11 → RX_DONE, `result.local.datagrams == 10`, lost 0.
  - `test_loss_reported`: 1..10 without 4,5 → report sent with error_cnt 2; decode captured tx frame with `bmi_report_decode` to check; captured frame UDP dport == client sport.
  - `test_amsdu_rx`: 3 A-MSDU frames × 7 datagrams → 21 datagrams, lost 0.
  - `test_repeat_fin_resends_same_report`: FINs -11, -12, -13 → 3 report frames, identical bytes 16..127, stats unchanged.
  - `test_other_sport_ignored_during_session`.
  - `test_second_session_resets`: after RX_DONE, ids 1..5 + FIN → new result datagrams 5.
  - `test_noise_ignored`: mgmt frame, null-data, IPv6 LLC, wrong IP, wrong port, fragment, truncated A-MSDU interleaved → stats identical to clean run.
  - `test_32bit_client_ids`: flags without HEADER_SEQNO64B, id2 garbage → ids taken from 32-bit field.
- [ ] **Step 2: Run** — fails. **Step 3: Implement `src/rx.c`.** **Step 4: Run `make test`** — all test executables pass (including Task 6's after the move).
- [ ] **Step 5: Commit** `git commit -m "Add RX server engine with iperf2 server report"`

---

### Task 8: Linux TAP shim and interop with stock iperf2

**Files:**
- Create: `port/linux-tap/bmi_tap.c`, `tools/tap-setup.sh`, `tools/interop.sh`
- Modify: `Makefile` (`tap` target → `build/bmi-tap`), `.gitignore` (`build/`)

**Interfaces:**
- Consumes: public API only (`include/bmiperf.h`).
- Produces: `build/bmi-tap` CLI:
  `bmi-tap --dev bmi0 --own-ip 192.168.77.2 --own-mac 02:00:00:00:00:02 --peer-ip 192.168.77.1 --peer-mac <bmi0 mac> --mode tx|rx [--amsdu] [--batch N] [--len 1470] [--time 10] [--port 5001] [--interval 1] [--rx-amsdu]`
  Prints interval lines and a final line `RESULT mode=<tx|rx> datagrams=… bytes=… lost=… ooo=… jitter_us=… peer_valid=<0|1>` (+ `PEER …` line when valid). Exit 0 on TX_DONE/RX_DONE, 2 on error.

Shim behaviour (plays the WiFi HW):
- `tx()`: MSDU mode: buffer = LLC+IP… → Ethernet frame `dst=peer_mac, src=own_mac, ethertype from SNAP bytes 6-7`, body after LLC. A-MSDU mode: for each subframe use its DA/SA, length field for body length (skip LLC). Write each Ethernet frame to the TAP fd, call `bmi_tx_done` immediately, return n (on `EAGAIN` return count written so far).
- RX: non-blocking read from TAP; wrap each Ethernet frame into an 802.11 QoS data FromDS frame: FC `88 02`, duration 0, addr1 = own_mac, addr2 = `02:00:00:00:00:AA` (fake BSSID), addr3 = Ethernet src, seq 0, QoS ctrl `00 00` (or `80 00` with `--rx-amsdu`, body as a single A-MSDU subframe with DA/SA/len), then LLC/SNAP + Ethernet payload. Call `bmi_rx_input`.
- `now_us` = `CLOCK_MONOTONIC`. Main loop: read all pending RX frames, then `bmi_tx_poll` in TX mode; exit when state DONE (RX: also exit after `--time` + 5 s with no session).

`tools/tap-setup.sh` (run with sudo once): `ip tuntap add dev bmi0 mode tap user $SUDO_USER; ip addr add 192.168.77.1/24 dev bmi0; ip link set bmi0 up; ip neigh replace 192.168.77.2 lladdr 02:00:00:00:00:02 dev bmi0 nud permanent`.

`tools/interop.sh`: builds stock iperf out-of-tree into `build/iperf2` (`../../../iperf2-code/configure && make`, skip if built; fallback `IPERF=${IPERF:-/usr/bin/iperf}`), then runs 4 cases, each asserting with grep:
1. TX MSDU: `iperf -s -u -B 192.168.77.1 -i 1` in background; `bmi-tap --mode tx --time 5` → RESULT has `peer_valid=1` and PEER datagrams ≥ 99% of local datagrams; iperf server output shows a final line with `0/` or low loss percentage.
2. TX A-MSDU (`--amsdu --batch 7`): same assertions.
3. RX: `bmi-tap --mode rx` in background; `iperf -c 192.168.77.2 -u -b 100M -t 5 -i 1` → iperf client output contains `Server Report:` and no `WARNING: did not receive ack`; bmi-tap RESULT datagrams equals the report's datagram count.
4. RX with `--rx-amsdu`: same.

- [ ] **Step 1: Write `port/linux-tap/bmi_tap.c`, Makefile `tap` target, `tools/tap-setup.sh`.**
- [ ] **Step 2: Run `make tap`** — builds with no warnings.
- [ ] **Step 3: Ask the user to run `! sudo tools/tap-setup.sh`** (needs root; one-time).
- [ ] **Step 4: Write `tools/interop.sh`; run it** — expect `4/4 interop cases passed`. On failure, capture `tcpdump -i bmi0 -w build/fail.pcap` and compare against a stock-client capture before changing library code.
- [ ] **Step 5: Commit** `git commit -m "Add Linux TAP shim and interop tests against stock iperf2"`

---

### Task 9: Target port template and README

**Files:**
- Create: `port/template/port.c`, `README.md`

**Interfaces:**
- Consumes: public API.

- [ ] **Step 1: Write `port/template/port.c`**: static `bmi`, static pool array sized by a `#define BMI_POOL_BYTES` the porter sets (with a `_Static_assert`-style runtime check via `bmi_pool_bytes`), stub `now_us`/`tx` with `/* PORT: ... */` comments stating the contract (prefix-accept return, call `bmi_tx_done` when HW releases buffer, buffer `data` starts at LLC/SNAP or A-MSDU subframe header), example main loop for TX and RX, and an RX driver callback calling `bmi_rx_input`. Must compile: add `make template` target compiling it with `-c` only.
- [ ] **Step 2: Write `README.md`**: what it is, license note (Apache-2.0), build/test commands, platform contract (hooks, buffer ownership, main-loop-only), cfg fields table, PC-side commands (`iperf -s -u`, `iperf -c <ip> -u -b <rate>`, static neighbour entry), TAP interop instructions.
- [ ] **Step 3: Run `make && make test && make template`** — all succeed.
- [ ] **Step 4: Commit** `git commit -m "Add target port template and README"`

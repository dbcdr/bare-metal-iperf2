/*
 * Copyright (c) 2026 The bare-metal-iperf2 authors
 * SPDX-License-Identifier: Apache-2.0
 */
#include <string.h>
#include "wifi80211.h"
#include "bytes.h"
#include "iperf_wire.h"

int bmi_80211_hdr_len(const uint8_t *f, size_t len, bool *amsdu) {
    *amsdu = false;
    if (len < 24) return -1;
    uint8_t type = (f[0] >> 2) & 3, subtype = f[0] >> 4;
    if (type != 2 || (subtype & 0x4)) return -1;  /* data frames only, not "no data" subtypes */
    size_t h = 24;
    if ((f[1] & 3) == 3) h += 6;                   /* ToDS and FromDS: addr4 */
    if (subtype & 0x8) {                           /* QoS */
        if (len < h + 2) return -1;
        *amsdu = (f[h] & 0x80) != 0;
        h += 2;
        if (f[1] & 0x80) h += 4;                   /* +HTC */
    }
    if (len < h) return -1;
    return (int)h;
}

#define BMI_80211_HDR_MAX 36   /* 24 + addr4 6 + QoS 2 + HTC 4 */

/* The walker is inlined into each entry point, so with a compile-time buffer size
 * (BMI_RX_BUF_SIZE) the divisions below become constants (a shift and a mask for 512). */
#if defined(__GNUC__) || defined(__clang__)
#define BMI_WALK_INLINE static inline __attribute__((always_inline))
#else
#define BMI_WALK_INLINE static inline
#endif

#ifdef BMI_RX_BUF_SIZE
static_assert(BMI_RX_BUF_SIZE > 0, "BMI_RX_BUF_SIZE must be positive");
#endif

typedef struct { const uint8_t *const *bufs; size_t bs; } chain;

/* n contiguous bytes at frame offset off (off + n <= frame length): in place when they sit in
 * one buffer, else gathered into scratch. */
BMI_WALK_INLINE const uint8_t *chain_view(chain c, size_t off, size_t n, uint8_t *scratch) {
    size_t i = off / c.bs, o = off % c.bs;
    if (o + n <= c.bs) return c.bufs[i] + o;
    for (uint8_t *d = scratch; n; i++, o = 0) {
        size_t k = c.bs - o < n ? c.bs - o : n;
        memcpy(d, c.bufs[i] + o, k);
        d += k; n -= k;
    }
    return scratch;
}

BMI_WALK_INLINE void deliver(chain c, size_t off, size_t len, bmi_msdu_fn fn, void *u) {
    uint8_t scratch[BMI_RX_PEEK];
    size_t a = len < BMI_RX_PEEK ? len : BMI_RX_PEEK;
    fn(u, (bmi_view){chain_view(c, off, a, scratch), a, len});
}

BMI_WALK_INLINE int walk(chain c, size_t len, uint16_t skip, uint16_t trim, bmi_msdu_fn fn, void *u) {
    uint8_t hs[BMI_80211_HDR_MAX], ss[BMI_SUBFRAME_HDR];
    size_t hn = len < BMI_80211_HDR_MAX ? len : BMI_80211_HDR_MAX;
    bool amsdu;
    int h = bmi_80211_hdr_len(chain_view(c, 0, hn, hs), hn, &amsdu);
    if (h < 0) return 0;
    size_t start = (size_t)h + skip;
    if (len < trim || len - trim <= start) return 0;
    size_t blen = len - trim - start;
    if (!amsdu) { deliver(c, start, blen, fn, u); return 1; }

    int n = 0;
    size_t off = 0;                                   /* relative to the body: padding is too */
    while (off + BMI_SUBFRAME_HDR <= blen) {
        size_t sl = get_be16(chain_view(c, start + off, BMI_SUBFRAME_HDR, ss) + 12);
        if (sl == 0 || sl > blen - off - BMI_SUBFRAME_HDR) break;
        deliver(c, start + off + BMI_SUBFRAME_HDR, sl, fn, u);
        n++;
        off = (off + BMI_SUBFRAME_HDR + sl + 3) & ~(size_t)3;
    }
    return n;
}

int bmi_80211_for_each_msdu(const uint8_t *f, size_t len, uint16_t skip, uint16_t trim,
                            bmi_msdu_fn fn, void *u) {
    if (!len) return 0;
    const uint8_t *one[1] = {f};
    return walk((chain){one, len}, len, skip, trim, fn, u);
}

int bmi_80211_for_each_msdu_chain(const uint8_t *const bufs[], unsigned nbufs, size_t bufsz,
                                  size_t len, uint16_t skip, uint16_t trim, bmi_msdu_fn fn, void *u) {
#ifdef BMI_RX_BUF_SIZE
    if (bufsz != BMI_RX_BUF_SIZE) return 0;
    const size_t bs = BMI_RX_BUF_SIZE;      /* compile-time constant from here on */
#else
    const size_t bs = bufsz;
    if (!bs) return 0;
#endif
    if (!len || (len + bs - 1) / bs > nbufs) return 0;
    return walk((chain){bufs, bs}, len, skip, trim, fn, u);
}

static const uint8_t llc_snap_ipv4[BMI_LLC_LEN] = {0xAA, 0xAA, 0x03, 0x00, 0x00, 0x00, 0x08, 0x00};

bool bmi_ipv4_udp_payload(bmi_view m, const bmi_cfg *c, bmi_view *payload, uint16_t *sport) {
    if (m.avail < BMI_LLC_LEN + BMI_IPV4_LEN + BMI_UDP_LEN) return false;
    if (memcmp(m.p, llc_snap_ipv4, BMI_LLC_LEN) != 0) return false;
    const uint8_t *ip = m.p + BMI_LLC_LEN;
    if ((ip[0] >> 4) != 4) return false;
    size_t ihl = (size_t)(ip[0] & 0xF) * 4;
    if (ihl < BMI_IPV4_LEN) return false;
    size_t hdrs = BMI_LLC_LEN + ihl + BMI_UDP_LEN;
    if (hdrs > m.avail) return false;               /* IPv4 options past the readable part */
    size_t total = get_be16(ip + 2);
    if (total < ihl + BMI_UDP_LEN || total > m.len - BMI_LLC_LEN) return false;
    if (get_be16(ip + 6) & 0x3FFF) return false;    /* MF or fragment offset */
    if (ip[9] != 17) return false;
    if (get_be32(ip + 12) != c->peer_ip || get_be32(ip + 16) != c->own_ip) return false;
    const uint8_t *udp = ip + ihl;
    size_t ulen = get_be16(udp + 4);
    if (ulen < BMI_UDP_LEN || ulen > total - ihl) return false;
    if (get_be16(udp + 2) != c->own_port) return false;
    *sport = get_be16(udp);
    payload->p = udp + BMI_UDP_LEN;
    payload->len = ulen - BMI_UDP_LEN;
    payload->avail = m.avail - hdrs < payload->len ? m.avail - hdrs : payload->len;
    return true;
}

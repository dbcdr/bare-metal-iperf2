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

int bmi_80211_for_each_msdu(const uint8_t *f, size_t len, uint16_t skip, uint16_t trim,
                            bmi_msdu_fn fn, void *u) {
    bool amsdu;
    int h = bmi_80211_hdr_len(f, len, &amsdu);
    if (h < 0) return 0;
    size_t start = (size_t)h + skip;
    if (len < trim || len - trim <= start) return 0;
    const uint8_t *body = f + start;
    size_t blen = len - trim - start;
    if (!amsdu) { fn(u, body, blen); return 1; }

    int n = 0;
    size_t off = 0;
    while (off + BMI_SUBFRAME_HDR <= blen) {
        size_t sl = get_be16(body + off + 12);
        if (sl == 0 || sl > blen - off - BMI_SUBFRAME_HDR) break;
        fn(u, body + off + BMI_SUBFRAME_HDR, sl);
        n++;
        off = (off + BMI_SUBFRAME_HDR + sl + 3) & ~(size_t)3;
    }
    return n;
}

static const uint8_t llc_snap_ipv4[BMI_LLC_LEN] = {0xAA, 0xAA, 0x03, 0x00, 0x00, 0x00, 0x08, 0x00};

const uint8_t *bmi_ipv4_udp_payload(const uint8_t *p, size_t len, const bmi_cfg *c,
                                    size_t *plen, uint16_t *sport) {
    if (len < BMI_LLC_LEN + BMI_IPV4_LEN + BMI_UDP_LEN) return NULL;
    if (memcmp(p, llc_snap_ipv4, BMI_LLC_LEN) != 0) return NULL;
    const uint8_t *ip = p + BMI_LLC_LEN;
    size_t avail = len - BMI_LLC_LEN;
    if ((ip[0] >> 4) != 4) return NULL;
    size_t ihl = (size_t)(ip[0] & 0xF) * 4;
    if (ihl < BMI_IPV4_LEN) return NULL;
    size_t total = get_be16(ip + 2);
    if (total < ihl + BMI_UDP_LEN || total > avail) return NULL;
    if (get_be16(ip + 6) & 0x3FFF) return NULL;    /* MF or fragment offset */
    if (ip[9] != 17) return NULL;
    if (get_be32(ip + 12) != c->peer_ip || get_be32(ip + 16) != c->own_ip) return NULL;
    const uint8_t *udp = ip + ihl;
    size_t ulen = get_be16(udp + 4);
    if (ulen < BMI_UDP_LEN || ulen > total - ihl) return NULL;
    if (get_be16(udp + 2) != c->own_port) return NULL;
    *sport = get_be16(udp);
    *plen = ulen - BMI_UDP_LEN;
    return udp + BMI_UDP_LEN;
}

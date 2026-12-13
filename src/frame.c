/*
 * Copyright (c) 2026 The bare-metal-iperf2 authors
 * SPDX-License-Identifier: Apache-2.0
 */
#include <string.h>
#include "frame.h"
#include "iperf_wire.h"

static const uint8_t llc_snap_ipv4[BMI_LLC_LEN] = {0xAA, 0xAA, 0x03, 0x00, 0x00, 0x00, 0x08, 0x00};

uint16_t bmi_ipv4_checksum(const uint8_t *h) {
    uint32_t sum = 0;
    for (int i = 0; i < BMI_IPV4_LEN; i += 2) sum += get_be16(h + i);
    while (sum >> 16) sum = (sum & 0xFFFF) + (sum >> 16);
    return (uint16_t)~sum;
}

size_t bmi_frame_build_headers_port(uint8_t *d, const bmi_cfg *c, bool amsdu,
                                    uint16_t plen, uint16_t dport) {
    size_t o = 0;
    if (amsdu) {
        memcpy(d, c->peer_mac, 6);
        memcpy(d + 6, c->own_mac, 6);
        put_be16(d + 12, (uint16_t)(BMI_L3L4_HDRS + plen));
        o = BMI_SUBFRAME_HDR;
    }
    memcpy(d + o, llc_snap_ipv4, BMI_LLC_LEN);
    o += BMI_LLC_LEN;

    uint8_t *ip = d + o;
    ip[0] = 0x45; ip[1] = 0x00;
    put_be16(ip + 2, (uint16_t)(BMI_IPV4_LEN + BMI_UDP_LEN + plen));
    put_be16(ip + 4, 0);          /* fixed ID: atomic datagram (DF), RFC 6864 */
    put_be16(ip + 6, 0x4000);     /* DF */
    ip[8] = 64; ip[9] = 17;
    put_be16(ip + 10, 0);
    put_be32(ip + 12, c->own_ip);
    put_be32(ip + 16, c->peer_ip);
    put_be16(ip + 10, bmi_ipv4_checksum(ip));
    o += BMI_IPV4_LEN;

    uint8_t *udp = d + o;
    put_be16(udp, c->own_port);
    put_be16(udp + 2, dport);
    put_be16(udp + 4, (uint16_t)(BMI_UDP_LEN + plen));
    put_be16(udp + 6, 0);         /* no UDP checksum (legal for IPv4) */
    return o + BMI_UDP_LEN;
}

size_t bmi_frame_build_headers(uint8_t *d, const bmi_cfg *c, bool amsdu, uint16_t plen) {
    return bmi_frame_build_headers_port(d, c, amsdu, plen, c->peer_port);
}

void bmi_frame_write_client_hdr(uint8_t *p, const bmi_cfg *c) {
    memset(p + BMI_UDP_DGRAM_LEN, 0, (size_t)c->payload_len - BMI_UDP_DGRAM_LEN);
    /* client_hdr_v1 */
    put_be32(p + 16, HEADER_SEQNO64B | HEADER_EXTEND);
    put_be32(p + 20, 1);                                   /* numThreads */
    put_be32(p + 24, c->peer_port);                        /* mPort */
    put_be32(p + 28, c->payload_len);                      /* mBufLen */
    put_be32(p + 32, 0);                                   /* mWinBand */
    put_be32(p + 36, (uint32_t)-(int32_t)(c->duration_ms / 10)); /* mAmount: time mode, 10 ms units */
    /* client_hdrext */
    put_be32(p + 52, IPERF_VERSION_MAJORHEX);
    put_be32(p + 56, IPERF_VERSION_MINORHEX);
    put_be32(p + 64, KDEFAULT_UDPRATE);                    /* lRate */
}

size_t bmi_frame_amsdu_padded_len(size_t n) { return (n + 3) & ~(size_t)3; }

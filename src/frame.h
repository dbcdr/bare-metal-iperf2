/*
 * Copyright (c) 2026 The bare-metal-iperf2 authors
 * SPDX-License-Identifier: Apache-2.0
 */
/* TX frame construction and the per-datagram hot-path patch. */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "bmiperf.h"
#include "bytes.h"

/* Writes [A-MSDU subframe hdr if amsdu] + LLC/SNAP + IPv4 + UDP headers for a UDP payload
 * of udp_payload_len bytes, src = own, dst = peer. Returns offset of the UDP payload. */
size_t   bmi_frame_build_headers(uint8_t *dst, const bmi_cfg *cfg, bool amsdu, uint16_t udp_payload_len);

/* Same, with an explicit UDP destination port (used for the server report). */
size_t   bmi_frame_build_headers_port(uint8_t *dst, const bmi_cfg *cfg, bool amsdu,
                                      uint16_t udp_payload_len, uint16_t dport);

/* RFC 1071 one's-complement checksum over a 20-byte IPv4 header, checksum field as-is. */
uint16_t bmi_ipv4_checksum(const uint8_t *hdr20);

/* Writes iperf2 client test header (bytes 16..75) and zeroes bytes 76..payload_len-1. */
void     bmi_frame_write_client_hdr(uint8_t *iperf, const bmi_cfg *cfg);

size_t   bmi_frame_amsdu_padded_len(size_t subframe_len);

/* Hot path: writes struct UDP_datagram (id, tv_sec, tv_usec, id2) - 16 bytes only. */
static inline void bmi_frame_patch(uint8_t *iperf, int64_t id, uint32_t tv_sec, uint32_t tv_usec) {
    uint64_t u = (uint64_t)id;
    put_be32(iperf, (uint32_t)u);
    put_be32(iperf + 4, tv_sec);
    put_be32(iperf + 8, tv_usec);
    put_be32(iperf + 12, (uint32_t)(u >> 32));
}

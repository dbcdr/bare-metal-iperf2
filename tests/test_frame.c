/*
 * Copyright (c) 2026 The bare-metal-iperf2 authors
 * SPDX-License-Identifier: Apache-2.0
 */
#include "bmiperf.h"
#include "frame.h"
#include "bytes.h"
#include "check.h"

static bmi_cfg cfg(void) {
    bmi_cfg c; bmi_cfg_defaults(&c);
    const uint8_t own[6] = {2,0,0,0,0,2}, peer[6] = {2,0,0,0,0,1};
    memcpy(c.own_mac, own, 6); memcpy(c.peer_mac, peer, 6);
    c.own_ip = 0xC0A84D02; c.peer_ip = 0xC0A84D01;
    return c;
}

static const uint8_t msdu_hdr[36] = {
    0xAA,0xAA,0x03,0x00,0x00,0x00,0x08,0x00,
    0x45,0x00,0x05,0xDA,0x00,0x00,0x40,0x00,0x40,0x11,0x00,0x00,0xC0,0xA8,0x4D,0x02,0xC0,0xA8,0x4D,0x01,
    0x13,0x89,0x13,0x89,0x05,0xC6,0x00,0x00 };

static void check_l3(const uint8_t *p) {
    CHECK_MEM(p, msdu_hdr, 18);          /* up to checksum */
    CHECK_MEM(p + 20, msdu_hdr + 20, 16);
    CHECK_EQ(bmi_ipv4_checksum(p + 8), 0);
}

static void test_msdu_headers_exact(void) {
    bmi_cfg c = cfg(); uint8_t buf[2304] = {0};
    CHECK_EQ(bmi_frame_build_headers(buf, &c, false, 1470), 36);
    check_l3(buf);
}

static void test_amsdu_headers_exact(void) {
    bmi_cfg c = cfg(); uint8_t buf[2304] = {0};
    const uint8_t sub[14] = {2,0,0,0,0,1, 2,0,0,0,0,2, 0x05,0xE2};
    CHECK_EQ(bmi_frame_build_headers(buf, &c, true, 1470), 50);
    CHECK_MEM(buf, sub, 14);
    check_l3(buf + 14);
}

static void test_ipv4_checksum_known(void) {
    const uint8_t h[20] = {0x45,0,0,0x73,0,0,0x40,0,0x40,0x11,0,0,0xC0,0xA8,0,1,0xC0,0xA8,0,0xC7};
    CHECK_EQ(bmi_ipv4_checksum(h), 0xB861);
}

static void test_client_hdr_fields(void) {
    bmi_cfg c = cfg(); uint8_t p[1470]; memset(p, 0xEE, sizeof p);
    bmi_frame_write_client_hdr(p, &c);
    CHECK_EQ(get_be32(p + 16), 0x48000000u);
    CHECK_EQ(get_be32(p + 20), 1);
    CHECK_EQ(get_be32(p + 24), 5001);
    CHECK_EQ(get_be32(p + 28), 1470);
    CHECK_EQ(get_be32(p + 32), 0);
    CHECK_EQ(get_be32(p + 36), (uint32_t)-1000);
    CHECK_EQ(get_be32(p + 40), 0); CHECK_EQ(get_be32(p + 44), 0);
    CHECK_EQ(get_be16(p + 48), 0); CHECK_EQ(get_be16(p + 50), 0);
    CHECK_EQ(get_be32(p + 52), 0x00020002u); CHECK_EQ(get_be32(p + 56), 0x00030003u);
    CHECK_EQ(get_be16(p + 60), 0); CHECK_EQ(get_be16(p + 62), 0);
    CHECK_EQ(get_be32(p + 64), 1048576); CHECK_EQ(get_be32(p + 68), 0); CHECK_EQ(get_be32(p + 72), 0);
    for (int i = 76; i < 1470; i++) if (p[i]) { CHECK_EQ(i, -1); break; }
    for (int i = 0; i < 16; i++) if (p[i] != 0xEE) { CHECK_EQ(i, -1); break; } /* seq/ts untouched */
}

static void test_patch_only_touches_16_bytes(void) {
    uint8_t p[1470]; memset(p, 0x5A, sizeof p);
    bmi_frame_patch(p, 0x0000000100000002LL, 3, 4);
    const uint8_t e[16] = {0,0,0,2, 0,0,0,3, 0,0,0,4, 0,0,0,1};
    CHECK_MEM(p, e, 16);
    for (int i = 16; i < 1470; i++) if (p[i] != 0x5A) { CHECK_EQ(i, -1); break; }
}

static void test_patch_negative_id(void) {
    uint8_t p[16] = {0};
    bmi_frame_patch(p, -5, 0, 0);
    CHECK_EQ(get_be32(p), 0xFFFFFFFBu);
    CHECK_EQ(get_be32(p + 12), 0xFFFFFFFFu);
}

static void test_amsdu_padded_len(void) {
    CHECK_EQ(bmi_frame_amsdu_padded_len(1520), 1520);
    CHECK_EQ(bmi_frame_amsdu_padded_len(1521), 1524);
    CHECK_EQ(bmi_frame_amsdu_padded_len(1523), 1524);
}

int main(void) {
    RUN(test_msdu_headers_exact); RUN(test_amsdu_headers_exact); RUN(test_ipv4_checksum_known);
    RUN(test_client_hdr_fields); RUN(test_patch_only_touches_16_bytes); RUN(test_patch_negative_id);
    RUN(test_amsdu_padded_len);
    TEST_MAIN_END("test_frame");
}

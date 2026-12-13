/*
 * Copyright (c) 2026 The bare-metal-iperf2 authors
 * SPDX-License-Identifier: Apache-2.0
 */
#include "bmiperf.h"
#include "report.h"
#include "bytes.h"
#include "check.h"

static bmi_stats sample(void) {
    return (bmi_stats){ .bytes = 0x100000005ULL, .datagrams = 0x200000003ULL, .lost = 7,
                        .out_of_order = 2, .jitter_us = 1234567, .duration_us = 10500000 };
}

static void test_report_roundtrip(void) {
    uint8_t b[256]; bmi_stats s = sample(), d;
    CHECK_EQ(bmi_report_encode(b, -11, &s), 128);
    CHECK(bmi_report_decode(b, 128, &d));
    CHECK_EQ(d.bytes, s.bytes); CHECK_EQ(d.datagrams, s.datagrams); CHECK_EQ(d.lost, s.lost);
    CHECK_EQ(d.out_of_order, s.out_of_order); CHECK_EQ(d.jitter_us, s.jitter_us);
    CHECK_EQ(d.duration_us, s.duration_us);
}

static void test_report_flags_bytes(void) {
    uint8_t b[256]; bmi_stats s = sample();
    bmi_report_encode(b, -11, &s);
    const uint8_t f[4] = {0x88, 0, 0, 0}, t[8] = {0,0,0,0x0A, 0,0x07,0xA1,0x20};
    CHECK_MEM(b + 16, f, 4);
    CHECK_MEM(b + 28, t, 8);
    CHECK_EQ(get_be32(b), (uint32_t)-11);
    CHECK_EQ(get_be32(b + 12), 0xFFFFFFFFu);
    CHECK_EQ(get_be32(b + 112), 1);           /* IPGsum */
    CHECK_EQ(get_be32(b + 108), (uint32_t)(0x200000003ULL * 1000000 / 10500000)); /* cntIPG = pkts/sec */
}

static void test_decode_rejects_short(void) {
    uint8_t b[256]; bmi_stats s = sample(), d;
    bmi_report_encode(b, -1, &s);
    CHECK(!bmi_report_decode(b, 55, &d));
}

static void test_decode_rejects_no_version1(void) {
    uint8_t b[256]; bmi_stats s = sample(), d;
    bmi_report_encode(b, -1, &s);
    put_be32(b + 16, 0);
    CHECK(!bmi_report_decode(b, 128, &d));
}

static void test_decode_32bit_only(void) {
    uint8_t b[256]; bmi_stats s = sample(), d;
    bmi_report_encode(b, -1, &s);
    put_be32(b + 16, 0x80000000u);
    CHECK(bmi_report_decode(b, 56, &d));
    CHECK_EQ(d.datagrams, 3); CHECK_EQ(d.lost, 7); CHECK_EQ(d.bytes, s.bytes);
}

static void test_decode_stock_client_hdr_ack_ignored(void) {
    uint8_t b[52] = {0}; bmi_stats d;
    put_be32(b + 16, 0x80000000u);
    CHECK(!bmi_report_decode(b, 52, &d));
}

int main(void) {
    RUN(test_report_roundtrip); RUN(test_report_flags_bytes); RUN(test_decode_rejects_short);
    RUN(test_decode_rejects_no_version1); RUN(test_decode_32bit_only);
    RUN(test_decode_stock_client_hdr_ack_ignored);
    TEST_MAIN_END("test_report");
}

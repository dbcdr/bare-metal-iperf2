/*
 * Copyright (c) 2026 The bare-metal-iperf2 authors
 * SPDX-License-Identifier: Apache-2.0
 */
#include "bmiperf.h"
#include "rxstats.h"
#include "check.h"
#include <math.h>

static bmi_stats run(const int64_t *ids, int n) {
    bmi_rxstats s; bmi_rxstats_reset(&s);
    for (int i = 0; i < n; i++) bmi_rxstats_packet(&s, ids[i], 1000 + (uint64_t)i * 10, 1500 + (uint64_t)i * 10, 100);
    bmi_stats o; bmi_rxstats_final(&s, &o); return o;
}

static void test_in_order_no_loss(void) {
    int64_t ids[100]; for (int i = 0; i < 100; i++) ids[i] = i + 1;
    bmi_stats o = run(ids, 100);
    CHECK_EQ(o.datagrams, 100); CHECK_EQ(o.lost, 0); CHECK_EQ(o.out_of_order, 0);
}
static void test_gap_counts_loss(void) {
    bmi_stats o = run((int64_t[]){1, 2, 5, 6}, 4);
    CHECK_EQ(o.lost, 2); CHECK_EQ(o.datagrams, 6);
}
static void test_reorder(void) {
    bmi_stats o = run((int64_t[]){1, 2, 4, 3, 5}, 5);
    CHECK_EQ(o.lost, 0); CHECK_EQ(o.out_of_order, 1); CHECK_EQ(o.datagrams, 5);
}
static void test_duplicate_counts_ooo(void) {
    bmi_stats o = run((int64_t[]){1, 2, 2, 3}, 4);
    CHECK_EQ(o.out_of_order, 1); CHECK_EQ(o.lost, 0);
}
static void test_constant_transit_zero_jitter(void) {
    bmi_rxstats s; bmi_rxstats_reset(&s);
    for (int i = 1; i <= 50; i++) bmi_rxstats_packet(&s, i, (uint64_t)i * 1000, (uint64_t)i * 1000 + 500, 10);
    bmi_stats o; bmi_rxstats_final(&s, &o); CHECK_EQ(o.jitter_us, 0);
}
static void test_jitter_alternating(void) {
    bmi_rxstats s; bmi_rxstats_reset(&s);
    double J = 0, sum = 0, last = 0; int cnt = 0;
    for (int i = 1; i <= 1000; i++) {
        uint64_t sent = (uint64_t)i * 10000, tr = (i & 1) ? 1000 : 2000;
        bmi_rxstats_packet(&s, i, sent, sent + tr, 10);
        if (i > 1) { J += (fabs((double)tr - last) - J) / 16.0; sum += J; cnt++; }
        last = (double)tr;
    }
    bmi_stats o; bmi_rxstats_final(&s, &o);
    double ref = sum / cnt;
    CHECK(fabs((double)o.jitter_us - ref) <= ref * 0.05);
}
static void test_bytes_and_duration(void) {
    bmi_rxstats s; bmi_rxstats_reset(&s);
    bmi_rxstats_packet(&s, 1, 0, 5000, 1470);
    bmi_rxstats_packet(&s, 2, 0, 1005000, 1470);
    bmi_stats o; bmi_rxstats_final(&s, &o);
    CHECK_EQ(o.bytes, 2940); CHECK_EQ(o.duration_us, 1000000);
}
static void test_sender_clock_ahead(void) {
    /* sender clock far ahead of receiver: transit negative, jitter still sane */
    bmi_rxstats s; bmi_rxstats_reset(&s);
    for (int i = 1; i <= 20; i++) bmi_rxstats_packet(&s, i, 1000000000ULL + (uint64_t)i * 100, (uint64_t)i * 100, 10);
    bmi_stats o; bmi_rxstats_final(&s, &o); CHECK_EQ(o.jitter_us, 0);
}

int main(void) {
    RUN(test_in_order_no_loss); RUN(test_gap_counts_loss); RUN(test_reorder); RUN(test_duplicate_counts_ooo);
    RUN(test_constant_transit_zero_jitter); RUN(test_jitter_alternating); RUN(test_bytes_and_duration);
    RUN(test_sender_clock_ahead);
    TEST_MAIN_END("test_rxstats");
}

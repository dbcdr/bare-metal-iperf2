/*
 * Copyright (c) 2026 The bare-metal-iperf2 authors
 * SPDX-License-Identifier: Apache-2.0
 */
#include "bmiperf.h"
#include "check.h"

static uint64_t now0(void *c) { (void)c; return 0; }
static int tx0(void *c, bmi_txbuf *const b[], unsigned n, bool a) { (void)c; (void)b; (void)a; return (int)n; }
static const bmi_platform plat = { .ctx = 0, .now_us = now0, .tx = tx0, .log = 0 };

static _Alignas(8) uint8_t pool[256 * 1024];
static bmi b;

static bmi_err init_with(const bmi_cfg *cfg) {
    return bmi_init(&b, &plat, cfg, pool, sizeof pool);
}

static void test_defaults(void) {
    bmi_cfg c; bmi_cfg_defaults(&c);
    CHECK_EQ(c.own_port, 5001); CHECK_EQ(c.peer_port, 5001);
    CHECK_EQ(c.payload_len, 1470); CHECK_EQ(c.duration_ms, 10000);
    CHECK_EQ(c.batch, 7); CHECK_EQ(c.pool_count, 14);
    CHECK(!c.amsdu); CHECK(!c.amsdu_pad_last);
    CHECK_EQ(c.rx_skip_after_hdr, 0); CHECK_EQ(c.rx_trim_tail, 0);
}

static void test_rejects_bad_batch(void) {
    bmi_cfg c; bmi_cfg_defaults(&c);
    c.batch = 0; CHECK_EQ(init_with(&c), BMI_EINVAL);
    c.batch = 8; c.pool_count = 16; CHECK_EQ(init_with(&c), BMI_EINVAL);
    c.batch = 7; c.pool_count = 6; CHECK_EQ(init_with(&c), BMI_EINVAL);
}

static void test_rejects_small_payload(void) {
    bmi_cfg c; bmi_cfg_defaults(&c);
    c.payload_len = 75; CHECK_EQ(init_with(&c), BMI_EINVAL);
    c.payload_len = 76; CHECK_EQ(init_with(&c), BMI_OK);
}

static void test_rejects_big_payload(void) {
    bmi_cfg c; bmi_cfg_defaults(&c);
    c.payload_len = 2252; CHECK_EQ(init_with(&c), BMI_EINVAL);
    c.payload_len = 2251; CHECK_EQ(init_with(&c), BMI_OK);
}

static void test_rejects_small_pool(void) {
    bmi_cfg c; bmi_cfg_defaults(&c);
    size_t need = bmi_pool_bytes(&c);
    CHECK(need > 0);
    CHECK_EQ(bmi_init(&b, &plat, &c, pool, need - 1), BMI_ENOMEM);
    CHECK_EQ(bmi_init(&b, &plat, &c, pool, need), BMI_OK);
    c.batch = 0; CHECK_EQ(bmi_pool_bytes(&c), 0);
}

static void test_rejects_null_hooks(void) {
    bmi_cfg c; bmi_cfg_defaults(&c);
    bmi_platform p = plat; p.tx = 0;
    CHECK_EQ(bmi_init(&b, &p, &c, pool, sizeof pool), BMI_EINVAL);
    p = plat; p.now_us = 0;
    CHECK_EQ(bmi_init(&b, &p, &c, pool, sizeof pool), BMI_EINVAL);
}

static void test_state_idle_after_init(void) {
    bmi_cfg c; bmi_cfg_defaults(&c);
    CHECK_EQ(init_with(&c), BMI_OK);
    CHECK_EQ(bmi_get_state(&b), BMI_IDLE);
}

int main(void) {
    RUN(test_defaults); RUN(test_rejects_bad_batch); RUN(test_rejects_small_payload);
    RUN(test_rejects_big_payload); RUN(test_rejects_small_pool); RUN(test_rejects_null_hooks);
    RUN(test_state_idle_after_init);
    TEST_MAIN_END("test_core");
}

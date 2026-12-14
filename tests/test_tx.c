/*
 * Copyright (c) 2026 The bare-metal-iperf2 authors
 * SPDX-License-Identifier: Apache-2.0
 */
#include "bmiperf.h"
#include "fake_platform.h"
#include "frame.h"
#include "report.h"
#include "bytes.h"
#include "check.h"

static fake_plat fp;
static bmi b;
static _Alignas(8) uint8_t pool[256 * 1024];

static bmi_cfg base_cfg(void) {
    bmi_cfg c; bmi_cfg_defaults(&c);
    const uint8_t own[6] = {2,0,0,0,0,2}, peer[6] = {2,0,0,0,0,1};
    memcpy(c.own_mac, own, 6); memcpy(c.peer_mac, peer, 6);
    c.own_ip = 0xC0A84D02; c.peer_ip = 0xC0A84D01;
    c.duration_ms = 1000;
    return c;
}

static void setup(bmi_cfg c) {
    bmi_platform p; fake_plat_init(&fp, &p, &b);
    CHECK_EQ(bmi_init(&b, &p, &c, pool, sizeof pool), BMI_OK);
    CHECK_EQ(bmi_tx_start(&b), BMI_OK);
}

/* 802.11 QoS FromDS frame carrying UDP from peer:sport to own:dport with given payload. */
static size_t mk_rx(uint8_t *f, const bmi_cfg *c, uint16_t sport, uint16_t dport, const uint8_t *pl, uint16_t plen) {
    memset(f, 0, 26); f[0] = 0x88; f[1] = 0x02;
    bmi_cfg r = *c;                         /* swap roles to build the inner packet */
    r.own_ip = c->peer_ip; r.peer_ip = c->own_ip; r.own_port = sport; r.peer_port = dport;
    size_t o = bmi_frame_build_headers(f + 26, &r, false, plen);
    memcpy(f + 26 + o, pl, plen);
    return 26 + o + plen;
}

static void test_ids_consecutive_msdu(void) {
    setup(base_cfg());
    bmi_tx_poll(&b);
    CHECK(fp.nframes >= 14);
    for (unsigned i = 0; i < 14; i++) {
        CHECK_EQ(fake_frame_iperf_id(&fp, i, false), i + 1);
        CHECK(!fp.frame_amsdu[i]);
        CHECK_EQ(fp.frame_len[i], 1506);
    }
    CHECK_EQ(fp.frame_call[0], 1); CHECK_EQ(fp.frame_call[6], 1); CHECK_EQ(fp.frame_call[7], 2);
}

static void test_amsdu_batches(void) {
    bmi_cfg c = base_cfg(); c.amsdu = true;
    setup(c);
    bmi_tx_poll(&b);
    CHECK(fp.nframes >= 14);
    for (unsigned i = 0; i < 14; i++) {
        CHECK(fp.frame_amsdu[i]);
        CHECK_EQ(fake_frame_iperf_id(&fp, i, true), i + 1);
        CHECK_EQ(fp.frame_len[i], 1520);  /* last subframe unpadded, but 1520 is already 4-aligned */
        CHECK_EQ(fp.frame_call[i], i / 7 + 1);
    }
}

static void test_amsdu_last_unpadded(void) {
    bmi_cfg c = base_cfg(); c.amsdu = true; c.payload_len = 1471;  /* subframe 1521 -> padded 1524 */
    setup(c);
    bmi_tx_poll(&b);
    for (unsigned i = 0; i < 14; i++) CHECK_EQ(fp.frame_len[i], (i % 7 == 6) ? 1521 : 1524);
    c.amsdu_pad_last = true; setup(c); bmi_tx_poll(&b);
    CHECK_EQ(fp.frame_len[6], 1524);
}

static void test_timestamp_once_per_batch(void) {
    setup(base_cfg());
    fp.now = 1000000 + 123456;   /* still within duration (start was 1000000) */
    bmi_tx_poll(&b);
    for (unsigned i = 0; i < 7; i++) {
        const uint8_t *p = fake_frame_iperf(&fp, i, false);
        CHECK_EQ(get_be32(p + 4), 1); CHECK_EQ(get_be32(p + 8), 123456);
    }
}

/* Compares all frames to frame 0 over the first `upto` bytes: only seqno/timestamp may differ. */
static void check_only_seq_ts_change(bool compact, size_t upto) {
    bmi_cfg c = base_cfg(); c.compact_pool = compact;
    setup(c);
    bmi_tx_poll(&b);                 /* ids 1..14, slots reused after auto release */
    fp.now += 1000; bmi_tx_poll(&b);
    CHECK(fp.nframes >= 28);
    if (!upto) upto = fp.frame_len[0];
    unsigned diff_outside = 0;
    for (unsigned j = 1; j < 28; j++)
        for (size_t k = 0; k < upto; k++)
            if (fp.frames[j][k] != fp.frames[0][k] && (k < 36 || k >= 52)) diff_outside++;
    CHECK_EQ(diff_outside, 0);
}

static void test_only_seq_ts_change(void) { check_only_seq_ts_change(false, 0); }

/* Compact pool: a slot owns its first 112 bytes; the rest is other slots' bytes. */
static void test_only_seq_ts_change_compact(void) { check_only_seq_ts_change(true, 36 + 76); }

static void test_busy_resubmits_same(void) {
    setup(base_cfg());
    fp.accept_limit = 3;
    for (int i = 0; i < 10; i++) { bmi_tx_poll(&b); fp.now += 100; }
    CHECK(fp.nframes >= 30);
    for (unsigned i = 0; i < fp.nframes; i++) CHECK_EQ(fake_frame_iperf_id(&fp, i, false), i + 1);
    fp.accept_limit = 0; bmi_tx_poll(&b);
    unsigned n = fp.nframes; fp.accept_limit = -1; bmi_tx_poll(&b);
    CHECK_EQ(fake_frame_iperf_id(&fp, n, false), n + 1);
}

static void test_no_release_stalls(void) {
    setup(base_cfg());
    fp.auto_release = false;
    bmi_tx_poll(&b); bmi_tx_poll(&b);
    CHECK_EQ(fp.nframes, 14);
    for (unsigned i = 0; i < 7; i++) bmi_tx_done(&b, fp.outstanding[i]);
    for (unsigned i = 0; i < 7; i++) fp.outstanding[i] = fp.outstanding[i + 7];
    fp.noutstanding = 7;
    bmi_tx_poll(&b);
    CHECK_EQ(fp.nframes, 21);
    CHECK_EQ(fake_frame_iperf_id(&fp, 20, false), 21);
}

/* Frames from a compact pool must match a normal pool's frames byte for byte up to the end
 * of the iperf2 header (what the server reads), with the same length. */
static uint8_t ref[64][2304];
static size_t  ref_len[64];

static void check_compact_matches(bmi_cfg c) {
    const size_t hdr = (c.amsdu ? 14u : 0u) + 36 + 76;
    for (int pass = 0; pass < 2; pass++) {
        c.compact_pool = pass == 1;
        setup(c);
        for (int i = 0; i < 6; i++) { bmi_tx_poll(&b); fp.now += 100; }
        CHECK(fp.nframes >= 64);
        for (unsigned i = 0; i < 64; i++) {
            if (pass == 0) { memcpy(ref[i], fp.frames[i], fp.frame_len[i]); ref_len[i] = fp.frame_len[i]; continue; }
            CHECK_EQ(fp.frame_len[i], ref_len[i]);
            CHECK_MEM(fp.frames[i], ref[i], hdr);
        }
    }
}

static void test_compact_matches_normal_msdu(void) { check_compact_matches(base_cfg()); }

static void test_compact_matches_normal_amsdu(void) {
    bmi_cfg c = base_cfg(); c.amsdu = true;
    check_compact_matches(c);
}

/* While a buffer is in the HW, reusing other (overlapping) slots must not touch its headers. */
static void test_compact_inflight_headers_intact(void) {
    bmi_cfg c = base_cfg(); c.compact_pool = true;
    setup(c);
    fp.auto_release = false;
    bmi_tx_poll(&b);
    CHECK_EQ(fp.nframes, 14);
    for (unsigned i = 0; i < 14; i += 2) bmi_tx_done(&b, fp.outstanding[i]);   /* free every other slot */
    fp.now += 100; bmi_tx_poll(&b);
    CHECK_EQ(fp.nframes, 21);
    for (unsigned i = 1; i < 14; i += 2)                                         /* still in HW */
        CHECK_MEM(fp.outstanding[i]->data, fp.frames[i], 36 + 76);
}

static void enter_fin(void) {
    bmi_tx_poll(&b);
    fp.now += 1000000;   /* past duration */
    bmi_tx_poll(&b);
}

static void test_fin_after_duration(void) {
    setup(base_cfg());
    bmi_tx_poll(&b);
    unsigned sent = fp.nframes;
    fp.now += 1000000; bmi_tx_poll(&b);
    CHECK_EQ(bmi_get_state(&b), BMI_TX_FIN);
    CHECK_EQ(fp.nframes, sent + 1);
    CHECK_EQ(fake_frame_iperf_id(&fp, sent, false), -(int64_t)(sent + 1));
}

static void test_fin_retries_and_gives_up(void) {
    setup(base_cfg());
    enter_fin();
    unsigned first = fp.nframes - 1;
    int64_t id0 = fake_frame_iperf_id(&fp, first, false);
    for (int i = 0; i < 199; i++) { fp.now += 10000; bmi_tx_poll(&b); }
    CHECK_EQ(fp.nframes - first, 200);
    CHECK_EQ(fake_frame_iperf_id(&fp, fp.nframes - 1, false), id0 - 199);
    CHECK_EQ(bmi_get_state(&b), BMI_TX_FIN);
    fp.now += 10000; bmi_tx_poll(&b);
    CHECK_EQ(bmi_get_state(&b), BMI_TX_DONE);
    CHECK_EQ(fp.nframes - first, 200);
    bmi_result r; bmi_get_result(&b, &r); CHECK(!r.peer_valid);
}

static void test_fin_held_batch_not_counted(void) {
    /* buffers rejected at the moment the duration expires must not create a seqno gap */
    setup(base_cfg());
    fp.accept_limit = 3; bmi_tx_poll(&b);          /* 3 sent, 4 held */
    fp.now += 1000000; bmi_tx_poll(&b);
    CHECK_EQ(fake_frame_iperf_id(&fp, fp.nframes - 1, false), -4);
    bmi_result r; bmi_get_result(&b, &r); CHECK_EQ(r.local.datagrams, 3);
}

static void test_report_completes(void) {
    bmi_cfg c = base_cfg(); setup(c);
    enter_fin();
    bmi_stats s = { .bytes = 1000, .datagrams = 50, .lost = 2, .jitter_us = 77, .duration_us = 1000000 };
    uint8_t rp[128], f[400]; bmi_report_encode(rp, -51, &s);
    size_t n = mk_rx(f, &c, 5001, 5001, rp, 128);
    bmi_rx_input(&b, f, n);
    CHECK_EQ(bmi_get_state(&b), BMI_TX_DONE);
    bmi_result r; bmi_get_result(&b, &r);
    CHECK(r.peer_valid); CHECK_EQ(r.peer.datagrams, 50); CHECK_EQ(r.peer.lost, 2); CHECK_EQ(r.peer.jitter_us, 77);
    CHECK(r.local.datagrams > 0); CHECK_EQ(r.local.bytes, r.local.datagrams * 1470);
}

static void test_report_wrong_port_ignored(void) {
    bmi_cfg c = base_cfg(); setup(c);
    enter_fin();
    bmi_stats s = { .datagrams = 50 };
    uint8_t rp[128], f[400]; bmi_report_encode(rp, -51, &s);
    size_t n = mk_rx(f, &c, 5001, 5002, rp, 128);
    bmi_rx_input(&b, f, n);
    CHECK_EQ(bmi_get_state(&b), BMI_TX_FIN);
    n = mk_rx(f, &c, 6000, 5001, rp, 128);
    bmi_rx_input(&b, f, n);
    CHECK_EQ(bmi_get_state(&b), BMI_TX_FIN);
    n = mk_rx(f, &c, 5001, 5001, rp, 40);          /* too short: CLIENTHDRACK-like */
    bmi_rx_input(&b, f, n);
    CHECK_EQ(bmi_get_state(&b), BMI_TX_FIN);
}

static unsigned ival_calls; static uint64_t ival_dgrams;
static void on_ival(void *ctx, const bmi_stats *s) { (void)ctx; ival_calls++; ival_dgrams += s->datagrams;
    CHECK_EQ(s->duration_us, 100000); }

static void test_interval_callback(void) {
    bmi_cfg c = base_cfg(); c.interval_ms = 100; c.on_interval = on_ival;
    ival_calls = 0; ival_dgrams = 0;
    setup(c);
    for (int i = 0; i < 10; i++) { fp.now += 25000; bmi_tx_poll(&b); }   /* 250 ms */
    CHECK_EQ(ival_calls, 2);
    for (int i = 0; i < 30; i++) { fp.now += 25000; bmi_tx_poll(&b); }   /* 1000 ms total -> FIN */
    CHECK_EQ(ival_calls, 9);
    CHECK(ival_dgrams > 0);
}

static void test_start_requires_idle(void) {
    setup(base_cfg());
    CHECK_EQ(bmi_tx_start(&b), BMI_ESTATE);
}

static void test_restart_refused_while_in_hw(void) {
    bmi_cfg c = base_cfg(); setup(c);
    fp.auto_release = false;
    bmi_tx_poll(&b);
    fp.now += 1000000; bmi_tx_poll(&b);                 /* FIN out, ctrl in HW */
    bmi_stats s = { .datagrams = 14 };
    uint8_t rp[128], f[400]; bmi_report_encode(rp, -15, &s);
    bmi_rx_input(&b, f, mk_rx(f, &c, 5001, 5001, rp, 128));
    CHECK_EQ(bmi_get_state(&b), BMI_TX_DONE);
    CHECK_EQ(bmi_tx_start(&b), BMI_ESTATE);
    fake_plat_release_all(&fp);
    CHECK_EQ(bmi_tx_start(&b), BMI_OK);
}

static void test_bad_release_ignored(void) {
    setup(base_cfg());
    fp.auto_release = false;
    bmi_tx_poll(&b);
    CHECK_EQ(fp.nframes, 14);
    bmi_txbuf *x = fp.outstanding[0];
    bmi_tx_done(&b, x); bmi_tx_done(&b, x);             /* double release */
    bmi_txbuf foreign = { .data = 0, .len = 0, .index = 999 };
    bmi_tx_done(&b, &foreign);                          /* out of range */
    bmi_tx_poll(&b);
    CHECK_EQ(fp.nframes, 15);
    CHECK_EQ(fake_frame_iperf_id(&fp, 14, false), 15);
}

static void test_release_of_held_ignored(void) {
    setup(base_cfg());
    fp.accept_limit = 3; bmi_tx_poll(&b);               /* 3 accepted, 4 held */
    for (unsigned i = 0; i < b.held_n; i++) bmi_tx_done(&b, b.held[i]);
    fp.accept_limit = -1; bmi_tx_poll(&b); bmi_tx_poll(&b);
    for (unsigned i = 0; i < fp.nframes; i++) CHECK_EQ(fake_frame_iperf_id(&fp, i, false), i + 1);
    /* no slot may be in flight twice: with auto release every sent frame was released once */
    CHECK(b.free_top <= b.cfg.pool_count);
}

static void test_fin_gives_up_when_ctrl_stuck(void) {
    setup(base_cfg());
    enter_fin();
    fp.auto_release = false;
    for (int i = 0; i < 400 && bmi_get_state(&b) == BMI_TX_FIN; i++) { fp.now += 10000; bmi_tx_poll(&b); }
    CHECK_EQ(bmi_get_state(&b), BMI_TX_DONE);
}

int main(void) {
    RUN(test_restart_refused_while_in_hw); RUN(test_bad_release_ignored);
    RUN(test_release_of_held_ignored); RUN(test_fin_gives_up_when_ctrl_stuck);
    RUN(test_ids_consecutive_msdu); RUN(test_amsdu_batches); RUN(test_amsdu_last_unpadded);
    RUN(test_timestamp_once_per_batch); RUN(test_only_seq_ts_change); RUN(test_only_seq_ts_change_compact); RUN(test_busy_resubmits_same);
    RUN(test_no_release_stalls); RUN(test_fin_after_duration); RUN(test_fin_retries_and_gives_up);
    RUN(test_fin_held_batch_not_counted); RUN(test_report_completes); RUN(test_report_wrong_port_ignored);
    RUN(test_interval_callback); RUN(test_start_requires_idle);
    RUN(test_compact_matches_normal_msdu); RUN(test_compact_matches_normal_amsdu);
    RUN(test_compact_inflight_headers_intact);
    TEST_MAIN_END("test_tx");
}

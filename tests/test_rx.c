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
static bmi_cfg C;
static uint16_t client_sport = 40000;
static bool seq64 = true;
static uint16_t client_plen = 200;

static void setup(bool amsdu) {
    bmi_cfg_defaults(&C);
    const uint8_t own[6] = {2,0,0,0,0,2}, peer[6] = {2,0,0,0,0,1};
    memcpy(C.own_mac, own, 6); memcpy(C.peer_mac, peer, 6);
    C.own_ip = 0xC0A84D02; C.peer_ip = 0xC0A84D01; C.amsdu = amsdu;
    bmi_platform p; fake_plat_init(&fp, &p, &b);
    CHECK_EQ(bmi_init(&b, &p, &C, pool, sizeof pool), BMI_OK);
    CHECK_EQ(bmi_rx_start(&b), BMI_OK);
    client_sport = 40000; seq64 = true; client_plen = 200;
}

/* Client-side cfg: the PC sending to us. */
static bmi_cfg client_cfg(void) {
    bmi_cfg r = C;
    r.own_ip = C.peer_ip; r.peer_ip = C.own_ip; r.own_port = client_sport; r.peer_port = C.own_port;
    memcpy(r.own_mac, C.peer_mac, 6); memcpy(r.peer_mac, C.own_mac, 6);
    r.payload_len = client_plen;
    return r;
}

/* One 802.11 QoS FromDS frame with k iperf datagrams (A-MSDU if k > 1 or force_amsdu). */
static size_t mk_rx(uint8_t *f, const int64_t *ids, unsigned k, bool force_amsdu) {
    bmi_cfg r = client_cfg();
    bool amsdu = k > 1 || force_amsdu;
    memset(f, 0, 26); f[0] = 0x88; f[1] = 0x02; f[24] = amsdu ? 0x80 : 0;
    size_t o = 26;
    for (unsigned i = 0; i < k; i++) {
        size_t h = bmi_frame_build_headers(f + o, &r, amsdu, r.payload_len);
        uint8_t *p = f + o + h;
        bmi_frame_write_client_hdr(p, &r);
        if (!seq64) put_be32(p + 16, 0);
        uint64_t t = fp.now - 300;                       /* sender clock: 300 us transit */
        bmi_frame_patch(p, ids[i], (uint32_t)(t / 1000000), (uint32_t)(t % 1000000));
        if (!seq64) put_be32(p + 12, 0xDEADBEEF);
        o += h + r.payload_len;
        if (amsdu && i + 1 < k) o = 26 + bmi_frame_amsdu_padded_len(o - 26);
    }
    return o;
}

static void send_ids(const int64_t *ids, unsigned n) {
    uint8_t f[2304];
    for (unsigned i = 0; i < n; i++) { fp.now += 100; size_t len = mk_rx(f, &ids[i], 1, false); bmi_rx_input(&b, f, len); }
}
static void send_range(int64_t a, int64_t z) { for (int64_t i = a; i <= z; i++) send_ids(&i, 1); }

static const uint8_t *report_of(unsigned i, uint16_t *dport) {
    const uint8_t *fr = fp.frames[i] + (fp.frame_amsdu[i] ? 14 : 0);
    *dport = get_be16(fr + 8 + 20 + 2);
    return fr + 36;
}

static void test_session_starts_on_first_positive(void) {
    setup(false);
    send_ids((int64_t[]){-3, -2}, 2);
    CHECK_EQ(bmi_get_state(&b), BMI_RX_WAITING);
    send_range(1, 10);
    CHECK_EQ(bmi_get_state(&b), BMI_RX_RUNNING);
    send_ids((int64_t[]){-11}, 1);
    CHECK_EQ(bmi_get_state(&b), BMI_RX_DONE);
    bmi_result r; bmi_get_result(&b, &r);
    CHECK_EQ(r.local.datagrams, 10); CHECK_EQ(r.local.lost, 0); CHECK_EQ(r.local.bytes, 2000);
    CHECK_EQ(r.local.duration_us, 900);
}

static void test_loss_reported(void) {
    setup(false);
    send_ids((int64_t[]){1, 2, 3, 6, 7, 8, 9, 10, -11}, 9);
    CHECK_EQ(fp.nframes, 1);
    uint16_t dport; const uint8_t *rp = report_of(0, &dport);
    CHECK_EQ(dport, 40000);
    CHECK_EQ(fp.frame_len[0], 36 + 128);
    bmi_stats s; CHECK(bmi_report_decode(rp, 128, &s));
    CHECK_EQ(s.lost, 2); CHECK_EQ(s.datagrams, 10); CHECK_EQ(s.bytes, 1600);
    /* report IPv4 header is valid */
    CHECK_EQ(bmi_ipv4_checksum(fp.frames[0] + 8), 0);
    CHECK_EQ(get_be16(fp.frames[0] + 8 + 2), 20 + 8 + 128);
}

static void test_report_amsdu_mode(void) {
    setup(true);
    send_ids((int64_t[]){1, 2, -3}, 3);
    CHECK_EQ(fp.nframes, 1); CHECK(fp.frame_amsdu[0]);
    CHECK_EQ(fp.frame_len[0], 14 + 36 + 128);
    CHECK_EQ(get_be16(fp.frames[0] + 12), 36 + 128);
    CHECK_MEM(fp.frames[0], C.peer_mac, 6);
}

static void test_amsdu_rx(void) {
    setup(false);
    uint8_t f[2304 * 7];
    int64_t id = 1;
    for (int j = 0; j < 3; j++) {
        int64_t ids[7]; for (int i = 0; i < 7; i++) ids[i] = id++;
        fp.now += 1000; size_t n = mk_rx(f, ids, 7, true); bmi_rx_input(&b, f, n);
    }
    send_ids((int64_t[]){-22}, 1);
    bmi_result r; bmi_get_result(&b, &r);
    CHECK_EQ(r.local.datagrams, 21); CHECK_EQ(r.local.lost, 0); CHECK_EQ(r.local.out_of_order, 0);
}

/* Feeds a frame to the library as a chain of 512-byte buffers. */
static void rx_chain(const uint8_t *f, size_t n) {
    static uint8_t bufs[32][512]; const uint8_t *ptrs[32]; unsigned nb = 0;
    for (size_t o = 0; o < n; o += 512, nb++) {
        memset(bufs[nb], 0xEE, 512);
        memcpy(bufs[nb], f + o, n - o < 512 ? n - o : 512);
        ptrs[nb] = bufs[nb];
    }
    bmi_rx_input_chain(&b, ptrs, nb, n);
}

static void test_chain_session(void) {
    setup(false);
    CHECK_EQ(C.rx_buf_size, 512);
    client_plen = 1470;
    static uint8_t f[2304 * 7];
    int64_t id = 1;
    for (int j = 0; j < 3; j++) {                                    /* 3 A-MSDUs of 7 x 1470 */
        int64_t ids[7]; for (int i = 0; i < 7; i++) ids[i] = id++;
        fp.now += 1000; rx_chain(f, mk_rx(f, ids, 7, true));
    }
    fp.now += 100; rx_chain(f, mk_rx(f, (int64_t[]){-22}, 1, false));
    bmi_result r; bmi_get_result(&b, &r);
    CHECK_EQ(bmi_get_state(&b), BMI_RX_DONE);
    CHECK_EQ(r.local.datagrams, 21); CHECK_EQ(r.local.bytes, 21 * 1470);
    CHECK_EQ(r.local.lost, 0); CHECK_EQ(r.local.out_of_order, 0);
    CHECK_EQ(fp.nframes, 1);                                          /* server report sent */
}

static void test_repeat_fin_resends_same_report(void) {
    setup(false);
    send_range(1, 10);
    send_ids((int64_t[]){-11, -12, -13}, 3);
    CHECK_EQ(fp.nframes, 3);
    uint16_t d; const uint8_t *a = report_of(0, &d), *x = report_of(1, &d), *y = report_of(2, &d);
    CHECK_MEM(a + 16, x + 16, 112); CHECK_MEM(a + 16, y + 16, 112);
    bmi_result r; bmi_get_result(&b, &r); CHECK_EQ(r.local.datagrams, 10);
}

static void test_report_skipped_while_ctrl_busy(void) {
    setup(false);
    fp.auto_release = false;
    send_range(1, 5);
    send_ids((int64_t[]){-6, -7}, 2);
    CHECK_EQ(fp.nframes, 1);
    fake_plat_release_all(&fp);
    send_ids((int64_t[]){-8}, 1);
    CHECK_EQ(fp.nframes, 2);
}

static void test_other_sport_ignored_during_session(void) {
    setup(false);
    send_range(1, 5);
    client_sport = 40001; send_range(100, 105); send_ids((int64_t[]){-106}, 1);
    CHECK_EQ(bmi_get_state(&b), BMI_RX_RUNNING);
    client_sport = 40000; send_ids((int64_t[]){-6}, 1);
    bmi_result r; bmi_get_result(&b, &r);
    CHECK_EQ(r.local.datagrams, 5); CHECK_EQ(r.local.lost, 0);
}

static void test_second_session_resets(void) {
    setup(false);
    send_range(1, 10); send_ids((int64_t[]){-11}, 1);
    client_sport = 40010;
    send_range(1, 5); send_ids((int64_t[]){-6}, 1);
    bmi_result r; bmi_get_result(&b, &r);
    CHECK_EQ(r.local.datagrams, 5); CHECK_EQ(r.local.bytes, 1000);
    uint16_t d; report_of(fp.nframes - 1, &d); CHECK_EQ(d, 40010);
}

static void noise(void) {
    uint8_t f[2304]; int64_t one = 1; size_t n;
    f[0] = 0x80; f[1] = 0; bmi_rx_input(&b, f, 100);                         /* beacon */
    memset(f, 0, 30); f[0] = 0xC8; f[1] = 0x01; bmi_rx_input(&b, f, 26);     /* QoS null */
    n = mk_rx(f, &one, 1, false); f[26 + 7] = 0xDD; f[26 + 6] = 0x86; bmi_rx_input(&b, f, n); /* IPv6 */
    n = mk_rx(f, &one, 1, false); f[26 + 8 + 19] = 9; bmi_rx_input(&b, f, n);  /* wrong dst ip */
    n = mk_rx(f, &one, 1, false); f[26 + 8 + 20 + 3] = 0x8A; bmi_rx_input(&b, f, n); /* wrong dport */
    n = mk_rx(f, &one, 1, false); f[26 + 8 + 6] = 0x20; bmi_rx_input(&b, f, n);  /* MF fragment */
    int64_t ids[2] = {1, 2}; n = mk_rx(f, ids, 2, true); put_be16(f + 26 + 12, 3000); bmi_rx_input(&b, f, n); /* bad A-MSDU */
    bmi_rx_input(&b, f, 10);                                                    /* runt */
}

static void test_noise_ignored(void) {
    setup(false);
    send_range(1, 3); noise(); send_range(4, 6); noise();
    send_ids((int64_t[]){-7}, 1);
    bmi_result r; bmi_get_result(&b, &r);
    CHECK_EQ(r.local.datagrams, 6); CHECK_EQ(r.local.lost, 0); CHECK_EQ(r.local.out_of_order, 0);
    CHECK_EQ(r.local.bytes, 1200);
}

static void test_32bit_client_ids(void) {
    setup(false);
    seq64 = false;
    send_range(1, 4); send_ids((int64_t[]){-5}, 1);
    bmi_result r; bmi_get_result(&b, &r);
    CHECK_EQ(bmi_get_state(&b), BMI_RX_DONE);
    CHECK_EQ(r.local.datagrams, 4); CHECK_EQ(r.local.lost, 0);
}

static void test_skip_trim_cfg(void) {
    setup(false);
    b.cfg.rx_skip_after_hdr = 8; b.cfg.rx_trim_tail = 8;
    uint8_t f[2304], g[2304]; int64_t id = 1;
    size_t n = mk_rx(f, &id, 1, false);
    memcpy(g, f, 26); memset(g + 26, 0xCC, 8); memcpy(g + 34, f + 26, n - 26); memset(g + n + 8, 0xCC, 8);
    bmi_rx_input(&b, g, n + 16);
    CHECK_EQ(bmi_get_state(&b), BMI_RX_RUNNING);
}

static void test_late_dup_after_fin_ignored(void) {
    setup(false);
    send_range(1, 100); send_ids((int64_t[]){-101}, 1);
    send_ids((int64_t[]){100, 99}, 2);                  /* late / duplicate data after FIN */
    CHECK_EQ(bmi_get_state(&b), BMI_RX_DONE);
    send_ids((int64_t[]){-102}, 1);
    bmi_result r; bmi_get_result(&b, &r);
    CHECK_EQ(r.local.datagrams, 100); CHECK_EQ(r.local.lost, 0);
    uint16_t d; bmi_stats s; CHECK(bmi_report_decode(report_of(fp.nframes - 1, &d), 128, &s));
    CHECK_EQ(s.datagrams, 100); CHECK_EQ(s.lost, 0);
}

static void test_same_port_restart_at_one(void) {
    setup(false);
    send_range(1, 10); send_ids((int64_t[]){-11}, 1);
    send_range(1, 4); send_ids((int64_t[]){-5}, 1);
    bmi_result r; bmi_get_result(&b, &r); CHECK_EQ(r.local.datagrams, 4);
}

static void test_stale_session_taken_over(void) {
    setup(false);
    send_range(1, 5);                                   /* client vanishes without FIN */
    fp.now += 1500000;
    client_sport = 40002; send_range(1, 3); send_ids((int64_t[]){-4}, 1);
    CHECK_EQ(bmi_get_state(&b), BMI_RX_DONE);
    bmi_result r; bmi_get_result(&b, &r); CHECK_EQ(r.local.datagrams, 3);
}

static void test_start_refused_while_report_in_hw(void) {
    setup(false);
    fp.auto_release = false;
    send_range(1, 3); send_ids((int64_t[]){-4}, 1);
    CHECK_EQ(bmi_tx_start(&b), BMI_ESTATE);
    CHECK_EQ(bmi_rx_start(&b), BMI_ESTATE);
    fake_plat_release_all(&fp);
    CHECK_EQ(bmi_rx_start(&b), BMI_OK);
}

int main(void) {
    RUN(test_late_dup_after_fin_ignored); RUN(test_same_port_restart_at_one);
    RUN(test_stale_session_taken_over); RUN(test_start_refused_while_report_in_hw);
    RUN(test_session_starts_on_first_positive); RUN(test_loss_reported); RUN(test_report_amsdu_mode);
    RUN(test_amsdu_rx); RUN(test_repeat_fin_resends_same_report); RUN(test_report_skipped_while_ctrl_busy);
    RUN(test_other_sport_ignored_during_session); RUN(test_second_session_resets); RUN(test_noise_ignored);
    RUN(test_32bit_client_ids); RUN(test_skip_trim_cfg); RUN(test_chain_session);
    TEST_MAIN_END("test_rx");
}

/*
 * Copyright (c) 2026 The bare-metal-iperf2 authors
 * SPDX-License-Identifier: Apache-2.0
 */
#include "bmiperf.h"
#include "wifi80211.h"
#include "bytes.h"
#include "check.h"
#include <stdlib.h>

/* Builds an 802.11 data frame: header per fc0/fc1 (+QoS ctrl, +HTC if QoS+Order) then body. */
static size_t mk_frame(uint8_t *out, uint8_t fc0, uint8_t fc1, bool amsdu, const uint8_t *body, size_t blen) {
    size_t h = 24;
    memset(out, 0, 40);
    out[0] = fc0; out[1] = fc1;
    if ((fc1 & 3) == 3) h += 6;
    if (fc0 & 0x80) { out[h] = amsdu ? 0x80 : 0; h += 2; if (fc1 & 0x80) h += 4; }
    memcpy(out + h, body, blen);
    return h + blen;
}

typedef struct { int n; const uint8_t *p[16]; size_t len[16], avail[16]; uint8_t data[16][256]; } got_t;
static void collect(void *u, bmi_view m) {
    got_t *g = u;
    if (g->n < 16) {
        g->p[g->n] = m.p; g->len[g->n] = m.len; g->avail[g->n] = m.avail;
        memcpy(g->data[g->n], m.p, m.avail);       /* m.p may point to a scratch copy */
    }
    g->n++;
}

static void test_hdrlen_plain_data(void) { uint8_t f[64] = {0x08, 0x02}; bool a = true;
    CHECK_EQ(bmi_80211_hdr_len(f, 64, &a), 24); CHECK(!a); }
static void test_hdrlen_qos(void) { uint8_t f[64] = {0x88, 0x02}; bool a;
    CHECK_EQ(bmi_80211_hdr_len(f, 64, &a), 26); }
static void test_hdrlen_4addr_qos(void) { uint8_t f[64] = {0x88, 0x03}; bool a;
    CHECK_EQ(bmi_80211_hdr_len(f, 64, &a), 32); }
static void test_hdrlen_qos_htc(void) { uint8_t f[64] = {0x88, 0x82}; bool a;
    CHECK_EQ(bmi_80211_hdr_len(f, 64, &a), 30); }
static void test_hdrlen_nonqos_order_no_htc(void) { uint8_t f[64] = {0x08, 0x82}; bool a;
    CHECK_EQ(bmi_80211_hdr_len(f, 64, &a), 24); }
static void test_hdrlen_rejects_mgmt(void) { uint8_t f[64] = {0x80, 0x00}; bool a;
    CHECK_EQ(bmi_80211_hdr_len(f, 64, &a), -1); }
static void test_hdrlen_rejects_null(void) { uint8_t f[64] = {0x48, 0x01}; bool a;
    CHECK_EQ(bmi_80211_hdr_len(f, 64, &a), -1);
    f[0] = 0xC8; CHECK_EQ(bmi_80211_hdr_len(f, 64, &a), -1); }
static void test_hdrlen_short(void) { uint8_t f[64] = {0x88, 0x02}; bool a;
    CHECK_EQ(bmi_80211_hdr_len(f, 25, &a), -1);
    CHECK_EQ(bmi_80211_hdr_len(f, 1, &a), -1); }
static void test_amsdu_flag(void) { uint8_t f[64] = {0x88, 0x02}; bool a = false;
    f[24] = 0x80; CHECK_EQ(bmi_80211_hdr_len(f, 64, &a), 26); CHECK(a); }

static void test_single_msdu_delivered(void) {
    uint8_t body[100], f[200]; for (int i = 0; i < 100; i++) body[i] = (uint8_t)i;
    size_t n = mk_frame(f, 0x88, 0x02, false, body, 100);
    got_t g = {0};
    CHECK_EQ(bmi_80211_for_each_msdu(f, n, 0, 0, collect, &g), 1);
    CHECK_EQ(g.n, 1); CHECK_EQ(g.len[0], 100); CHECK_EQ(g.avail[0], 100); CHECK(g.p[0] == f + 26);
}

static size_t mk_sub(uint8_t *o, size_t len, bool pad) {
    memset(o, 0, 14); put_be16(o + 12, (uint16_t)len);
    for (size_t i = 0; i < len; i++) o[14 + i] = (uint8_t)(len + i);
    size_t t = 14 + len;
    return pad ? (t + 3) & ~(size_t)3 : t;
}

static void test_amsdu_three_subframes(void) {
    uint8_t body[512] = {0}, f[600]; size_t o = 0;
    o += mk_sub(body + o, 100, true); o += mk_sub(body + o, 101, true); o += mk_sub(body + o, 102, false);
    size_t n = mk_frame(f, 0x88, 0x02, true, body, o);
    got_t g = {0};
    CHECK_EQ(bmi_80211_for_each_msdu(f, n, 0, 0, collect, &g), 3);
    CHECK_EQ(g.len[0], 100); CHECK_EQ(g.len[1], 101); CHECK_EQ(g.len[2], 102);
    CHECK_EQ(g.p[1][0], 101); CHECK_EQ(g.p[2][0], 102);
}

static void test_amsdu_truncated_subframe(void) {
    uint8_t body[512] = {0}, f[600]; size_t o = 0;
    o += mk_sub(body + o, 100, true); size_t s2 = o; o += mk_sub(body + o, 50, false);
    put_be16(body + s2 + 12, 400);                 /* overruns */
    size_t n = mk_frame(f, 0x88, 0x02, true, body, o);
    uint8_t *heap = malloc(n); memcpy(heap, f, n);  /* exact-size for ASan */
    got_t g = {0};
    CHECK_EQ(bmi_80211_for_each_msdu(heap, n, 0, 0, collect, &g), 1);
    free(heap);
}

static void test_skip_and_trim(void) {
    uint8_t body[200] = {0}, f[300];
    body[8] = 0xAA; body[9] = 0xAA; body[10] = 0x03;
    size_t n = mk_frame(f, 0x88, 0x42, false, body, 116);  /* Protected bit set, 8 hdr + 100 + 8 mic */
    got_t g = {0};
    CHECK_EQ(bmi_80211_for_each_msdu(f, n, 8, 8, collect, &g), 1);
    CHECK_EQ(g.len[0], 100); CHECK_EQ(g.p[0][0], 0xAA);
    CHECK_EQ(bmi_80211_for_each_msdu(f, 30, 8, 8, collect, &g), 0);  /* too short after skip/trim */
}

/* ---- chains of fixed-size buffers ---- */

/* Splits f[0..n) into buffers of `bs` bytes (last one exactly the remainder, so ASan
 * catches any read past the frame) and runs the chain walker. */
static int run_chain(const uint8_t *f, size_t n, size_t bs, uint16_t skip, uint16_t trim, got_t *g) {
    static const uint8_t *bufs[4096]; static uint8_t *heap[4096]; unsigned nb = 0;
    for (size_t o = 0; o < n; o += bs) {
        size_t k = n - o < bs ? n - o : bs;
        heap[nb] = malloc(k); memcpy(heap[nb], f + o, k); bufs[nb] = heap[nb]; nb++;
    }
    int r = bmi_80211_for_each_msdu_chain(bufs, nb, bs, n, skip, trim, collect, g);
    for (unsigned i = 0; i < nb; i++) free(heap[i]);
    return r;
}

static void check_chain_matches(const uint8_t *f, size_t n, uint16_t skip, uint16_t trim) {
    static got_t ref, g;
    memset(&ref, 0, sizeof ref);
    int nref = bmi_80211_for_each_msdu(f, n, skip, trim, collect, &ref);
    CHECK(nref > 0);
#ifdef BMI_RX_BUF_SIZE
    for (size_t bs = BMI_RX_BUF_SIZE; bs == BMI_RX_BUF_SIZE; bs++) {   /* the only size accepted */
#else
    for (size_t bs = 1; bs <= 600; bs++) {
#endif
        memset(&g, 0, sizeof g);
        int k = run_chain(f, n, bs, skip, trim, &g);
        if (k != nref) { CHECK_EQ(k, nref); fprintf(stderr, "  buffer size %zu\n", bs); return; }
        for (int i = 0; i < k; i++) {
            if (g.len[i] != ref.len[i] || g.avail[i] != ref.avail[i] ||
                memcmp(g.data[i], ref.data[i], ref.avail[i]) != 0) {
                CHECK(!"msdu differs"); fprintf(stderr, "  buffer size %zu, msdu %d\n", bs, i); return;
            }
        }
    }
}

/* Every buffer size from 1 to 600 bytes puts every header across a boundary somewhere. */
static void test_chain_amsdu_matches_contiguous(void) {
    static uint8_t body[4000], f[4100]; size_t o = 0;
    const size_t lens[] = {300, 301, 999, 20, 600, 1, 513};
    for (int i = 0; i < 7; i++) o += mk_sub(body + o, lens[i], i < 6);
    size_t n = mk_frame(f, 0x88, 0x02, true, body, o);
    check_chain_matches(f, n, 0, 0);
}

/* Fixed 512-byte buffers: growing the first subframe byte by byte moves every later
 * header across the buffer boundaries. */
static void test_chain_512_every_alignment(void) {
    static uint8_t body[4000], f[4100]; static got_t ref, g;
    const uint8_t *bufs[8];
    for (size_t k = 0; k < 600; k++) {
        size_t o = 0;
        const size_t lens[] = {100 + k, 301, 999, 20, 600, 1, 513};
        for (int i = 0; i < 7; i++) o += mk_sub(body + o, lens[i], i < 6);
        size_t n = mk_frame(f, 0x88, 0x02, true, body, o);
        memset(&ref, 0, sizeof ref); memset(&g, 0, sizeof g);
        CHECK_EQ(bmi_80211_for_each_msdu(f, n, 0, 0, collect, &ref), 7);
        unsigned nb = 0;
        for (size_t c = 0; c < n; c += 512) bufs[nb++] = f + c;
        CHECK_EQ(bmi_80211_for_each_msdu_chain(bufs, nb, 512, n, 0, 0, collect, &g), 7);
        for (int i = 0; i < 7; i++)
            if (g.len[i] != ref.len[i] || g.avail[i] != ref.avail[i] ||
                memcmp(g.data[i], ref.data[i], ref.avail[i]) != 0) { CHECK(!"msdu differs"); return; }
    }
}

#ifdef BMI_RX_BUF_SIZE
/* Built for a fixed buffer size: any other size is refused instead of misparsed. */
static void test_chain_other_size_refused(void) {
    static uint8_t body[1600], f[1700]; static got_t g; memset(&g, 0, sizeof g);
    size_t n = mk_frame(f, 0x88, 0x02, false, body, 200);
    const uint8_t *bufs[2] = {f, f + 256};
    CHECK_EQ(bmi_80211_for_each_msdu_chain(bufs, 2, 256, n, 0, 0, collect, &g), 0);
}
#endif

static void test_chain_msdu_matches_contiguous(void) {
    static uint8_t body[1600], f[1700];
    for (int i = 0; i < 1500; i++) body[i] = (uint8_t)(i * 7);
    size_t n = mk_frame(f, 0x88, 0x03, false, body, 1500);         /* 4-address: 32-byte header */
    check_chain_matches(f, n, 0, 0);
    check_chain_matches(f, n, 8, 8);                                /* crypto header + MIC */
}

/* Readable bytes per MSDU are capped at BMI_RX_PEEK; the length is the real one. */
static void test_msdu_view_capped(void) {
    static uint8_t body[1600], f[1700]; static got_t g; memset(&g, 0, sizeof g);
    size_t n = mk_frame(f, 0x88, 0x02, false, body, 1500);
    CHECK_EQ(bmi_80211_for_each_msdu(f, n, 0, 0, collect, &g), 1);
    CHECK_EQ(g.len[0], 1500); CHECK_EQ(g.avail[0], BMI_RX_PEEK);
}

static void test_chain_too_short_ignored(void) {
    static uint8_t body[1600], f[1700]; static got_t g; memset(&g, 0, sizeof g);
    size_t n = mk_frame(f, 0x88, 0x02, false, body, 900);    /* 926 bytes: 2 x 512 */
    const uint8_t *bufs[2] = {f, f + 512};
    CHECK_EQ(bmi_80211_for_each_msdu_chain(bufs, 2, 512, n, 0, 0, collect, &g), 1);
    CHECK_EQ(bmi_80211_for_each_msdu_chain(bufs, 1, 512, n, 0, 0, collect, &g), 0);  /* len > 1 x 512 */
    CHECK_EQ(bmi_80211_for_each_msdu_chain(bufs, 2, 0, n, 0, 0, collect, &g), 0);
    CHECK_EQ(bmi_80211_for_each_msdu_chain(bufs, 0, 512, 0, 0, 0, collect, &g), 0);
}

/* ---- IPv4/UDP filter ---- */
static bmi_cfg cfg(void) {
    bmi_cfg c; bmi_cfg_defaults(&c);
    c.own_ip = 0xC0A84D02; c.peer_ip = 0xC0A84D01;
    return c;
}

static size_t mk_udp(uint8_t *o, size_t plen) {
    const uint8_t llc[8] = {0xAA,0xAA,3,0,0,0,8,0};
    memcpy(o, llc, 8);
    uint8_t *ip = o + 8; memset(ip, 0, 20);
    ip[0] = 0x45; put_be16(ip + 2, (uint16_t)(28 + plen)); put_be16(ip + 6, 0x4000);
    ip[8] = 64; ip[9] = 17; put_be32(ip + 12, 0xC0A84D01); put_be32(ip + 16, 0xC0A84D02);
    uint8_t *u = ip + 20; put_be16(u, 40000); put_be16(u + 2, 5001); put_be16(u + 4, (uint16_t)(8 + plen)); put_be16(u + 6, 0);
    for (size_t i = 0; i < plen; i++) u[8 + i] = (uint8_t)i;
    return 36 + plen;
}

static bmi_view whole(const uint8_t *p, size_t n) { return (bmi_view){p, n, n}; }

static void test_udp_filter_accepts(void) {
    bmi_cfg c = cfg(); uint8_t p[300]; size_t n = mk_udp(p, 200); bmi_view pl; uint16_t sp = 0;
    CHECK(bmi_ipv4_udp_payload(whole(p, n), &c, &pl, &sp));
    CHECK(pl.p == p + 36); CHECK_EQ(pl.len, 200); CHECK_EQ(pl.avail, 200); CHECK_EQ(sp, 40000);
    /* trailing bytes beyond IPv4 total length are ignored */
    CHECK(bmi_ipv4_udp_payload(whole(p, n + 3), &c, &pl, &sp));
    CHECK(pl.p == p + 36); CHECK_EQ(pl.len, 200); CHECK_EQ(pl.avail, 200);
}

/* Only the first `avail` bytes are readable: lengths are checked against len, reads stay in avail. */
static void test_udp_filter_partial_view(void) {
    bmi_cfg c = cfg(); uint8_t p[300]; size_t n = mk_udp(p, 200); bmi_view pl; uint16_t sp;
    uint8_t *h = malloc(56); memcpy(h, p, 56);                    /* ASan: nothing past avail */
    CHECK(bmi_ipv4_udp_payload((bmi_view){h, 56, n}, &c, &pl, &sp));
    CHECK(pl.p == h + 36); CHECK_EQ(pl.len, 200); CHECK_EQ(pl.avail, 20);
    CHECK(!bmi_ipv4_udp_payload((bmi_view){h, 35, n}, &c, &pl, &sp));   /* headers not readable */
    CHECK(!bmi_ipv4_udp_payload((bmi_view){h, 56, 100}, &c, &pl, &sp)); /* IP total > MSDU len */
    free(h);
}

static void test_udp_filter_rejects(void) {
    bmi_cfg c = cfg(); uint8_t p[300]; size_t n; bmi_view pl; uint16_t sp;
#define REJ(mut) do { n = mk_udp(p, 200); mut; CHECK(!bmi_ipv4_udp_payload(whole(p, n), &c, &pl, &sp)); } while (0)
    REJ(put_be16(p + 6, 0x86DD));
    REJ(put_be32(p + 8 + 16, 0xC0A84D03));
    REJ(put_be32(p + 8 + 12, 0xC0A84D09));
    REJ(put_be16(p + 28 + 2, 5002));
    REJ(p[8 + 9] = 6);
    REJ(put_be16(p + 8 + 6, 0x6000));
    REJ(put_be16(p + 8 + 6, 0x4001));
    REJ(p[8] = 0x44);
    REJ(p[8] = 0x65);
    REJ(put_be16(p + 8 + 2, 400));
    REJ(put_be16(p + 28 + 4, 7));
    REJ(put_be16(p + 28 + 4, 300));
    REJ(n = 30);
    REJ(p[0] = 0);
#undef REJ
}

int main(void) {
    RUN(test_hdrlen_plain_data); RUN(test_hdrlen_qos); RUN(test_hdrlen_4addr_qos); RUN(test_hdrlen_qos_htc);
    RUN(test_hdrlen_nonqos_order_no_htc); RUN(test_hdrlen_rejects_mgmt); RUN(test_hdrlen_rejects_null);
    RUN(test_hdrlen_short); RUN(test_amsdu_flag); RUN(test_single_msdu_delivered);
    RUN(test_amsdu_three_subframes); RUN(test_amsdu_truncated_subframe); RUN(test_skip_and_trim);
    RUN(test_udp_filter_accepts); RUN(test_udp_filter_rejects); RUN(test_udp_filter_partial_view);
    RUN(test_chain_amsdu_matches_contiguous); RUN(test_chain_msdu_matches_contiguous);
    RUN(test_msdu_view_capped); RUN(test_chain_too_short_ignored); RUN(test_chain_512_every_alignment);
#ifdef BMI_RX_BUF_SIZE
    RUN(test_chain_other_size_refused);
#endif
    TEST_MAIN_END("test_wifi80211");
}

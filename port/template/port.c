/*
 * Copyright (c) 2026 The bare-metal-iperf2 authors
 * SPDX-License-Identifier: Apache-2.0
 */
/* Skeleton port for a real target. Replace every "PORT:" item with the platform's WiFi API.
 * Contract (see README):
 *   - every bmi_* call is made from the single main loop, never from an interrupt;
 *   - tx() may be called from inside bmi_rx_input_chain();
 *   - tx() returns how many buffers it accepted, counted from the first (0 = busy);
 *   - when the HW no longer needs an accepted buffer, call bmi_tx_done() for it
 *     (right away if the driver copies the data). */
#include "bmiperf.h"

/* PORT: size of the pool memory; bmi_init() fails with BMI_ENOMEM if too small.
 * bmi_pool_bytes(&cfg) gives the exact need for a configuration. */
#ifndef BMI_POOL_BYTES
#define BMI_POOL_BYTES (64u * 1024u)
#endif

static bmi g_bmi;
static _Alignas(8) uint8_t g_pool[BMI_POOL_BYTES];

static uint64_t port_now_us(void *ctx) {
    (void)ctx;
    return 0;   /* PORT: monotonic microsecond clock */
}

/* PORT: the WiFi driver's send call (example shape): sends n payloads, the HW adds the
 * 802.11 header; returns how many it accepted (or < 0 on error). */
int wifi_tx(void *payload[], uint32_t sizes[], int n);

static int port_tx(void *ctx, bmi_txbuf *const bufs[], unsigned n, bool amsdu) {
    (void)ctx;
    /*  amsdu == false: each bufs[i]->data (len bufs[i]->len) is one MSDU starting at LLC/SNAP.
     *  amsdu == true:  bufs[0..n-1] are the A-MSDU subframes (DA/SA/len + LLC/SNAP + ... + pad)
     *                  of ONE frame; tell the driver/HW to send them as one A-MSDU.
     * PORT: if the CPU has a data cache, clean bufs[i]->data..+len before the HW reads it. */
    void *p[BMI_MAX_BATCH];
    uint32_t sz[BMI_MAX_BATCH];
    for (unsigned i = 0; i < n; i++) { p[i] = bufs[i]->data; sz[i] = bufs[i]->len; }
    /* amsdu always equals cfg.amsdu (chosen per test in port_iperf_run). If the driver takes
     * the A-MSDU choice per call, pass it here; if it is a HW mode, it was set before start. */
    (void)amsdu;
    int k = wifi_tx(p, sz, (int)n);
    return k < 0 ? 0 : k;                         /* accepted, counted from the first; 0 = busy */
}

/* Maps a payload pointer the driver reports as sent back to its buffer. */
static bmi_txbuf *txbuf_of(bmi *b, const void *data) {
    for (unsigned i = 0; i <= b->cfg.pool_count; i++)    /* data slots + control slot */
        if (b->bufs[i].data == data) return &b->bufs[i];
    return 0;
}

/* PORT: call from the main loop (not an interrupt) for every payload the HW has finished
 * sending. Unknown or repeated pointers are ignored. */
void port_on_tx_done(void *payload) {
    bmi_txbuf *t = txbuf_of(&g_bmi, payload);
    if (t) bmi_tx_done(&g_bmi, t);
}

/* PORT: call from the main loop for every received 802.11 frame (decrypted, FCS removed),
 * stored by the HW in a chain of cfg.rx_buf_size-byte buffers (default 512). The buffers can
 * be returned to the HW as soon as this returns. If the frame is contiguous instead, use
 * bmi_rx_input(&g_bmi, frame, len). */
void port_on_rx_frame(const uint8_t *const bufs[], unsigned nbufs, size_t len) {
    bmi_rx_input_chain(&g_bmi, bufs, nbufs, len);
}

/* tx_mode/amsdu: chosen by the user for each test. */
int port_iperf_run(bool tx_mode, bool amsdu) {
    bmi_cfg cfg;
    bmi_cfg_defaults(&cfg);
    /* PORT: fill in addresses (all user-provided; no ARP is done). */
    static const uint8_t own_mac[6]  = {0x02, 0, 0, 0, 0, 0x02};
    static const uint8_t peer_mac[6] = {0x02, 0, 0, 0, 0, 0x01};
    for (int i = 0; i < 6; i++) { cfg.own_mac[i] = own_mac[i]; cfg.peer_mac[i] = peer_mac[i]; }
    cfg.own_ip  = 0xC0A84D02;   /* 192.168.77.2 */
    cfg.peer_ip = 0xC0A84D01;   /* 192.168.77.1 */
    cfg.amsdu = amsdu;          /* TX framing for this test; RX accepts both regardless */
    cfg.batch = 7;
    cfg.duration_ms = 10000;

    const bmi_platform plat = { .ctx = 0, .now_us = port_now_us, .tx = port_tx, .log = 0 };
    if (bmi_init(&g_bmi, &plat, &cfg, g_pool, sizeof g_pool) != BMI_OK) return -1;
    /* PORT: if A-MSDU is a driver/HW mode rather than a per-call flag, set it to
     * cfg.amsdu here, before the first frame (the FIN and server report use it too). */
    if ((tx_mode ? bmi_tx_start(&g_bmi) : bmi_rx_start(&g_bmi)) != BMI_OK) return -1;

    for (;;) {
        /* PORT: poll the driver: deliver RX frames via port_on_rx_frame() and TX
         * completions via port_on_tx_done(). Keep doing so after the test time is up:
         * in TX mode the server report arrives as an RX frame. */
        if (tx_mode) bmi_tx_poll(&g_bmi);
        bmi_state s = bmi_get_state(&g_bmi);
        if (s == BMI_TX_DONE || s == BMI_RX_DONE) break;
    }
    bmi_result r;
    bmi_get_result(&g_bmi, &r);
    /* PORT: print r.local (and r.peer when r.peer_valid). */
    return 0;
}

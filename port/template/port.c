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

static int port_tx(void *ctx, bmi_txbuf *const bufs[], unsigned n, bool amsdu) {
    (void)ctx;
    /* PORT: hand bufs[0..n-1] to the WiFi driver.
     *  amsdu == false: each bufs[i]->data (len bufs[i]->len) is one MSDU starting at LLC/SNAP;
     *                  the HW adds the 802.11 header.
     *  amsdu == true:  bufs[0..n-1] are the A-MSDU subframes (DA/SA/len + LLC/SNAP + ... + pad)
     *                  of ONE frame; the HW adds the 802.11 header.
     * Return the number accepted. Later, when the driver releases bufs[i], call
     * bmi_tx_done(&g_bmi, bufs[i]) (from the main loop). */
    (void)bufs; (void)amsdu;
    return (int)n;
}

/* PORT: call from the main loop for every received 802.11 frame (decrypted, FCS removed),
 * stored by the HW in a chain of cfg.rx_buf_size-byte buffers (default 512). The buffers can
 * be returned to the HW as soon as this returns. If the frame is contiguous instead, use
 * bmi_rx_input(&g_bmi, frame, len). */
void port_on_rx_frame(const uint8_t *const bufs[], unsigned nbufs, size_t len) {
    bmi_rx_input_chain(&g_bmi, bufs, nbufs, len);
}

int port_iperf_run(bool tx_mode) {
    bmi_cfg cfg;
    bmi_cfg_defaults(&cfg);
    /* PORT: fill in addresses (all user-provided; no ARP is done). */
    static const uint8_t own_mac[6]  = {0x02, 0, 0, 0, 0, 0x02};
    static const uint8_t peer_mac[6] = {0x02, 0, 0, 0, 0, 0x01};
    for (int i = 0; i < 6; i++) { cfg.own_mac[i] = own_mac[i]; cfg.peer_mac[i] = peer_mac[i]; }
    cfg.own_ip  = 0xC0A84D02;   /* 192.168.77.2 */
    cfg.peer_ip = 0xC0A84D01;   /* 192.168.77.1 */
    cfg.amsdu = false;          /* true if the peer supports A-MSDU */
    cfg.batch = 7;
    cfg.duration_ms = 10000;

    const bmi_platform plat = { .ctx = 0, .now_us = port_now_us, .tx = port_tx, .log = 0 };
    if (bmi_init(&g_bmi, &plat, &cfg, g_pool, sizeof g_pool) != BMI_OK) return -1;
    if ((tx_mode ? bmi_tx_start(&g_bmi) : bmi_rx_start(&g_bmi)) != BMI_OK) return -1;

    for (;;) {
        /* PORT: poll the driver: deliver RX frames via port_on_rx_frame(), and
         * TX completions via bmi_tx_done(). */
        if (tx_mode) bmi_tx_poll(&g_bmi);
        bmi_state s = bmi_get_state(&g_bmi);
        if (s == BMI_TX_DONE || s == BMI_RX_DONE) break;
    }
    bmi_result r;
    bmi_get_result(&g_bmi, &r);
    /* PORT: print r.local (and r.peer when r.peer_valid). */
    return 0;
}

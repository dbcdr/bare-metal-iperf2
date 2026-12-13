/*
 * Copyright (c) 2026 The bare-metal-iperf2 authors
 * SPDX-License-Identifier: Apache-2.0
 */
#include <string.h>
#include "internal.h"
#include "frame.h"
#include "bytes.h"
#include "report.h"
#include "wifi80211.h"
#include "iperf_wire.h"

static size_t subframe_len(const bmi *b) {
    return BMI_SUBFRAME_HDR + BMI_L3L4_HDRS + b->cfg.payload_len;
}

static void build_slot(bmi *b, bmi_txbuf *t) {
    size_t off = bmi_frame_build_headers(t->data, &b->cfg, b->cfg.amsdu, b->cfg.payload_len);
    bmi_frame_write_client_hdr(t->data + off, &b->cfg);
    b->iperf_off = (uint16_t)off;
    t->len = (uint16_t)(off + b->cfg.payload_len);
    if (b->cfg.amsdu) t->len = (uint16_t)bmi_frame_amsdu_padded_len(t->len);
}

bmi_err bmi_tx_start(bmi *b) {
    if (b->state != BMI_IDLE && b->state != BMI_TX_DONE && b->state != BMI_RX_DONE) return BMI_ESTATE;
    for (uint16_t i = 0; i <= b->cfg.pool_count; i++) build_slot(b, &b->bufs[i]);
    b->free_top = 0;
    for (uint16_t i = 0; i < b->cfg.pool_count; i++) b->free_stack[b->free_top++] = i;
    b->ctrl_busy = false;
    b->held_n = 0;
    b->next_id = 1;
    b->fin_sent = 0;
    memset(&b->result, 0, sizeof b->result);
    b->start_us = b->last_batch_us = b->plat.now_us(b->plat.ctx);
    bmi_interval_reset(b, b->start_us);
    b->state = BMI_TX_RUNNING;
    return BMI_OK;
}

void bmi_tx_done(bmi *b, bmi_txbuf *t) {
    if (t->index == b->cfg.pool_count) { b->ctrl_busy = false; return; }
    if (b->free_top < b->cfg.pool_count) b->free_stack[b->free_top++] = t->index;
}

static void finish(bmi *b) {
    b->result.local.duration_us = b->last_batch_us - b->start_us;
    b->state = BMI_TX_DONE;
}

static void enter_fin(bmi *b) {
    /* Buffers patched but never accepted: give them back and reuse their ids for the FIN,
     * so the server sees no gap. */
    if (b->held_n) {
        b->next_id = (int64_t)get_be32(b->held[0]->data + b->iperf_off) |
                     ((int64_t)get_be32(b->held[0]->data + b->iperf_off + 12) << 32);
        for (unsigned i = 0; i < b->held_n; i++) bmi_tx_done(b, b->held[i]);
        b->held_n = 0;
    }
    b->result.local.duration_us = b->last_batch_us - b->start_us;
    b->state = BMI_TX_FIN;
}

static void send_fin(bmi *b, uint64_t now) {
    if (b->fin_sent && now - b->fin_last_us < BMI_FIN_RETRY_US) return;
    if (b->fin_sent >= BMI_FIN_RETRY_MAX) { finish(b); return; }
    if (b->ctrl_busy) return;
    bmi_txbuf *t = bmi_ctrl_buf(b);
    bmi_frame_patch(t->data + b->iperf_off, -(b->next_id + (int64_t)b->fin_sent),
                    (uint32_t)(now / 1000000), (uint32_t)(now % 1000000));
    if (b->cfg.amsdu && !b->cfg.amsdu_pad_last) t->len = (uint16_t)subframe_len(b);
    bmi_txbuf *one[1] = {t};
    b->ctrl_busy = true;            /* set first: tx() may release synchronously */
    if (b->plat.tx(b->plat.ctx, one, 1, b->cfg.amsdu) == 1) {
        b->fin_sent++;
        b->fin_last_us = now;
    } else {
        b->ctrl_busy = false;
    }
}

void bmi_tx_poll(bmi *b) {
    if (b->state == BMI_TX_FIN) { send_fin(b, b->plat.now_us(b->plat.ctx)); return; }
    if (b->state != BMI_TX_RUNNING) return;

    const uint64_t dur_us = (uint64_t)b->cfg.duration_ms * 1000;
    const uint32_t pl = b->cfg.payload_len;
    const bool amsdu = b->cfg.amsdu;
    const uint16_t padded = (uint16_t)bmi_frame_amsdu_padded_len(subframe_len(b));
    const uint16_t last_len = b->cfg.amsdu_pad_last ? padded : (uint16_t)subframe_len(b);
    unsigned budget = b->cfg.pool_count;   /* bound the work done per call */

    while (budget) {
        uint64_t now = b->plat.now_us(b->plat.ctx);
        if (now - b->start_us >= dur_us) { enter_fin(b); send_fin(b, now); return; }
        bmi_interval_check(b, now, &b->result.local);

        if (!b->held_n) {
            unsigned n = b->cfg.batch;
            if (n > b->free_top) n = b->free_top;
            if (n > budget) n = budget;
            if (!n) return;
            uint32_t sec = (uint32_t)(now / 1000000), usec = (uint32_t)(now % 1000000);
            for (unsigned i = 0; i < n; i++) {
                bmi_txbuf *t = &b->bufs[b->free_stack[--b->free_top]];
                bmi_frame_patch(t->data + b->iperf_off, b->next_id++, sec, usec);
                if (amsdu) t->len = padded;
                b->held[i] = t;
            }
            if (amsdu) b->held[n - 1]->len = last_len;
            b->held_n = n;
        }

        unsigned n = b->held_n;
        int k = b->plat.tx(b->plat.ctx, b->held, n, amsdu);
        if (k < 0) k = 0;
        if ((unsigned)k > n) k = (int)n;
        if (k) {
            b->result.local.datagrams += (unsigned)k;
            b->result.local.bytes += (uint64_t)k * pl;
            b->last_batch_us = now;
            budget = (unsigned)k >= budget ? 0 : budget - (unsigned)k;
        }
        if ((unsigned)k < n) {
            memmove(b->held, b->held + k, (n - (unsigned)k) * sizeof b->held[0]);
            b->held_n = n - (unsigned)k;
            return;
        }
        b->held_n = 0;
    }
}

void bmi_tx_handle_udp(bmi *b, const uint8_t *p, size_t len, uint16_t sport) {
    if (b->state != BMI_TX_FIN || sport != b->cfg.peer_port) return;
    bmi_stats s;
    if (!bmi_report_decode(p, len, &s)) return;
    b->result.peer = s;
    b->result.peer_valid = true;
    finish(b);
}

/* ---- temporary RX dispatch (moves to rx.c in the RX task) ---- */
static void on_msdu(void *u, const uint8_t *llc, size_t len) {
    bmi *b = u;
    size_t plen; uint16_t sport;
    const uint8_t *p = bmi_ipv4_udp_payload(llc, len, &b->cfg, &plen, &sport);
    if (p) bmi_tx_handle_udp(b, p, plen, sport);
}

void bmi_rx_input(bmi *b, const uint8_t *f, size_t len) {
    bmi_80211_for_each_msdu(f, len, b->cfg.rx_skip_after_hdr, b->cfg.rx_trim_tail, on_msdu, b);
}

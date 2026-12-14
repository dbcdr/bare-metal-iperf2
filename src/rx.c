/*
 * Copyright (c) 2026 The bare-metal-iperf2 authors
 * SPDX-License-Identifier: Apache-2.0
 */
#include <string.h>
#include "internal.h"
#include "bytes.h"
#include "frame.h"
#include "report.h"
#include "rxstats.h"
#include "wifi80211.h"
#include "iperf_wire.h"

bmi_err bmi_rx_start(bmi *b) {
    if (b->state != BMI_IDLE && b->state != BMI_RX_DONE && b->state != BMI_TX_DONE) return BMI_ESTATE;
    if (b->in_hw_n) return BMI_ESTATE;      /* HW still owns buffers from the previous test */
    bmi_rxstats_reset(&b->rx);
    memset(&b->result, 0, sizeof b->result);
    b->report_ready = false;
    b->state = BMI_RX_WAITING;
    return BMI_OK;
}

static void send_report(bmi *b) {
    if (!b->report_ready || bmi_ctrl_busy(b)) return;   /* client retransmits its FIN */
    bmi_txbuf *t = bmi_ctrl_buf(b);
    size_t off = bmi_frame_build_headers_port(t->data, &b->cfg, b->cfg.amsdu,
                                              BMI_SERVER_RPT_LEN, b->peer_sport);
    memcpy(t->data + off, b->report, BMI_SERVER_RPT_LEN);
    size_t len = off + BMI_SERVER_RPT_LEN;
    if (b->cfg.amsdu && b->cfg.amsdu_pad_last) len = bmi_frame_amsdu_padded_len(len);
    t->len = (uint16_t)len;
    bmi_txbuf *one[1] = {t};
    bmi_submit(b, one, 1, b->cfg.amsdu);
}

static int64_t datagram_id(const uint8_t *p, size_t len) {
    if (len >= 20 && (get_be32(p + 16) & HEADER_SEQNO64B))
        return (int64_t)(((uint64_t)get_be32(p + 12) << 32) | get_be32(p));
    return (int64_t)(int32_t)get_be32(p);
}

typedef struct { bmi *b; uint64_t now; bool have_now; } rx_ctx;

static uint64_t now_of(rx_ctx *c) {
    if (!c->have_now) { c->now = c->b->plat.now_us(c->b->plat.ctx); c->have_now = true; }
    return c->now;
}

static void handle_udp(rx_ctx *c, bmi_view d, uint16_t sport) {
    bmi *b = c->b;
    if (d.avail < BMI_UDP_DGRAM_LEN) return;
    const uint8_t *p = d.p;
    int64_t id = datagram_id(p, d.avail);

    switch (b->state) {
    case BMI_RX_DONE:
        if (sport == b->peer_sport) {
            if (id < 0) { send_report(b); return; }
            if (id != 1) return;                     /* late / duplicate data of the finished run */
        }
        [[fallthrough]];   /* new client (or same port restarting at 1) starts a new session */
    case BMI_RX_WAITING:
    new_session:
        if (id <= 0) return;                         /* stale FINs from an earlier run */
        bmi_rxstats_reset(&b->rx);
        memset(&b->result, 0, sizeof b->result);
        b->report_ready = false;
        b->peer_sport = sport;
        b->state = BMI_RX_RUNNING;
        bmi_interval_reset(b, now_of(c));
        break;
    case BMI_RX_RUNNING:
        if (sport != b->peer_sport) {
            /* the old client vanished without a FIN: let a new one take over */
            if (id > 0 && now_of(c) - b->rx.last_rx_us >= BMI_RX_TAKEOVER_US) goto new_session;
            return;
        }
        break;
    default:
        return;
    }

    uint64_t now = now_of(c);
    if (id > 0) {
        uint64_t sent = (uint64_t)get_be32(p + 4) * 1000000 + get_be32(p + 8);
        bmi_rxstats_packet(&b->rx, id, sent, now, (uint32_t)d.len);
        if (b->cfg.interval_ms && b->cfg.on_interval &&
            now - b->ival_start_us >= (uint64_t)b->cfg.interval_ms * 1000) {
            bmi_stats cur;
            bmi_rxstats_final(&b->rx, &cur);
            bmi_interval_check(b, now, &cur);
        }
        return;
    }
    /* FIN */
    bmi_rxstats_final(&b->rx, &b->result.local);
    bmi_report_encode(b->report, id, &b->result.local);
    b->report_ready = true;
    b->state = BMI_RX_DONE;
    send_report(b);
}

static void on_msdu(void *u, bmi_view msdu) {
    rx_ctx *c = u;
    bmi_view d; uint16_t sport;
    if (!bmi_ipv4_udp_payload(msdu, &c->b->cfg, &d, &sport)) return;
    switch (c->b->state) {
    case BMI_TX_RUNNING: case BMI_TX_FIN: case BMI_TX_DONE:
        bmi_tx_handle_udp(c->b, d.p, d.avail, sport); break;   /* server report: 128 bytes */
    case BMI_RX_WAITING: case BMI_RX_RUNNING: case BMI_RX_DONE:
        handle_udp(c, d, sport); break;
    default: break;
    }
}

void bmi_rx_input(bmi *b, const uint8_t *f, size_t len) {
    rx_ctx c = { .b = b };
    bmi_80211_for_each_msdu(f, len, b->cfg.rx_skip_after_hdr, b->cfg.rx_trim_tail, on_msdu, &c);
}

void bmi_rx_input_chain(bmi *b, const uint8_t *const bufs[], unsigned nbufs, size_t len) {
    rx_ctx c = { .b = b };
    bmi_80211_for_each_msdu_chain(bufs, nbufs, b->cfg.rx_buf_size, len, b->cfg.rx_skip_after_hdr,
                                  b->cfg.rx_trim_tail, on_msdu, &c);
}

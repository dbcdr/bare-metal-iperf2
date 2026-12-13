/*
 * Copyright (c) 2026 The bare-metal-iperf2 authors
 * SPDX-License-Identifier: Apache-2.0
 */
#include <string.h>
#include "rxstats.h"

void bmi_rxstats_reset(bmi_rxstats *s) { memset(s, 0, sizeof *s); }

void bmi_rxstats_packet(bmi_rxstats *s, int64_t id, uint64_t sent_us, uint64_t rx_us, uint32_t bytes) {
    if (!s->have_transit) s->first_rx_us = rx_us;   /* first packet of the session */
    s->last_rx_us = rx_us;
    s->bytes += bytes;

    /* Reporter.c reporter_handle_packet_server_udp */
    if (id != s->max_id + 1) {
        if (id < s->max_id + 1) s->ooo++;
        else s->lost_raw += (uint64_t)(id - s->max_id - 1);
    }
    if (id > s->max_id) s->max_id = id;

    /* RFC 1889 jitter, J += (|D| - J)/16, kept in Q4 (x16) microseconds */
    int64_t transit = (int64_t)(rx_us - sent_us);
    if (s->have_transit) {
        int64_t d = transit - s->last_transit_us;
        uint64_t ad = (uint64_t)(d < 0 ? -d : d);
        s->jitter_q4 = s->jitter_q4 - s->jitter_q4 / 16 + ad;
        s->jitter_sum_q4 += s->jitter_q4;
        s->jitter_cnt++;
    }
    s->last_transit_us = transit;
    s->have_transit = true;
}

void bmi_rxstats_final(const bmi_rxstats *s, bmi_stats *o) {
    memset(o, 0, sizeof *o);
    o->bytes = s->bytes;
    o->datagrams = s->max_id > 0 ? (uint64_t)s->max_id : 0;
    o->out_of_order = s->ooo;
    o->lost = s->lost_raw > s->ooo ? s->lost_raw - s->ooo : 0;
    o->jitter_us = s->jitter_cnt ? (uint32_t)(s->jitter_sum_q4 / s->jitter_cnt / 16) : 0;
    o->duration_us = s->last_rx_us - s->first_rx_us;
}

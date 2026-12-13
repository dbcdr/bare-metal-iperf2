/*
 * Copyright (c) 2026 The bare-metal-iperf2 authors
 * SPDX-License-Identifier: Apache-2.0
 */
#include <string.h>
#include "report.h"
#include "bytes.h"
#include "iperf_wire.h"
#include "frame.h"

size_t bmi_report_encode(uint8_t *d, int64_t fin_id, const bmi_stats *s) {
    memset(d, 0, BMI_SERVER_RPT_LEN);
    bmi_frame_patch(d, fin_id, 0, 0);
    uint8_t *h = d + BMI_UDP_DGRAM_LEN;
    put_be32(h + 0, HEADER_VERSION1 | HEADER_SEQNO64B);
    put_be32(h + 4, (uint32_t)(s->bytes >> 32));
    put_be32(h + 8, (uint32_t)s->bytes);
    put_be32(h + 12, (uint32_t)(s->duration_us / 1000000));
    put_be32(h + 16, (uint32_t)(s->duration_us % 1000000));
    put_be32(h + 20, (uint32_t)s->lost);
    put_be32(h + 24, (uint32_t)s->out_of_order);
    put_be32(h + 28, (uint32_t)s->datagrams);
    put_be32(h + 32, s->jitter_us / 1000000);
    put_be32(h + 36, s->jitter_us % 1000000);
    /* server_hdr_extension at +40: only cntIPG and IPGsum are set (as write_UDP_AckFIN does) */
    uint32_t ipg = s->duration_us >= 1000000 ? (uint32_t)(s->datagrams * 1000000 / s->duration_us) : 0;
    put_be32(h + 92, ipg);
    put_be32(h + 96, 1);
    /* server_hdr_extension2 at +100 */
    put_be32(h + 100, (uint32_t)(s->lost >> 32));
    put_be32(h + 104, (uint32_t)(s->out_of_order >> 32));
    put_be32(h + 108, (uint32_t)(s->datagrams >> 32));
    return BMI_SERVER_RPT_LEN;
}

bool bmi_report_decode(const uint8_t *p, size_t len, bmi_stats *o) {
    if (len < BMI_UDP_DGRAM_LEN + 40) return false;
    const uint8_t *h = p + BMI_UDP_DGRAM_LEN;
    uint32_t flags = get_be32(h);
    if (!(flags & HEADER_VERSION1)) return false;
    memset(o, 0, sizeof *o);
    o->bytes = ((uint64_t)get_be32(h + 4) << 32) | get_be32(h + 8);
    o->duration_us = (uint64_t)get_be32(h + 12) * 1000000 + get_be32(h + 16);
    o->lost = get_be32(h + 20);
    o->out_of_order = get_be32(h + 24);
    o->datagrams = get_be32(h + 28);
    o->jitter_us = get_be32(h + 32) * 1000000 + get_be32(h + 36);
    if ((flags & HEADER_SEQNO64B) && len >= BMI_SERVER_RPT_LEN) {
        o->lost |= (uint64_t)get_be32(h + 100) << 32;
        o->out_of_order |= (uint64_t)get_be32(h + 104) << 32;
        o->datagrams |= (uint64_t)get_be32(h + 108) << 32;
    }
    return true;
}

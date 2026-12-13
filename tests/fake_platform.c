/*
 * Copyright (c) 2026 The bare-metal-iperf2 authors
 * SPDX-License-Identifier: Apache-2.0
 */
#include <string.h>
#include "fake_platform.h"
#include "bytes.h"

static uint64_t fk_now(void *c) { return ((fake_plat *)c)->now; }

static int fk_tx(void *c, bmi_txbuf *const bufs[], unsigned n, bool amsdu) {
    fake_plat *f = c;
    unsigned k = n;
    if (f->accept_limit >= 0 && (unsigned)f->accept_limit < k) k = (unsigned)f->accept_limit;
    f->calls++;
    for (unsigned i = 0; i < k; i++) {
        if (f->nframes < FAKE_MAX_FRAMES) {
            memcpy(f->frames[f->nframes], bufs[i]->data, bufs[i]->len);
            f->frame_len[f->nframes] = bufs[i]->len;
            f->frame_amsdu[f->nframes] = amsdu;
            f->frame_call[f->nframes] = f->calls;
            f->nframes++;
        }
        if (f->auto_release) bmi_tx_done(f->b, bufs[i]);
        else f->outstanding[f->noutstanding++] = bufs[i];
    }
    return (int)k;
}

void fake_plat_init(fake_plat *f, bmi_platform *p, bmi *b) {
    memset(f, 0, sizeof *f);
    f->accept_limit = -1;
    f->auto_release = true;
    f->now = 1000000;
    f->b = b;
    *p = (bmi_platform){ .ctx = f, .now_us = fk_now, .tx = fk_tx, .log = 0 };
}

void fake_plat_release_all(fake_plat *f) {
    for (unsigned i = 0; i < f->noutstanding; i++) bmi_tx_done(f->b, f->outstanding[i]);
    f->noutstanding = 0;
}

const uint8_t *fake_frame_iperf(const fake_plat *f, unsigned i, bool amsdu) {
    return f->frames[i] + (amsdu ? 14 : 0) + 36;
}

int64_t fake_frame_iperf_id(const fake_plat *f, unsigned i, bool amsdu) {
    const uint8_t *p = fake_frame_iperf(f, i, amsdu);
    return (int64_t)(((uint64_t)get_be32(p + 12) << 32) | get_be32(p));
}

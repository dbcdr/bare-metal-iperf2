/*
 * Copyright (c) 2026 The bare-metal-iperf2 authors
 * SPDX-License-Identifier: Apache-2.0
 */
/* Fake platform for host tests: manual clock, captures every accepted TX buffer. */
#pragma once
#include "bmiperf.h"

#define FAKE_MAX_FRAMES 4096

typedef struct fake_plat {
    uint64_t now;            /* test advances manually */
    int      accept_limit;   /* -1 = accept all; else max accepted per call */
    bool     auto_release;   /* call bmi_tx_done immediately on accept */
    bmi     *b;
    uint8_t  frames[FAKE_MAX_FRAMES][2304];
    size_t   frame_len[FAKE_MAX_FRAMES];
    bool     frame_amsdu[FAKE_MAX_FRAMES];
    unsigned frame_call[FAKE_MAX_FRAMES];   /* which tx() call carried it */
    unsigned nframes;
    unsigned calls;
    bmi_txbuf *outstanding[FAKE_MAX_FRAMES]; /* accepted but not released (auto_release=false) */
    unsigned noutstanding;
} fake_plat;

/* Tests declare fake_plat as a static global (large capture buffer). */
void    fake_plat_init(fake_plat *f, bmi_platform *p, bmi *b);
void    fake_plat_release_all(fake_plat *f);
int64_t fake_frame_iperf_id(const fake_plat *f, unsigned i, bool amsdu);
const uint8_t *fake_frame_iperf(const fake_plat *f, unsigned i, bool amsdu);

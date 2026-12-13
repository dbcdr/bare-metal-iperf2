/*
 * Copyright (c) 2026 The bare-metal-iperf2 authors
 * SPDX-License-Identifier: Apache-2.0
 */
/* Internal helpers shared between core, tx and rx. */
#pragma once
#include "bmiperf.h"

#define BMI_FIN_RETRY_US   10000u   /* iperf2 Client.cpp RETRYTIMER */
#define BMI_FIN_RETRY_MAX  200u     /* iperf2 RETRYCOUNT: 2 s worth of retries */

static inline bmi_txbuf *bmi_ctrl_buf(bmi *b) { return &b->bufs[b->cfg.pool_count]; }

/* Calls cfg.on_interval when interval_ms elapsed; cur = running totals. */
void bmi_interval_check(bmi *b, uint64_t now, const bmi_stats *cur);
void bmi_interval_reset(bmi *b, uint64_t now);

/* TX side: a UDP payload from the peer arrived while a TX test runs. */
void bmi_tx_handle_udp(bmi *b, const uint8_t *p, size_t len, uint16_t sport);

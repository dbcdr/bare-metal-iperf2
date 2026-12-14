/*
 * Copyright (c) 2026 The bare-metal-iperf2 authors
 * SPDX-License-Identifier: Apache-2.0
 */
/* Internal helpers shared between core, tx and rx. */
#pragma once
#include "bmiperf.h"

#define BMI_FIN_RETRY_US   10000ull   /* iperf2 Client.cpp RETRYTIMER */
#define BMI_FIN_RETRY_MAX  200u     /* iperf2 RETRYCOUNT: 2 s worth of retries */

static inline bmi_txbuf *bmi_ctrl_buf(bmi *b) { return &b->bufs[b->cfg.pool_count]; }
static inline bool bmi_ctrl_busy(const bmi *b) { return b->in_hw[b->cfg.pool_count] != 0; }

#define BMI_FIN_GIVEUP_US   (BMI_FIN_RETRY_US * (BMI_FIN_RETRY_MAX + 1))  /* wall-clock cap on FIN phase */
#define BMI_RX_TAKEOVER_US  1000000u  /* silent session may be replaced by a new client */

/* Calls plat.tx with ownership tracking; returns accepted count (clamped 0..n). */
int  bmi_submit(bmi *b, bmi_txbuf *const bufs[], unsigned n, bool amsdu);

/* Calls cfg.on_interval when interval_ms elapsed; cur = running totals. */
void bmi_interval_check(bmi *b, uint64_t now, const bmi_stats *cur);
void bmi_interval_reset(bmi *b, uint64_t now);

/* TX side: a UDP payload from the peer arrived while a TX test runs. */
void bmi_tx_handle_udp(bmi *b, const uint8_t *p, size_t len, uint16_t sport);

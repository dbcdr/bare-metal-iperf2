/*
 * Copyright (c) 2026 The bare-metal-iperf2 authors
 * SPDX-License-Identifier: Apache-2.0
 */
/* iperf2-compatible server-side loss / out-of-order / jitter accounting. */
#pragma once
#include "bmiperf.h"

void bmi_rxstats_reset(bmi_rxstats *s);
/* id > 0 only. sent_us = sender timestamp, rx_us = local receive time. */
void bmi_rxstats_packet(bmi_rxstats *s, int64_t id, uint64_t sent_us, uint64_t rx_us, uint32_t bytes);
void bmi_rxstats_final(const bmi_rxstats *s, bmi_stats *out);

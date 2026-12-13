/*
 * Copyright (c) 2026 The bare-metal-iperf2 authors
 * SPDX-License-Identifier: Apache-2.0
 */
/* iperf2 UDP server report ("FIN ack"): UDP_datagram + struct server_hdr. */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "bmiperf.h"

/* Writes BMI_SERVER_RPT_LEN bytes; UDP_datagram id = fin_id, timestamps 0. */
size_t bmi_report_encode(uint8_t *dst, int64_t fin_id, const bmi_stats *s);
/* Accepts len >= 56 with HEADER_VERSION1; 64-bit counters if HEADER_SEQNO64B and len >= 128. */
bool   bmi_report_decode(const uint8_t *p, size_t len, bmi_stats *out);

/*
 * Copyright (c) 2026 The bare-metal-iperf2 authors
 * SPDX-License-Identifier: Apache-2.0
 */
/* 802.11 RX parsing (decrypted data frames, FCS removed) and IPv4/UDP filtering. */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "bmiperf.h"

/* MAC header length (24, +6 four-address, +2 QoS, +4 HTC if QoS and Order), or -1 when the
 * frame is not a data frame carrying data, or is shorter than its header. */
int bmi_80211_hdr_len(const uint8_t *f, size_t len, bool *amsdu);

typedef void (*bmi_msdu_fn)(void *u, const uint8_t *llc, size_t len);

/* Calls fn for every MSDU (LLC onwards), after skipping `skip` bytes past the MAC header and
 * dropping `trim` bytes at the end. Returns the number of MSDUs delivered. */
int bmi_80211_for_each_msdu(const uint8_t *f, size_t len, uint16_t skip, uint16_t trim,
                            bmi_msdu_fn fn, void *u);

/* Validates LLC/SNAP IPv4 + UDP addressed from cfg->peer_ip to cfg->own_ip:own_port.
 * Returns the UDP payload, its length in *plen and the UDP source port in *sport; NULL if not ours. */
const uint8_t *bmi_ipv4_udp_payload(const uint8_t *llc, size_t len, const bmi_cfg *cfg,
                                    size_t *plen, uint16_t *sport);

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

/* Readable bytes delivered per MSDU: LLC 8 + IPv4 up to 60 + UDP 8 + server report 128 fit. */
#define BMI_RX_PEEK 256

/* The first `avail` bytes of something `len` bytes long (avail <= len). */
typedef struct { const uint8_t *p; size_t avail; size_t len; } bmi_view;

typedef void (*bmi_msdu_fn)(void *u, bmi_view msdu);

/* Calls fn for every MSDU (LLC onwards), after skipping `skip` bytes past the MAC header and
 * dropping `trim` bytes at the end, with min(len, BMI_RX_PEEK) readable bytes.
 * Returns the number of MSDUs delivered. */
int bmi_80211_for_each_msdu(const uint8_t *f, size_t len, uint16_t skip, uint16_t trim,
                            bmi_msdu_fn fn, void *u);

/* Same for a frame of len bytes stored in nbufs buffers of bufsz bytes. Readable bytes that
 * cross a buffer boundary are copied to a stack buffer; nothing is kept after the call. */
int bmi_80211_for_each_msdu_chain(const uint8_t *const bufs[], unsigned nbufs, size_t bufsz,
                                  size_t len, uint16_t skip, uint16_t trim, bmi_msdu_fn fn, void *u);

/* Validates LLC/SNAP IPv4 + UDP addressed from c->peer_ip to c->own_ip:own_port, reading only
 * msdu.avail bytes. Sets *payload to the UDP payload (real length, readable part) and *sport to
 * the UDP source port; false if not ours. */
bool bmi_ipv4_udp_payload(bmi_view msdu, const bmi_cfg *c, bmi_view *payload, uint16_t *sport);

/*
 * Copyright (c) 2026 The bare-metal-iperf2 authors
 * SPDX-License-Identifier: Apache-2.0
 */
#include <string.h>
#include "bmiperf.h"
#include "iperf_wire.h"
#include "internal.h"

#define ROUND_UP(x, a) (((x) + ((a) - 1)) & ~(size_t)((a) - 1))

void bmi_cfg_defaults(bmi_cfg *c) {
    memset(c, 0, sizeof *c);
    c->own_port = 5001;
    c->peer_port = 5001;
    c->payload_len = 1470;
    c->duration_ms = 10000;
    c->batch = 7;
    c->pool_count = 14;
    c->compact_pool = true;
#ifdef BMI_RX_BUF_SIZE
    c->rx_buf_size = BMI_RX_BUF_SIZE;
#else
    c->rx_buf_size = 512;
#endif
}

static bool cfg_valid(const bmi_cfg *c) {
    if (c->batch == 0 || c->batch > BMI_MAX_BATCH) return false;
    if (c->pool_count < c->batch || c->pool_count > 4096) return false;
    if (c->payload_len < BMI_CLIENT_HDR_LEN || c->payload_len > BMI_PAYLOAD_MAX) return false;
#ifdef BMI_RX_BUF_SIZE
    if (c->rx_buf_size != BMI_RX_BUF_SIZE) return false;   /* library built for one size */
#endif
    return true;
}

static size_t slot_bytes(const bmi_cfg *c) {
    size_t pl = c->payload_len > BMI_SERVER_RPT_LEN ? c->payload_len : BMI_SERVER_RPT_LEN;
    return ROUND_UP(BMI_SUBFRAME_HDR + BMI_L3L4_HDRS + pl + 3, 4);
}

/* Distance between data slots. A compact pool overlaps the slots: each one owns only the
 * bytes the peer reads (L2-L4 headers + the 76-byte iperf2 header); the rest of its payload
 * is the following slots' bytes, and the last slot's tail. */
static size_t slot_stride(const bmi_cfg *c) {
    if (!c->compact_pool) return slot_bytes(c);
    return ROUND_UP((c->amsdu ? BMI_SUBFRAME_HDR : 0) + BMI_L3L4_HDRS + BMI_CLIENT_HDR_LEN, 4);
}

/* Data slots, then the control slot (always full size). */
static size_t slots_bytes(const bmi_cfg *c) {
    return ((size_t)c->pool_count - 1) * slot_stride(c) + 2 * slot_bytes(c);
}

size_t bmi_pool_bytes(const bmi_cfg *c) {
    if (!cfg_valid(c)) return 0;
    size_t n = (size_t)c->pool_count + 1;
    size_t sz = slots_bytes(c);
    sz = ROUND_UP(sz, 8) + n * sizeof(bmi_txbuf);
    sz = ROUND_UP(sz, 8) + (size_t)c->pool_count * sizeof(uint16_t);
    sz += n;                                    /* in_hw flags */
    return sz + 8; /* slack for aligning the caller's pointer */
}

bmi_err bmi_init(bmi *b, const bmi_platform *p, const bmi_cfg *cfg, void *pool_mem, size_t pool_size) {
    if (!b || !p || !cfg || !p->now_us || !p->tx || !pool_mem) return BMI_EINVAL;
    if (!cfg_valid(cfg)) return BMI_EINVAL;
    if (pool_size < bmi_pool_bytes(cfg)) return BMI_ENOMEM;

    memset(b, 0, sizeof *b);
    b->plat = *p;
    b->cfg = *cfg;
    b->state = BMI_IDLE;

    uint8_t *data = (uint8_t *)pool_mem + ((8 - (uintptr_t)pool_mem % 8) % 8);  /* 8-aligned */
    size_t n = (size_t)cfg->pool_count + 1;
    size_t sl = slot_bytes(cfg), stride = slot_stride(cfg);
    size_t off = ROUND_UP(slots_bytes(cfg), 8);
    b->bufs = (bmi_txbuf *)(data + off);
    off = ROUND_UP(off + n * sizeof(bmi_txbuf), 8);
    b->free_stack = (uint16_t *)(data + off);
    off += (size_t)cfg->pool_count * sizeof(uint16_t);
    b->in_hw = data + off;
    memset(b->in_hw, 0, n);
    b->slot_len = (uint16_t)sl;
    for (size_t i = 0; i < n; i++) {
        /* the control slot (i = pool_count) follows the last data slot's full frame */
        b->bufs[i].data = i < cfg->pool_count ? data + i * stride : data + (i - 1) * stride + sl;
        b->bufs[i].len = 0;
        b->bufs[i].index = (uint16_t)i;
    }
    return BMI_OK;
}

bmi_state bmi_get_state(const bmi *b) { return b->state; }

void bmi_get_result(const bmi *b, bmi_result *out) { *out = b->result; }

void bmi_interval_reset(bmi *b, uint64_t now) {
    b->ival_start_us = now;
    memset(&b->ival_base, 0, sizeof b->ival_base);
}

void bmi_interval_check(bmi *b, uint64_t now, const bmi_stats *cur) {
    if (!b->cfg.interval_ms || !b->cfg.on_interval) return;
    if (now - b->ival_start_us < (uint64_t)b->cfg.interval_ms * 1000) return;
    bmi_stats d = {
        .bytes = cur->bytes - b->ival_base.bytes,
        .datagrams = cur->datagrams - b->ival_base.datagrams,
        .lost = cur->lost - b->ival_base.lost,
        .out_of_order = cur->out_of_order - b->ival_base.out_of_order,
        .jitter_us = cur->jitter_us,
        .duration_us = now - b->ival_start_us,
    };
    b->cfg.on_interval(b->plat.ctx, &d);
    b->ival_base = *cur;
    b->ival_start_us = now;
}

int bmi_submit(bmi *b, bmi_txbuf *const bufs[], unsigned n, bool amsdu) {
    /* Mark first: tx() may release synchronously (calls bmi_tx_done before returning). */
    for (unsigned i = 0; i < n; i++) { b->in_hw[bufs[i]->index] = 1; b->in_hw_n++; }
    int k = b->plat.tx(b->plat.ctx, bufs, n, amsdu);
    if (k < 0) k = 0;
    if ((unsigned)k > n) k = (int)n;
    for (unsigned i = (unsigned)k; i < n; i++)
        if (b->in_hw[bufs[i]->index]) { b->in_hw[bufs[i]->index] = 0; b->in_hw_n--; }
    return k;
}

void bmi_tx_done(bmi *b, bmi_txbuf *buf) {
    if (!buf || buf->index > b->cfg.pool_count || &b->bufs[buf->index] != buf) return;  /* not ours */
    if (!b->in_hw[buf->index]) return;                                         /* double / bogus release */
    b->in_hw[buf->index] = 0;
    b->in_hw_n--;
    if (buf->index < b->cfg.pool_count) b->free_stack[b->free_top++] = buf->index;
}

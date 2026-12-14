/*
 * Copyright (c) 2026 The bare-metal-iperf2 authors
 * SPDX-License-Identifier: Apache-2.0
 */
/* bmiperf: bare-metal iperf2-compatible UDP client/server over a raw WiFi frame API. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define BMI_MAX_BATCH 7

typedef struct bmi_txbuf {
    uint8_t  *data;      /* start of payload handed to HW (LLC/SNAP or A-MSDU subframe header) */
    uint16_t  len;       /* bytes to send */
    uint16_t  index;     /* pool slot */
} bmi_txbuf;

typedef struct bmi_stats {
    uint64_t bytes;          /* UDP payload bytes */
    uint64_t datagrams;      /* RX: highest seqno seen; TX: datagrams sent */
    uint64_t lost;           /* RX: lost - out_of_order, clamped >= 0 */
    uint64_t out_of_order;
    uint32_t jitter_us;
    uint64_t duration_us;
} bmi_stats;

typedef struct bmi_platform {
    void     *ctx;
    uint64_t (*now_us)(void *ctx);
    /* Submit n (1..7) buffers; amsdu => they are subframes of one A-MSDU.
     * Returns how many were accepted, counted from the start (0 = busy). */
    int      (*tx)(void *ctx, bmi_txbuf *const bufs[], unsigned n, bool amsdu);
    void     (*log)(void *ctx, const char *msg);   /* may be NULL */
} bmi_platform;

typedef struct bmi_cfg {
    uint8_t  own_mac[6], peer_mac[6];
    uint32_t own_ip, peer_ip;          /* host byte order */
    uint16_t own_port, peer_port;      /* default 5001 each */
    uint16_t payload_len;              /* UDP payload bytes, default 1470 */
    uint32_t duration_ms;              /* TX test length, default 10000 */
    bool     amsdu;                    /* A-MSDU framing mode */
    uint8_t  batch;                    /* datagrams per tx() call, 1..7, default 7 */
    bool     amsdu_pad_last;           /* pad the last subframe too, default false */
    uint16_t pool_count;               /* >= batch, default 2*batch */
    bool     compact_pool;             /* overlap TX buffers to save RAM, default true (see README) */
    uint32_t interval_ms;              /* 0 = no interval callback */
    void   (*on_interval)(void *ctx, const bmi_stats *interval);
    uint16_t rx_skip_after_hdr;        /* bytes after the 802.11 header (crypto header), default 0 */
    uint16_t rx_trim_tail;             /* bytes to drop at frame end (MIC), default 0 */
    uint16_t rx_buf_size;              /* bmi_rx_input_chain buffer size, default 512 */
} bmi_cfg;

typedef enum { BMI_IDLE, BMI_TX_RUNNING, BMI_TX_FIN, BMI_TX_DONE,
               BMI_RX_WAITING, BMI_RX_RUNNING, BMI_RX_DONE } bmi_state;

typedef struct bmi_result { bmi_stats local; bmi_stats peer; bool peer_valid; } bmi_result;

typedef enum { BMI_OK = 0, BMI_EINVAL = -1, BMI_ENOMEM = -2, BMI_ESTATE = -3 } bmi_err;

/* RX accounting state (internal; see src/rxstats.h). */
typedef struct bmi_rxstats {
    uint64_t first_rx_us, last_rx_us;
    uint64_t bytes, lost_raw, ooo;
    int64_t  max_id;
    int64_t  last_transit_us;
    bool     have_transit;
    uint64_t jitter_q4;
    uint64_t jitter_sum_q4, jitter_cnt;
} bmi_rxstats;

/* Library instance. Caller allocates; all fields are private. */
typedef struct bmi {
    bmi_platform plat;
    bmi_cfg      cfg;
    bmi_state    state;
    bmi_result   result;
    /* pool */
    bmi_txbuf   *bufs;          /* pool_count data slots + 1 control slot (last) */
    uint16_t    *free_stack;
    uint16_t     free_top;
    uint8_t     *in_hw;        /* per slot: accepted by tx(), not yet released */
    uint16_t     in_hw_n;
    uint16_t     slot_len;      /* padded length of a data slot buffer */
    uint16_t     iperf_off;     /* offset of UDP payload in a data slot */
    /* TX */
    int64_t      next_id;
    uint64_t     start_us, last_batch_us, fin_last_us, fin_start_us;
    unsigned     fin_sent;
    bmi_txbuf   *held[BMI_MAX_BATCH];
    unsigned     held_n;
    /* RX */
    bmi_rxstats  rx;
    uint16_t     peer_sport;
    uint8_t      report[128];
    bool         report_ready;
    /* interval */
    uint64_t     ival_start_us;
    bmi_stats    ival_base;
} bmi;

void      bmi_cfg_defaults(bmi_cfg *cfg);
size_t    bmi_pool_bytes(const bmi_cfg *cfg);      /* 0 if cfg invalid */
bmi_err   bmi_init(bmi *b, const bmi_platform *p, const bmi_cfg *cfg, void *pool_mem, size_t pool_size);
bmi_err   bmi_tx_start(bmi *b);
void      bmi_tx_poll(bmi *b);
void      bmi_tx_done(bmi *b, bmi_txbuf *buf);
bmi_err   bmi_rx_start(bmi *b);
void      bmi_rx_input(bmi *b, const uint8_t *frame, size_t len);
/* Same, for a frame the HW stored in a chain of cfg.rx_buf_size-byte buffers: frame byte i is
 * at bufs[i / rx_buf_size][i % rx_buf_size]; len is the frame length. Nothing is kept after
 * the call returns. Ignored if len does not fit in nbufs buffers. */
void      bmi_rx_input_chain(bmi *b, const uint8_t *const bufs[], unsigned nbufs, size_t len);
bmi_state bmi_get_state(const bmi *b);
void      bmi_get_result(const bmi *b, bmi_result *out);

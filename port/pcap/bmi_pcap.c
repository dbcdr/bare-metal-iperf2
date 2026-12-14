/*
 * Copyright (c) 2026 The bare-metal-iperf2 authors
 * SPDX-License-Identifier: Apache-2.0
 */
/* Host tool: runs the TX engine against a fake "hardware" that does what the WiFi HW
 * would do (prepend an 802.11 QoS Data header, ToDS, station -> AP) and writes the
 * resulting frames to a pcap file (LINKTYPE_IEEE802_11 = 105, no FCS, no radiotap).
 *
 *   bmi-pcap [--amsdu] [--no-compact] [--frames N] [--len BYTES] [--batch N] OUT.pcap
 *
 * Without --amsdu every buffer becomes one frame (payload starts at LLC/SNAP).
 * With --amsdu every tx() call (up to batch buffers) becomes one A-MSDU frame. */
#include <getopt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bmiperf.h"

#define LINKTYPE_IEEE802_11 105
#define WLAN_HDR_LEN        26      /* 3-address QoS data header */

static const uint8_t bssid[6] = {0x02, 0x00, 0x00, 0x00, 0x00, 0xAA};

typedef struct {
    bmi      *b;
    FILE     *f;
    uint64_t  now;
    unsigned  frames, max_frames;
    uint16_t  seq;
    uint8_t   frame[WLAN_HDR_LEN + 7 * 2304];
} hw;

static void put_le32(FILE *f, uint32_t v) {
    uint8_t b[4] = {(uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24)};
    fwrite(b, 1, 4, f);
}

static void pcap_header(FILE *f) {
    put_le32(f, 0xA1B2C3D4u);
    put_le32(f, 0x00040002u);          /* version 2.4 (major/minor as two LE u16) */
    put_le32(f, 0);                    /* thiszone */
    put_le32(f, 0);                    /* sigfigs */
    put_le32(f, 65535);                /* snaplen */
    put_le32(f, LINKTYPE_IEEE802_11);
}

static void pcap_record(FILE *f, uint64_t ts_us, const uint8_t *p, size_t len) {
    put_le32(f, (uint32_t)(ts_us / 1000000u));
    put_le32(f, (uint32_t)(ts_us % 1000000u));
    put_le32(f, (uint32_t)len);
    put_le32(f, (uint32_t)len);
    fwrite(p, 1, len, f);
}

/* What the HW adds: QoS Data, ToDS=1. Addr1 = BSSID (RA), Addr2 = own MAC (TA/SA),
 * Addr3 = DA for a plain MSDU, BSSID for an A-MSDU (IEEE 802.11-2020 Table 9-30). */
static size_t wlan_header(hw *h, bool amsdu) {
    const bmi_cfg *c = &h->b->cfg;
    uint8_t *p = h->frame;
    p[0] = 0x88;                                   /* type Data, subtype QoS Data */
    p[1] = 0x01;                                   /* ToDS */
    p[2] = 0; p[3] = 0;                            /* duration */
    memcpy(p + 4, bssid, 6);
    memcpy(p + 10, c->own_mac, 6);
    memcpy(p + 16, amsdu ? bssid : c->peer_mac, 6);
    uint16_t sc = (uint16_t)(h->seq++ << 4);       /* fragment 0 */
    p[22] = (uint8_t)sc; p[23] = (uint8_t)(sc >> 8);
    p[24] = amsdu ? 0x80 : 0x00;                   /* TID 0, A-MSDU Present bit */
    p[25] = 0;
    return WLAN_HDR_LEN;
}

static uint64_t hw_now(void *ctx) { return ((hw *)ctx)->now; }

static int hw_tx(void *ctx, bmi_txbuf *const bufs[], unsigned n, bool amsdu) {
    hw *h = ctx;
    unsigned done = 0;
    if (amsdu) {
        if (h->frames >= h->max_frames) return 0;
        size_t o = wlan_header(h, true);
        for (unsigned i = 0; i < n; i++) { memcpy(h->frame + o, bufs[i]->data, bufs[i]->len); o += bufs[i]->len; }
        pcap_record(h->f, h->now, h->frame, o);
        h->frames++;
        done = n;
    } else {
        for (; done < n && h->frames < h->max_frames; done++) {
            size_t o = wlan_header(h, false);
            memcpy(h->frame + o, bufs[done]->data, bufs[done]->len);
            pcap_record(h->f, h->now, h->frame, o + bufs[done]->len);
            h->frames++;
            h->now += 10;
        }
    }
    h->now += 100;
    for (unsigned i = 0; i < done; i++) bmi_tx_done(h->b, bufs[i]);   /* "sent", give back */
    return (int)done;
}

static void usage(void) {
    fprintf(stderr, "usage: bmi-pcap [--amsdu] [--no-compact] [--frames N] [--len BYTES] [--batch N] OUT.pcap\n");
    exit(2);
}

static bmi b;
static _Alignas(8) uint8_t pool[1 << 20];

int main(int argc, char **argv) {
    bmi_cfg cfg; bmi_cfg_defaults(&cfg);
    static const uint8_t own[6] = {0x02, 0, 0, 0, 0, 0x02}, peer[6] = {0x02, 0, 0, 0, 0, 0x01};
    memcpy(cfg.own_mac, own, 6); memcpy(cfg.peer_mac, peer, 6);
    cfg.own_ip  = 0xC0A84D02;            /* 192.168.77.2 */
    cfg.peer_ip = 0xC0A84D01;            /* 192.168.77.1 */
    unsigned frames = 8;
    static const struct option opts[] = {
        {"amsdu", 0, 0, 'a'}, {"frames", 1, 0, 'n'}, {"len", 1, 0, 'l'}, {"batch", 1, 0, 'b'}, {"no-compact", 0, 0, 'c'}, {0, 0, 0, 0}};
    int c;
    while ((c = getopt_long(argc, argv, "", opts, NULL)) != -1) {
        char *e;
        unsigned long v = 0;
        if (optarg) { v = strtoul(optarg, &e, 10); if (*e || e == optarg) usage(); }
        switch (c) {
        case 'a': cfg.amsdu = true; break;
        case 'c': cfg.compact_pool = false; break;
        case 'n': if (v < 1 || v > 100000) usage(); frames = (unsigned)v; break;
        case 'l': if (v > UINT16_MAX) usage(); cfg.payload_len = (uint16_t)v; break;
        case 'b': if (v > 7) usage(); cfg.batch = (uint8_t)v; break;
        default: usage();
        }
    }
    if (optind != argc - 1) usage();
    if (cfg.amsdu && cfg.payload_len == 1470) cfg.payload_len = 1400;  /* 7 subframes fit in ~11k A-MSDU */
    cfg.pool_count = (uint16_t)(2 * cfg.batch);

    hw h = {.b = &b, .now = 1000000, .max_frames = frames};
    h.f = fopen(argv[optind], "wb");
    if (!h.f) { perror(argv[optind]); return 1; }
    pcap_header(h.f);
    bmi_platform p = {.ctx = &h, .now_us = hw_now, .tx = hw_tx};
    bmi_err e = bmi_init(&b, &p, &cfg, pool, sizeof pool);
    if (e == BMI_OK) e = bmi_tx_start(&b);
    if (e != BMI_OK) { fprintf(stderr, "init/start failed: %d\n", e); return 1; }
    while (h.frames < h.max_frames) bmi_tx_poll(&b);
    fclose(h.f);
    printf("%s: %u %s frames\n", argv[optind], h.frames, cfg.amsdu ? "A-MSDU" : "MSDU");
    return 0;
}

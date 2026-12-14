/*
 * Copyright (c) 2026 The bare-metal-iperf2 authors
 * SPDX-License-Identifier: Apache-2.0
 */
/* Linux host shim: emulates the WiFi hardware API on top of a TAP device so the library
 * can be tested against stock iperf2.
 *   TX: our buffers (LLC/SNAP... or A-MSDU subframes) -> Ethernet frames on the TAP.
 *   RX: Ethernet frames from the TAP -> synthetic 802.11 QoS data (FromDS) frames. */
#define _GNU_SOURCE  // NOLINT(bugprone-reserved-identifier,cert-dcl37-c,cert-dcl51-cpp)
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <linux/if.h>
#include <linux/if_tun.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>
#include "bmiperf.h"

typedef struct {
    int  fd;
    bool rx_amsdu;
    bmi *b;
    uint8_t own_mac[6];
    uint8_t peer_mac[6];
    uint32_t own_ip;
} tap_ctx;

static uint64_t now_us(void *c) {
    (void)c;
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u;
}

static int write_eth(tap_ctx *t, const uint8_t *da, const uint8_t *sa, const uint8_t *llc, size_t len) {
    uint8_t f[2048];
    if (len < 8 || len - 8 + 14 > sizeof f) return 0;
    memcpy(f, da, 6); memcpy(f + 6, sa, 6);
    memcpy(f + 12, llc + 6, 2);                 /* ethertype from SNAP */
    memcpy(f + 14, llc + 8, len - 8);
    ssize_t r = write(t->fd, f, 14 + len - 8);
    return r < 0 ? -1 : 1;
}

static int hw_tx(void *c, bmi_txbuf *const bufs[], unsigned n, bool amsdu) {
    tap_ctx *t = c;
    unsigned i;
    for (i = 0; i < n; i++) {
        const uint8_t *d = bufs[i]->data;
        int r;
        if (amsdu) {
            size_t sl = (size_t)d[12] << 8 | d[13];
            r = write_eth(t, d, d + 6, d + 14, sl);
        } else {
            r = write_eth(t, t->peer_mac, t->own_mac, d, bufs[i]->len);
        }
        if (r < 0) {
            if (errno == EAGAIN || errno == ENOBUFS) break;
            perror("tap write");
            break;
        }
    }
    /* copy semantics: buffers are free again immediately */
    for (unsigned j = 0; j < i; j++) bmi_tx_done(t->b, bufs[j]);
    return (int)i;
}

/* Test-harness only: the Linux TAP drops static neighbour entries whenever it loses carrier
 * (no process holding it open), so the shim answers ARP for the emulated target. The library
 * itself never does ARP; on real hardware the PC uses a static neighbour entry. */
static bool answer_arp(tap_ctx *t, const uint8_t *eth, size_t len) {
    if (len < 42 || eth[12] != 0x08 || eth[13] != 0x06) return false;
    const uint8_t *a = eth + 14;
    if (a[6] != 0 || a[7] != 1) return true;                           /* not a request */
    uint32_t tip = (uint32_t)a[24] << 24 | a[25] << 16 | a[26] << 8 | a[27];
    if (tip != t->own_ip) return true;
    uint8_t r[42];
    memcpy(r, eth + 6, 6); memcpy(r + 6, t->own_mac, 6); r[12] = 0x08; r[13] = 0x06;
    memcpy(r + 14, a, 6); r[20] = 0; r[21] = 2;                         /* reply */
    memcpy(r + 22, t->own_mac, 6); memcpy(r + 28, a + 24, 4);           /* sender = us */
    memcpy(r + 32, a + 8, 10);                                          /* target = requester */
    if (write(t->fd, r, sizeof r) < 0) perror("arp reply");
    return true;
}

static void hw_rx(tap_ctx *t, const uint8_t *eth, size_t len) {
    if (len < 14) return;
    if (answer_arp(t, eth, len)) return;
    static const uint8_t bssid[6] = {0x02, 0, 0, 0, 0, 0xAA};
    uint8_t f[2400];
    size_t o = 0;
    memset(f, 0, 26);
    f[0] = 0x88; f[1] = 0x02;                   /* QoS data, FromDS */
    memcpy(f + 4, eth, 6);                      /* addr1 = DA */
    memcpy(f + 10, bssid, 6);                   /* addr2 = BSSID */
    memcpy(f + 16, eth + 6, 6);                 /* addr3 = SA */
    f[24] = t->rx_amsdu ? 0x80 : 0;
    o = 26;
    size_t body = 8 + len - 14;
    if (o + 14 + body > sizeof f) return;
    if (t->rx_amsdu) {
        memcpy(f + o, eth, 12);
        f[o + 12] = (uint8_t)(body >> 8); f[o + 13] = (uint8_t)body;
        o += 14;
    }
    static const uint8_t llc[6] = {0xAA, 0xAA, 0x03, 0, 0, 0};
    memcpy(f + o, llc, 6); memcpy(f + o + 6, eth + 12, 2);
    memcpy(f + o + 8, eth + 14, len - 14);
    /* Like the target HW: hand the frame over as a chain of rx_buf_size-byte buffers. */
    static uint8_t chain[8][512];
    const uint8_t *bufs[8];
    size_t flen = o + body, bs = t->b->cfg.rx_buf_size;
    unsigned nb = 0;
    if (bs > sizeof chain[0]) bs = sizeof chain[0];
    for (size_t c = 0; c < flen && nb < 8; c += bs, nb++) {
        memcpy(chain[nb], f + c, flen - c < bs ? flen - c : bs);
        bufs[nb] = chain[nb];
    }
    bmi_rx_input_chain(t->b, bufs, nb, flen);
}

[[noreturn]] static void usage(void);

/* Parses an unsigned number in [0, max] in the given base that must be followed by the
 * character `end` ('\0' = end of string). Returns a pointer to that character, or NULL. */
static const char *parse_num(const char *s, int base, unsigned long max, char end, unsigned long *v) {
    char *e;
    if (!isxdigit((unsigned char)*s)) return NULL;  /* strtoul would accept sign / whitespace */
    errno = 0;
    *v = strtoul(s, &e, base);
    if (e == s || errno != 0 || *v > max || *e != end) return NULL;
    return e;
}

static unsigned long num_arg(const char *s, unsigned long max) {
    unsigned long v;
    if (!parse_num(s, 10, max, '\0', &v)) usage();
    return v;
}

static int parse_mac(const char *s, uint8_t m[6]) {
    for (int i = 0; i < 6; i++) {
        unsigned long v;
        s = parse_num(s, 16, 255, i < 5 ? ':' : '\0', &v);
        if (!s) return -1;
        m[i] = (uint8_t)v;
        s++;
    }
    return 0;
}

static int parse_ip(const char *s, uint32_t *ip) {
    *ip = 0;
    for (int i = 0; i < 4; i++) {
        unsigned long v;
        s = parse_num(s, 10, 255, i < 3 ? '.' : '\0', &v);
        if (!s) return -1;
        *ip = *ip << 8 | (uint32_t)v;
        s++;
    }
    return 0;
}

static void print_stats(const char *tag, const bmi_stats *s) {
    double secs = (double)s->duration_us / 1e6;
    printf("%s datagrams=%llu bytes=%llu lost=%llu ooo=%llu jitter_us=%u duration_us=%llu mbps=%.2f\n",
           tag, (unsigned long long)s->datagrams, (unsigned long long)s->bytes,
           (unsigned long long)s->lost, (unsigned long long)s->out_of_order, s->jitter_us,
           (unsigned long long)s->duration_us, secs > 0 ? (double)s->bytes * 8 / secs / 1e6 : 0.0);
}

static void on_interval(void *c, const bmi_stats *s) { (void)c; print_stats("INTERVAL", s); fflush(stdout); }

[[noreturn]] static void usage(void) {
    fprintf(stderr,
        "usage: bmi-tap --dev IF --own-ip A --own-mac M --peer-ip A --peer-mac M --mode tx|rx\n"
        "               [--amsdu] [--batch N] [--len BYTES] [--time SEC] [--port P] [--interval SEC]\n"
        "               [--rx-amsdu] [--pool N] [--no-compact]\n");
    exit(2);
}

static bmi b;
static _Alignas(8) uint8_t pool[4 << 20];

int main(int argc, char **argv) {
    bmi_cfg cfg; bmi_cfg_defaults(&cfg);
    const char *dev = NULL, *mode = NULL;
    tap_ctx t = {0};
    unsigned interval = 0, time_s = 10;
    int pool_n = -1;
    bool have[4] = {0};
    static const struct option opts[] = {
        {"dev", 1, 0, 'd'}, {"own-ip", 1, 0, 'i'}, {"own-mac", 1, 0, 'm'}, {"peer-ip", 1, 0, 'I'},
        {"peer-mac", 1, 0, 'M'}, {"mode", 1, 0, 'o'}, {"amsdu", 0, 0, 'a'}, {"batch", 1, 0, 'b'},
        {"len", 1, 0, 'l'}, {"time", 1, 0, 't'}, {"port", 1, 0, 'p'}, {"interval", 1, 0, 'v'},
        {"rx-amsdu", 0, 0, 'r'}, {"pool", 1, 0, 'P'}, {"no-compact", 0, 0, 'c'}, {0, 0, 0, 0}};
    int c;
    while ((c = getopt_long(argc, argv, "", opts, NULL)) != -1) {
        switch (c) {
        case 'd': dev = optarg; break;
        case 'i': if (parse_ip(optarg, &cfg.own_ip)) usage(); have[0] = 1; break;
        case 'm': if (parse_mac(optarg, cfg.own_mac)) usage(); have[1] = 1; break;
        case 'I': if (parse_ip(optarg, &cfg.peer_ip)) usage(); have[2] = 1; break;
        case 'M': if (parse_mac(optarg, cfg.peer_mac)) usage(); have[3] = 1; break;
        case 'o': mode = optarg; break;
        case 'a': cfg.amsdu = true; break;
        case 'b': cfg.batch = (uint8_t)num_arg(optarg, UINT8_MAX); break;
        case 'l': cfg.payload_len = (uint16_t)num_arg(optarg, UINT16_MAX); break;
        case 't': time_s = (unsigned)num_arg(optarg, UINT32_MAX / 1000); break;
        case 'p': cfg.own_port = cfg.peer_port = (uint16_t)num_arg(optarg, UINT16_MAX); break;
        case 'v': interval = (unsigned)num_arg(optarg, UINT32_MAX / 1000); break;
        case 'r': t.rx_amsdu = true; break;
        case 'c': cfg.compact_pool = false; break;
        case 'P': pool_n = (int)num_arg(optarg, UINT16_MAX); break;
        default: usage();
        }
    }
    if (!dev || !mode || !have[0] || !have[1] || !have[2] || !have[3]) usage();
    bool tx = strcmp(mode, "tx") == 0;
    if (!tx && strcmp(mode, "rx") != 0) usage();
    cfg.duration_ms = time_s * 1000;
    cfg.pool_count = pool_n > 0 ? (uint16_t)pool_n : (uint16_t)(2 * cfg.batch);
    cfg.interval_ms = interval * 1000;
    cfg.on_interval = on_interval;
    memcpy(t.peer_mac, cfg.peer_mac, 6);
    t.own_ip = cfg.own_ip;
    memcpy(t.own_mac, cfg.own_mac, 6);

    t.fd = open("/dev/net/tun", O_RDWR | O_NONBLOCK);
    if (t.fd < 0) { perror("/dev/net/tun"); return 2; }
    struct ifreq ifr = {0};
    ifr.ifr_flags = IFF_TAP | IFF_NO_PI;
    snprintf(ifr.ifr_name, IFNAMSIZ, "%s", dev);
    if (ioctl(t.fd, TUNSETIFF, &ifr) < 0) { perror("TUNSETIFF (run tools/tap-setup.sh first)"); return 2; }

    bmi_platform plat = { .ctx = &t, .now_us = now_us, .tx = hw_tx, .log = NULL };
    t.b = &b;
    bmi_err e = bmi_init(&b, &plat, &cfg, pool, sizeof pool);
    if (e) { fprintf(stderr, "bmi_init failed: %d\n", e); return 2; }
    e = tx ? bmi_tx_start(&b) : bmi_rx_start(&b);
    if (e) { fprintf(stderr, "start failed: %d\n", e); return 2; }

    uint64_t start = now_us(NULL), idle_limit = (uint64_t)(time_s + 5) * 1000000;
    uint8_t eth[2048];
    for (;;) {
        for (int k = 0; k < 64; k++) {
            ssize_t r = read(t.fd, eth, sizeof eth);
            if (r <= 0) break;
            hw_rx(&t, eth, (size_t)r);
        }
        bmi_state s = bmi_get_state(&b);
        if (s == BMI_TX_DONE) break;
        if (s == BMI_RX_DONE) {
            /* keep answering repeated FINs briefly, then exit */
            uint64_t t0 = now_us(NULL);
            while (now_us(NULL) - t0 < 300000) {
                struct pollfd p = {t.fd, POLLIN, 0};
                if (poll(&p, 1, 10) > 0) {
                    ssize_t r;
                    while ((r = read(t.fd, eth, sizeof eth)) > 0) hw_rx(&t, eth, (size_t)r);
                }
            }
            break;
        }
        if (tx) {
            bmi_tx_poll(&b);
            if (bmi_get_state(&b) == BMI_TX_FIN) { struct pollfd p = {t.fd, POLLIN, 0}; poll(&p, 1, 1); }
        } else {
            if (s == BMI_RX_WAITING && now_us(NULL) - start > idle_limit) {
                fprintf(stderr, "no session\n"); return 2;
            }
            struct pollfd p = {t.fd, POLLIN, 0};
            poll(&p, 1, 10);
        }
    }

    bmi_result r; bmi_get_result(&b, &r);
    printf("RESULT mode=%s peer_valid=%d ", tx ? "tx" : "rx", r.peer_valid);
    print_stats("", &r.local);
    if (r.peer_valid) print_stats("PEER", &r.peer);
    close(t.fd);
    return 0;
}

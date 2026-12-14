/*
 * Copyright (c) 2026 The bare-metal-iperf2 authors
 * SPDX-License-Identifier: Apache-2.0
 */
/* Minimal test harness. */
#pragma once
#include <stdio.h>
#include <string.h>

static int check_failures;

#define CHECK(c) do { if (!(c)) { check_failures++; \
    fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #c); } } while (0)

#define CHECK_EQ(a, b) do { long long _a = (long long)(a), _b = (long long)(b); \
    if (_a != _b) { check_failures++; \
    fprintf(stderr, "%s:%d: CHECK_EQ failed: %s (%lld / 0x%llx) != %s (%lld / 0x%llx)\n", \
            __FILE__, __LINE__, #a, _a, (unsigned long long)_a, #b, _b, (unsigned long long)_b); } } while (0)

#define CHECK_MEM(a, b, n) do { const unsigned char *_a = (const unsigned char *)(a), *_b = (const unsigned char *)(b); \
    size_t _n = (n); if (memcmp(_a, _b, _n) != 0) { check_failures++; \
    fprintf(stderr, "%s:%d: CHECK_MEM failed: %s vs %s\n", __FILE__, __LINE__, #a, #b); \
    for (size_t _i = 0; _i < _n; _i++) if (_a[_i] != _b[_i]) \
        fprintf(stderr, "  [%zu] %02x != %02x\n", _i, _a[_i], _b[_i]); } } while (0)

#define RUN(t) do { int _f = check_failures; t(); \
    if (check_failures != _f) fprintf(stderr, "FAIL %s\n", #t); } while (0)

#define TEST_MAIN_END(name) do { if (check_failures) { \
    fprintf(stderr, "%s: %d check(s) failed\n", name, check_failures); return 1; } \
    printf("%s: all passed\n", name); return 0; } while (0)

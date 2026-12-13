/*
 * Copyright (c) 2026 The bare-metal-iperf2 authors
 * SPDX-License-Identifier: Apache-2.0
 */
/* iperf2 wire constants (values copied from iperf2-code/include/payloads.h, version.h, Settings.cpp). */
#pragma once

#define HEADER_VERSION1        0x80000000u
#define HEADER_EXTEND          0x40000000u
#define HEADER_SEQNO64B        0x08000000u
#define SERVER_HEADER_EXTEND   0x40000000u
#define IPERF_VERSION_MAJORHEX 0x00020002u
#define IPERF_VERSION_MINORHEX 0x00030003u
#define KDEFAULT_UDPRATE       1048576u

#define BMI_UDP_DGRAM_LEN   16   /* struct UDP_datagram */
#define BMI_CLIENT_HDR_LEN  76   /* UDP_datagram 16 + client_hdr_v1 24 + client_hdrext 36 */
#define BMI_SERVER_RPT_LEN  128  /* 16 + server_hdr_v1 40 + extension 60 + extension2 12 */
#define BMI_SUBFRAME_HDR    14
#define BMI_LLC_LEN         8
#define BMI_IPV4_LEN        20
#define BMI_UDP_LEN         8
#define BMI_L3L4_HDRS       (BMI_LLC_LEN + BMI_IPV4_LEN + BMI_UDP_LEN)
#define BMI_MSDU_MAX        2304
#define BMI_PAYLOAD_MAX     (BMI_MSDU_MAX - BMI_SUBFRAME_HDR - BMI_L3L4_HDRS - 3)

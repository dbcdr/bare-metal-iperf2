#!/bin/sh
# Copyright (c) 2026 The bare-metal-iperf2 authors
# SPDX-License-Identifier: Apache-2.0
# One-time host setup for the TAP interop tests. Run with sudo.
#   PC side (stock iperf): 192.168.77.1 on bmi0
#   emulated target (bmi-tap): 192.168.77.2 / 02:00:00:00:00:02
set -e
DEV=${DEV:-bmi0}
USER_NAME=${SUDO_USER:-$USER}
ip link show "$DEV" >/dev/null 2>&1 || ip tuntap add dev "$DEV" mode tap user "$USER_NAME"
ip addr replace 192.168.77.1/24 dev "$DEV"
ip link set "$DEV" up
ip neigh replace 192.168.77.2 lladdr 02:00:00:00:00:02 dev "$DEV" nud permanent
echo "TAP $DEV ready (owner $USER_NAME)"

#!/bin/bash
# Copyright (c) 2026 The bare-metal-iperf2 authors
# SPDX-License-Identifier: Apache-2.0
# Interop tests: bmi-tap (emulated target) against stock iperf2 over the TAP set up by tap-setup.sh.
set -u
cd "$(dirname "$0")/.."
DEV=${DEV:-bmi0}
T=${T:-3}
OUT=build/interop; mkdir -p "$OUT"
IPERF=${IPERF:-build/iperf2/src/iperf}
[ -x "$IPERF" ] || IPERF=/usr/bin/iperf
make -s tap || exit 1
PEER_MAC=$(cat /sys/class/net/$DEV/address) || { echo "run: sudo tools/tap-setup.sh"; exit 1; }
BMI="build/bmi-tap --dev $DEV --own-ip 192.168.77.2 --own-mac 02:00:00:00:00:02 --peer-ip 192.168.77.1 --peer-mac $PEER_MAC --time $T --interval 1"
echo "using $($IPERF -v 2>&1)"

pass=0; fail=0
ok()  { echo "PASS $1"; pass=$((pass+1)); }
bad() { echo "FAIL $1: $2"; fail=$((fail+1)); }
field() { sed -n "s/.*$1 .*$2=\([0-9]*\).*/\1/p" "$3" | tail -1; }

tx_case() { # name, extra bmi args
    local n=$1; shift
    $IPERF -s -u -B 192.168.77.1 -i 1 > "$OUT/$n.iperf" 2>&1 & local sp=$!
    sleep 0.5
    $BMI --mode tx "$@" > "$OUT/$n.bmi" 2>&1
    sleep 0.5; kill $sp 2>/dev/null; wait $sp 2>/dev/null
    local valid local_d peer_d
    valid=$(sed -n 's/.*peer_valid=\([01]\).*/\1/p' "$OUT/$n.bmi")
    local_d=$(field RESULT datagrams "$OUT/$n.bmi"); peer_d=$(field PEER datagrams "$OUT/$n.bmi")
    if [ "$valid" != 1 ]; then bad $n "no server report (see $OUT/$n.*)"; return; fi
    if [ -z "$local_d" ] || [ "$local_d" -eq 0 ] || [ $((peer_d * 100)) -lt $((local_d * 99)) ]; then
        bad $n "local=$local_d peer=$peer_d"; return; fi
    grep -qE '[0-9.]+ ms +[0-9]+/ *[0-9]+' "$OUT/$n.iperf" || { bad $n "iperf server printed no UDP report"; return; }
    ok "$n (sent $local_d, server got $peer_d)"
}

rx_case() { # name, extra bmi args
    local n=$1; shift
    $BMI --mode rx "$@" > "$OUT/$n.bmi" 2>&1 & local bp=$!
    sleep 0.5
    $IPERF -c 192.168.77.2 -u -b 100M -t $T -i 1 > "$OUT/$n.iperf" 2>&1
    wait $bp
    local d
    d=$(field RESULT datagrams "$OUT/$n.bmi")
    grep -q 'Server Report' "$OUT/$n.iperf" || { bad $n "iperf client got no Server Report"; return; }
    grep -qi 'did not receive ack' "$OUT/$n.iperf" && { bad $n "ack warning"; return; }
    [ -n "$d" ] && [ "$d" -gt 0 ] || { bad $n "target counted nothing"; return; }
    ok "$n (target counted $d datagrams)"
}

tx_case tx-msdu
tx_case tx-amsdu --amsdu --batch 7
tx_case tx-msdu-full --no-compact
tx_case tx-amsdu-full --amsdu --batch 7 --no-compact
rx_case rx-msdu
rx_case rx-amsdu --rx-amsdu
echo "$pass/$((pass+fail)) interop cases passed"
[ $fail -eq 0 ]

#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Two rings share their ports, and the ports move to a new bridge again and again. The second port may join it
# between the check of the one ring and that of the other. Then the ring that was checked too early must be
# checked again, or it still watches the old bridge.
# No root: runs in a user + network namespace.
set -euo pipefail

repo=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd)
daemon=${ERPSD:-$repo/build/gcc/erpsd}
client=${ERPSCTL:-$repo/build/gcc/erpsctl}

[[ -x $daemon && -x $client ]] || { echo "build erpsd and erpsctl first" >&2; exit 1; }

if [[ ${ERPS_MOVE_INSIDE:-0} != 1 ]]; then
    exec unshare -Urnm --propagation private -- env ERPS_MOVE_INSIDE=1 ERPSD="$daemon" \
        ERPSCTL="$client" bash "$repo/tests/linux/move.sh"
fi

# Our own mount namespace: /sys/class/net must show this network namespace.
mount -t sysfs sysfs /sys

tmp=$(mktemp -d)
pid=
trap '[[ -z $pid ]] || kill -KILL "$pid" 2>/dev/null || true; rm -rf -- "$tmp"' EXIT

ctl() { "$client" -s "$tmp/sock" "$@"; }
within() { # <seconds> <command...>
    local i n=$(($1 * 50))
    shift
    for ((i = 0; i < n; i++)); do
        if "$@"; then return 0; fi
        sleep 0.02
    done
    return 1
}
started() { grep -Eq "$1: start:" "$tmp/log"; }
fail() {
    echo "FAIL: $1"
    tail -n 40 "$tmp/log"
    exit 1
}

ip link add br0 type bridge vlan_filtering 1
ip link set br0 up
for p in 0 1; do
    ip link add "ring$p" type veth peer name "peer$p"
    ip link set "ring$p" master br0
    ip link set "ring$p" up
    ip link set "peer$p" up
done
ip link add noise type dummy

"$daemon" -s "$tmp/sock" >>"$tmp/log" 2>&1 &
pid=$!
within 5 ctl show version >/dev/null 2>&1 || fail "erpsd does not answer"
for r in 1 2; do
    ctl erps ring "R$r" ring-id "$r" raps-vid "${r}00" port0 ring0 port1 ring1 protected-vlans "${r}0" \
        node-id 02:00:00:00:00:01 >/dev/null
    ctl erps ring "R$r" enable >/dev/null
done

for round in {0..39}; do
    : >"$tmp/log"
    {
        printf '%s\n' "link del br0" "link add br0 type bridge vlan_filtering 1" "link set br0 up" \
            "link set ring0 master br0"
        for ((k = 0; k < round % 4; k++)); do echo "link show noise"; done
        echo "link set ring1 master br0"
    } >"$tmp/batch"
    ip -batch "$tmp/batch" >/dev/null
    for r in R1 R2; do within 10 started "$r" || fail "round $round: $r has not noticed the move"; done
done
echo "PASS: both rings notice each move to another bridge"

kill -TERM "$pid"
wait "$pid" && rc=0 || rc=$?
pid=
[[ $rc == 0 ]] || fail "exit code $rc"
! grep -E "AddressSanitizer|LeakSanitizer|runtime error:" "$tmp/log" || fail "sanitizer report"
echo "PASS: move"

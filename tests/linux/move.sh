#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors
# SPDX-License-Identifier: Apache-2.0
# Two rings share their ports, and the ports move to a new bridge again and again. The second port may join it
# between the check of the one ring and that of the other. Then the ring that was checked too early must be
# checked again, or it still watches the old bridge.
# Then a third ring shares one of the ports and stays in the old bridge: a port cannot serve rings in two bridges.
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

# ring1 also belongs to R3, together with ring2.
ip link add ring2 type veth peer name peer2
ip link set ring2 master br0
ip link set ring2 up
ip link set peer2 up
ctl erps ring R3 ring-id 3 raps-vid 300 port0 ring2 port1 ring1 protected-vlans 30 node-id 02:00:00:00:00:01 \
    >/dev/null
ctl erps ring R3 enable >/dev/null
has_vlan() { grep -Eqw "$2" <<<"$(bridge vlan show dev "$1")"; }
shows() { grep -Eq "$2" <<<"$(ctl show erps ring "$1")"; }
within 5 has_vlan ring1 30 || fail "R3 does not open ring1"

: >"$tmp/log"
printf '%s\n' "link add br1 type bridge vlan_filtering 1 vlan_default_pvid 0" "link set br1 up" \
    "link set ring0 master br1" "link set ring1 master br1" >"$tmp/batch"
ip -batch "$tmp/batch" >/dev/null
for r in R1 R2; do
    within 5 shows "$r" "ring1 is still used by ring R3 in another bridge" || fail "$r does not say why it waits"
done
grep -q "R3: port 1: signal fail$" "$tmp/log" || fail "R3 does not notice the loss of ring1"
! grep -q "R3: port 1: signal fail cleared" "$tmp/log" || fail "R3 takes ring1 for good in another bridge"
sleep 1.2 # another try of R1 and R2
for p in ring0 ring1; do ! has_vlan "$p" "10|20|30" || fail "$p has VLANs of a ring in the wrong bridge"; done
! started "R[12]" || fail "R1 or R2 has started"
echo "PASS: rings wait as long as another ring has the port in another bridge"

: >"$tmp/log"
ip link set ring2 master br1
for r in R1 R2 R3; do within 5 started "$r" || fail "$r does not start"; done
within 5 has_vlan ring1 30 || fail "R3 does not open ring1 in the new bridge"
on_a_port() { has_vlan ring0 "$1" || has_vlan ring1 "$1"; }
for v in 10 20; do within 5 on_a_port "$v" || fail "no port is open for VLAN $v in the new bridge"; done
echo "PASS: and start together when it has moved too"

kill -TERM "$pid"
wait "$pid" && rc=0 || rc=$?
pid=
[[ $rc == 0 ]] || fail "exit code $rc"
! grep -E "AddressSanitizer|LeakSanitizer|runtime error:" "$tmp/log" || fail "sanitizer report"
echo "PASS: move"

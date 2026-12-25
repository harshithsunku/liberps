#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors
# SPDX-License-Identifier: Apache-2.0
# tests/hw/erps-hwtest, which tests switches, tests our own nodes here: erpsd with a kernel bridge, and
# erps-node. A bridge without ERPS must fail.
# No root: runs in a user + network namespace.
set -euo pipefail

repo=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd)
daemon=${ERPSD:-$repo/build/gcc/erpsd}
client=${ERPSCTL:-$repo/build/gcc/erpsctl}
node=$(dirname -- "$daemon")/erps-node

[[ -x $daemon && -x $client && -x $node ]] || { echo "build erpsd, erpsctl and erps-node first" >&2; exit 1; }

if [[ ${ERPS_HW_INSIDE:-0} != 1 ]]; then
    exec unshare -Urnm --propagation private -- env ERPS_HW_INSIDE=1 ERPSD="$daemon" \
        ERPSCTL="$client" bash "$repo/tests/linux/hw.sh"
fi

# Our own mount namespace: /sys/class/net must show this network namespace.
mount -t sysfs sysfs /sys

tmp=$(mktemp -d)
pids=()
failures=0
failed=()
# shellcheck disable=SC2154 # p is set in the trap
trap 'for p in "${pids[@]}"; do kill -KILL "$p" 2>/dev/null || true; done; rm -rf -- "$tmp"' EXIT

report() { # <description> <exit code> <file>
    if [[ $2 == 0 ]]; then echo "PASS: $1"; else echo "FAIL: $1"; failures=$((failures + 1)); fi
    sed 's/^/      /' "$3"
}
hwtest() { python3 -I "$repo/tests/hw/erps-hwtest" "$@"; }

# Each device is <name>: its ring ports are <name>w and <name>e, ours <name>W and <name>E.
cable() { # <name>
    local side
    for side in w e; do
        ip link add "$1$side" type veth peer name "$1${side^}"
        ip link set "$1$side" up
        ip link set "$1${side^}" up
    done
}
bridge() { # <name>
    local side
    ip link add "$1br" type bridge vlan_filtering 1 vlan_default_pvid 0
    for side in w e; do ip link set "$1$side" master "$1br"; done
    ip link set "$1br" up
}
config() { # <name> <continuity check mode> <port0> <port1>
    cat <<EOF
erps ring R1 ring-id 1 raps-vid 100 port0 $3 port1 $4 protected-vlans 10 node-id 02:00:00:00:00:01
EOF
    [[ $2 == off ]] || cat <<EOF
erps ring R1 continuity-check port 0 meg-id icc WEST mep 2 peer 1 interval 100ms
erps ring R1 continuity-check port 1 meg-id icc EAST mep 4 peer 3 interval 100ms
erps ring R1 continuity-check mode $2
EOF
    echo "erps ring R1 enable"
}
start() { # <name> <mode>
    cable "$1"
    if [[ $1 == node* ]]; then
        config "$1" "$2" w e >"$tmp/$1.conf"
        "$node" --asic "w=if:$1w" "e=if:$1e" -c "$tmp/$1.conf" -s "$tmp/$1.sock" >"$tmp/$1.log" 2>&1 &
    else
        bridge "$1"
        config "$1" "$2" "$1w" "$1e" >"$tmp/$1.conf"
        "$daemon" -c "$tmp/$1.conf" -s "$tmp/$1.sock" >"$tmp/$1.log" 2>&1 &
    fi
    pids+=($!)
}
ccm=(--ccm-west WEST:1:2 --ccm-east EAST:3:4)
declare -A mode=([hard]=hardware [soft]=software [link]=off [nodeh]=hardware [nodes]=software [nodel]=off) job=()
for name in "${!mode[@]}"; do start "$name" "${mode[$name]}"; done
for name in "${!mode[@]}"; do
    options=(--west "${name}W" --east "${name}E" --limit "${ERPS_HW_LIMIT:-300}" --allow-inject)
    [[ ${mode[$name]} == off ]] || options+=("${ccm[@]}")
    # the kernel does not tell that a CCM has a wrong MEG ID or MEP ID as long as right ones come too
    [[ $name != hard ]] || options+=(idle forward switch format recover foreign forced ccm rdi)
    hwtest run "${options[@]}" >"$tmp/$name.out" 2>&1 &
    job[$name]=$!
done

# not a ring node: it forwards everything
cable plain
bridge plain
for side in w e; do for vid in 10 100; do command bridge vlan add dev "plain$side" vid "$vid"; done; done
hwtest run --west plainW --east plainE --allow-inject idle switch recover format >"$tmp/plain.out" 2>&1 &
job[plain]=$!
hwtest listen --west hardW --east hardE --seconds 3 >"$tmp/listen.out" 2>&1 &
job[listen]=$!

for name in "${!mode[@]}"; do
    wait "${job[$name]}" && rc=0 || rc=$?
    report "$name: ${mode[$name]/off/link state}" "$rc" "$tmp/$name.out"
    [[ $rc == 0 ]] || failed+=("$name")
done
wait "${job[plain]}" && rc=0 || rc=$?
[[ $rc == 1 && $(grep -c '^FAIL' "$tmp/plain.out") == 3 ]] && rc=0 || rc=1
report "a bridge without ERPS fails" "$rc" "$tmp/plain.out"
wait "${job[listen]}" && rc=0 || rc=$?
grep -q "R-APS(NR,RB) ring 1 node 02:00:00:00:ee:01 level 7 version 1 VLAN 100" "$tmp/listen.out" || rc=1
grep -q "CCM MEP 2 MEG .*WEST.* interval 100ms level 0" "$tmp/listen.out" || rc=1
head -n 3 "$tmp/listen.out" >"$tmp/listen.head"
report "listen shows R-APS and CCM" "$rc" "$tmp/listen.head"
hwtest run --west hardW --east hardE >"$tmp/refused.out" 2>&1 && rc=1 || rc=0
report "nothing is sent without --allow-inject" "$rc" "$tmp/refused.out"

if ((failures)); then
    for name in "${failed[@]}"; do
        echo "--- $name"
        cat "$tmp/$name.log"
        for command in "erps runtime" "erps continuity-check" node; do
            [[ $command != node || $name == node* ]] || continue
            read -ra words <<<"$command"
            "$client" -s "$tmp/$name.sock" show "${words[@]}" || true
        done
    done
    echo "FAIL: hardware test tool ($failures)"
    exit 1
fi
echo "PASS: hardware test tool"

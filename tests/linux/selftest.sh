#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors
# SPDX-License-Identifier: Apache-2.0
# erpsd --self-test on a bridge with a cable between two of its ports. No root: runs in a user + network
# namespace.
set -euo pipefail

repo=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd)
daemon=${ERPSD:-$repo/build/gcc/erpsd}
[[ -x $daemon ]] || { echo "build erpsd first" >&2; exit 1; }
if [[ ${ERPS_SELFTEST_INSIDE:-0} != 1 ]]; then
    exec unshare -Urnm --propagation private -- env ERPS_SELFTEST_INSIDE=1 ERPSD="$daemon" \
        bash "$repo/tests/linux/selftest.sh"
fi
mount -t sysfs sysfs /sys

failures=0
check() { # <description> <command...>
    local what=$1
    shift
    if "$@"; then echo "PASS: $what"; else echo "FAIL: $what"; failures=$((failures + 1)); fi
}
not() { ! "$@"; }
says() { grep -Eq -- "$1" <<<"$out"; }
run() { # <arguments>: sets out and rc
    out=$(timeout 60 "$daemon" "$@" 2>&1) && rc=0 || rc=$?
    echo "    ${out//$'\n'/$'\n'    }"
}

ip link add br0 type bridge vlan_filtering 1 vlan_default_pvid 0 # the cable joins two ports of it
ip link add p0 type veth peer name p1
for p in p0 p1; do
    ip link set "$p" master br0
    ip link set "$p" up
done
ip link set br0 up

# 100 ms: a busy computer does not run a process every 35 ms
echo "--- a good cable"
run --self-test p0,p1,100,10,100ms
check "passes" test "$rc" = 0
check "R-APS on both ports" says '^ok +r-aps'
check "the kernel finds a loss" says '^ok +ccm hardware loss is noticed'
check "the library finds a loss" says '^ok +ccm software loss is noticed'
check "nothing is left on the ports" not bash -c 'bridge -c vlan show | grep -E "p[01] .*\b(10|100)\b"'

echo "--- no link"
ip link set p1 down
run -t p0,p1
check "fails" test "$rc" = 1
check "says why" says '^FAIL +link .*p1: .* down'
ip link set p1 up

echo "--- wrong arguments"
for arg in p0 p0,p1,0 p0,p1,100,5000 p0,p1,100,10,7ms p0,p1,100,10,10ms,more ""; do
    run --self-test "$arg"
    check "'$arg' is refused" test "$rc" = 1
done

((failures == 0)) || { echo "FAIL: self-test ($failures)"; exit 1; }
echo "PASS: self-test"

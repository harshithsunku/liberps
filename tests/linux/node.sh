#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# One erpsd on one bridge: what the kernel tells the daemon, and what the operator can see.
# The test plays the neighbour on both ring links. No root: runs in a user + network namespace.
set -euo pipefail

repo=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd)
daemon=${ERPSD:-$repo/build/gcc/erpsd}
client=${ERPSCTL:-$repo/build/gcc/erpsctl}

[[ -x $daemon && -x $client ]] || { echo "build erpsd and erpsctl first" >&2; exit 1; }

if [[ ${ERPS_NODE_INSIDE:-0} != 1 ]]; then
    exec unshare -Urnm --propagation private -- env ERPS_NODE_INSIDE=1 ERPSD="$daemon" \
        ERPSCTL="$client" bash "$repo/tests/linux/node.sh"
fi

tmp=$(mktemp -d)
pid=
failures=0
trap '[[ -z $pid ]] || kill -KILL "$pid" 2>/dev/null || true; rm -rf -- "$tmp"' EXIT

check() { # <description> <command...>: report and count, so that one run shows every problem
    local what=$1
    shift
    if "$@"; then echo "PASS: $what"; else echo "FAIL: $what"; failures=$((failures + 1)); fi
}
ctl() { "$client" -s "$tmp/sock" "$@"; }
json() { # <json view of ring R1> <python expression over r>
    ctl show erps ring R1 "$1" json | python3 -Ic 'import json, sys
r = json.load(sys.stdin)
sys.exit(0 if eval(sys.argv[1]) else 1)' "$2"
}
eventually() { # <command...>: up to 5 s
    local i
    for i in {1..50}; do
        if "$@"; then return 0; fi
        sleep 0.1
    done
    return 1
}
not() { ! "$@"; }
log_has() { grep -Eq -- "$1" "$tmp/log"; }

ip link add br0 type bridge vlan_filtering 1
ip link set br0 up
for p in 0 1; do
    ip link add "ring$p" type veth peer name "peer$p"
    ip link set "ring$p" master br0
    ip link set "ring$p" up
    ip link set "peer$p" up
done
ip link add noise type dummy

"$daemon" -s "$tmp/sock" -c /dev/null >>"$tmp/log" 2>&1 & # append: the test empties the log
pid=$!
eventually test -S "$tmp/sock"
check "control socket is closed to other users" test "$(stat -c %a "$tmp/sock")" = 660

ring="raps-vid 100 port0 ring0 port1 ring1 node-id 02:00:00:00:00:01"
# shellcheck disable=SC2086  # $ring is a list of words
{
    ctl erps ring R0 ring-id 1 $ring
    check "a ring that protects no VLAN is refused" not ctl erps ring R0 enable
    ctl no erps ring R0
    ctl erps ring R1 ring-id 1 $ring protected-vlans 10
    ctl erps ring R1 enable
}

# --- debug levels: per ring, changed at run time -------------------------------------------
: >"$tmp/log"
ctl erps ring R1 manual-switch port 0 >/dev/null
check "no debug lines at the default level" not log_has ' debug '
ctl debug erps ring R1 level debug >/dev/null
ctl erps ring R1 force-switch port 0 >/dev/null
check "'debug erps ring R1 level debug' prints debug lines" log_has ' debug '
ctl debug erps ring R1 level error >/dev/null
: >"$tmp/log"
ctl erps ring R1 clear >/dev/null
check "'debug erps ring R1 level error' silences the rest" not log_has 'R1'
ctl debug erps ring R1 level notice >/dev/null

# --- a frame of another VLAN that carries the R-APS VLAN as inner tag ------------------------
send_raps() { # <peer port> <tags in hex>
    python3 -Ic 'import socket, sys
port, tags = sys.argv[1:]
s = socket.socket(socket.AF_PACKET, socket.SOCK_RAW)
s.bind((port, 0))
s.send(bytes.fromhex("0119a7000001" "020000000099" + tags + "8902" "e1280020" "0000"
                     "020000000099" + "00" * 24 + "00"))' "$@"
}
rx='sum(r["counters"]["ports"][0]["rx"].values())'
ctl clear erps counters >/dev/null
send_raps peer0 81000064
check "R-APS on the R-APS VLAN is received" eventually json counters "$rx == 1"
send_raps peer0 810000c881000064
sleep 0.3
check "R-APS inside another VLAN is not" json counters "$rx == 1"
send_raps peer0 81000065
check "R-APS on a wrong VLAN is shown" eventually \
    sh -c "'$client' -s '$tmp/sock' show erps | grep -q 'belong to no ring here.*ring0.*VLAN 101'"

# --- link events lost by the kernel ----------------------------------------------------------
for i in {1..3000}; do echo "link set noise mtu $((1000 + i % 2))"; done >"$tmp/flood"
while_stopped() { # <command...>: run it while erpsd cannot read and its event queue is full
    kill -STOP "$pid"
    ip -batch "$tmp/flood"
    "$@"
    sleep 1.5 # the kernel reports a carrier change up to a second later
    kill -CONT "$pid"
}
while_stopped ip link set peer1 down
check "a link failure is seen although the kernel dropped the event" \
    eventually json status 'r["status"]["ports"][1]["sf"]'
while_stopped ip link set peer1 up
check "so is the recovery" eventually json status 'not r["status"]["ports"][1]["sf"]'
check "the daemon really lost events in this test" log_has 'lost link events'

# Only the truth counts, not the old events that were still queued: a wrong signal fail would start a
# five-minute wait-to-restore.
flap_then_flood() {
    ip link set ring1 down
    ip link set ring1 up
    ip -batch "$tmp/flood"
}
: >"$tmp/log"
kill -STOP "$pid"
flap_then_flood
sleep 1.5
kill -CONT "$pid"
check "the daemon lost events again" eventually log_has 'lost link events'
sleep 0.3
check "outdated link events are not acted on" not log_has 'signal fail'

# --- a client that sends a command and leaves at once -----------------------------------------
python3 -Ic 'import socket, sys
s = socket.socket(socket.AF_UNIX)
s.connect(sys.argv[1])
s.sendall(b"erps ring GONE ring-id 7\nerps ring GONE raps-vid 107\n")
s.close()' "$tmp/sock"
check "its commands are carried out" eventually \
    sh -c "'$client' -s '$tmp/sock' show erps | grep -q 'GONE  *7  *107'"

# --- the interface itself disappears, while it is forwarding ----------------------------------
check "port 0 is forwarding" json status 'not r["status"]["ports"][0]["blocked"]'
while_stopped ip link del peer0
check "a removed interface is a signal fail" \
    eventually json status 'r["status"]["ports"][0]["sf"] and r["status"]["state"] == "Protection"'
check "a removed interface counts as blocked, so the failure is advertised" \
    json status 'not any(p["hw_pending"] for p in r["status"]["ports"])'
check "a removed interface is not a platform error" json counters 'r["counters"]["platform_errors"] == 0'

ctl erps ring R1 disable >/dev/null && rc=0 || rc=$?
check "the ring can still be disabled" test "$rc" = 0

kill -TERM "$pid"
wait "$pid" && rc=0 || rc=$?
pid=
check "clean exit" test "$rc" = 0
check "no sanitizer report" not log_has 'AddressSanitizer|LeakSanitizer|runtime error:'

if ((failures)); then
    echo "--- daemon log (end) ---"
    tail -n 30 "$tmp/log"
    echo "FAIL: node end-to-end ($failures)"
    exit 1
fi
echo "PASS: node end-to-end"

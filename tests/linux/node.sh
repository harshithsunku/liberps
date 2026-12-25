#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors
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

# Our own mount namespace: /sys/class/net must show this network namespace.
mount -t sysfs sysfs /sys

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

# The sample configuration must work, with all that it suggests.
ip link add sample type bridge vlan_filtering 1 vlan_default_pvid 0
for p in 1 2; do ip link add "eth$p" type veth peer name "far$p"; ip link set "eth$p" master sample; done
sed 's/^! erps/erps/' "$repo/packaging/erpsd.conf" >"$tmp/conf"
"$daemon" -s "$tmp/sock" -c "$tmp/conf" >"$tmp/ready" 2>&1 &
pid=$!
eventually test -S "$tmp/sock"
check "the sample configuration works" \
    sh -c "'$client' -s '$tmp/sock' show erps ring R1 continuity-check | grep -q 'port 1 (eth2).*(auto)'"
kill "$pid"
wait "$pid" || cat "$tmp/ready"
ip link del sample
ip link del eth1
ip link del eth2

# What systemd does with Type=notify: it waits for a message.
python3 -Ic 'import socket, sys
s = socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM)
s.bind(sys.argv[1])
s.settimeout(10)
print(s.recv(100).decode(), flush=True)' "$tmp/notify" >"$tmp/ready" &
eventually test -S "$tmp/notify"
echo 'erps ring RC ring-id 9' >"$tmp/conf"
NOTIFY_SOCKET="$tmp/notify" "$daemon" -s "$tmp/sock" -c "$tmp/conf" >>"$tmp/log" 2>&1 & # append: the test empties it
pid=$!
check "the daemon says when it is ready" eventually grep -qx 'READY=1' "$tmp/ready"
check "then it has its configuration and answers" sh -c "'$client' -s '$tmp/sock' show erps | grep -q RC"
ctl no erps ring RC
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

# --- erpsctl -----------------------------------------------------------------------------------
check "a line end in an argument is refused" not ctl show version $'\nno erps ring R1'
check "a script can end with quit" \
    sh -c "printf 'show version\nquit\nfrobnicate\n' | '$client' -s '$tmp/sock' | grep -q liberps"
python3 -Ic 'import os, pty, select, sys
def talk(fd, text, until, ms=5000):
    os.write(fd, text)
    got = b""
    while until not in got:
        if not select.select([fd], [], [], ms / 1000)[0]:
            sys.exit(f"no {until} in {got}")
        got += os.read(fd, 4096)
pid, fd = pty.fork()
if pid == 0:
    os.execv(sys.argv[1], sys.argv[1:3] + sys.argv[3:])
talk(fd, b"debug erps cli\n", b"erpsctl> ")
talk(fd, b"monitor\n", b"stop)")
os.system(f"{sys.argv[1]} -s {sys.argv[3]} nonsense >/dev/null")
talk(fd, b"", b"failed")
talk(fd, b"\n", b"erpsctl> ")
talk(fd, b"no debug erps cli\n", b"erpsctl> ")
os.write(fd, b"quit\n")
sys.exit(os.waitstatus_to_exitcode(os.waitpid(pid, 0)[1]))' "$client" -s "$tmp/sock" && rc=0 || rc=$?
check "monitor in a terminal ends with Enter" test "$rc" = 0

# --- the interface itself disappears, while it is forwarding ----------------------------------
# a second ring shares both ports
ctl erps ring R2 ring-id 2 raps-vid 200 port0 ring0 port1 ring1 node-id 02:00:00:00:00:01 \
    protected-vlans 20-90,300-4094
ctl erps ring R2 enable
check "port 0 is forwarding" json status 'not r["status"]["ports"][0]["blocked"]'
while_stopped ip link del peer0
check "a removed interface is a signal fail" \
    eventually json status 'r["status"]["ports"][0]["sf"] and r["status"]["state"] == "Protection"'
check "a removed interface counts as blocked, so the failure is advertised" \
    json status 'not any(p["hw_pending"] for p in r["status"]["ports"])'
check "a removed interface is not a platform error" json counters 'r["counters"]["platform_errors"] == 0'

# --- the interface comes back: another one with the same name ----------------------------------
# Whoever creates the interface adds the protected VLANs, as a network
# manager would; on a blocked port they must not stay.
in_vlan() { # <port> <vid>
    bridge -j vlan show dev "$1" | python3 -Ic 'import json, sys
v = [r for p in json.load(sys.stdin) for r in p["vlans"]]
sys.exit(0 if any(r["vlan"] <= int(sys.argv[1]) <= r.get("vlanEnd", r["vlan"]) for r in v) else 1)' "$2"
}
create() { # <n>: ring<n> and its neighbour, in the bridge
    ip link add "ring$1" type veth peer name "peer$1"
    ip link set "ring$1" master br0
    ip link set "ring$1" up
    ip link set "peer$1" up
}
matches() { # <port number>: the VLANs in the kernel are what "show" says
    if json status "r['status']['ports'][$1]['blocked']"; then not in_vlan "ring$1" 10
    else in_vlan "ring$1" 10; fi
}
works() { json status 'not any(p["sf"] or p["hw_pending"] for p in r["status"]["ports"])'; }
before=$(cat /sys/class/net/ring1/ifindex)
create 0
bridge vlan add dev ring0 vid 10
check "the ring uses an interface that was created again" eventually works
check "the other port is the same as before" test "$(cat /sys/class/net/ring1/ifindex)" = "$before"
check "its VLANs are right" eventually matches 0
check "so are those of the other port" matches 1
ctl clear erps counters >/dev/null
send_raps peer0 81000064
check "R-APS arrive on the new interface" eventually json counters "$rx == 1"
check "the second ring uses it too" sh -c "'$client' -s '$tmp/sock' show erps ring R2 status json |
    grep -q '\"sf\": *false.*\"sf\": *false'"

ctl erps ring R1 force-switch port 1 >/dev/null
check "port 1 is blocked" eventually not in_vlan ring1 10
# other protected VLANs while the ring runs
runs=$(ctl show erps ring R1 history json)
ctl erps ring R1 protected-vlans add 12-14 && rc=0 || rc=$?
check "a ring that is running takes new VLANs" test "$rc" = 0
check "the open port gets them" in_vlan ring0 13
check "the blocked one does not" not in_vlan ring1 13
ctl erps ring R1 protected-vlans remove 13 && rc=0 || rc=$?
check "and gives them back" test "$rc" = 0
check "the open port loses them" not in_vlan ring0 13
check "but only them" in_vlan ring0 14
check "the ring has not started again" test "$(ctl show erps ring R1 history json)" = "$runs"
: >"$tmp/log"
bridge vlan add dev ring1 vid 10
check "VLANs that somebody adds to a blocked port are removed" eventually not in_vlan ring1 10
check "and the log says so" log_has 'R1: protected VLANs were added to the blocked port ring1'
bridge vlan add dev ring1 vid 11
sleep 0.3
check "other VLANs stay" in_vlan ring1 11

ip link set ring0 nomaster
check "a port that leaves the bridge has failed" eventually json status 'r["status"]["ports"][0]["sf"]'
ip link set ring0 master br0
bridge vlan add dev ring0 vid 10
check "it is used again when it comes back" eventually works
check "with the VLANs that it had" eventually matches 0

ip link del br0
check "without the bridge both ports have failed" \
    eventually json status 'all(p["sf"] for p in r["status"]["ports"])'
ip link add br0 type bridge vlan_filtering 1
ip link set br0 up
ip link set ring0 master br0
ip link set ring1 master br0
check "a new bridge is used" eventually works
check "with the right VLANs on port 0" eventually matches 0
check "and on port 1" eventually matches 1
: >"$tmp/log"
ip link set br0 type bridge vlan_filtering 0
check "switching off the VLAN filter is an error in the log" \
    eventually log_has ' error .*R1: there may be a loop: vlan_filtering'
ip link set br0 type bridge vlan_filtering 1

# A bridge that the rings cannot use yet. They must not stay off when it is ready.
: >"$tmp/log"
ip link del br0
ip link add br0 type bridge vlan_filtering 0
ip link set br0 up
ip link set ring0 master br0
ip link set ring1 master br0
summary_says() { grep -q "$1" <<<"$(ctl show erps)"; }
check "a ring that cannot run says why" eventually summary_says "R1 cannot run: the bridge needs vlan_filtering 1"
config_says() { grep -q "$1" <<<"$(ctl show running-config)"; }
check "it is still enabled" config_says "^erps ring R1 enable"
sleep 1.2
check "the reason is in the log once" test "$(grep -c "R1: waits to start again" "$tmp/log")" = 1
ip link set br0 type bridge vlan_filtering 1
check "it runs as soon as it can" eventually log_has 'R1: the ring runs again'
check "both rings do" eventually log_has 'R2: the ring runs again'
check "and work again" eventually works
check "with the right VLANs again" eventually matches 0

while_stopped sh -c 'ip link set ring0 nomaster; ip link set ring0 master br0; bridge vlan add dev ring0 vid 10'
check "a port that was out while events were lost has the right VLANs" eventually matches 0
check "and works" eventually works

ctl erps ring R1 disable >/dev/null && rc=0 || rc=$?
check "the ring can still be disabled" test "$rc" = 0
check "its ports are blocked" sh -c "! bridge vlan show | grep -qw 10"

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

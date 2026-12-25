#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors
# SPDX-License-Identifier: Apache-2.0
# Continuity check on Linux: a ring of two nodes. A sends its CCM with the kernel (mode hardware), B with the
# library (mode software), so each checks the other. In the middle of each link is a bridge, like another
# switch: there a link can fail in one direction only, and neither node sees its link go down.
# No root: runs in a user + network namespace.
set -euo pipefail

repo=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd)
daemon=${ERPSD:-$repo/build/gcc/erpsd}
client=${ERPSCTL:-$repo/build/gcc/erpsctl}

[[ -x $daemon && -x $client ]] || { echo "build erpsd and erpsctl first" >&2; exit 1; }

if [[ ${ERPS_CC_INSIDE:-0} != 1 ]]; then
    exec unshare -Urnm --propagation private -- env ERPS_CC_INSIDE=1 ERPSD="$daemon" \
        ERPSCTL="$client" bash "$repo/tests/linux/cc.sh"
fi

# Our own mount namespace: /sys/class/net must show this network namespace.
mount -t sysfs sysfs /sys

tmp=$(mktemp -d)
declare -A pid=()
failures=0
# shellcheck disable=SC2154 # p is set in the trap
trap 'for p in "${pid[@]}"; do kill -KILL "$p" 2>/dev/null || true; done; rm -rf -- "$tmp"' EXIT

check() { # <description> <command...>: report and count, so that one run shows every problem
    local what=$1
    shift
    if "$@"; then echo "PASS: $what"; else echo "FAIL: $what"; failures=$((failures + 1)); fi
}
not() { ! "$@"; }
quiet() { "$@" >/dev/null 2>&1; }
within() { # <seconds> <command...>
    local i n=$(($1 * 20))
    shift
    for ((i = 0; i < n; i++)); do
        if "$@"; then return 0; fi
        sleep 0.05
    done
    return 1
}
ctl() { # <node> <command>
    local node=$1
    shift
    "$client" -s "$tmp/$node.sock" "$@"
}
cc() { # <node> <port> <python expression over s, the session>
    ctl "$1" show erps ring R1 continuity-check json | python3 -Ic 'import json, sys
all = json.load(sys.stdin)
if len(all) != 2: sys.exit(1) # the ring is disabled
s = all[int(sys.argv[1])]
sys.exit(0 if eval(sys.argv[2]) else 1)' "$2" "$3"
}
ring() { # <node> <python expression over r, its status>
    ctl "$1" show erps ring R1 status json | python3 -Ic 'import json, sys
r = json.load(sys.stdin)["status"]
sys.exit(0 if eval(sys.argv[1]) else 1)' "$2"
}
log_has() { grep -Eq -- "$2" "$tmp/$1.log"; }
start() { # <node>
    "$daemon" -s "$tmp/$1.sock" >>"$tmp/$1.log" 2>&1 &
    pid[$1]=$!
    within 5 ctl "$1" show version >/dev/null 2>&1
}
stop() { # <node> <signal>
    kill "-$2" "${pid[$1]}"
    wait "${pid[$1]}" 2>/dev/null && rc=0 || rc=$?
    unset "pid[$1]"
}

# --- two nodes; link <n> is a<n> - x<n> [mid<n>] y<n> - b<n> ------------------------------------
# Both links together are a loop for each VLAN that is on all four ports, so there is none before erpsd runs.
for br in brA brB; do ip link add "$br" type bridge vlan_filtering 1 vlan_default_pvid 0; done
for n in 0 1; do
    ip link add "mid$n" type bridge
    ip link add "a$n" type veth peer name "x$n"
    ip link add "b$n" type veth peer name "y$n"
    ip link set "a$n" master brA
    ip link set "b$n" master brB
    ip link set "x$n" master "mid$n"
    ip link set "y$n" master "mid$n"
    for dev in "a$n" "b$n" "x$n" "y$n" "mid$n"; do ip link set "$dev" up; done
done
ip link set brA up
ip link set brB up
for dev in a0 b0; do bridge vlan add dev "$dev" vid 1 pvid untagged; done # for two checks. Not on a1 and b1
# CCM and R-APS are multicast: do not send them to one side
breaks() { bridge link set dev "$1" mcast_flood off; }
heals() { bridge link set dev "$1" mcast_flood on; }

configure() { # <node> <port prefix> <mep> <peer> <role>
    ctl "$1" erps ring R1 ring-id 1 raps-vid 100 port0 "${2}0" port1 "${2}1" protected-vlans 10 \
        node-id "02:00:00:00:00:0$3" >/dev/null
    ctl "$1" erps ring R1 relaxed-timers on >/dev/null
    ctl "$1" erps ring R1 timers wtr 1s guard 100ms >/dev/null
    ctl "$1" erps ring R1 role "$5" rpl-port 0 >/dev/null
    for n in 0 1; do
        ctl "$1" erps ring R1 continuity-check port "$n" mep "$3" peer "$4" meg-id icc "LINK$n" interval 100ms \
            >/dev/null
    done
}
start A
start B
configure A a 1 2 owner
configure B b 2 1 neighbour

# --- a bridge that would forward the CCM -------------------------------------------------------
ctl B erps ring R1 continuity-check mode software >/dev/null
ctl B erps ring R1 enable >"$tmp/out" 2>&1 && rc=0 || rc=$?
check "CCM without a tag need ports without a PVID" test "$rc" != 0
check "and the message says what to do" grep -q 'bridge vlan del dev b0 vid 1' "$tmp/out"
bridge vlan del dev b0 vid 1
bridge vlan add dev b1 vid 7
ctl B erps ring R1 continuity-check port 1 vlan 7 >/dev/null
check "a CCM VLAN that the bridge forwards is refused" not quiet ctl B erps ring R1 enable
ctl B erps ring R1 continuity-check port 1 vlan untagged >/dev/null

# --- the kernel does its part ---------------------------------------------------------------------
ctl A erps ring R1 continuity-check mode hardware >/dev/null
ctl A erps ring R1 continuity-check port 1 vlan 7 >/dev/null
check "the kernel does not take a session in a VLAN" not quiet ctl A erps ring R1 enable
check "the log says why" log_has A 'no CCM in the kernel: it cannot send them with a VLAN tag'
ctl A erps ring R1 continuity-check port 1 vlan untagged >/dev/null
foreign() { # add|delete: a CFM instance of another program on a0
    python3 -Ic 'import socket, struct, sys
def attr(kind, value): return struct.pack("HH", 4 + len(value), kind) + value
u32 = lambda kind, value: attr(kind, struct.pack("I", value))
nest = lambda kind, value: attr(kind | 0x8000, value)
port = socket.if_nametoindex("a0")
# IFLA_BRIDGE_CFM_MEP_CREATE { instance 1, domain port, direction down, port } or _MEP_DELETE { instance 1 }
what = nest(1, u32(1, 1) + u32(2, 0) + u32(3, 0) + u32(4, port)) if sys.argv[1] == "add" else nest(2, u32(1, 1))
body = struct.pack("BxHiII", socket.AF_BRIDGE, 0, port, 0, 0) + nest(26, nest(5, what))
s = socket.socket(socket.AF_NETLINK, socket.SOCK_RAW, 0)
s.send(struct.pack("IHHII", 16 + len(body), 19, 5, 1, 0) + body)
sys.exit(-struct.unpack_from("i", s.recv(4096), 16)[0])' "$1"
}
foreign add
check "nor does it if another program uses the port" not quiet ctl A erps ring R1 enable
check "which the log says too" log_has A 'another program has a CFM instance on this port'
ctl A erps ring R1 continuity-check mode auto >/dev/null
ctl A erps ring R1 enable >/dev/null
check "mode auto takes the library then" cc A 0 's["runs_in"] == "software"'
check "for this port only" cc A 1 's["runs_in"] == "hardware"'
check "and warns about the bridge" log_has A 'warning .*R1: CCM: the bridge would forward .* a0, .*vid 1$'
ctl A erps ring R1 disable >/dev/null
foreign delete
ctl A erps ring R1 continuity-check mode hardware >/dev/null
ctl A erps ring R1 enable >/dev/null
ctl B erps ring R1 enable >/dev/null
check "A runs in the kernel" cc A 0 's["runs_in"] == "hardware"'
check "B runs in the library" cc B 0 's["runs_in"] == "software"'
fine() { # both ends of both links
    local node n
    for node in A B; do
        for n in 0 1; do
            cc "$node" "$n" 's["state"] == "ok" and not s["signal_fail"]' || return 1
        done
        ring "$node" 'r["state"] == "Idle" and not any(p["sf"] or p["hw_pending"] for p in r["ports"])' || return 1
    done
}
check "the kernel and the library understand each other" within 8 fine
check "no CCM was wrong" cc B 0 's["rx_wrong"] == 0 and s["rx"] > 0'

# --- one direction of a link breaks ---------------------------------------------------------------
up() { [[ $(< /sys/class/net/a1/carrier) == 1 && $(< /sys/class/net/b1/carrier) == 1 ]]; }
breaks y1 # from A to B
check "B notices that nothing comes from A" within 2 cc B 1 's["signal_fail"] and s["state"] == "loc"'
check "and says so in its CCM" within 3 cc A 1 's["state"] == "rdi" and not s["signal_fail"]'
check "both nodes switch" within 2 ring A 'r["state"] == "Protection"'
check "nobody is blamed for the VLANs that erpsd itself adds and removes" \
    not grep -q 'protected VLANs were added' "$tmp/A.log" "$tmp/B.log"
check "the link was up all the time" up
heals y1
check "the link is used again" within 8 fine
: >"$tmp/A.log"
breaks x1 # from B to A
check "the kernel notices that nothing comes from B" within 1 ring A 'r["ports"][1]["sf"]'
check "and tells B" within 2 cc B 1 '"rdi" in s["state"]'
: >"$tmp/A.log"
ip link set a1 nomaster # the kernel deletes the session ...
ip link set a1 master brA
sleep 0.2
check "B is told again after the port has left the bridge and come back" within 2 cc B 1 '"rdi" in s["state"]'
sleep 1.5 # ... and the new one shows no defect at first
check "but that does not count as good news" not log_has A 'signal fail cleared'
check "the link still has no CCM from B" ring A 'r["ports"][1]["sf"]'
heals x1
check "this direction heals too" within 8 fine

# --- the port of a session leaves the bridge --------------------------------------------------------
ip link set a1 nomaster
check "a port without a bridge has failed" within 2 ring A 'r["ports"][1]["sf"]'
check "B misses its CCM" within 2 cc B 1 's["signal_fail"]'
ip link set a1 master brA
check "the session runs again when it is back" within 8 fine
check "without an error" not log_has A ' error '

# --- mode auto ---------------------------------------------------------------------------------------
change() { # <node> <continuity-check setting>
    local node=$1
    shift
    ctl "$node" erps ring R1 disable >/dev/null
    ctl "$node" erps ring R1 continuity-check "$@" >/dev/null
    ctl "$node" erps ring R1 enable >/dev/null
}
change B mode auto
check "auto takes the kernel" within 8 fine
check "on both ports" cc B 1 's["runs_in"] == "hardware"'
bridge vlan del dev b1 vid 7
for node in A B; do change "$node" vlan 7 mode auto; done
check "in a VLAN it takes the library" within 8 fine
check "on both nodes" cc A 0 's["runs_in"] == "software"'
for node in A B; do change "$node" vlan untagged; done
check "and goes back" within 8 fine
check "to the kernel" cc A 0 's["runs_in"] == "hardware"'

# --- a long interval: whether CCM arrive is known only after 3.5 s ----------------------------------
interval() { # <interval>: of both nodes, which start again with empty logs
    local node n
    for node in A B; do ctl "$node" erps ring R1 disable >/dev/null; done
    for node in A B; do
        for n in 0 1; do ctl "$node" erps ring R1 continuity-check port "$n" interval "$1" >/dev/null; done
        : >"$tmp/$node.log"
    done
    for node in A B; do ctl "$node" erps ring R1 enable >/dev/null; done
}
interval 1s
check "a ring with CCM once a second starts" within 8 fine
check "and never thought that a link had failed" not grep -q 'signal fail' "$tmp/A.log" "$tmp/B.log"
interval 100ms
check "back to the short interval" within 8 fine

# --- erpsd dies ----------------------------------------------------------------------------------------
sends_ccm() { # does A, MEP 1, send CCM on link 1? Its bridge may forward those of B. Up to half a second
    python3 -Ic 'import socket, sys, time
s = socket.socket(socket.AF_PACKET, socket.SOCK_RAW, socket.htons(3)) # all: the bridge takes the others
s.bind(("x1", 3))
end = time.monotonic() + 0.5
while (left := end - time.monotonic()) > 0:
    s.settimeout(left)
    try: frame, where = s.recvfrom(200)
    except TimeoutError: break
    ccm = frame[12:14] == b"\x89\x02" and frame[15] == 1
    if where[2] != socket.PACKET_OUTGOING and ccm and frame[22:24] == b"\0\1": sys.exit(0)
sys.exit(1)'
}
stop A KILL
rm -f "$tmp/A.sock"
check "without erpsd the kernel stops, so B notices" within 14 cc B 1 's["signal_fail"]'
: >"$tmp/A.log"
start A
configure A a 1 2 owner
ctl A erps ring R1 continuity-check mode hardware >/dev/null
check "a new erpsd takes over" quiet ctl A erps ring R1 enable
check "from the one that has died" log_has A 'removing the CCM session of an erpsd that has died'
check "and the ring works again" within 8 fine

# --- the end ------------------------------------------------------------------------------------------
check "A sends CCM" sends_ccm
stop A TERM
check "A ends cleanly" test "$rc" = 0
check "and sends nothing more" not sends_ccm
stop B TERM
check "B ends cleanly" test "$rc" = 0
check "no sanitizer report" not grep -Eq 'AddressSanitizer|LeakSanitizer|runtime error:' "$tmp/A.log" "$tmp/B.log"

if ((failures)); then
    for node in A B; do
        echo "--- log of $node (end) ---"
        tail -n 30 "$tmp/$node.log"
    done
    echo "FAIL: continuity check end-to-end ($failures)"
    exit 1
fi
echo "PASS: continuity check end-to-end"

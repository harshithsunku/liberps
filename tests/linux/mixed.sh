#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors
# SPDX-License-Identifier: Apache-2.0
# A ring of three different nodes on network interfaces: erps-node with CCM in software, erpsd with a kernel
# bridge, erps-node with its ASIC. Behind each is a host with an IP address, and the hosts talk to each other.
# No root: runs in a user + network namespace.
set -euo pipefail

repo=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd)
daemon=${ERPSD:-$repo/build/gcc/erpsd}
client=${ERPSCTL:-$repo/build/gcc/erpsctl}
node=$(dirname -- "$daemon")/erps-node

[[ -x $daemon && -x $client && -x $node ]] || { echo "build erpsd, erpsctl and erps-node first" >&2; exit 1; }

if [[ ${ERPS_MIXED_INSIDE:-0} != 1 ]]; then
    exec unshare -Urnm --propagation private -- env ERPS_MIXED_INSIDE=1 ERPSD="$daemon" \
        ERPSCTL="$client" bash "$repo/tests/linux/mixed.sh"
fi

# Our own mount namespace: /sys/class/net must show this network namespace.
mount -t sysfs sysfs /sys

tmp=$(mktemp -d)
declare -A pid=()
failures=0
trap 'for p in "${pid[@]}"; do kill -KILL "$p" 2>/dev/null || true; done; rm -rf -- "$tmp"' EXIT

check() { # <description> <command...>: report and count, so that one run shows every problem
    local what=$1
    shift
    if "$@"; then echo "PASS: $what"; else echo "FAIL: $what"; failures=$((failures + 1)); fi
}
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
    local n=$1
    shift
    "$client" -s "$tmp/$n.sock" "$@"
}
state() { # <state>: of the ring at all nodes
    local n
    for n in 1 2 3; do
        [[ $(ctl "$n" show erps ring R1 status json) == *"\"state\":\"$1\""* ]] || return 1
    done
}
ccm_ok() { # <node> <mode that it uses>
    ctl "$1" show erps ring R1 continuity-check json | python3 -Ic 'import json, sys
s = json.load(sys.stdin)
sys.exit(0 if [(x["state"], x["runs_in"]) for x in s] == [("ok", sys.argv[1])] * 2 else 1)' "$2"
}

# --- links: e<n> of a node leads to w<n+1> of the next, h<n> to its host -------------------------
for n in 1 2 3; do
    ip link add "e$n" type veth peer name "w$((n % 3 + 1))"
    ip link add "h$n" type veth peer name "host$n"
    unshare -n sleep infinity &
    pid[host$n]=$!
done
for n in 1 2 3; do
    for dev in "e$n" "w$n" "h$n"; do ip link set "$dev" up; done
    # "unshare" needs a moment until the namespace is there
    within 5 test "$(readlink /proc/self/ns/net)" != "$(readlink "/proc/${pid[host$n]}/ns/net")"
    ip link set "host$n" netns "${pid[host$n]}"
    in_host() { nsenter -t "${pid[host$1]}" -n "${@:2}"; }
    in_host "$n" ip link set lo up
    in_host "$n" ip link set "host$n" up
    in_host "$n" ip link add link "host$n" name vlan10 type vlan id 10
    in_host "$n" ip addr add "192.0.2.$n/24" dev vlan10
    in_host "$n" ip link set vlan10 up
done

ip link add br2 type bridge vlan_filtering 1 vlan_default_pvid 0
for dev in w2 e2 h2; do ip link set "$dev" master br2; done
ip link set br2 up
bridge vlan add dev h2 vid 10

config() { # <node> <port0> <port1> <mode>
    local role=
    [[ $1 != 1 ]] || role='erps ring R1 role owner rpl-port 0'
    [[ $1 != 3 ]] || role='erps ring R1 role neighbour rpl-port 1'
    # the link to the previous node is LINK<n>, that to the next one LINK<n+1>
    cat >"$tmp/$1.conf" <<EOF
erps ring R1 ring-id 1 raps-vid 100 port0 $2 port1 $3 protected-vlans 10 node-id 02:00:00:00:00:0$1
erps ring R1 relaxed-timers on
erps ring R1 timers wtr 1s guard 50ms
$role
erps ring R1 continuity-check port 0 meg-id icc LINK$1 mep 2 peer 1 interval 100ms
erps ring R1 continuity-check port 1 meg-id icc LINK$(($1 % 3 + 1)) mep 1 peer 2 interval 100ms
erps ring R1 continuity-check mode $4
erps ring R1 enable
EOF
}
config 1 w e software
config 2 w2 e2 auto
config 3 w e hardware
old_umask=$(umask)
umask 0 # the capture file must not be open to everybody even then
"$node" --capture "$tmp/1.pcapng" --host h=if:h1 w=if:w1 e=if:e1 -c "$tmp/1.conf" -s "$tmp/1.sock" >"$tmp/1.log" 2>&1 &
pid[1]=$!
umask "$old_umask"
"$daemon" -c "$tmp/2.conf" -s "$tmp/2.sock" >"$tmp/2.log" 2>&1 &
pid[2]=$!
"$node" --asic --host h=if:h3 w=if:w3 e=if:e3 -c "$tmp/3.conf" -s "$tmp/3.sock" >"$tmp/3.log" 2>&1 &
pid[3]=$!

check "all three nodes reach Idle" within 15 state Idle
check "erps-node checks both links in software" within 3 ccm_ok 1 software
check "erpsd: the kernel checks both links" within 3 ccm_ok 2 hardware
check "erps-node: the ASIC checks both links" within 3 ccm_ok 3 hardware

# --- hosts ---------------------------------------------------------------------------------------
ping_all() {
    local a b
    for a in 1 2 3; do
        for b in 1 2 3; do
            in_host "$a" ping -q -c 1 -W 1 "192.0.2.$b" >/dev/null || { echo "no answer: host $a to $b"; return 1; }
        done
    done
}
check "the hosts reach each other" ping_all
check "also with frames of full size" in_host 1 ping -q -M "do" -s 1472 -c 3 -i 0.05 -W 1 192.0.2.3 >/dev/null

# 2 seconds of traffic between each pair, 100 packets a second in each direction
traffic() { # <what> <most that may be lost> <command that breaks something...>
    local what=$1 most=$2 p i jobs=()
    shift 2
    for p in "1 2" "2 3" "3 1"; do
        in_host "${p% *}" ping -q -i 0.01 -c 200 -W 1 "192.0.2.${p#* }" >"$tmp/ping${p% *}" 2>&1 &
        jobs+=($!)
    done
    sleep 0.3
    "$@"
    for i in "${jobs[@]}"; do wait "$i" || true; done
    local lost
    for i in 1 2 3; do
        lost=$(awk '/packets transmitted/ { print $1 - $4 }' "$tmp/ping$i")
        check "$what: traffic of host $i goes on (lost: ${lost:-all})" test "${lost:-200}" -le "$most"
        check "$what: no packet comes twice to host $i" bash -c '! grep -q duplicates "$1"' _ "$tmp/ping$i"
    done
}
node_port() { ctl 1 node port "$1" "$2" >/dev/null; }

traffic "erpsd loses a link" 40 ip link set e2 down
check "... all nodes are in Protection" within 5 state Protection
check "... the hosts reach each other" ping_all
traffic "the link comes back" 40 ip link set e2 up
check "... all nodes are in Idle again" within 10 state Idle
traffic "erps-node switches off its interface" 40 node_port e down
check "... all nodes are in Protection" within 5 state Protection
check "... the kernel sees it" bash -c '[[ $(cat /sys/class/net/w2/carrier 2>/dev/null) == 0 ]]'
traffic "... and switches it on again" 40 node_port e up
check "... all nodes are in Idle again" within 10 state Idle
check "the hosts reach each other at the end" ping_all

# --- the capture file, and the end ----------------------------------------------------------------
kill -TERM "${pid[1]}"
wait "${pid[1]}" && rc=0 || rc=$?
unset "pid[1]"
check "erps-node ends without an error" test "$rc" = 0
cat >"$tmp/pcapng.py" <<'EOF'
"""Read a pcapng file strictly, and see that it has what this test has caused."""
import struct
import sys

data = open(sys.argv[1], "rb").read()
at, names, kinds = 0, [], {}
last = 0
while at < len(data):
    kind, total = struct.unpack_from("=II", data, at)
    assert total % 4 == 0 and total >= 12 and at + total <= len(data), f"block length {total} at {at}"
    assert struct.unpack_from("=I", data, at + total - 4)[0] == total, f"second length at {at}"
    body = data[at + 8:at + total - 4]
    if at == 0:
        assert kind == 0x0A0D0D0A and struct.unpack_from("=IHH", body) == (0x1A2B3C4D, 1, 0), "section header"
    elif kind == 1:
        assert struct.unpack_from("=H", body)[0] == 1, "Ethernet"
        option, length = struct.unpack_from("=HH", body, 8)
        assert option == 2, "if_name"
        names.append(body[12:12 + length].decode())
    else:
        assert kind == 6, f"block type {kind}"
        port, high, low, captured, original = struct.unpack_from("=IIIII", body)
        assert port < len(names) and captured == original, "interface, length"
        option = 20 + (captured + 3) // 4 * 4
        assert struct.unpack_from("=HH", body, option) == (2, 4), "epb_flags"
        direction = struct.unpack_from("=I", body, option + 4)[0]
        assert direction in (1, 2) and body[option + 8:] == bytes(4), "direction, end of options"
        now = high << 32 | low
        assert now + 1_000_000 > last, "time"
        last = max(last, now)
        frame = body[20:20 + captured]
        tagged = frame[12:14] == b"\x81\x00"
        vlan, ethertype = (int.from_bytes(frame[14:16], "big") & 0xFFF, frame[16:18]) if tagged else (0, frame[12:14])
        what = "raps" if frame[:5] == b"\x01\x19\xa7\0\0" else "ccm" if ethertype == b"\x89\x02" else "data"
        kinds.setdefault((names[port], direction, what), set()).add(vlan)
    at += total
assert names == ["h", "w", "e"], names
for port in "we":
    for direction in (1, 2):
        for what, vlan in (("raps", 100), ("ccm", 0), ("data", 10)):
            assert vlan in kinds.get((port, direction, what), ()), f"{port} {direction} {what}: {kinds}"
assert not any(port == "h" and what != "data" for port, _, what in kinds if _ == 2), "control frames to the host"
EOF
check "only its owner can write to the capture file" test "$(stat -c %a "$tmp/1.pcapng")" = 644
check "the capture file is right, with frames of every kind in both directions" python3 -I "$tmp/pcapng.py" "$tmp/1.pcapng"
for n in 2 3; do kill -TERM "${pid[$n]}"; done
for n in 2 3; do
    wait "${pid[$n]}" && rc=0 || rc=$?
    unset "pid[$n]"
    check "node $n ends without an error" test "$rc" = 0
done
if grep -hE "ERROR|Sanitizer|runtime error|loop" "$tmp"/[123].log; then check "nothing bad in the logs" false; fi

if ((failures)); then
    for n in 1 2 3; do echo "--- node $n"; tail -n 40 "$tmp/$n.log"; done
    echo "mixed: $failures checks failed"
    exit 1
fi
echo "mixed: all checks passed"

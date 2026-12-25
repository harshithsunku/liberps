#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors
# SPDX-License-Identifier: Apache-2.0
# Run the examples in <directory of the programs>: each breaks cables in a ring and says whether all went well.
set -euo pipefail
bin=$1
repo=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd)
tmp=$(mktemp -d)
declare -A job=()
daemon=
trap '[[ -z $daemon ]] || kill -KILL "$daemon" 2>/dev/null || true; rm -rf -- "$tmp"' EXIT
failures=0
report() { # <name> <exit code>
    if [[ $2 == 0 ]]; then echo "PASS: $1"; else
        echo "FAIL: $1 ($2)"
        cat "$tmp/$1"
        failures=$((failures + 1))
    fi
}

"$bin/two_nodes" >"$tmp/two_nodes" 2>&1 && rc=0 || rc=$?
report two_nodes "$rc"
timeout 60 "$bin/nos_selftest" >"$tmp/nos_selftest" 2>&1 && rc=0 || rc=$?
report nos_selftest "$rc"
for program in nos_thread nos_eventloop nos_cpp; do
    [[ -x $bin/$program ]] || { echo "SKIP: $program was not built (no C++ compiler)"; continue; }
    for mode in off software hardware auto; do
        timeout 60 "$bin/$program" "$mode" >"$tmp/$program-$mode" 2>&1 &
        job[$program-$mode]=$!
    done
done

# the process: erpsctl talks to it
sock=$tmp/sock
ctl() { "$bin/erpsctl" -s "$sock" "$@"; }
"$bin/nos_process" -c "$repo/examples/nos/nos_process.conf" -s "$sock" >"$tmp/nos_process" 2>&1 &
daemon=$!
idle() { grep -q '"state":"Idle"' <<<"$(ctl show erps ring R1 status json 2>/dev/null)"; }
rc=1
for _ in {1..200}; do
    if idle; then rc=0; break; fi
    sleep 0.05
done
{
    ctl show erps
    ctl show erps continuity-check
    ctl show ports
    ctl help
} >"$tmp/ctl" 2>&1 || rc=1
grep -q "eth1 up" "$tmp/ctl" && grep -q "show ports  .*link state" "$tmp/ctl" && grep -q "in hardware (auto)" "$tmp/ctl" || rc=1
kill -TERM "$daemon"
wait "$daemon" || rc=$?
daemon=
[[ $rc == 0 ]] || cat "$tmp/ctl"
report nos_process "$rc"

for name in "${!job[@]}"; do
    wait "${job[$name]}" && rc=0 || rc=$?
    report "$name" "$rc"
done
if grep -lE "Sanitizer|runtime error:" "$tmp"/*; then failures=$((failures + 1)); fi
((failures == 0)) || { echo "FAIL: examples ($failures)"; exit 1; }
echo "PASS: examples"

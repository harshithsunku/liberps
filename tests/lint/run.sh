#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors
# SPDX-License-Identifier: Apache-2.0
# Static analysis; every finding is a failure. Tools that are not installed are skipped, unless LINT_ALL=1.
# shellcheck disable=SC2329 # start() calls the functions
set -euo pipefail
cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.."
tmp=$(mktemp -d)
trap 'rm -rf -- "$tmp"' EXIT
flags=(-std=c11 -Iinclude -Isrc -D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE -DERPS_BUILDING)
library=(src/core/*.c src/cc/*.c src/rt/*.c src/rt/linux/*.c src/cli/*.c)
programs=(src/platform/*/*.c apps/*.c)
jobs=$(($(nproc) / 2 + 1))
declare -A pid=()
gcc=${LINT_GCC:-gcc}

# gcc does not see that client_close() takes the client out of the list, that erps_rt_listen() keeps the socket
# in *ctl for erpsi_rt_ctl_close(), and that a UDP socket may be bound and then connected.
known='ctl.c:.*(use after .free. of .cl.|leak of file descriptor)|link_udp.c:.*in wrong phase'

analyzer() {
    printf '%s\0' "${library[@]}" "${programs[@]}" |
        xargs -0 -P "$jobs" -I{} "$gcc" "${flags[@]}" -O2 -fanalyzer -fdiagnostics-plain-output -c {} -o /dev/null
}
tidy() { printf '%s\0' "${library[@]}" "${programs[@]}" | xargs -0 -P "$jobs" -I{} clang-tidy --quiet {} -- "${flags[@]}" 2>&1; }
cpp_check() {
    cppcheck --std=c11 -j"$jobs" --quiet --enable=warning,portability,performance --check-level=exhaustive \
        --inline-suppr --suppress=missingIncludeSystem --suppress=constStatement --error-exitcode=1 \
        -Iinclude -Isrc -D__linux__ -DERPS_BUILDING "${library[@]}" "${programs[@]}"
}
shell() { shellcheck tests/*/*.sh; }
license() { # who owns each file, and under which license it is
    cmp LICENSE LICENSES/Apache-2.0.txt && reuse lint
}

start() { # <name> <program> <function>
    if command -v "$2" >/dev/null; then
        "$3" >"$tmp/$1" 2>&1 &
        pid[$1]=$!
    elif [[ ${LINT_ALL:-0} == 1 ]]; then
        echo "FAIL: $1: $2 is not installed"
        failures=1
    else
        echo "SKIP: $1: $2 is not installed"
    fi
}
failures=0
start "gcc -fanalyzer" "$gcc" analyzer
start clang-tidy clang-tidy tidy
start cppcheck cppcheck cpp_check
start shellcheck shellcheck shell
# The tool asks git which files belong to the project.
if [[ -e .git ]]; then start "reuse (licenses)" reuse license; else echo "SKIP: reuse (licenses): not a git repository"; fi
for name in "${!pid[@]}"; do
    wait "${pid[$name]}" && rc=0 || rc=$?
    if [[ $name == gcc* ]] && grep -E 'warning:|error:' "$tmp/$name" | grep -Ev "$known" >/dev/null; then rc=1; fi
    if [[ $rc == 0 ]]; then echo "PASS: $name"; else
        echo "FAIL: $name"
        cat "$tmp/$name"
        failures=1
    fi
done
exit "$failures"

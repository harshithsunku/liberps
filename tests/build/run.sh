#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors
# SPDX-License-Identifier: Apache-2.0
# The ways to get the library into another project, each with a small program outside of this directory:
# the single file, CMake as a subdirectory and as an installed package, and pkg-config.
# usage: run.sh <directory that "make DESTDIR=... PREFIX=/usr/local install" has filled>
set -euo pipefail
installed=$1
repo=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd)
tmp=$(mktemp -d)
trap 'rm -rf -- "$tmp"' EXIT
cp "$repo/tests/build/user.c" "$tmp/"
cd "$tmp"
failures=0
part() { # <name> <function...>: report and count
    local name=$1 rc
    shift
    # Not "if (...)": there bash ignores set -e, and only the last command of the function would count.
    set +e
    (set -e; "$@") >"$tmp/log" 2>&1
    rc=$?
    set -e
    if ((rc == 0)); then echo "PASS: $name"; else
        echo "FAIL: $name"
        cat "$tmp/log"
        failures=$((failures + 1))
    fi
}

single_file() { # <compiler...>: no flags but warnings
    rm -f single
    "$@" -Wall -Wextra -Werror -DONEFILE -Ione -o single one/liberps.c user.c -pthread
    ./single
}
python3 "$repo/tools/amalgamate.py" one
for cc in gcc clang "g++ -x c++" "clang++ -x c++"; do
    if command -v "${cc%% *}" >/dev/null; then
        read -ra words <<<"$cc"
        part "single file with $cc" single_file "${words[@]}"
    fi
done
cat >one/mine.h <<'END'
#include <stdio.h>
#include <stdlib.h>
#define ERPS_PORT_MALLOC(size) (puts("memory from mine.h"), malloc(size))
#define ERPS_PORT_FREE(ptr) free(ptr)
#define ERPS_PORT_LOG_KEEP 100
#define ERPS_HISTORY_MAX 32
END
single_file_own_header() {
    single_file "${CC:-cc}" '-DERPS_PORT_HEADER="mine.h"' | tee own
    grep -q "memory from mine.h" own
}
part "single file with a porting header of the user" single_file_own_header

licensed() { # a copy of the library must have its license with it
    cmp "$repo/LICENSE" "$installed/usr/local/share/doc/liberps/LICENSE"
    cmp "$repo/LICENSE" one/LICENSE
    grep -q "SPDX-FileCopyrightText: " one/liberps.c
    grep -q "SPDX-FileCopyrightText: " "$installed/usr/local/include/erps/erps_rt.h"
}
part "the license is installed" licensed

installed_guides() { # every picture and every guide that an installed guide names is installed too
    local doc=$installed/usr/local/share/doc/liberps guide target count=0
    for guide in "$doc"/*.md; do
        while read -r target; do
            [[ -f $doc/$target ]] || { echo "${guide##*/}: no $target"; return 1; }
            count=$((count + 1))
        done < <(grep -oE '\]\([^):#]+\.(svg|md)[)#]' "$guide" | sed -E 's/^\]\(//; s/[)#]$//' | sort -u)
    done
    ((count > 20))
}
part "the installed guides are complete" installed_guides

package() { # pkg-config with the installed files
    export PKG_CONFIG_PATH=$installed/usr/local/lib/pkgconfig PKG_CONFIG_SYSROOT_DIR=$installed
    read -ra flags <<<"$(pkg-config --cflags --libs erps)"
    "${CC:-cc}" -o package user.c "${flags[@]}"
    LD_LIBRARY_PATH=$installed/usr/local/lib ./package
}
readme() { # what README.md shows: its program, and its commands
    export PKG_CONFIG_PATH=$installed/usr/local/lib/pkgconfig PKG_CONFIG_SYSROOT_DIR=$installed
    read -ra flags <<<"$(pkg-config --cflags --libs erps)"
    awk '/^```/ { inside = !inside && $0 == "```c"; next } inside' "$repo/README.md" >program
    sed '/^};/q' program >readme-table.h
    sed '1,/^};/d' program >readme-calls.h
    grep -E '^(no )?(erps ring|show erps|debug erps) ' "$repo/README.md" | sed 's/.*/"&",/' >readme-commands.h
    grep -q erps_rt_create readme-calls.h
    grep -q enable readme-commands.h
    "${CC:-cc}" -Wall -Wextra -Werror -o readme "$repo/tests/build/readme.c" -I. "${flags[@]}"
    LD_LIBRARY_PATH=$installed/usr/local/lib ./readme
}
guides() { # the longer programs in docs/, against the header of an imaginary SDK
    local guide start
    for guide in "INTEGRATION.md:static int nos_tx" "OFFLOAD.md:static int nos_cc_create"; do
        start=${guide#*:} guide=${guide%%:*}
        { echo '#include "sdk.h"'; awk -v start="$start" '/^```/ { if (inside && index(block, start)) printf "%s", block
              inside = !inside && $0 == "```c"; block = ""; next } inside { block = block $0 "\n" }' "$repo/docs/$guide"
        } >guide.c
        grep -qF "$start" guide.c
        "${CC:-cc}" -std=c11 -Wall -Wextra -Werror -Wno-unused-parameter -Wno-unused-function -Wno-unused-variable \
            -fsyntax-only guide.c -I"$repo/tests/build" -I"$installed/usr/local/include"
    done
}
part "the programs in docs/" guides
steps() { # docs/SEVEN-STEPS.md: the program of the page in a ring of three switches, with the commands of the page
    local page=$repo/docs/SEVEN-STEPS.md
    awk '/^```/ { inside = !inside && $0 == "```c"; next } inside' "$page" >steps-program.h
    # Each list of commands ends with "enable": switch 1, 2 and 3, then the continuity check at switch 1.
    awk '/^```/ { open = !open; inside = open && $0 == "```"; next } inside && /^erps ring / { printf "\"%s\",\n", $0
         if (/ enable$/) print "--" }' "$page" >steps-lists
    [[ $(grep -c '^--$' steps-lists) == 4 ]]
    awk '/^--$/ { n++; next } n < 3 { if (n != last || !seen) printf "%s{ ", seen ? "NULL },\n" : ""; seen = 1; last = n; print }
         END { print "NULL }," }' steps-lists >steps-commands.h
    awk '/^--$/ { n++; next } n == 3' steps-lists >steps-checks.h
    "${CC:-cc}" -std=gnu11 -Wall -Wextra -Werror -Wno-unused-parameter -o steps "$repo/tests/build/steps.c" one/liberps.c \
        "$repo"/examples/nos/{mock_sdk,nos_platform}.c -I. -Ione -I"$repo/tests/build" -I"$repo/examples/nos" \
        -I"$installed/usr/local/include" -pthread
    ./steps >steps.out 2>steps.log || { cat steps.log steps.out; return 1; }
}
part "docs/SEVEN-STEPS.md, step by step" steps
if command -v pkg-config >/dev/null; then
    part "pkg-config" package
    part "the program and the commands in README.md" readme
else
    echo "SKIP: pkg-config: not installed"
fi

project() { # <directory> <line that finds the library>
    mkdir -p "$1"
    cp user.c "$1/"
    cat >"$1/CMakeLists.txt" <<END
cmake_minimum_required(VERSION 3.16)
project(user C)
$2
add_executable(user user.c)
target_link_libraries(user PRIVATE erps::erps)
END
}
cmake_build() { # <source> <build> <arguments...>
    local src=$1 build=$2
    shift 2
    cmake -S "$src" -B "$build" "$@"
    cmake --build "$build" -j"$(nproc)"
}
subdirectory() {
    project sub "add_subdirectory($repo liberps)"
    cmake_build sub sub/build
    ./sub/build/user
}
find_package() { # <ON or OFF: shared>
    project "find-$1" "find_package(erps $version REQUIRED)"
    cmake_build "$repo" "lib-$1" -DBUILD_SHARED_LIBS="$1" -DCMAKE_INSTALL_PREFIX="$tmp/prefix-$1" \
        -DCMAKE_C_FLAGS="-Wall -Wextra -Werror"
    cmake --install "lib-$1"
    cmake_build "find-$1" "find-$1/build" -DCMAKE_PREFIX_PATH="$tmp/prefix-$1"
    "./find-$1/build/user"
    "$tmp/prefix-$1/sbin/erpsd" --help
    cmp "$repo/LICENSE" "$tmp/prefix-$1/share/doc/erps/LICENSE"
    if [[ $1 == ON ]]; then test -e "$tmp/prefix-ON/lib/liberps.so"; fi
}
own_header() {
    if cmake -S sub -B sub/build2 -DERPS_PORT_HEADER=nosuch.h; then return 1; fi
    # The compiler would find the header of the library in its place, so nothing of this one would count.
    mkdir other
    cp one/mine.h other/erps_port.h
    if cmake -S sub -B sub/build2 -DERPS_PORT_HEADER=other/erps_port.h; then return 1; fi
    if "${CC:-cc}" -fsyntax-only -DERPS_PORT_HEADER='"erps_port.h"' -Iother -I"$repo/include" -I"$repo/src" \
        "$repo/src/core/pdu.c" 2>error; then return 1; fi
    grep -q "Give your header another name" error
    cmake_build sub sub/build3 -DERPS_PORT_HEADER=one/mine.h
    ./sub/build3/user | tee own
    grep -q "memory from mine.h" own
}
if command -v cmake >/dev/null; then
    version=$(sed -nE 's/^#define ERPS_VERSION_(MAJOR|MINOR) *//p' "$repo/include/erps/erps.h" | paste -sd.)
    part "CMake: add_subdirectory" subdirectory
    part "CMake: a porting header of the user" own_header
    part "CMake: find_package" find_package OFF
    part "CMake: find_package, shared library" find_package ON
else
    echo "SKIP: CMake: not installed"
fi

((failures == 0)) || { echo "FAIL: use in other projects ($failures)"; exit 1; }
echo "PASS: use in other projects"

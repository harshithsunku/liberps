#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors
# SPDX-License-Identifier: Apache-2.0
"""Write the library as liberps.c and liberps.h, for a NOS that prefers to add files to its own build.

usage: tools/amalgamate.py <directory>

The directory gets liberps.c, liberps.h, erps_port.h (the header to edit), and the licence. liberps.c needs no
compiler flags; on Linux link with -pthread. Files are only written if their content changes.
"""
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
PUBLIC = ["erps.h", "erps_pdu.h", "erps_cc.h", "erps_mgr.h", "erps_rt.h"]
SOURCES = ["src/core/*.c", "src/cc/*.c", "src/rt/*.c", "src/cli/*.c", "src/rt/linux/*.c"]
LOCAL = re.compile(r'^[ \t]*#[ \t]*include[ \t]+"([^"]+)".*\n', re.M)
MACRO = re.compile(r"^[ \t]*#[ \t]*define[ \t]+(\w+)", re.M)
# REUSE-IgnoreStart
LICENCE = ("/* SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors */\n"
           "/* SPDX-License-Identifier: Apache-2.0 */\n")
# REUSE-IgnoreEnd


def find(name: str, user: pathlib.Path) -> pathlib.Path:
    for base in (user.parent, ROOT / "src", ROOT / "include"):
        path = (base / name).resolve()
        if path.is_file():
            return path
    sys.exit(f"{user}: cannot find {name}")


def expand(path: pathlib.Path, done: set) -> str:
    """The text of a file; each local header in it is replaced by its text, once."""

    def include(match: re.Match) -> str:
        header = find(match[1], path)
        if header in done:
            return ""
        done.add(header)
        return expand(header, done)

    text = path.read_text(encoding="utf-8").removeprefix(LICENCE)
    return f"\n/* ==== {path.relative_to(ROOT)} ==== */\n" + LOCAL.sub(include, text)


def head(what: str) -> str:
    text = (ROOT / "include/erps/erps.h").read_text(encoding="utf-8")
    version = ".".join(re.search(rf"ERPS_VERSION_{part}\s+(\d+)", text)[1] for part in ("MAJOR", "MINOR", "PATCH"))
    return (LICENCE + f"/*\n * liberps {version}: {what}\n"
            " * Made by tools/amalgamate.py from the files named below: change those, not this one.\n */\n")


def main() -> None:
    if len(sys.argv) != 2 or sys.argv[1].startswith("-"):
        sys.exit(__doc__)
    out = pathlib.Path(sys.argv[1])
    port = ROOT / "include/erps/erps_port.h"

    done = set()
    public = head("every public header.") + "#ifndef LIBERPS_H\n#define LIBERPS_H\n"
    for name in PUBLIC:
        path = ROOT / "include/erps" / name
        if path not in done:
            done.add(path)
            public += expand(path, done)
    public += "\n#endif /* LIBERPS_H */\n"

    # The port header stays a file of its own. It comes first, since it may change sizes in the others.
    done.add(port)
    library = head("the whole library. Compile it as C11 or C++17, or later.") + (
        "#ifndef _GNU_SOURCE\n#define _GNU_SOURCE\n#endif\n"
        "#ifndef ERPS_BUILDING\n#define ERPS_BUILDING\n#endif\n"
        '#define ERPS_PORT_USE_OS 1\n#include "erps_port.h"\n#include "liberps.h"\n')
    for pattern in SOURCES:
        files = sorted(ROOT.glob(pattern))
        if not files:
            sys.exit(f"no {pattern}")
        for path in files:
            library += expand(path, done)
            # macros of a .c file are its own
            for macro in dict.fromkeys(MACRO.findall(path.read_text(encoding="utf-8"))):
                if macro != "_GNU_SOURCE":
                    library += f"#undef {macro}\n"

    out.mkdir(parents=True, exist_ok=True)
    for name, text in (("liberps.h", public), ("liberps.c", library), ("erps_port.h", port.read_text(encoding="utf-8")),
                       ("LICENSE", (ROOT / "LICENSE").read_text(encoding="utf-8"))):
        path = out / name
        if not path.is_file() or path.read_text(encoding="utf-8") != text:
            path.write_text(text, encoding="utf-8")


if __name__ == "__main__":
    main()

#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors
# SPDX-License-Identifier: Apache-2.0
# Write what a release consists of to build/dist: the source, the library as one file, their checksums, and the
# text of the release from CHANGELOG.md. The same commit always gives the same archives.
# usage: dist.sh [<tag>]    with a tag, it must be the version of the headers
set -euo pipefail
cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.."
version=$(awk '/^#define ERPS_VERSION_(MAJOR|MINOR|PATCH) / { v = v dot $3; dot = "." } END { print v }' include/erps/erps.h)
if [[ -n ${1:-} && $1 != "v$version" ]]; then
    echo "the tag is $1, but include/erps/erps.h says $version" >&2
    exit 1
fi
if [[ -n $(git status --porcelain --untracked-files=no) ]]; then
    echo "there are changes that are not committed: the archives would not be those of the commit" >&2
    exit 1
fi
name=liberps-$version
out=build/dist
rm -rf -- "$out"
mkdir -p "$out"

git archive --format=tar --prefix="$name/" HEAD | gzip -9n >"$out/$name.tar.gz"
python3 tools/amalgamate.py "$out/$name-single-file"
tar --format=ustar --sort=name --mtime="@$(git log -1 --format=%ct)" --owner=0 --group=0 --numeric-owner --mode=a=rX,u+w \
    -C "$out" -cf - "$name-single-file" | gzip -9n >"$out/$name-single-file.tar.gz"
rm -r -- "${out:?}/$name-single-file"
(cd "$out" && sha256sum -- *.tar.gz >SHA256SUMS)

# The links of the changelog are relative to the repository; those of a release are not. And a release shows each
# line break, so the lines of a paragraph become one.
awk -v version="$version" '/^## / { inside = $2 == version; next }
    !inside { next }
    /^$/ || /^- / { if (text != "") print text; text = $0; if ($0 == "") print ""; next }
    { sub(/^ +/, ""); text = text == "" ? $0 : text " " $0 }
    END { if (text != "") print text }' CHANGELOG.md |
    sed -E "s#\]\(([a-zA-Z]+[/a-zA-Z0-9_.-]*\.(md|h))#](https://github.com/harshithsunku/liberps/blob/v$version/\1#g" \
        >"$out/notes.md"
if ! grep -q '[^[:space:]]' "$out/notes.md"; then
    echo "CHANGELOG.md has no section \"## $version\"" >&2
    exit 1
fi
cat >>"$out/notes.md" <<END

**Files**

- \`$name-single-file.tar.gz\`: the library to add to your build
- \`$name.tar.gz\`: everything, with tools, tests and guides
- \`SHA256SUMS\`: the checksums. \`gh attestation verify <file> --repo harshithsunku/liberps\` proves where a file comes from
END
cat "$out/SHA256SUMS"

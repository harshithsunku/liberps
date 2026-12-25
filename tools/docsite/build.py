#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors
# SPDX-License-Identifier: Apache-2.0
"""Build the liberps documentation site (docs/*.html).

usage: python3 tools/docsite/build.py [--check]

Most pages are made from the Markdown files in docs/, so the repository and the site say the same. The home page
and "Get started" are fragments in tools/docsite/pages/. This script adds the head, top bar and footer and writes
docs/<name>.html. The site is plain static HTML: GitHub Pages serves docs/ as committed.

It also checks the documents: links between them and to files in the repository must exist, and docs/COMMANDS.md
must have every command of the table in src/cli/cli.c. --check writes nothing and exits 1 if the committed pages
are not what the sources would produce, so CI catches stale output.

The ring diagram on the home page is generated here from the ring geometry (to scale).
"""
import html
import math
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
PAGES_DIR = os.path.join(ROOT, "tools", "docsite", "pages")
OUT_DIR = os.path.join(ROOT, "docs")
SITE = "https://harshithsunku.github.io/liberps/"
REPO = "https://github.com/harshithsunku/liberps"

# (file, nav label, <title>, meta description, Markdown file in docs/ or None for a fragment in pages/)
PAGES = [
    ("index", "Home", "liberps — G.8032 ring protection for any NOS",
     "liberps implements ITU-T G.8032 Ethernet Ring Protection Switching for a single ring in C: protocol, "
     "threads, continuity check in software or in the ASIC, and commands, ready for a network operating system.",
     None),
    ("getting-started", "Get started", "Get started — liberps",
     "Build liberps, run a ring of virtual switches on a Linux PC, and choose the way into your system.", None),
    ("integration", "Integration", "Connect liberps to your NOS",
     "From the source to a ring on your switch: build, platform table, run modes, events, commands, tests.",
     "INTEGRATION.md"),
    ("offload", "CCM offload", "Continuity check in software or in the ASIC — liberps",
     "How liberps lets a switch chip send and check CCM: functions, events, rules, and how to map "
     "them to your SDK.", "OFFLOAD.md"),
    ("hardware-lab", "Lab", "Simulator and hardware lab — liberps",
     "Rings of virtual switches on one PC, virtual nodes in a ring with real switches, and a test for a switch "
     "of any make.", "HARDWARE-LAB.md"),
    ("cli", "Commands", "Command reference — liberps",
     "All configuration, operator, show, clear and debug commands of liberps, with examples.", "COMMANDS.md"),
    ("linux", "Linux", "ERPS on Linux bridges — liberps",
     "erpsd and erpsctl: ring protection on Linux bridges, configuration, continuity check in the kernel, limits.",
     "LINUX.md"),
    ("api", "C API", "C API — liberps",
     "The headers of liberps, the runtime at a glance, the protocol core alone, and the changes since 0.1.",
     "API.md"),
    ("architecture", "Design", "Design — liberps",
     "How liberps is built and why: layers, the runtime with one thread, the control process of G.8032, platforms.",
     "DESIGN.md"),
    ("conformance", "Conformance", "G.8032 conformance — liberps",
     "Clause-by-clause mapping of G.8032 (03/2020) to the liberps implementation and tests, "
     "with every interpretation and its reason.", "CONFORMANCE.md"),
    ("quality", "Testing", "How liberps is tested",
     "All checks of liberps, what they prove and what they do not, what they have found, and how to repeat a "
     "failure.", "TESTING.md"),
]
PAGE_OF = {source: file for file, _, _, _, source in PAGES if source}
LABEL_OF = {source: label for _, label, _, _, source in PAGES if source}  # "see [OFFLOAD.md](OFFLOAD.md)"

HEAD = """<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="UTF-8">
<meta name="viewport" content="width=device-width, initial-scale=1.0">
<title>{title}</title>
<meta name="description" content="{desc}">
<meta property="og:title" content="{title}">
<meta property="og:description" content="{desc}">
<meta property="og:type" content="website">
<meta property="og:url" content="{url}">
<meta name="theme-color" content="#0f161d">
<script>try{{var t=localStorage.getItem("liberps-theme");if(t==="dark"||t==="light")document.documentElement.setAttribute("data-theme",t)}}catch(e){{}}</script>
<link rel="preconnect" href="https://fonts.googleapis.com">
<link rel="preconnect" href="https://fonts.gstatic.com" crossorigin>
<link rel="stylesheet" href="https://fonts.googleapis.com/css2?family=Barlow+Semi+Condensed:wght@500;600;700&family=IBM+Plex+Mono:wght@400;500&family=IBM+Plex+Sans:ital,wght@0,400;0,500;0,600;1,400&display=swap">
<link rel="icon" type="image/svg+xml" href="assets/favicon.svg">
<link rel="stylesheet" href="assets/styles.css">
</head>
<body>
<header class="topbar">
  <div class="frame">
    <a class="brand" href="./">{mark}<span>liberps</span></a>
    <nav class="nav" aria-label="Documentation">
{nav}
    </nav>
    <div class="bar-right">
      <a class="gh" href="{repo}">GitHub</a>
      <button class="theme-btn" id="theme-toggle" type="button" aria-label="Toggle light or dark theme">
        <svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true"><circle cx="12" cy="12" r="4"/><path d="M12 2v2M12 20v2M4.93 4.93l1.41 1.41M17.66 17.66l1.41 1.41M2 12h2M20 12h2M4.93 19.07l1.41-1.41M17.66 6.34l1.41-1.41"/></svg>
      </button>
    </div>
  </div>
</header>
<main class="frame">
"""

FOOT = """</main>
<footer class="site">
  <div class="frame">
    <span>liberps · Apache-2.0 · <a href="{repo}">source on GitHub</a></span>
    <span>G.8032/Y.1344 is © ITU. These pages are original documentation of this implementation.</span>
  </div>
</footer>
<script src="assets/docs.js"></script>
</body>
</html>
"""

# Brand mark: a ring of nodes with one blocked (amber) segment, the RPL.
MARK = ('<svg viewBox="0 0 26 26" aria-hidden="true"><circle cx="13" cy="13" r="9" fill="none" '
        'stroke="currentColor" stroke-width="2.2" stroke-dasharray="44 13" '
        'transform="rotate(-62 13 13)" style="color:var(--link)"/><path d="M8.6 4.6 L11.4 6.9" '
        'stroke="var(--block)" stroke-width="3" stroke-linecap="round"/></svg>')

FAVICON = """<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 26 26"><rect width="26" height="26" rx="6" fill="#0f161d"/><circle cx="13" cy="13" r="8" fill="none" stroke="#74a9d8" stroke-width="2.4" stroke-dasharray="39 11.3" transform="rotate(-62 13 13)"/><path d="M9.3 5.6 L11.8 7.6" stroke="#e8a23c" stroke-width="3" stroke-linecap="round"/></svg>
"""


def ring_svg() -> str:
    """Seven-node ring A..G (Appendix III); link i joins node i port 1 and node i+1 port 0."""
    names, ids = "ABCDEFG", [81, 26, 89, 62, 71, 31, 75]
    cx, cy, r, nr = 230, 215, 150, 22
    pos = []
    for i in range(7):
        th = math.radians(-90 + (i + 0.5) * 360 / 7)
        pos.append((cx + r * math.cos(th), cy + r * math.sin(th), th))
    out = ['<svg class="ringsvg" viewBox="-25 22 520 405" role="img" '
           'aria-label="Seven-node ring A to G; the RPL is the link between G and A">']
    for i in range(7):
        x1, y1, _ = pos[i]
        x2, y2, _ = pos[(i + 1) % 7]
        out.append(f'<line id="l{i}" class="lk" x1="{x1:.1f}" y1="{y1:.1f}" x2="{x2:.1f}" y2="{y2:.1f}"/>')
        mx, my = (x1 + x2) / 2, (y1 + y2) / 2
        out.append(f'<g id="x{i}" class="xm" visibility="hidden"><circle cx="{mx:.1f}" cy="{my:.1f}" r="9"/>'
                   f'<path d="M{mx-4:.1f} {my-4:.1f}L{mx+4:.1f} {my+4:.1f}M{mx+4:.1f} {my-4:.1f}L{mx-4:.1f} {my+4:.1f}"/></g>')
    x1, y1, _ = pos[6]
    x2, y2, _ = pos[0]
    out.append(f'<text class="rpl-l" x="{(x1+x2)/2:.1f}" y="{(y1+y2)/2-14:.1f}" text-anchor="middle">RPL</text>')
    for i in range(7):
        for port, j in ((1, (i + 1) % 7), (0, (i - 1) % 7)):
            x1, y1, _ = pos[i]
            x2, y2, _ = pos[j]
            dx, dy = x2 - x1, y2 - y1
            length = math.hypot(dx, dy)
            ux, uy = dx / length, dy / length
            px, py = x1 + ux * 33, y1 + uy * 33
            nx, ny = -uy * 10, ux * 10
            on = " on" if (i, port) in ((6, 1), (0, 0)) else ""  # resting state: Idle
            out.append(f'<line id="b{i}-{port}" class="blk{on}" x1="{px-nx:.1f}" y1="{py-ny:.1f}" '
                       f'x2="{px+nx:.1f}" y2="{py+ny:.1f}"/>')
    for i in range(7):
        x, y, th = pos[i]
        out.append(f'<g class="nd"><circle cx="{x:.1f}" cy="{y:.1f}" r="{nr}"/>'
                   f'<text class="nn" x="{x:.1f}" y="{y+5:.1f}" text-anchor="middle">{names[i]}</text></g>')
        lx, ly = cx + (r + 44) * math.cos(th), cy + (r + 44) * math.sin(th)
        anchor = "middle" if abs(math.cos(th)) < 0.3 else ("start" if math.cos(th) > 0 else "end")
        role = " · owner" if i == 6 else (" · neighbour" if i == 0 else "")
        out.append(f'<text class="nid" x="{lx:.1f}" y="{ly+4:.1f}" text-anchor="{anchor}">ID {ids[i]}{role}</text>')
    out.append("</svg>")
    return "\n".join(out)


# ---- Markdown: the part of it that docs/*.md use -------------------------------------------------

FENCE, TABLE, QUOTE = "```", "|", ">"
ITEM = re.compile(r"^(\d+\.|-)\s+")
HEADING = re.compile(r"^(#{1,4})\s+(.*)$")
LINK = re.compile(r"\[([^\]]+)\]\(([^)\s]+)\)")


def plain(text: str) -> str:
    return LINK.sub(r"\1", text).replace("`", "").replace("**", "")


def slug(text: str) -> str:
    """The anchor that GitHub gives a heading, so that links work in both places."""
    return re.sub(r"[^\w\- ]", "", plain(text).lower()).strip().replace(" ", "-")


def site_link(url: str) -> str:
    """Where a link in docs/<name>.md leads to on the site: another page, or the file on GitHub."""
    path, _, anchor = url.partition("#")
    if not path or "://" in url:
        return url
    anchor = "#" + anchor if anchor else ""
    page = PAGE_OF.get(path)
    if page:
        return page + ".html" + anchor
    target = os.path.normpath(os.path.join("docs", path))
    kind = "tree" if os.path.isdir(os.path.join(ROOT, target)) else "blob"
    return f"{REPO}/{kind}/main/{target}{anchor}"


def md_inline(text: str) -> str:
    codes = []

    def keep(m):
        codes.append(m.group(1))
        return f"\x00{len(codes) - 1}\x00"

    text = re.sub(r"`([^`]+)`", keep, text)
    text = html.escape(text, quote=False)
    text = LINK.sub(lambda m: f'<a href="{site_link(m.group(2))}">{LABEL_OF.get(m.group(1), m.group(1))}</a>', text)
    text = re.sub(r"\*\*(.+?)\*\*", r"<strong>\1</strong>", text)
    text = re.sub(r"(?<![*\w])\*([^*]+)\*(?![*\w])", r"<em>\1</em>", text)
    return re.sub(r"\x00(\d+)\x00", lambda m: f"<code>{html.escape(codes[int(m.group(1))], quote=False)}</code>", text)


def md_code(lang: str, lines: list) -> str:
    text = html.escape("\n".join(lines), quote=False)
    if lang in ("c", "cpp"):
        text = re.sub(r"/\*.*?\*/", r'<span class="c">\g<0></span>', text, flags=re.S)
    elif lang in ("sh", "bash"):
        text = re.sub(r"(?m)(^|\s)(# .*)$", r'\1<span class="c">\2</span>', text)
    return f'<pre class="code">{text}</pre>'


def md_table(rows: list) -> str:
    def cells(row):
        return [c.strip().replace("\\|", "|") for c in re.split(r"(?<!\\)\|", row.strip())[1:-1]]

    def cell(text):
        wrap = ' class="wrap"' if len(plain(text)) > 34 else ""
        return f"<td{wrap}>{md_inline(text)}</td>"

    head, width = cells(rows[0]), len(cells(rows[0]))
    out = ['<div class="tw"><table>']
    if any(head):
        out.append("<thead><tr>" + "".join(f"<th>{md_inline(c)}</th>" for c in head) + "</tr></thead>")
    out.append("<tbody>")
    for row in rows[2:]:
        if len(cells(row)) != width:
            raise SystemExit(f"table row with {len(cells(row))} instead of {width} cells: {row}")
        out.append("<tr>" + "".join(cell(c) for c in cells(row)) + "</tr>")
    out.append("</tbody></table></div>")
    return "\n".join(out)


def md_item(lines: list) -> str:
    """What is in a list item. Its first paragraph is text without <p>."""
    n = next((i for i, l in enumerate(lines) if i and (not l.strip() or starts_block(l))), len(lines))
    rest = md_blocks(lines[n:])
    return "<li>" + md_inline(" ".join(l.strip() for l in lines[:n])) + ("\n" + rest if rest else "") + "</li>"


def md_list(lines: list) -> str:
    items = []
    for line in lines:
        m = ITEM.match(line)
        if m:
            indent = m.end()
            items.append([line[indent:]])
        else:  # a line that belongs to the item: without its indentation, as far as it has one
            items[-1].append(line[min(indent, len(line) - len(line.lstrip())):])
    tag = "ol" if lines[0][0].isdigit() else "ul"
    return f'<{tag} class="plain read">\n' + "\n".join(md_item(i) for i in items) + f"\n</{tag}>"


def starts_block(line: str) -> bool:
    return bool(line.startswith((FENCE, TABLE, QUOTE)) or ITEM.match(line) or HEADING.match(line))


def md_blocks(lines: list) -> str:
    out, i = [], 0
    while i < len(lines):
        line, first = lines[i], i
        i += 1
        if not line.strip():
            continue
        if line.startswith(FENCE):
            while lines[i] != FENCE:
                i += 1
            out.append(md_code(line[3:], lines[first + 1:i]))
            i += 1
        elif HEADING.match(line):
            level, text = HEADING.match(line).groups()
            out.append(f'<h{len(level)} id="{slug(text)}">{md_inline(text)}</h{len(level)}>')
        elif line.startswith((TABLE, QUOTE)):
            while i < len(lines) and lines[i].startswith(line[0]):
                i += 1
            block = lines[first:i]
            out.append(md_table(block) if line[0] == TABLE else
                       '<div class="note">' + md_blocks([l[1:].lstrip() for l in block]) + "</div>")
        elif ITEM.match(line):
            # until a line that is not indented, unless it continues a paragraph or is the next item
            while i < len(lines) and (ITEM.match(lines[i]) or lines[i].startswith("  ") or
                                      (not lines[i].strip() and i + 1 < len(lines) and
                                       (ITEM.match(lines[i + 1]) or lines[i + 1].startswith("  "))) or
                                      (lines[i].strip() and lines[i - 1].strip() and not starts_block(lines[i]))):
                i += 1
            out.append(md_list(lines[first:i]))
        else:
            while i < len(lines) and lines[i].strip() and not starts_block(lines[i]):
                i += 1
            out.append(f'<p class="read">{md_inline(" ".join(lines[first:i]))}</p>')
    return "\n".join(out)


def readme_program() -> str:
    """The first C program of README.md, which tests/build/run.sh compiles and runs."""
    with open(os.path.join(ROOT, "README.md"), encoding="utf-8") as f:
        return md_code("c", re.search(r"(?ms)^```c\n(.*?)\n```$", f.read()).group(1).splitlines())


def md_split(path: str) -> list:
    """[(heading, lines)]: the title with what comes before the first "## ", then the sections."""
    with open(os.path.join(ROOT, path), encoding="utf-8") as f:
        lines = f.read().splitlines()
    parts, code = [], False
    for line in lines:
        code ^= line.startswith(FENCE)
        if not code and re.match(r"^##? ", line):
            parts.append((line.lstrip("#").strip(), []))
        else:
            parts[-1][1].append(line)
    return parts


def md_page(path: str, eyebrow: str) -> str:
    (title, intro), *sections = md_split(path)
    text = "\n".join(intro).strip().split("\n\n")
    out = [f'<div class="page-head">\n  <p class="eyebrow">{eyebrow}</p>\n  <h1>{md_inline(title)}</h1>\n'
           f'  <p class="lead">{md_inline(" ".join(text[0].splitlines()))}</p>\n</div>']
    toc = ('<nav class="toc" aria-label="On this page">' +
           "".join(f'<a href="#{slug(h)}">{md_inline(h)}</a>' for h, _ in sections) + "</nav>")
    rest = md_blocks("\n\n".join(text[1:]).splitlines())
    out.append(f"<section>\n{toc}\n{rest}\n</section>")
    for heading, lines in sections:
        out.append(f'<section id="{slug(heading)}">\n<header><h2>{md_inline(heading)}</h2></header>\n'
                   f"{md_blocks(lines)}\n</section>")
    return "\n\n".join(out)


# ---- do the documents still fit the source? ---------------------------------------------------------

def anchors(path: str) -> set:
    with open(path, encoding="utf-8") as f:
        text = re.sub(r"(?ms)^```.*?^```$", "", f.read())
    found = [slug(m.group(2)) for m in map(HEADING.match, text.splitlines()) if m]
    if len(found) != len(set(found)):
        raise SystemExit(f"{path}: two headings with the same name")
    return set(found)


def check_sources() -> list:
    wrong = []
    documents = ["README.md", "docs/spec/NOTES.md"] + ["docs/" + s for _, _, _, _, s in PAGES if s]
    for doc in documents:
        with open(os.path.join(ROOT, doc), encoding="utf-8") as f:
            text = re.sub(r"(?ms)^```.*?^```$", "", f.read())
        for _, url in LINK.findall(text):
            path, _, anchor = url.partition("#")
            target = os.path.join(ROOT, os.path.dirname(doc), path) if path else os.path.join(ROOT, doc)
            if "://" in url:
                continue
            if not os.path.exists(target) or (anchor and anchor not in anchors(target)):
                wrong.append(f"{doc}: link to {url}")
    with open(os.path.join(ROOT, "src/cli/cli.c"), encoding="utf-8") as f:
        source = f.read()
    with open(os.path.join(ROOT, "docs/COMMANDS.md"), encoding="utf-8") as f:
        reference = f.read().replace("\\|", "|")
    table = source[source.index("commands[] = {"):]
    commands = re.findall(r'\{ "([^"]+)",\s+"', table[:table.index("};")])
    if len(commands) < 30:
        raise SystemExit("command table not found in src/cli/cli.c")
    wrong += [f"docs/COMMANDS.md: '{c}' of src/cli/cli.c is missing" for c in commands if f"`{c}`" not in reference]
    return wrong


# ---- pages --------------------------------------------------------------------------------------------

def render(name: str, title: str, desc: str, source: str) -> str:
    if source:
        label = next(p[1] for p in PAGES if p[0] == name)
        body = md_page("docs/" + source, label)
    else:
        with open(os.path.join(PAGES_DIR, name + ".html"), encoding="utf-8") as f:
            body = f.read().replace("{{RING_SVG}}", ring_svg()).replace("{{README_PROGRAM}}", readme_program())
    nav = []
    for file, label, _, _, _ in PAGES:
        if file == "index":
            continue
        cur = ' aria-current="page"' if file == name else ""
        nav.append(f'      <a href="{file}.html"{cur}>{label}</a>')
    url = SITE + ("" if name == "index" else name + ".html")
    head = HEAD.format(title=title, desc=desc, url=url, mark=MARK, nav="\n".join(nav), repo=REPO)
    return head + body.rstrip("\n") + "\n" + FOOT.format(repo=REPO)


def main() -> int:
    check = "--check" in sys.argv[1:]
    wrong = check_sources()
    for w in wrong:
        print("wrong: " + w)
    if wrong:
        return 1
    outputs = {os.path.join(OUT_DIR, f + ".html"): render(f, t, d, s) for f, _, t, d, s in PAGES}
    outputs[os.path.join(OUT_DIR, "assets", "favicon.svg")] = FAVICON
    outputs[os.path.join(OUT_DIR, ".nojekyll")] = ""
    stale = []
    for path, text in outputs.items():
        current = None
        if os.path.exists(path):
            with open(path, encoding="utf-8") as f:
                current = f.read()
        if current != text:
            stale.append(os.path.relpath(path, ROOT))
            if not check:
                os.makedirs(os.path.dirname(path), exist_ok=True)
                with open(path, "w", encoding="utf-8") as f:
                    f.write(text)
    if check and stale:
        print("docs site out of date; run: python3 tools/docsite/build.py")
        for p in stale:
            print("  " + p)
        return 1
    print(("checked " if check else "wrote ") + f"{len(outputs)} files" +
          (f" ({len(stale)} changed)" if not check else ""))
    return 0


if __name__ == "__main__":
    sys.exit(main())

#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors
# SPDX-License-Identifier: Apache-2.0
"""Build the liberps documentation site (docs/*.html).

usage: python3 tools/docsite/build.py [--check]

Most pages are made from the Markdown files in docs/, so the repository and the site say the same. The home page, "Get
started" and the page for wrong addresses are fragments in tools/docsite/pages/. This script puts the frame around them and
writes docs/<name>.html, the drawings of drawings.py, the index for the search, and the site map. The site is plain static
HTML: GitHub Pages serves docs/ as committed, and it needs nothing from another server.

It also checks the documents: links between them and to files in the repository must exist, and docs/COMMANDS.md must have
every command of the table in src/cli/cli.c. --check writes nothing and exits 1 if the committed files are not what the
sources would produce, so CI catches stale output.
"""
import hashlib
import html
import json
import os
import re
import sys
from html.parser import HTMLParser

sys.dont_write_bytecode = True
import drawings  # noqa: E402
import iso  # noqa: E402
from markdown import HEADING, LINK, Converter, code, sections, slug  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
PAGES_DIR = os.path.join(ROOT, "tools", "docsite", "pages")
OUT_DIR = os.path.join(ROOT, "docs")
SITE = "https://harshithsunku.github.io/liberps/"
REPO = "https://github.com/harshithsunku/liberps"

# group: [(file, label in the menu, <title>, description, Markdown file in docs/ or None for a fragment in pages/)]
GROUPS = {
    "Start": [
        ("index", "Home", "liberps — Ethernet ring protection for any switch",
         "liberps implements ITU-T G.8032 Ethernet Ring Protection Switching for a single ring in C: protocol, "
         "threads, continuity check in software or in the ASIC, and commands, ready for a network operating system.", None),
        ("getting-started", "Try it on a PC", "Try it on a PC — liberps",
         "Build liberps, run a ring of virtual switches on a Linux PC, and choose the way into your system.", None),
        ("seven-steps", "Integrate in 7 steps", "Integrate liberps in 7 steps",
         "From the source to a protected ring on your switch: the code to write, what you should see after each step, and "
         "what to do if you see something else.", "SEVEN-STEPS.md"),
    ],
    "Integrate": [
        ("integration", "Integration guide", "Connect liberps to your NOS",
         "The reference for an integration: build, platform table, run modes, events, commands, threads, errors, checklist.",
         "INTEGRATION.md"),
        ("offload", "CCM in the ASIC", "Continuity check in software or in the ASIC — liberps",
         "How liberps lets a switch chip send and check CCM: functions, events, rules, and how to map them to your SDK.",
         "OFFLOAD.md"),
        ("hardware-lab", "Simulator and lab", "Simulator and hardware lab — liberps",
         "Rings of virtual switches on one PC, virtual nodes in a ring with real switches, and a test for a switch "
         "of any make.", "HARDWARE-LAB.md"),
        ("api", "C API", "C API — liberps",
         "The headers of liberps, the runtime at a glance, the protocol core alone, and the changes since 0.1.", "API.md"),
    ],
    "Use": [
        ("cli", "Commands", "Command reference — liberps",
         "All configuration, operator, show, clear and debug commands of liberps, with examples.", "COMMANDS.md"),
        ("linux", "Linux bridges", "ERPS on Linux bridges — liberps",
         "erpsd and erpsctl: ring protection on Linux bridges, configuration, continuity check in the kernel, limits.",
         "LINUX.md"),
    ],
    "Inside": [
        ("architecture", "Design", "Design — liberps",
         "How liberps is built and why: layers, the runtime with one thread, the control process of G.8032, platforms.",
         "DESIGN.md"),
        ("conformance", "Conformance", "G.8032 conformance — liberps",
         "Clause-by-clause mapping of G.8032 (03/2020) to the liberps implementation and tests, "
         "with every interpretation and its reason.", "CONFORMANCE.md"),
        ("quality", "Testing", "How liberps is tested",
         "All checks of liberps, what they prove and what they do not, what they have found, and how to repeat a "
         "failure.", "TESTING.md"),
    ],
}
PAGES = [page for group in GROUPS.values() for page in group]
GROUP_OF = {page[0]: group for group, pages in GROUPS.items() for page in pages}
PAGE_OF = {source: file for file, _, _, _, source in PAGES if source}
LABEL_OF = {source: label for _, label, _, _, source in PAGES if source}  # "see [OFFLOAD.md](OFFLOAD.md)"

# Set before the page is shown, so that it does not flash in the other colours.
EARLY = ('var d=document.documentElement;d.classList.add("js");try{var t=localStorage.getItem("liberps-theme");'
         'if(t==="dark"||t==="light")d.setAttribute("data-theme",t);'
         'if(localStorage.getItem("liberps-motion")==="off")d.classList.add("still")}catch(e){}')

HEAD = """<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="UTF-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
{base}<title>{title}</title>
<meta name="description" content="{desc}">
<meta property="og:title" content="{title}">
<meta property="og:description" content="{desc}">
<meta property="og:type" content="website">
<meta property="og:site_name" content="liberps">
<meta property="og:url" content="{url}">
<meta property="og:image" content="{site}assets/preview.png">
<meta property="og:image:width" content="1200">
<meta property="og:image:height" content="630">
<meta property="og:image:alt" content="A ring of switches with one blocked link">
<meta name="twitter:card" content="summary_large_image">
<meta name="theme-color" content="#f4f6f8" media="(prefers-color-scheme: light)">
<meta name="theme-color" content="#0f161d" media="(prefers-color-scheme: dark)">
{robots}<script>{early}</script>
<link rel="preload" href="assets/fonts/inter.woff2" as="font" type="font/woff2" crossorigin>
<link rel="icon" type="image/svg+xml" href="assets/favicon.svg">
<link rel="stylesheet" href="{styles}">
<link rel="stylesheet" href="{draw}">
</head>
<body{body}>
<a class="skip" href="#content">Skip to the text</a>
<header class="topbar">
  <div class="bar">
    <details class="menu">
      <summary aria-label="Menu"><svg viewBox="0 0 24 24" aria-hidden="true"><path d="M4 7h16M4 12h16M4 17h16"/></svg></summary>
      <nav aria-label="All pages">{menu}</nav>
    </details>
    <a class="brand" href="./">{mark}<span>liberps</span></a>
    <span class="version">{version}</span>
    <nav class="main-links" aria-label="Main pages">{links}</nav>
    <button class="search-open" type="button" aria-label="Search" aria-keyshortcuts="/" hidden><svg viewBox="0 0 24 24" aria-hidden="true"><circle cx="11" cy="11" r="6.5"/><path d="M16 16l4.5 4.5"/></svg><span>Search</span><kbd>/</kbd></button>
    <a class="gh" href="{repo}">GitHub</a>
    <button class="theme" type="button" aria-label="Light or dark colours" hidden><svg viewBox="0 0 24 24" aria-hidden="true"><circle cx="12" cy="12" r="4"/><path d="M12 2.5v2M12 19.5v2M5.3 5.3l1.4 1.4M17.3 17.3l1.4 1.4M2.5 12h2M19.5 12h2M5.3 18.7l1.4-1.4M17.3 6.7l1.4-1.4"/></svg></button>
  </div>
</header>
"""

FOOT = """<footer class="site">
  <div>
    <p><strong>liberps</strong> {version} · © 2026 harshithsunku and liberps contributors · <a href="{repo}/blob/main/LICENSE">Apache-2.0</a></p>
    <p>ITU-T G.8032 is © ITU. These pages are original documentation of this implementation.</p>
  </div>
  <nav aria-label="Project">
    <a href="{repo}">Source</a>
    <a href="{repo}/blob/main/CHANGELOG.md">Changes</a>
    <a href="{repo}/blob/main/CONTRIBUTING.md">Contribute</a>
    <a href="{repo}/blob/main/SECURITY.md">Security</a>
    <a href="{repo}/issues">Issues</a>
  </nav>
</footer>
<script src="{script}" data-index="{index}" defer></script>
</body>
</html>
"""

# Brand mark: a ring with one blocked (amber) segment, the RPL.
MARK = ('<svg viewBox="0 0 26 26" aria-hidden="true"><circle cx="13" cy="13" r="9" fill="none" '
        'stroke="currentColor" stroke-width="2.2" stroke-dasharray="44 13" '
        'transform="rotate(-62 13 13)" style="color:var(--link)"/><path d="M8.6 4.6 L11.4 6.9" '
        'stroke="var(--block)" stroke-width="3" stroke-linecap="round"/></svg>')
FAVICON = """<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 26 26"><rect width="26" height="26" rx="6" fill="#0f161d"/><circle cx="13" cy="13" r="8" fill="none" stroke="#74a9d8" stroke-width="2.4" stroke-dasharray="39 11.3" transform="rotate(-62 13 13)"/><path d="M9.3 5.6 L11.8 7.6" stroke="#e8a23c" stroke-width="3" stroke-linecap="round"/></svg>
"""


def read(path: str) -> str:
    with open(os.path.join(ROOT, path), encoding="utf-8") as f:
        return f.read()


# ---- pieces of a page -----------------------------------------------------------------------------------------------------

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


def figure(svg: str) -> str:
    return f'<figure class="fig">\n{svg}\n</figure>'


def drawing(name: str) -> str:
    if name not in drawings.ALL:
        raise SystemExit(f"there is no drawing {name}")
    return figure(drawings.ring(False).inline(' id="ring" data-step="idle"') if name == "ring" else
                  drawings.ALL[name]().inline())


CONVERTER = Converter(site_link, lambda text: LABEL_OF.get(text, text),
                      lambda _, url: drawing(os.path.basename(url).removesuffix(".svg")))


def readme_program() -> str:
    """The first C program of README.md, which tests/build/run.sh compiles and runs."""
    return code("c", re.search(r"(?ms)^```c\n(.*?)\n```$", read("README.md")).group(1).splitlines())


def markdown_page(source: str, group: str) -> str:
    (title, intro), *rest = sections(read("docs/" + source))
    text = "\n".join(intro).strip().split("\n\n")
    out = [f'<header class="page-head">\n<p class="eyebrow">{group}</p>\n<h1>{CONVERTER.inline(title)}</h1>\n'
           f'<p class="lead">{CONVERTER.inline(" ".join(text[0].splitlines()))}</p>\n</header>',
           CONVERTER.blocks("\n\n".join(text[1:]).splitlines())]
    for heading, lines in rest:
        out += [CONVERTER.heading(2, heading), CONVERTER.blocks(lines)]
    return "\n".join(filter(None, out))


class Contents(HTMLParser):
    """The sections of a page with their text, for the list beside it and for the search."""

    def __init__(self, text: str):
        super().__init__()
        self.found, self.skip, self.level, self.first = [], 0, 0, ""
        self.feed(text)

    def handle_starttag(self, tag, attrs):
        a = dict(attrs)
        if self.skip or tag in ("svg", "button") or a.get("class") == "anchor":
            self.skip += tag not in ("path", "circle", "ellipse", "rect", "br", "img", "input")
        elif tag in ("h1", "h2", "h3"):
            self.level = int(tag[1])
            self.found.append({"level": self.level, "id": a.get("id", ""), "title": "", "text": ""})

    def handle_endtag(self, tag):
        if self.skip:
            self.skip -= tag not in ("path", "circle", "ellipse", "rect")
        elif tag in ("h1", "h2", "h3"):
            self.level = 0

    def handle_data(self, data):
        if self.skip or not self.found:
            return
        self.found[-1]["title" if self.level else "text"] += data if self.level else " " + data


def contents(text: str) -> list:
    found = Contents(text).found
    for part in found:
        part["title"] = " ".join(part["title"].split())
        part["text"] = " ".join(part["text"].split())
    return found


def on_page(parts: list) -> str:
    links = [p for p in parts if p["level"] in (2, 3) and p["id"]]
    if len(links) < 2:
        return ""
    return "".join(f'<a class="l{p["level"]}" href="#{p["id"]}">{html.escape(p["title"], quote=False)}</a>' for p in links)


def menu(current: str) -> str:
    out = []
    for group, pages in GROUPS.items():
        out.append(f"<h2>{group}</h2><ul>" + "".join(
            f'<li><a href="{"./" if file == "index" else file + ".html"}"{" aria-current=" + chr(34) + "page" + chr(34) if file == current else ""}>'
            f"{label}</a></li>" for file, label, _, _, _ in pages) + "</ul>")
    return "".join(out)


# ---- do the documents still fit the source? ---------------------------------------------------------------------------------

def anchors(path: str) -> set:
    text = re.sub(r"(?ms)^```.*?^```$", "", read(path))
    found = [slug(m.group(2)) for m in map(HEADING.match, text.splitlines()) if m]
    if len(found) != len(set(found)):
        raise SystemExit(f"{path}: two headings with the same name")
    return set(found)


def check_sources() -> list:
    wrong = []
    documents = ["README.md", "CONTRIBUTING.md", "CHANGELOG.md", "SECURITY.md", "docs/spec/NOTES.md"] + [
        "docs/" + s for _, _, _, _, s in PAGES if s]
    pictures = {f"docs/assets/draw/{name}.svg" for name in drawings.ALL}
    for doc in documents:
        text = re.sub(r"(?ms)^```.*?^```$", "", read(doc))
        for url in [u for _, u in LINK.findall(text)] + re.findall(r"!\[[^\]]+\]\(([^)\s]+)\)", text):
            path, _, anchor = url.partition("#")
            target = os.path.normpath(os.path.join(os.path.dirname(doc), path)) if path else doc
            if "://" in url or target in pictures:
                continue
            if not os.path.exists(os.path.join(ROOT, target)) or (anchor and anchor not in anchors(target)):
                wrong.append(f"{doc}: link to {url}")
    source = read("src/cli/cli.c")
    reference = read("docs/COMMANDS.md").replace("\\|", "|")
    table = source[source.index("commands[] = {"):]
    commands = re.findall(r'\{ "([^"]+)",\s+"', table[:table.index("};")])
    if len(commands) < 30:
        raise SystemExit("command table not found in src/cli/cli.c")
    wrong += [f"docs/COMMANDS.md: '{c}' of src/cli/cli.c is missing" for c in commands if f"`{c}`" not in reference]
    return wrong


# ---- pages --------------------------------------------------------------------------------------------------------------------

def fragment(name: str) -> str:
    text = read(f"tools/docsite/pages/{name}.html").replace("{{README_PROGRAM}}", readme_program())
    text = re.sub(r"\{\{draw ([\w-]+)\}\}", lambda m: drawing(m.group(1)), text)
    # the same code blocks and links to headings as in the pages made from Markdown
    text = re.sub(r"(?ms)^```(\w*)\n(.*?)\n```$", lambda m: code(m.group(1), m.group(2).splitlines()), text)
    return re.sub(r'<h2 id="([^"]+)">(.*?)</h2>',
                  lambda m: f'<h2 id="{m[1]}">{m[2]}<a class="anchor" href="#{m[1]}" aria-label="Link to: {m[2]}">#</a></h2>', text)


def neighbours(name: str) -> str:
    names = [p[0] for p in PAGES]
    i, out = names.index(name), []
    if i > 1:
        out.append(f'<a class="prev" href="{names[i - 1]}.html"><span>Previous</span>{PAGES[i - 1][1]}</a>')
    if i + 1 < len(PAGES):
        out.append(f'<a class="next" href="{names[i + 1]}.html"><span>Next</span>{PAGES[i + 1][1]}</a>')
    return '<nav class="neighbours" aria-label="Previous and next page">' + "".join(out) + "</nav>"


def build() -> dict:
    version = ".".join(re.search(rf"ERPS_VERSION_{part}\s+(\d+)", read("include/erps/erps.h"))[1]
                       for part in ("MAJOR", "MINOR", "PATCH"))
    files = {f"assets/draw/{name}.svg": draw().file() for name, draw in drawings.ALL.items()}
    files["assets/favicon.svg"] = FAVICON
    files["assets/draw.css"] = "/* Made by tools/docsite/build.py. */\n" + iso.css() + "".join(
        f'.drawing[data-step="{step}"] .on-{step}{{opacity:1}}' for step in drawings.STEPS) + "\n"
    files[".nojekyll"] = ""

    bodies, index = {}, []
    for name, label, title, _, source in PAGES:
        body = markdown_page(source, GROUP_OF[name]) if source else fragment(name)
        parts = contents(body)
        bodies[name] = body, parts
        for part in parts:
            index.append([("" if name == "index" else name + ".html") + ("#" + part["id"] if part["id"] else ""),
                          label, part["title"] if part["level"] > 1 else "", part["text"]])
    files["assets/search.js"] = ("// Made by tools/docsite/build.py: [address, page, section, text]\nwindow.liberpsIndex = " +
                                 json.dumps(index, ensure_ascii=False, separators=(",", ":")) + ";\n")

    def asset(path):  # a changed file gets another address, so nobody sees a new page with an old style sheet
        text = files[path] if path in files else read("docs/" + path)
        return f"{path}?{hashlib.sha256(text.encode()).hexdigest()[:8]}"

    common = {"repo": REPO, "version": version, "site": SITE}
    foot = FOOT.format(script=asset("assets/docs.js"), index=asset("assets/search.js"), **common)

    def head(name, title, desc, wide):
        links = "".join(f'<a href="{file}.html"{" aria-current=" + chr(34) + "page" + chr(34) if file == name else ""}>{text}</a>'
                        for file, text in (("getting-started", "Try it"), ("seven-steps", "Integrate"), ("cli", "Commands"),
                                           ("architecture", "Design")))
        return HEAD.format(title=html.escape(title), desc=html.escape(desc), url=SITE + ("" if name == "index" else name + ".html"),
                           base='<base href="/liberps/">\n' if name == "404" else "",
                           robots='<meta name="robots" content="noindex">\n' if name == "404" else "",
                           early=EARLY, styles=asset("assets/styles.css"), draw=asset("assets/draw.css"), mark=MARK,
                           body=' class="wide"' if wide else "", menu=menu(name), links=links, **common)

    for name, label, title, desc, source in PAGES:
        body, parts = bodies[name]
        if name == "index":
            files["index.html"] = head(name, title, desc, True) + f'<main id="content">\n{body}\n</main>\n' + foot
            continue
        listed = on_page(parts)
        path = f"docs/{source}" if source else f"tools/docsite/pages/{name}.html"
        files[name + ".html"] = (
            head(name, title, desc, False) +
            f'<div class="shell">\n<nav class="side" aria-label="All pages">{menu(name)}</nav>\n<main id="content" class="doc">\n' +
            (f'<details class="toc"><summary>On this page</summary><nav aria-label="On this page">{listed}</nav></details>\n'
             if listed else "") + body +
            f'\n<p class="edit"><a href="{REPO}/edit/main/{path}">Edit this page</a> · <a href="{REPO}/issues/new/choose">Report a problem</a></p>\n' +
            neighbours(name) + "\n</main>\n" +
            (f'<nav class="onpage" aria-label="Sections of this page"><h2>On this page</h2>{listed}</nav>\n' if listed else "") +
            "</div>\n" + foot)
    files["404.html"] = (head("404", "Page not found — liberps", "There is no such page.", True) +
                         f'<main id="content" class="missing">\n{fragment("404")}\n</main>\n' + foot)
    files["sitemap.xml"] = ('<?xml version="1.0" encoding="UTF-8"?>\n<urlset xmlns="http://www.sitemaps.org/schemas/sitemap/0.9">\n' +
                            "".join(f"<url><loc>{SITE}{'' if n == 'index' else n + '.html'}</loc></url>\n" for n, *_ in PAGES) +
                            "</urlset>\n")
    return files


def main() -> int:
    check = "--check" in sys.argv[1:]
    wrong = check_sources()
    for w in wrong:
        print("wrong: " + w)
    if wrong:
        return 1
    files, stale = build(), []
    for name, text in files.items():
        path = os.path.join(OUT_DIR, name)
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
    for name in sorted(os.listdir(os.path.join(OUT_DIR, "assets", "draw"))):
        if f"assets/draw/{name}" not in files:
            stale.append(f"docs/assets/draw/{name}: no such drawing, delete it")
    if check and stale:
        print("docs site out of date; run: python3 tools/docsite/build.py")
        for p in stale:
            print("  " + p)
        return 1
    print(("checked " if check else "wrote ") + f"{len(files)} files" + (f" ({len(stale)} changed)" if not check else ""))
    return 0


if __name__ == "__main__":
    sys.exit(main())

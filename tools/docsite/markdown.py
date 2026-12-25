# SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors
# SPDX-License-Identifier: Apache-2.0
"""The part of Markdown that docs/*.md use, as HTML, and colours for code."""
import html
import re

FENCE, TABLE, QUOTE = "```", "|", ">"
ITEM = re.compile(r"^(\d+\.|-)\s+")
HEADING = re.compile(r"^(#{1,4})\s+(.*)$")
LINK = re.compile(r"(?<!!)\[([^\]]+)\]\(([^)\s]+)\)")
IMAGE = re.compile(r"^!\[([^\]]+)\]\(([^)\s]+)\)$")


def plain(text: str) -> str:
    return LINK.sub(r"\1", text).replace("`", "").replace("**", "")


def slug(text: str) -> str:
    """The anchor that GitHub gives a heading, so that links work in both places."""
    return re.sub(r"[^\w\- ]", "", plain(text).lower()).strip().replace(" ", "-")


# ---- colours of code ----------------------------------------------------------------------------------------------------

C_TOKEN = re.compile(r"""(?P<c>/\*.*?\*/|//[^\n]*)|(?P<s>"(?:\\.|[^"\\\n])*"|'(?:\\.|[^'\\\n])*'|(?<=include[ ])<[^>\n]+>)
|(?P<p>^[ \t]*\#[ \t]*\w+)
|(?P<k>\b(?:static|const|struct|return|if|else|for|while|switch|case|break|goto|int|unsigned|void|char|bool|long|sizeof|enum
|typedef|extern|class|public|private|new|delete|true|false|NULL|nullptr|using|namespace)\b)
|(?P<t>\b\w+_t\b)|(?P<n>\b(?:0x[0-9A-Fa-f]+|\d+)u?\b)|(?P<m>\b(?:ERPS|erps)_\w+)|(?P<x>\w+)""", re.S | re.M | re.X)
ERPS = re.compile(r"\b(erps|show|debug|clear|no)\b")


def span(kind: str, text: str) -> str:
    text = html.escape(text, quote=False)
    return "\n".join(f'<span class="{kind}">{line}</span>' if line else "" for line in text.split("\n"))


def colour_c(text: str) -> str:
    out, at = [], 0
    for m in C_TOKEN.finditer(text):
        out.append(html.escape(text[at:m.start()], quote=False))
        kind = m.lastgroup
        out.append(html.escape(m.group(), quote=False) if kind == "x" else span(kind, m.group()))
        at = m.end()
    return "".join(out) + html.escape(text[at:], quote=False)


def colour_shell(text: str) -> str:
    lines = []
    for line in text.split("\n"):
        comment = re.search(r"(?:^|\s)#\s.*$", line)
        code, rest = (line[:comment.start()], line[comment.start():]) if comment else (line, "")
        lines.append(html.escape(code, quote=False) + (span("c", rest) if rest else ""))
    return "\n".join(lines)


def colour_session(text: str) -> str:
    """What one types after a prompt, and what comes back."""
    lines = []
    for line in text.split("\n"):
        m = re.match(r"^(\$|[\w-]*>) (.*)$", line)
        if m:
            command = colour_shell(m[2])
            lines.append(f'<span class="u">{html.escape(m[1])}</span> <b>{command}</b>')
        elif re.match(r"^(erps|show|debug|clear|no|node|sim) ", line):
            words = line.split(" ", 1)
            lines.append(span("k", words[0]) + " " + html.escape(words[1], quote=False))
        else:
            line = html.escape(line, quote=False)
            line = re.sub(r"^(ok|passed)\b", r'<span class="ok">\1</span>', line)
            lines.append(re.sub(r"^(FAIL|note)\b", r'<span class="p">\1</span>', line))
    return "\n".join(lines)


def code(language: str, lines: list) -> str:
    """A block of code. If it is a session, only what one types is copied."""
    text = "\n".join(lines)
    commands = [line[2:] for line in lines if line.startswith("$ ")]
    copy = f' data-copy="{html.escape(chr(10).join(commands), quote=True)}"' if commands else ""
    if language in ("c", "cpp"):
        body = colour_c(text)
    elif language in ("sh", "bash"):
        body = colour_shell(text)
    else:
        body = colour_session(text)
    return f'<pre class="code"{copy}>{body}</pre>'


# ---- the converter ----------------------------------------------------------------------------------------------------------

class Converter:
    """link(url) says where a link leads to on the site, label(text) may give it another text, and image(alt, url) returns
    the HTML of a picture."""

    def __init__(self, link, label, image):
        self.link, self.label, self.image = link, label, image

    def inline(self, text: str) -> str:
        codes = []

        def keep(m):
            codes.append(m.group(1))
            return f"\x00{len(codes) - 1}\x00"

        text = re.sub(r"`([^`]+)`", keep, text)
        text = html.escape(text, quote=False)
        text = LINK.sub(lambda m: f'<a href="{self.link(m.group(2))}">{self.label(m.group(1))}</a>', text)
        text = re.sub(r"\*\*(.+?)\*\*", r"<strong>\1</strong>", text)
        text = re.sub(r"(?<![*\w])\*([^*]+)\*(?![*\w])", r"<em>\1</em>", text)
        return re.sub(r"\x00(\d+)\x00", lambda m: f"<code>{html.escape(codes[int(m.group(1))], quote=False)}</code>", text)

    def heading(self, level: int, text: str) -> str:
        return (f'<h{level} id="{slug(text)}">{self.inline(text)}<a class="anchor" href="#{slug(text)}" '
                f'aria-label="Link to: {html.escape(plain(text), quote=True)}">#</a></h{level}>')

    def table(self, rows: list) -> str:
        def cells(row):
            return [c.strip().replace("\\|", "|") for c in re.split(r"(?<!\\)\|", row.strip())[1:-1]]

        def cell(text):
            wrap = ' class="wrap"' if len(plain(text)) > 34 else ""
            return f"<td{wrap}>{self.inline(text)}</td>"

        head, width = cells(rows[0]), len(cells(rows[0]))
        out = ['<div class="tw"><table>']
        if any(head):
            out.append("<thead><tr>" + "".join(f'<th scope="col">{self.inline(c)}</th>' if c else "<td></td>" for c in head) +
                       "</tr></thead>")
        out.append("<tbody>")
        for row in rows[2:]:
            if len(cells(row)) != width:
                raise SystemExit(f"table row with {len(cells(row))} instead of {width} cells: {row}")
            out.append("<tr>" + "".join(cell(c) for c in cells(row)) + "</tr>")
        out.append("</tbody></table></div>")
        return "\n".join(out)

    def item(self, lines: list) -> str:
        """What is in a list item. Its first paragraph is text without <p>."""
        n = next((i for i, l in enumerate(lines) if i and (not l.strip() or starts_block(l))), len(lines))
        rest = self.blocks(lines[n:])
        return "<li>" + self.inline(" ".join(l.strip() for l in lines[:n])) + ("\n" + rest if rest else "") + "</li>"

    def list(self, lines: list) -> str:
        items = []
        for line in lines:
            m = ITEM.match(line)
            if m:
                indent = m.end()
                items.append([line[indent:]])
            else:  # a line that belongs to the item: without its indentation, as far as it has one
                items[-1].append(line[min(indent, len(line) - len(line.lstrip())):])
        tag = "ol" if lines[0][0].isdigit() else "ul"
        return f"<{tag}>\n" + "\n".join(self.item(i) for i in items) + f"\n</{tag}>"

    def blocks(self, lines: list) -> str:
        out, i = [], 0
        while i < len(lines):
            line, first = lines[i], i
            i += 1
            if not line.strip():
                continue
            if line.startswith(FENCE):
                while lines[i] != FENCE:
                    i += 1
                out.append(code(line[3:], lines[first + 1:i]))
                i += 1
            elif HEADING.match(line):
                level, text = HEADING.match(line).groups()
                out.append(self.heading(len(level), text))
            elif IMAGE.match(line):
                out.append(self.image(*IMAGE.match(line).groups()))
            elif line.startswith((TABLE, QUOTE)):
                while i < len(lines) and lines[i].startswith(line[0]):
                    i += 1
                block = lines[first:i]
                out.append(self.table(block) if line[0] == TABLE else
                           '<div class="note">' + self.blocks([l[1:].lstrip() for l in block]) + "</div>")
            elif ITEM.match(line):
                # until a line that is not indented, unless it continues a paragraph or is the next item
                while i < len(lines) and (ITEM.match(lines[i]) or lines[i].startswith("  ") or
                                          (not lines[i].strip() and i + 1 < len(lines) and
                                           (ITEM.match(lines[i + 1]) or lines[i + 1].startswith("  "))) or
                                          (lines[i].strip() and lines[i - 1].strip() and not starts_block(lines[i]))):
                    i += 1
                out.append(self.list(lines[first:i]))
            else:
                while i < len(lines) and lines[i].strip() and not starts_block(lines[i]):
                    i += 1
                out.append(f'<p>{self.inline(" ".join(lines[first:i]))}</p>')
        return "\n".join(out)


def starts_block(line: str) -> bool:
    return bool(line.startswith((FENCE, TABLE, QUOTE)) or ITEM.match(line) or HEADING.match(line) or IMAGE.match(line))


def sections(text: str) -> list:
    """[(heading, lines)]: the title with what comes before the first "## ", then the sections."""
    parts, code = [], False
    for line in text.splitlines():
        code ^= line.startswith(FENCE)
        if not code and re.match(r"^##? ", line):
            parts.append((line.lstrip("#").strip(), []))
        else:
            parts[-1][1].append(line)
    return parts

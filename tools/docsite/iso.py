# SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors
# SPDX-License-Identifier: Apache-2.0
"""Drawings as SVG: isometric scenes of boxes, plates, cables and labels, and flat ones of boxes and arrows.

A Drawing collects shapes in the order in which they are drawn, so things behind come first, and finds its own size.
Its colours are CSS variables: file() gives an SVG with its own light and dark colours, which also works in Markdown on
GitHub; inline() gives one that takes the colours of the page, and css() the style sheet for that page.

Isometric coordinates: x goes to the right and down, y to the left and down, z up. One unit is one pixel along an axis.
"""
import html
import math

COS, SIN = math.cos(math.radians(30)), 0.5

# Kinds of boxes: nos = what a switch has already, lib = liberps, you = what the reader writes, chip = hardware, stop = a
# blocked port.
LIGHT = {
    "paper": "#f4f6f8", "ink": "#15212c", "muted": "#566776", "rule": "#c3ced7", "link": "#2d5f88", "block": "#b86e00", "amber": "#8a5300",
    "fail": "#c0392b", "ok": "#2c7a4b", "ground": "#e3e9ee", "edge": "#8fa0ae", "shade": "#15212c",
    "nos-t": "#ffffff", "nos-l": "#e0e7ed", "nos-r": "#cdd7df", "nos-i": "#15212c",
    "lib-t": "#8dbbe2", "lib-l": "#3a72a1", "lib-r": "#2a587f", "lib-i": "#ffffff",
    "you-t": "#9fd6b5", "you-l": "#2f8052", "you-r": "#23653f", "you-i": "#ffffff",
    "chip-t": "#4b5c6b", "chip-l": "#33414e", "chip-r": "#26313b", "chip-i": "#ffffff",
    "stop-t": "#f2b65a", "stop-l": "#d38510", "stop-r": "#b86e00", "stop-i": "#ffffff",
}
DARK = {
    "paper": "#0f161d", "ink": "#e2e8ee", "muted": "#93a3b2", "rule": "#33424f", "link": "#74a9d8", "block": "#e8a23c", "amber": "#e8a23c",
    "fail": "#ec6b5d", "ok": "#63c08b", "ground": "#17222c", "edge": "#50626f", "shade": "#000000",
    "nos-t": "#3a4a58", "nos-l": "#273541", "nos-r": "#1e2a34", "nos-i": "#e2e8ee",
    "lib-t": "#6fa6d6", "lib-l": "#2f638f", "lib-r": "#234d70", "lib-i": "#ffffff",
    "you-t": "#6cc492", "you-l": "#2a7449", "you-r": "#1f5a38", "you-i": "#ffffff",
    "chip-t": "#5c6f7f", "chip-l": "#3f4f5c", "chip-r": "#303d48", "chip-i": "#ffffff",
    "stop-t": "#ffd089", "stop-l": "#e8a23c", "stop-r": "#c17f1f", "stop-i": "#15212c",
}
SHARED = ("paper", "ink", "muted", "link", "block", "amber", "fail", "ok")  # the page has these already
SANS = 'Inter, system-ui, -apple-system, "Segoe UI", Roboto, sans-serif'
MONO = '"Spline Sans Mono", ui-monospace, "SFMono-Regular", Menlo, Consolas, monospace'
HEAD = '"Barlow Semi Condensed", "Arial Narrow", "Helvetica Neue", Arial, sans-serif'

RULES = "".join(f".d-{k}-{f}{{fill:var(--{k}-{f})}}.d-{k}-i{{fill:var(--{k}-i)}}" if f == "t" else
                f".d-{k}-{f}{{fill:var(--{k}-{f})}}" for k in ("nos", "lib", "you", "chip", "stop") for f in "tlr") + f"""
.d-e{{stroke:var(--edge);stroke-width:.8;stroke-linejoin:round}}
.d-g{{fill:var(--ground)}}
.d-s{{fill:var(--shade);opacity:.13}}
.d-glass{{fill:var(--link);fill-opacity:.07;stroke:var(--link);stroke-opacity:.55;stroke-width:1.2;stroke-dasharray:5 4;stroke-linejoin:round}}
.d-cable-o{{fill:none;stroke:var(--shade);stroke-opacity:.28;stroke-width:7;stroke-linecap:round;stroke-linejoin:round}}
.d-cable{{fill:none;stroke:var(--link);stroke-width:4.4;stroke-linecap:round;stroke-linejoin:round}}
.d-cable-f{{fill:none;stroke:var(--fail);stroke-width:4;stroke-dasharray:7 8;stroke-linecap:round}}
.d-thin{{fill:none;stroke:var(--muted);stroke-width:1.3}}
.d-dash{{stroke-dasharray:4 4}}
.d-arrow{{fill:none;stroke:var(--ink);stroke-width:1.8;stroke-linejoin:round}}
.d-tip{{fill:var(--ink)}}
.d-link{{fill:var(--link)}}.d-ok{{fill:var(--ok)}}.d-fail{{fill:var(--fail)}}.d-block{{fill:var(--block)}}.d-amber{{fill:var(--amber)}}.d-paper{{fill:var(--paper)}}
.d-muted{{fill:var(--muted)}}.d-ink{{fill:var(--ink)}}
.d-l-link{{stroke:var(--link)}}.d-l-ok{{stroke:var(--ok)}}.d-l-fail{{stroke:var(--fail)}}.d-l-block{{stroke:var(--block)}}
.d-frames{{fill:none;stroke-width:7;stroke-linecap:round;stroke-dasharray:.1 34;animation:d-go 1.1s linear infinite}}
.d-back{{animation-direction:reverse}}
.d-slow{{animation-duration:2.2s}}
@keyframes d-go{{from{{stroke-dashoffset:34.1}}to{{stroke-dashoffset:0}}}}
.d-card{{fill:var(--paper);stroke:var(--rule);stroke-width:1.2}}
.d-t{{font:400 14px {SANS};fill:var(--ink)}}
.d-b{{font:600 16px {HEAD};fill:var(--ink)}}
.d-m{{font:400 13px {SANS};fill:var(--muted)}}
.d-c{{font:400 12.5px {MONO};fill:var(--ink)}}
.d-f{{font:600 15px {HEAD}}}
.d-n{{font:700 17px {HEAD}}}
@media (prefers-reduced-motion:reduce){{.d-frames{{animation:none}}}}
"""


def variables(colours: dict, skip=()) -> str:
    return "".join(f"--{k}:{v};" for k, v in colours.items() if k not in skip)


def css() -> str:
    """For the pages of the site, which have their colours in the same variables."""
    dark = variables(DARK, SHARED)
    return (f":root{{{variables(LIGHT, SHARED)}}}\n"
            f"@media (prefers-color-scheme:dark){{:root:not([data-theme=\"light\"]){{{dark}}}}}\n"
            f":root[data-theme=\"dark\"]{{{dark}}}\n{RULES}")


def project(x: float, y: float, z: float = 0) -> tuple:
    return (x - y) * COS, (x + y) * SIN - z


def num(v: float) -> str:
    text = f"{v:.1f}".removesuffix(".0")
    return "0" if text == "-0" else text


class Drawing:
    def __init__(self, title: str, description: str):
        self.title, self.description = title, description
        self.out, self.extra = [], ""
        self.x0 = self.y0 = float("inf")
        self.x1 = self.y1 = float("-inf")

    # ---- size ------------------------------------------------------------------------------------
    def seen(self, *points) -> None:
        for x, y in points:
            self.x0, self.x1 = min(self.x0, x), max(self.x1, x)
            self.y0, self.y1 = min(self.y0, y), max(self.y1, y)

    def add(self, text: str) -> None:
        self.out.append(text)

    def group(self, classes: str = "", **attributes) -> "Group":
        return Group(self, classes, attributes)

    # ---- flat shapes: screen coordinates -----------------------------------------------------------
    def polygon(self, points: list, classes: str) -> None:
        self.seen(*points)
        self.add(f'<path class="{classes}" d="M{"L".join(f"{num(x)} {num(y)}" for x, y in points)}Z"/>')

    def line(self, points: list, classes: str) -> None:
        self.seen(*points)
        self.add(f'<path class="{classes}" d="M{"L".join(f"{num(x)} {num(y)}" for x, y in points)}"/>')

    def circle(self, x: float, y: float, r: float, classes: str) -> None:
        self.seen((x - r, y - r), (x + r, y + r))
        self.add(f'<circle class="{classes}" cx="{num(x)}" cy="{num(y)}" r="{num(r)}"/>')

    def rect(self, x: float, y: float, w: float, h: float, classes: str, r: float = 6) -> None:
        self.seen((x, y), (x + w, y + h))
        self.add(f'<rect class="{classes}" x="{num(x)}" y="{num(y)}" width="{num(w)}" height="{num(h)}" rx="{num(r)}"/>')

    def text(self, x: float, y: float, text: str, classes: str = "d-t", anchor: str = "start") -> None:
        """One line. Its width is only estimated, so leave it some room."""
        size = 8.6 if "d-c" in classes.split() else 7.6
        width = len(text) * size
        left = x - {"start": 0, "middle": width / 2, "end": width}[anchor]
        self.seen((left, y - 14), (left + width, y + 5))
        at = "" if anchor == "start" else f' text-anchor="{anchor}"'
        self.add(f'<text class="{classes}" x="{num(x)}" y="{num(y)}"{at}>{html.escape(text)}</text>')

    def lines(self, x: float, y: float, texts: list, anchor: str = "start", step: float = 18) -> None:
        """The first line in bold, the others below it. A line that begins with ` is code."""
        for i, text in enumerate(texts):
            code = text.startswith("`")
            self.text(x, y + i * step, text[1:] if code else text, "d-b" if i == 0 else "d-c" if code else "d-m", anchor)

    def arrow(self, points: list, classes: str = "d-arrow", tip: str = "d-tip", both: bool = False) -> None:
        ends = [(points[-2], points[-1])] + ([(points[1], points[0])] if both else [])
        shaft = list(points)
        heads = []
        for (ax, ay), (bx, by) in ends:
            length = math.hypot(bx - ax, by - ay)
            ux, uy = (bx - ax) / length, (by - ay) / length
            base = (bx - ux * 9, by - uy * 9)
            heads.append([(bx, by), (base[0] - uy * 4.6, base[1] + ux * 4.6), (base[0] + uy * 4.6, base[1] - ux * 4.6)])
            shaft[shaft.index((bx, by))] = base
        self.line(shaft, classes)
        for head in heads:
            self.polygon(head, tip)

    def card(self, x: float, y: float, w: float, h: float, texts: list, classes: str = "d-card") -> None:
        """A flat box with centred lines, the first one bold."""
        self.rect(x, y, w, h, classes)
        top = y + h / 2 - (len(texts) - 1) * 8.5 + 5
        for i, text in enumerate(texts):
            code = text.startswith("`")
            self.text(x + w / 2, top + i * 17, text[1:] if code else text,
                      "d-b" if i == 0 and not code else "d-c" if code else "d-m", "middle")

    # ---- isometric shapes: x, y, z -------------------------------------------------------------------
    def face(self, points: list, classes: str) -> None:
        self.polygon([project(*p) for p in points], classes)

    def plate(self, x: float, y: float, w: float, d: float, z: float = 0, classes: str = "d-g") -> None:
        self.face([(x, y, z), (x + w, y, z), (x + w, y + d, z), (x, y + d, z)], classes)

    def disc(self, x: float, y: float, r: float, z: float = 0, classes: str = "d-g") -> None:
        cx, cy = project(x, y, z)
        rx, ry = r * math.sqrt(2) * COS, r * math.sqrt(2) * SIN
        self.seen((cx - rx, cy - ry), (cx + rx, cy + ry))
        self.add(f'<ellipse class="{classes}" cx="{num(cx)}" cy="{num(cy)}" rx="{num(rx)}" ry="{num(ry)}"/>')

    def box(self, x: float, y: float, z: float, w: float, d: float, h: float, kind: str = "nos", shadow: float = 0) -> None:
        if shadow:
            self.plate(x + shadow, y + shadow, w, d, z, "d-s")
        self.face([(x, y + d, z), (x + w, y + d, z), (x + w, y + d, z + h), (x, y + d, z + h)], f"d-{kind}-l d-e")
        self.face([(x + w, y + d, z), (x + w, y, z), (x + w, y, z + h), (x + w, y + d, z + h)], f"d-{kind}-r d-e")
        self.plate(x, y, w, d, z + h, f"d-{kind}-t d-e")

    def glass(self, x: float, y: float, z: float, w: float, d: float, h: float) -> None:
        """A box that one can look through, for example a process. Draw it before its contents."""
        self.plate(x, y, w, d, z, "d-glass")
        self.line([project(x, y + d, z), project(x, y + d, z + h), project(x, y, z + h), project(x + w, y, z + h),
                   project(x + w, y, z)], "d-glass")
        self.line([project(x, y, z), project(x, y, z + h)], "d-glass")

    def cable(self, points: list, classes: str = "d-cable") -> None:
        flat = [project(*p) for p in points]
        if classes == "d-cable":
            self.line(flat, "d-cable-o")
        self.line(flat, classes)

    def frames(self, points: list, colour: str = "ok", more: str = "") -> None:
        """Frames that move along a way."""
        self.line([project(*p) for p in points], f"d-frames d-l-{colour}{' ' + more if more else ''}")

    def on_top(self, x: float, y: float, z: float, text: str, classes: str, anchor: str = "middle") -> None:
        """Text that lies on a horizontal face and reads along x."""
        self.skewed((COS, SIN, -COS, SIN), project(x, y, z), text, classes, anchor)

    def on_left(self, x: float, y: float, z: float, text: str, classes: str, anchor: str = "start") -> None:
        """Text on the face to the left: y is that of the face, z the base line."""
        self.skewed((COS, SIN, 0, 1), project(x, y, z), text, classes, anchor)

    def on_right(self, x: float, y: float, z: float, text: str, classes: str, anchor: str = "start") -> None:
        """Text on the face to the right: x is that of the face, y where the text begins."""
        self.skewed((COS, -SIN, 0, 1), project(x, y, z), text, classes, anchor)

    def skewed(self, matrix: tuple, at: tuple, text: str, classes: str, anchor: str) -> None:
        self.seen(at)
        numbers = " ".join(f"{v:.3f}" for v in matrix) + f" {num(at[0])} {num(at[1])}"
        side = "" if anchor == "start" else f' text-anchor="{anchor}"'
        self.add(f'<text class="{classes}" transform="matrix({numbers})"{side}>{html.escape(text)}</text>')

    # ---- things made of them -----------------------------------------------------------------------------
    def switch(self, x: float, y: float, z: float, w: float, d: float, h: float, ports: int = 0, lit: dict = None,
               kind: str = "nos") -> list:
        """A switch with its ports on the face to the left; returns the middle of each port."""
        self.box(x, y, z, w, d, h, kind, shadow=5)
        found = []
        size, gap = min(h * 0.5, 13), w / (ports + 1) if ports else 0
        for i in range(ports):
            px, pz = x + gap * (i + 1) - size / 2, z + h * 0.3
            self.face([(px, y + d, pz), (px + size, y + d, pz), (px + size, y + d, pz + size * 0.8),
                       (px, y + d, pz + size * 0.8)], "d-chip-r")
            colour = (lit or {}).get(i + 1)
            if colour:
                led = project(px + size / 2, y + d, pz + size * 0.8 + 4)
                self.circle(led[0], led[1], 2, f"d-{colour}")
            found.append((px + size / 2, y + d, pz + size * 0.4))
        return found

    def chip(self, x: float, y: float, z: float, w: float, d: float, h: float = 9, text: str = "") -> None:
        for i in range(4):
            at = (i + 0.5) / 4
            self.line([project(x + w * at, y + d, z + 2), project(x + w * at, y + d + 6, z)], "d-thin")
            self.line([project(x + w, y + d * at, z + 2), project(x + w + 6, y + d * at, z)], "d-thin")
        self.box(x, y, z, w, d, h, "chip")
        if text:
            self.on_top(x + w / 2, y + d / 2 + 5, z + h, text, "d-f d-chip-i")

    def computer(self, x: float, y: float, z: float = 0, size: float = 26) -> None:
        """A small computer with its screen to the left."""
        self.box(x, y, z, size, size * 0.8, 4, "nos", shadow=3)
        self.box(x + 2, y + size * 0.3, z + 4, size - 4, 4, size * 0.75, "chip")
        self.face([(x + 4, y + size * 0.3 + 4, z + 7), (x + size - 4, y + size * 0.3 + 4, z + 7),
                   (x + size - 4, y + size * 0.3 + 4, z + size * 0.75 + 1), (x + 4, y + size * 0.3 + 4, z + size * 0.75 + 1)],
                  "d-lib-t")

    def barrier(self, x: float, y: float, z: float = 0, size: float = 15, height: float = 24) -> None:
        """A blocked port: a block on the cable, with the bar of a no-entry sign."""
        a, b = x - size / 2, y - size / 2
        self.box(a, b, z, size, size, height, "stop")
        low, high, edge = z + height * 0.4, z + height * 0.62, size * 0.2
        self.face([(a + edge, b + size, low), (a + size - edge, b + size, low), (a + size - edge, b + size, high),
                   (a + edge, b + size, high)], "d-paper")
        self.face([(a + size, b + size - edge, low), (a + size, b + edge, low), (a + size, b + edge, high),
                   (a + size, b + size - edge, high)], "d-paper")

    def broken(self, x: float, y: float, z: float) -> None:
        """A cross where a cable is broken."""
        cx, cy = project(x, y, z)
        self.circle(cx, cy, 11, "d-fail")
        self.add(f'<path d="M{num(cx - 4.5)} {num(cy - 4.5)}l9 9m0-9l-9 9" fill="none" stroke="var(--paper)" '
                 'stroke-width="2.6" stroke-linecap="round"/>')

    def callout(self, at: tuple, to: tuple, texts: list, anchor: str = "start") -> None:
        """Text beside the scene with a thin line to a point in it. `at` is x, y, z, `to` is on the screen."""
        start = project(*at)
        side = -1 if anchor == "end" else 1
        self.line([start, (to[0] - side * 22, to[1] - 5), (to[0] - side * 7, to[1] - 5)], "d-thin")
        self.circle(start[0], start[1], 2.6, "d-muted")
        self.lines(to[0], to[1], texts, anchor)

    # ---- result ----------------------------------------------------------------------------------------------
    def view(self, pad: float) -> tuple:
        return (math.floor(self.x0 - pad), math.floor(self.y0 - pad),
                math.ceil(self.x1 - self.x0 + 2 * pad), math.ceil(self.y1 - self.y0 + 2 * pad))

    def inline(self, attributes: str = "") -> str:
        x, y, w, h = self.view(6)
        label = html.escape(f"{self.title}. {self.description}", quote=True)
        return (f'<svg class="drawing" viewBox="{x} {y} {w} {h}" style="--w:{w}px" role="img" aria-label="{label}"{attributes}>\n'
                + "\n".join(self.out) + "\n</svg>")

    def file(self) -> str:
        """A file of its own. It has a background, since nobody knows the colour of the page around it."""
        x, y, w, h = self.view(22)
        return (f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="{x} {y} {w} {h}" width="{w}" height="{h}" role="img" '
                f'aria-labelledby="t d">\n<title id="t">{html.escape(self.title)}</title>\n'
                f'<desc id="d">{html.escape(self.description)}</desc>\n'
                f"<style>svg{{{variables(LIGHT)}}}@media (prefers-color-scheme:dark){{svg{{{variables(DARK)}}}}}\n"
                f"{RULES}{self.extra}</style>\n"
                f'<rect class="d-paper" x="{x}" y="{y}" width="{w}" height="{h}" rx="10"/>\n'
                + "\n".join(self.out) + "\n</svg>\n")


class Group:
    def __init__(self, drawing: Drawing, classes: str, attributes: dict):
        self.drawing = drawing
        self.tag = "<g" + (f' class="{classes}"' if classes else "") + "".join(
            f' {k.replace("_", "-")}="{html.escape(str(v), quote=True)}"' for k, v in attributes.items()) + ">"

    def __enter__(self):
        self.drawing.add(self.tag)
        return self.drawing

    def __exit__(self, *_):
        self.drawing.add("</g>")

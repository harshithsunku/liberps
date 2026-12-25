# SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors
# SPDX-License-Identifier: Apache-2.0
"""The drawings of the documentation. build.py writes each one to docs/assets/draw/<name>.svg for the Markdown files, and
puts it into the pages of the site."""
import math

from iso import Drawing, project

STEPS = ("idle", "fail", "pend", "wtr")


# ---- the ring ------------------------------------------------------------------------------------------------------------

def ring(playing: bool) -> Drawing:
    """Seven nodes A to G as in Appendix III of G.8032; G is the RPL owner, A its neighbour. Every shape that depends on the
    step of the story has the class of each step in which it is there. The page chooses the step; the file plays all of them."""
    d = Drawing("A ring of seven switches",
                "The link between G and A is blocked, so frames from one computer to the other take the way over C and D. "
                "When the link between C and D breaks, C and D block it, G and A open theirs, and the frames go the other "
                "way round. After the repair and a waiting time, everything is as before.")
    names, radius, half, high = "ABCDEFG", 168, 24, 17
    turn = [math.radians(-90 + (i + 0.5) * 360 / 7 - 45) for i in range(7)]
    at = [(radius * math.cos(t), radius * math.sin(t)) for t in turn]
    host = {1: "you", 4: "me"}
    out = {i: ((radius + 92) * math.cos(turn[i]), (radius + 92) * math.sin(turn[i])) for i in host}

    def when(*steps):
        return d.group("st " + " ".join("on-" + s for s in steps))

    d.disc(0, 0, 268)
    for i in range(7):  # link i joins node i, port 1, and node i + 1, port 0
        ends = [(*at[i], 6), (*at[(i + 1) % 7], 6)]
        if i == 2:
            with when("idle", "pend", "wtr"):
                d.cable(ends)
            with when("fail"):
                d.cable(ends, "d-cable-f")
        else:
            d.cable(ends)
    for i in host:
        d.cable([(*at[i], 6), (*out[i], 4)])

    def way(nodes):
        return [(*out[1], 7)] + [(*at[n], 9) for n in nodes] + [(*out[4], 7)]

    with when("idle", "wtr"):
        d.frames(way([1, 2, 3, 4]))
    with when("fail", "pend"):
        d.frames(way([1, 0, 6, 5, 4]))

    things = []

    def node(i):
        x, y = at[i]
        d.switch(x - half, y - half, 0, 2 * half, 2 * half, high, 3, {1: "ok", 2: "ok", 3: "ok"})
        d.on_top(x, y + 6, high, names[i], "d-n d-ink")

    def barrier(i, j, *steps):
        (x, y), (u, v) = at[i], at[j]
        length = math.hypot(u - x, v - y)
        bx, by = x + (u - x) / length * 46, y + (v - y) / length * 46

        def draw():
            with when(*steps):
                d.barrier(bx, by)
        things.append((bx + by, draw))

    for i in range(7):
        things.append((sum(at[i]), lambda i=i: node(i)))
    for i in host:
        things.append((sum(out[i]), lambda i=i: d.computer(out[i][0] - 16, out[i][1] - 13, 0, 32)))
    barrier(6, 0, "idle", "wtr")
    barrier(0, 6, "idle", "wtr")
    barrier(2, 3, "fail", "pend")
    barrier(3, 2, "fail")
    for _, draw in sorted(things, key=lambda t: t[0]):
        draw()
    with when("fail"):
        d.broken((at[2][0] + at[3][0]) / 2, (at[2][1] + at[3][1]) / 2, 14)

    def beside(i, dx, dy, text, anchor):
        x, y = project(*at[i], high)
        d.text(x + dx, y + dy, text, "d-m", anchor)

    beside(6, -46, -4, "RPL owner", "end")
    beside(0, 46, -4, "neighbour", "start")
    top = project((at[6][0] + at[0][0]) / 2, (at[6][1] + at[0][1]) / 2, 40)
    d.text(top[0], top[1], "RPL", "d-f d-amber", "middle")
    d.seen((-330, 0), (330, 0))
    if playing:
        story = [("idle", "The ring is whole. One link, the RPL, is blocked: no loop."),
                 ("fail", "A cable breaks. Its two ends block it, then the RPL opens."),
                 ("pend", "The cable is back. The ring waits before it trusts it."),
                 ("wtr", "The RPL is blocked again, and the first way is open.")]
        bottom = d.y1 + 34
        for step, text in story:
            with when(step):
                d.text(0, bottom, text, "d-t", "middle")
        d.extra = play()
    return d


def play() -> str:
    """The style with which the file goes through the steps without a script, five seconds for each."""
    rules = [".st{opacity:0;animation:20s step-end infinite}"]
    combinations = [("idle", "wtr"), ("fail", "pend"), ("idle", "pend", "wtr"), ("idle",), ("fail",), ("pend",), ("wtr",)]
    for steps in combinations:
        name = "-".join(steps)
        frames = "".join(f"{25 * i}%{{opacity:{int(step in steps)}}}" for i, step in enumerate(STEPS))
        only = "".join(f":not(.on-{s})" for s in STEPS if s not in steps)
        rules.append(f"@keyframes p-{name}{{{frames}}}" + "." + ".".join(f"on-{s}" for s in steps) + only +
                     f"{{animation-name:p-{name}}}")
    rules.append("@media (prefers-reduced-motion:reduce){.st{animation:none}.on-idle{opacity:1}}")
    return "\n" + "\n".join(rules)


# ---- integration -----------------------------------------------------------------------------------------------------------

def pieces() -> Drawing:
    d = Drawing("The pieces",
                "Four layers. On top your network operating system with its command line, its configuration and its events. "
                "Below it liberps with commands, queues and timers, the protocol, and the continuity check. Below that the table "
                "of functions that you write: tx, set_port_state, flush_fdb and some that are optional. At the bottom your switch "
                "with its SDK.")
    w, deep, gap = 250, 170, 92
    z = [i * gap for i in range(4)]
    # the switch
    d.switch(0, 0, z[0], w, deep, 30, 8, {1: "ok", 2: "ok", 5: "ok"})
    d.on_right(w, deep - 12, z[0] + 10, "SDK, ASIC", "d-f d-nos-i")
    # the table that the reader writes
    d.box(0, 0, z[1], w, deep, 20, "you", shadow=5)
    d.on_left(12, deep, z[1] + 5, "tx · set_port_state · flush_fdb", "d-f d-you-i")
    # the library
    d.box(0, 0, z[2], w, deep, 26, "lib", shadow=5)
    d.on_left(12, deep, z[2] + 8, "liberps", "d-n d-lib-i")
    d.on_right(w, deep - 12, z[2] + 8, "one thread", "d-f d-lib-i")
    # the NOS
    d.box(0, 0, z[3], w, deep, 26, "nos", shadow=5)
    d.on_left(12, deep, z[3] + 8, "your NOS", "d-n d-nos-i")
    for i, name in enumerate(("CLI", "config", "events")):
        d.box(12 + i * 78, 34, z[3] + 26, 68, 100, 16, "nos")
        d.on_top(46 + i * 78, 90, z[3] + 42, name, "d-f d-nos-i")
    right = project(w, 0)[0] + 34
    for i, texts in enumerate((["Your switch", "with its SDK: you have this"],
                               ["Your table of functions", "you write this: three are required"],
                               ["The library", "queues, timers, rings, R-APS, CCM,", "commands, log, debug output"],
                               ["Your NOS", "calls it from any thread:", "`erps_rt_exec  erps_rt_rx  erps_rt_link"])):
        top = (30, 20, 26, 26)[i]
        d.callout((w, 30, z[i] + top / 2), (right, project(w, 30, z[i] + top / 2)[1] - 4), texts)
    return d


def events() -> Drawing:
    d = Drawing("Events go up, calls go down",
                "The switch passes control frames and link changes up to the library with erps_rt_rx and erps_rt_link. The library "
                "calls your functions: tx to send a frame, set_port_state to block or open a port, flush_fdb to forget addresses.")
    d.switch(0, 0, 0, 280, 150, 26, 8, {1: "ok", 2: "ok"})
    d.chip(150, 34, 26, 84, 70, 9, "ASIC")
    d.box(20, 10, 150, 240, 130, 26, "lib")
    d.on_left(32, 140, 158, "liberps", "d-n d-lib-i")
    for x, colour, up in ((50, "ok", True), (92, "ok", True), (172, "link", False), (214, "link", False)):
        way = [project(x, 140, 32), project(x, 140, 148)]
        d.arrow(way if up else way[::-1], f"d-arrow d-l-{colour}", f"d-{colour}")
    left, right = project(50, 140, 95), project(214, 140, 80)
    d.lines(left[0] - 16, left[1] - 14, ["Events", "`erps_rt_rx()", "`erps_rt_link()"], "end")
    d.lines(right[0] + 190, right[1] - 62, ["Calls", "`tx()", "`set_port_state()", "`flush_fdb()"])
    d.line([(right[0] + 6, right[1] - 52), (right[0] + 158, right[1] - 67), (right[0] + 182, right[1] - 67)], "d-thin")
    return d


def three() -> Drawing:
    d = Drawing("Three switches in a ring",
                "Port eth2 of each switch is connected with port eth1 of the next one. The link between switch 3 and switch 1 is the ring "
                "protection link, blocked at both ends. Switch 1 is its owner, switch 3 its neighbour.")
    turn = [math.radians(a - 45) for a in (-28, 90, 208)]
    at = [(150 * math.cos(t), 150 * math.sin(t)) for t in turn]
    d.disc(0, 0, 212)
    for i in range(3):
        d.cable([(*at[i], 7), (*at[(i + 1) % 3], 7)])
    d.frames([(*at[0], 9), (*at[1], 9), (*at[2], 9)])
    things = [(sum(at[i]), i) for i in range(3)]

    def between(i, j, far):
        (x, y), (u, v) = at[i], at[j]
        length = math.hypot(u - x, v - y)
        return x + (u - x) / length * far, y + (v - y) / length * far

    for depth, i in sorted(things):
        x, y = at[i]
        d.switch(x - 34, y - 34, 0, 68, 68, 20, 3, {1: "ok", 2: "ok"})
        d.on_top(x, y + 6, 20, str(i + 1), "d-n d-ink")
        if i != 1:
            d.barrier(*between(i, 2 - i, 62))
    for i in range(3):
        for j, name in (((i + 1) % 3, "eth2"), ((i + 2) % 3, "eth1")):
            blocked = {i, j} == {0, 2}
            px, py = project(*between(i, j, 84 if blocked else 86 if i == 1 else 78), 8)
            dy = 26 if blocked else 5
            side = 0 if blocked else 16 if (i, j) in ((0, 1), (1, 0)) else -16
            d.text(px + side, py + dy, name, "d-c", "middle" if blocked else "start" if side > 0 else "end")
    for i, (dx, dy, anchor, texts) in enumerate(((70, -8, "start", ["Switch 1", "owner of the RPL"]), (0, 74, "middle", ["Switch 2"]),
                                                 (-70, -8, "end", ["Switch 3", "neighbour"]))):
        x, y = project(*at[i], 20)
        d.lines(x + dx, y + dy, texts, anchor)
    top = project(*between(0, 2, math.hypot(at[0][0] - at[2][0], at[0][1] - at[2][1]) / 2), 28)
    d.text(top[0], top[1], "RPL", "d-f d-amber", "middle")
    return d


def run_modes() -> Drawing:
    d = Drawing("Four ways to run it",
                "One: a thread of its own inside your process, erps_rt_start. Two: a task of yours, erps_rt_run. Three: inside "
                "your event loop, without any thread, erps_rt_process. Four: a process of its own beside your NOS, erps_main.")

    def at(k):  # the scenes stand side by side on the screen, so they move along x = -y
        return k * 128, -k * 128

    names = [("A thread of its own", "`erps_rt_start()"), ("Your own task", "`erps_rt_run()"),
             ("Your event loop", "`erps_rt_process()"), ("A process of its own", "`erps_main()")]
    for k, (name, call) in enumerate(names):
        x, y = at(k)
        if k < 3:
            d.glass(x, y, 0, 104, 104, 62)
        if k == 0:
            d.box(x + 12, y + 12, 0, 80, 34, 30, "nos", shadow=3)
            d.box(x + 12, y + 60, 0, 80, 30, 30, "lib", shadow=3)
            d.on_left(x + 18, y + 90, 10, "liberps", "d-f d-lib-i")
            d.on_top(x + 52, y + 35, 30, "NOS", "d-f d-nos-i")
        elif k == 1:
            for i in range(4):
                kind = "lib" if i == 2 else "nos"
                d.box(x + 12, y + 10 + i * 22, 0, 80, 15, 26, kind, shadow=2)
            d.on_top(x + 52, y + 67, 26, "liberps", "d-f d-lib-t-ink")
        elif k == 2:
            d.box(x + 12, y + 12, 0, 80, 78, 24, "nos", shadow=3)
            d.on_left(x + 18, y + 90, 8, "NOS", "d-f d-nos-i")
            d.box(x + 28, y + 26, 24, 48, 48, 18, "lib")
            d.on_left(x + 31, y + 74, 28, "liberps", "d-f d-lib-i")
        else:
            d.glass(x, y - 12, 0, 104, 48, 44)
            d.box(x + 11, y - 3, 0, 82, 30, 26, "nos", shadow=2)
            d.on_top(x + 52, y + 18, 26, "NOS", "d-f d-nos-i")
            d.glass(x, y + 70, 0, 104, 48, 44)
            d.box(x + 11, y + 79, 0, 82, 30, 26, "lib", shadow=2)
            d.on_left(x + 18, y + 109, 8, "liberps", "d-f d-lib-i")
        cx = project(x + 52, y + 52)[0]
        d.text(cx, 146, name, "d-b", "middle")
        d.text(cx, 166, call[1:], "d-c", "middle")
    return d


def self_test() -> Drawing:
    d = Drawing("The self-test",
                "One switch, and one cable between its two ring ports. Continuity check messages and R-APS go through the cable in "
                "both directions. One of the two ports is always blocked for traffic, so the cable makes no loop.")
    ports = d.switch(0, 0, 0, 300, 120, 34, 8, {2: "ok", 6: "ok"})
    d.chip(110, 30, 34, 80, 60, 9, "ASIC")
    (ax, ay, az), (bx, by, bz) = ports[1], ports[5]
    out = 58
    way = [(ax, ay, az), (ax, ay + out - 12, 4), (ax + 12, ay + out, 4), (bx - 12, by + out, 4), (bx, by + out - 12, 4), (bx, by, bz)]
    d.cable(way)
    d.frames(way, "ok")
    d.barrier(bx, by + 26, 0, 17, 26)
    d.callout((ax, ay + 30, 6), (project(ax, ay + out)[0] - 40, project(0, ay + out)[1] + 6), ["port0", "open"], "end")
    d.callout((bx + 8, by + 30, 14), (project(bx, by)[0] + 72, project(bx, by)[1] + 74), ["port1", "blocked for traffic,", "open for control frames"])
    d.callout(((ax + bx) / 2, ay + out, 4), (project((ax + bx) / 2, ay + out)[0] - 60, project((ax + bx) / 2, ay + out)[1] + 44),
              ["One cable", "CCM and R-APS in both directions"], "end")
    return d


def ccm() -> Drawing:
    d = Drawing("Continuity check in software or in the ASIC",
                "On the left the library sends and checks the messages: every one goes from the cable through the ASIC up to the CPU. On "
                "the right the ASIC sends and checks them, and only changes go up to the CPU.")

    def device(x, y, hardware):
        d.box(x, y, 0, 190, 130, 24, "nos", shadow=5)
        d.chip(x + 62, y + 34, 24, 74, 60, 9, "ASIC")
        d.box(x + 34, y + 10, 132, 130, 108, 16, "nos", shadow=0)
        d.box(x + 56, y + 26, 148, 86, 70, 20, "lib")
        d.on_left(x + 62, y + 96, 153, "liberps", "d-f d-lib-i")
        d.on_right(x + 164, y + 110, 135, "CPU", "d-f d-nos-i")
        port = (x + 95, y + 130, 12)
        cable = [port, (x + 95, y + 214, 4)]
        d.cable(cable)
        up = [(x + 99, y + 94, 34), (x + 99, y + 94, 146)]
        if hardware:
            d.frames(cable, "ok", "d-back")
            d.line([project(*p) for p in up], "d-thin d-dash")
            d.line([project(*p) for p in up], "d-frames d-slow d-l-link")
        else:
            d.line([project(*p) for p in up], "d-thin")
            d.frames([cable[1], port, (x + 99, y + 94, 34), up[1]], "ok")
        return project(x + 95, y + 130)

    left = device(0, 0, False)
    right = device(222, -222, True)
    base = 222
    d.text(left[0], base, "mode software", "d-b", "middle")
    d.text(left[0], base + 19, "every CCM goes to the CPU", "d-m", "middle")
    d.text(right[0], base, "mode hardware", "d-b", "middle")
    d.text(right[0], base + 19, "only changes go to the CPU", "d-m", "middle")
    return d


def lab() -> Drawing:
    d = Drawing("A real switch in a virtual ring",
                "A Linux computer with two network ports. In it two virtual nodes, B and C. Two cables connect its ports with the two "
                "ring ports of a real switch, so the three of them are a ring.")
    d.glass(-10, -10, 0, 270, 150, 74)
    d.switch(12, 40, 0, 86, 62, 24, 0)
    d.on_top(55, 76, 24, "node B", "d-f d-nos-i")
    d.switch(150, 40, 0, 86, 62, 24, 0)
    d.on_top(193, 76, 24, "node C", "d-f d-nos-i")
    d.cable([(98, 70, 10), (150, 70, 10)])
    d.on_top(124, 60, 10, "udp", "d-f d-muted")
    ports = d.switch(20, 290, 0, 210, 90, 30, 0)
    del ports
    for x in (55, 193):
        d.cable([(x, 102, 10), (x, 290, 14)])
        d.frames([(x, 102, 10), (x, 290, 14)], "ok", "d-back" if x > 100 else "")
    d.box(20, 290, 0, 210, 90, 30, "nos")
    d.chip(92, 306, 30, 66, 52, 9, "ASIC")
    d.on_left(32, 380, 9, "your switch", "d-n d-nos-i")
    d.callout((260, 20, 60), (project(260, 20, 60)[0] + 60, project(260, 20, 60)[1] - 20),
              ["Linux PC or VM", "`erps-node, twice"])
    d.callout((193, 200, 12), (project(193, 200, 12)[0] + 92, project(193, 200, 12)[1] + 22), ["Two cables", "`eth1 and eth2"])
    return d


def linux() -> Drawing:
    d = Drawing("ERPS on a Linux bridge",
                "A bridge of the Linux kernel with the ring ports eth1 and eth2. Above it the daemon erpsd, which receives R-APS from "
                "both ports, and opens and blocks them by adding and removing VLANs. The program erpsctl sends it commands.")
    d.box(0, 0, 0, 270, 150, 22, "nos", shadow=5)
    d.on_left(12, 150, 6, "bridge br0", "d-n d-nos-i")
    for y, name in ((18, "eth1"), (92, "eth2")):
        d.box(150, y, 22, 60, 40, 12, "chip")
        d.on_top(180, y + 25, 34, name, "d-f d-chip-i")
    for y in (38, 112):
        d.cable([(270, y, 11), (352, y, 4)])
        d.frames([(270, y, 11), (352, y, 4)], "ok", "d-back" if y > 50 else "")
    d.box(40, 24, 120, 130, 96, 30, "lib", shadow=0)
    d.on_left(50, 120, 130, "erpsd", "d-n d-lib-i")
    d.line([project(76, 120, 120), project(76, 120, 22)], "d-thin d-dash")
    d.line([project(118, 120, 120), project(118, 120, 22)], "d-thin d-dash")
    d.box(-130, 48, 124, 84, 46, 20, "nos")
    d.on_left(-124, 94, 130, "erpsctl", "d-f d-nos-i")
    d.line([project(-46, 71, 134), project(40, 71, 134)], "d-thin d-dash")
    d.callout((170, 60, 136), (project(170, 60, 136)[0] + 70, project(170, 60, 136)[1] - 6),
              ["The daemon", "receives and sends R-APS,", "adds and removes VLANs"])
    d.callout((300, 38, 10), (project(300, 38, 10)[0] + 60, project(300, 38, 10)[1] - 36), ["The ring", "goes on at both ports"])
    return d


def layers() -> Drawing:
    d = Drawing("The layers of the source",
                "From top to bottom: your NOS and erpsctl; the runtime with commands and continuity check in src/rt, src/cli and "
                "src/cc; the protocol in src/core; the table erps_platform_t; and the platforms, among them yours. Everything "
                "that depends on the operating system is behind the macros of erps_port.h.")
    w, deep, gap = 250, 150, 76
    z = [i * gap for i in range(5)]
    d.box(0, 0, z[0], w, deep, 24, "nos", shadow=5)
    d.on_left(12, deep, z[0] + 7, "platforms", "d-n d-nos-i")
    d.box(0, 0, z[1], w, deep, 14, "you", shadow=5)
    d.on_left(12, deep, z[1] + 3, "erps_platform_t", "d-f d-you-i")
    d.box(0, 0, z[2], w, deep, 24, "lib", shadow=5)
    d.on_left(12, deep, z[2] + 7, "protocol", "d-n d-lib-i")
    d.box(0, 0, z[3], w, deep, 24, "lib", shadow=5)
    d.on_left(12, deep, z[3] + 7, "runtime", "d-n d-lib-i")
    d.box(0, 0, z[4], w, deep, 24, "nos", shadow=5)
    d.on_left(12, deep, z[4] + 7, "your NOS, erpsctl", "d-n d-nos-i")
    right = project(w, 0)[0] + 34
    for i, texts in enumerate((["Platforms", "`src/platform/  examples/nos/", "Linux bridges, simulated switch, yours"],
                               ["One table of functions", "tx, set_port_state, flush_fdb, cc_create, ..."],
                               ["`src/core/", "one erps_t for each ring: no OS, no clock"],
                               ["`src/rt/  src/cli/  src/cc/", "inbox, rings, retries, log, self-test,", "commands, CCM codec and software MEP"],
                               ["Callers", "`erps_rt.h, from any thread or the socket"])):
        half = (24, 14, 24, 24, 24)[i] / 2
        d.callout((w, 30, z[i] + half), (right, project(w, 30, z[i] + half)[1] - 4), texts)
    return d


# ---- flat ones ---------------------------------------------------------------------------------------------------------------

def timeline() -> Drawing:
    d = Drawing("A failure, step by step",
                "At 0 milliseconds a cable goes dead without a link-down event. After 3.5 intervals of 10 milliseconds without CCM the "
                "node reports a loss. It blocks its port, waits until the switch confirms that, and sends R-APS with signal fail. The "
                "owner opens the ring protection link, all nodes forget their addresses, and traffic goes the other way.")

    def x(ms):
        return 40 + ms * 15.6

    top, base = 60, 150
    d.text(x(0) - 24, top - 26, "your traffic", "d-m")
    d.rect(x(0) - 24, top - 14, 24, 26, "d-ok", 0)
    d.rect(x(0), top - 14, x(35.7) - x(0), 26, "d-fail", 0)
    d.rect(x(35.7), top - 14, x(42.5) - x(35.7), 26, "d-ok", 0)
    d.text(x(17.5), top + 4, "lost", "d-f d-paper", "middle")
    d.text(x(39.1), top + 4, "other way", "d-f d-paper", "middle")
    d.arrow([(x(0) - 24, base), (x(42.8), base)])
    for ms in range(0, 41, 10):
        d.line([(x(ms), base - 5), (x(ms), base + 5)], "d-thin")
        d.text(x(ms), base + 22, f"{ms} ms", "d-m", "middle")
    for ms in (0, 10, 20, 30):
        d.text(x(ms) + (6 if ms == 0 else 0), base - 14, "last CCM" if ms == 0 else "no CCM", "d-m", "start" if ms == 0 else "middle")
        d.circle(x(ms), base, 5, "d-ok" if ms == 0 else "d-fail")
    d.circle(x(35), base, 5, "d-block")
    d.line([(x(35), base + 5), (x(35), base + 46)], "d-thin")
    cards = [("Loss", "3.5 intervals"), ("Block", "the dead port"), ("Confirmed", "by the switch"), ("R-APS(SF)", "to both sides"),
             ("Open", "the RPL"), ("Flush", "addresses")]
    width, space, y = 98, 18, base + 64
    left = x(35) - (len(cards) * (width + space) - space) + 105
    for i, card in enumerate(cards):
        d.card(left + i * (width + space), y, width, 50, list(card))
        if i:
            d.arrow([(left + i * (width + space) - space + 1, y + 25), (left + i * (width + space) - 1, y + 25)])
    d.text(left + 3 * (width + space) - space / 2, y + 76, "less than a millisecond in liberps, plus the time that your switch needs", "d-m", "middle")
    return d


def order() -> Drawing:
    d = Drawing("Block, confirm, open",
                "First the library blocks the failed port. Only when the switch has confirmed this, it tells the other nodes, and only "
                "then the blocked link opens. If the switch refuses, nothing opens, and the block is tried again every 100 milliseconds.")
    d.card(0, 0, 176, 66, ["1. Block", "`set_port_state()", "for the failed port"])
    d.card(226, 0, 176, 66, ["2. Confirm", "your function returns 0:", "the hardware has done it"])
    d.card(452, 0, 176, 66, ["3. Tell and open", "R-APS(SF) leaves;", "the other link opens"])
    d.arrow([(177, 33), (225, 33)])
    d.arrow([(403, 33), (451, 33)])
    d.arrow([(314, 67), (314, 118), (88, 118), (88, 68)])
    d.text(201, 112, "error: again after 100 ms", "d-m", "middle")
    return d


def states() -> Drawing:
    d = Drawing("The states of a ring",
                "Idle: no failure, the ring protection link is blocked. Protection: a link has failed. Manual switch and forced switch: an "
                "operator has blocked a port. Pending: the cause is gone, and the ring waits before it goes back to idle.")
    spot = {"Idle": (0, 110), "Protection": (270, 0), "Manual switch": (270, 110), "Forced switch": (270, 220), "Pending": (560, 110)}
    below = {"Idle": "the RPL is blocked", "Protection": "a link has failed", "Manual switch": "by the operator",
             "Forced switch": "by the operator, comes first", "Pending": "waiting before the return"}
    w, h = 176, 56
    for name, (x, y) in spot.items():
        d.card(x, y, w, h, [name, below[name]])
    d.arrow([(w, 124), (232, 28), (269, 28)])
    d.text(186, 62, "signal fail", "d-m", "end")
    d.arrow([(w + 1, 138), (269, 138)])
    d.text(222, 131, "manual", "d-m", "middle")
    d.arrow([(w, 152), (232, 248), (269, 248)])
    d.text(186, 224, "forced", "d-m", "end")
    d.arrow([(447, 28), (500, 28), (559, 124)])
    d.text(548, 62, "link is back", "d-m")
    d.arrow([(447, 138), (559, 138)])
    d.text(503, 131, "clear", "d-m", "middle")
    d.arrow([(447, 248), (500, 248), (559, 152)])
    d.text(548, 224, "clear", "d-m")
    d.arrow([(648, 167), (648, 312), (88, 312), (88, 167)])
    d.text(368, 305, "wait to restore or wait to block is over, or clear", "d-m", "middle")
    return d


def inbox() -> Drawing:
    d = Drawing("How events reach the ERPS thread",
                "Calls from other threads leave something behind one short mutex and go on: frames in a queue, link and continuity check "
                "events as the present state, commands as a waiting call. The ERPS thread takes them in the order of their time.")
    rows = [("R-APS", "`erps_rt_rx", "queue of fixed size", "full: dropped and counted"),
            ("Link, signal fail", "`erps_rt_link  erps_rt_sf", "present state of each port", "and if it was down in between"),
            ("CCM events of the ASIC", "`erps_rt_cc_event", "present state of each session", "and the same"),
            ("CCM frames", "`erps_rt_rx", "looked at where they arrive", "only a change goes on"),
            ("Commands", "`erps_rt_exec, ...", "list of waiting calls", "the caller sleeps until it is done")]
    d.text(110, -12, "any thread", "d-m", "middle")
    d.text(395, -12, "behind one short mutex", "d-m", "middle")
    d.text(660, -12, "one at a time, no lock held", "d-m", "middle")
    for i, (name, call, where, what) in enumerate(rows):
        y = i * 62
        d.card(0, y, 220, 50, [name, call])
        d.card(268, y, 254, 50, [where, what])
        d.arrow([(221, y + 25), (267, y + 25)])
        d.line([(523, y + 25), (546, y + 25)], "d-arrow")
    d.line([(546, 25), (546, 4 * 62 + 25)], "d-arrow")
    d.arrow([(546, 149), (569, 149)])
    d.rect(570, 0, 180, 4 * 62 + 50, "d-card d-l-link", 8)
    for i, text in enumerate(("ERPS thread", "read the clock", "states, frames, timers,", "in the order of their time", "waiting calls",
                              "your platform functions", "wait")):
        d.text(660, 60 + i * 34 - (16 if i == 3 else 0) - (12 if i > 3 else 0), text, "d-b" if i == 0 else "d-t", "middle")
    return d


def core() -> Drawing:
    d = Drawing("The way of an R-APS message through the core",
                "A frame is checked: VLAN, EtherType, address, level. It can be forwarded in software. Then the validity check. Valid messages "
                "go to the flush logic, and unless they come from this node or the guard timer runs, to the priority logic, together "
                "with the local signal fail and commands. The top request goes through Table 10-2, which blocks and opens ports, "
                "sends R-APS, starts timers and flushes.")
    d.card(0, 0, 180, 50, ["`erps_rx_frame()", "VLAN, EtherType, address"])
    d.card(222, 0, 160, 50, ["Level", "not below the ring MEL"])
    d.card(424, 0, 180, 50, ["Validity check", "ring ID, opcode, request"])
    d.card(222, 92, 160, 50, ["Forward it", "if the library has to"])
    d.card(424, 92, 180, 50, ["Own node? Guard?", "then it is not used"])
    d.card(646, 92, 160, 50, ["Flush logic", "(node ID, BPR) pairs"])
    d.arrow([(181, 25), (221, 25)])
    d.arrow([(383, 25), (423, 25)])
    d.arrow([(302, 51), (302, 91)])
    d.arrow([(514, 51), (514, 91)])
    d.arrow([(605, 25), (726, 25), (726, 91)])
    d.card(0, 184, 180, 50, ["Signal fail", "hold-off timer"])
    d.card(0, 252, 180, 50, ["`erps_command()", "compatibility filter"])
    d.card(646, 218, 160, 50, ["WTR, WTB", "running, expired"])
    d.rect(332, 184, 260, 118, "d-card d-l-link", 8)
    d.text(462, 232, "Priority logic", "d-b", "middle")
    d.text(462, 252, "Table 10-1: one top request", "d-m", "middle")
    d.arrow([(181, 209), (331, 209)])
    d.arrow([(181, 277), (331, 277)])
    d.arrow([(514, 143), (514, 183)])
    d.arrow([(645, 243), (593, 243)])
    d.rect(332, 344, 260, 62, "d-card d-l-link", 8)
    d.text(462, 372, "Request processing", "d-b", "middle")
    d.text(462, 391, "Table 10-2: one row", "d-m", "middle")
    d.arrow([(462, 303), (462, 343)])
    for i, (name, call) in enumerate((("Ports", "`set_port_state"), ("Messages", "`tx"), ("Timers", "WTR, WTB, guard"), ("Flush", "`flush_fdb"))):
        x = 60 + i * 206
        d.card(x, 462, 180, 50, [name, call])
        d.arrow([(462, 407), (462, 434), (x + 90, 434), (x + 90, 461)] if abs(x + 90 - 462) > 1 else [(462, 407), (462, 461)])
    d.arrow([(807, 117), (846, 117), (846, 440), (786, 440), (786, 461)])
    return d


ALL = {
    "ring": lambda: ring(True), "pieces": pieces, "events": events, "three": three, "run-modes": run_modes, "self-test": self_test, "ccm": ccm, "lab": lab,
    "linux": linux, "layers": layers, "timeline": timeline, "order": order, "states": states, "inbox": inbox, "core": core,
}

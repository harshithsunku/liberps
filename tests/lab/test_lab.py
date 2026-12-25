#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors
# SPDX-License-Identifier: Apache-2.0
"""Rings of real processes (tools/erps-lab): what breaks, how long is traffic interrupted, is there ever a loop?

  test_lab.py <erps-node> [name]...      all scenarios, or those with these names, side by side
"""
import concurrent.futures
import importlib.machinery
import importlib.util
import os
import pathlib
import random
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import time
import traceback

sys.dont_write_bytecode = True
ROOT = pathlib.Path(__file__).resolve().parents[2]
loader = importlib.machinery.SourceFileLoader("erps_lab", str(ROOT / "tools" / "erps-lab"))
erps_lab = importlib.util.module_from_spec(importlib.util.spec_from_loader("erps_lab", loader))
loader.exec_module(erps_lab)

# Longest interruption that we accept, in ms. The standard asks for 50 ms, on hardware. Here all nodes and other tests
# share a few CPUs, so this only finds what is really wrong; the report has the measured values.
LIMIT_MS = 400
# Frames that were on their way while the blocked port moved may come twice. In a loop it would be thousands.
FEW = 20
# CCM come every 10 ms, and a pause of 25 ms can be a loss. If a node did not run for so long, because the computer had
# other work, then a scenario that has failed tells nothing: it is repeated.
STANDSTILL_US = 20_000
TRIES = 4


class Scenario:
    def __init__(self, name, lab, program):
        self.name, self.lab, self.program, self.notes = name, lab, program, []
        self.busy = 0  # us; only of the scenario that has no ring

    def interruption(self, what, senders, fault, dead=()):
        """Send traffic, break something, and measure at all nodes."""
        lab = self.lab
        lab.traffic_start(senders)
        time.sleep(0.2)
        fault()
        time.sleep(0.8)
        lab.traffic_stop(senders)
        traffic, worst = lab.traffic(), 0
        for a in senders:
            for b in range(1, lab.size + 1):
                if a == b or b in dead:
                    continue
                t = traffic.get((a, b))
                assert t and t["received"], f"{what}: nothing from node {a} has arrived at node {b}"
                assert t["received"] > 500, f"{what}: node {a} to {b}: only {t['received']} frames"
                assert t["last_us"] < 300_000, f"{what}: node {a} to {b}: no traffic at the end"
                assert t["longest_lost"] <= LIMIT_MS, f"{what}: node {a} to {b}: {t['longest_lost']} frames lost"
                assert t["duplicates"] <= FEW, f"{what}: node {a} to {b}: {t['duplicates']} frames came twice"
                worst = max(worst, t["longest_lost"])
        self.notes.append(f"{what} {worst} ms")

    def idle(self, what):
        self.lab.wait(self.lab.idle, 15, what)

    def switched(self, what):
        self.lab.wait(lambda: all(r is None or r["state"] == "Protection" for r in self.lab.rings()), 5, what)


def cables(s):
    """Pull out each cable, and put it in again."""
    s.idle("start")
    for link in range(1, s.lab.size + 1):
        s.interruption(f"cut {link}", [1, 3], lambda link=link: s.lab.cut(link))
        s.switched(f"cut {link}")
        s.interruption(f"heal {link}", [1, 3], lambda link=link: s.lab.heal(link))
        s.idle(f"heal {link}")


def silent(s):
    """The link stays up, only the continuity check can notice: in both directions and in one."""
    s.idle("start")
    for what, sender in (("both ways", None), ("one way", 2), ("other way", 3)):
        s.interruption(what, [1, 3], lambda sender=sender: s.lab.cut(2, silent=True, sender=sender))
        s.switched(what)
        s.lab.heal()
        s.idle(f"healed after {what}")


def power(s):
    """A node loses its power and comes back; also the owner."""
    s.idle("start")
    for i in (2, s.lab.size):
        senders = [1, 3]
        s.interruption(f"node {i} off", senders, lambda i=i: s.lab.kill(i), dead=(i,))
        s.switched(f"node {i} off")
        s.lab.boot(i)
        s.idle(f"node {i} on")


def operator(s):
    """Forced and manual switch."""
    s.idle("start")
    node = s.lab.node(2)
    s.interruption("forced switch", [1, 3], lambda: node.ctl("erps ring R1 force-switch port 1"))
    s.lab.wait(lambda: s.lab.rings()[1]["ports"][1]["blocked"], 2, "forced switch")
    node.ctl("erps ring R1 clear")
    s.idle("cleared")
    s.interruption("manual switch", [1, 3], lambda: node.ctl("erps ring R1 manual-switch port 0"))
    s.lab.wait(lambda: s.lab.rings()[1]["ports"][0]["blocked"], 2, "manual switch")
    node.ctl("erps ring R1 clear")
    s.idle("cleared again")


def bad_asic(s):
    """The ASIC loses events, delivers them twice, or late, or does not answer."""
    s.idle("start")
    for i in range(1, s.lab.size + 1):
        s.lab.node(i).ctl("node asic twice on")
        s.lab.node(i).ctl("node asic delay 30")
    s.interruption("late and double events", [1, 3], lambda: s.lab.cut(2, silent=True))
    s.lab.heal()
    s.idle("healed")
    for i in range(1, s.lab.size + 1):
        s.lab.node(i).ctl("node asic delay 0")
        s.lab.node(i).ctl("node asic lose 1000")
    s.lab.cut(2, silent=True)
    s.switched("the runtime asks when events are lost")
    s.lab.heal()
    s.idle("healed without events")
    for i in range(1, s.lab.size + 1):
        s.lab.node(i).ctl("node asic lose 0")
        s.lab.node(i).ctl("node asic mute on")
    s.interruption("no answers", [1, 3], lambda: s.lab.cut(2, silent=True))
    s.lab.heal()
    s.idle("healed without answers")


def paused(s):
    """A node does not run for 60 ms, longer than the time after which CCM are missing. The CCM of that time are waiting
    when it goes on: it must not think that its neighbours were silent (they rightly think so of it)."""
    s.idle("start")
    for i in (1, 2):  # one has a chip, the other uses software
        node, pid = s.lab.node(i), s.lab.pid(i)
        def failures(node=node):
            return sum(session["failures"] for session in node.json("show erps ring R1 continuity-check"))
        before = failures()
        for _ in range(10):
            os.kill(pid, signal.SIGSTOP)
            time.sleep(0.06)
            os.kill(pid, signal.SIGCONT)
            time.sleep(0.1)
        assert failures() == before, f"node {i} has seen {failures() - before} failures that were none"
    assert standstill(s.lab) >= 50_000, "the nodes do not notice that they did not run"
    s.idle("the end")


def counting(s):
    """The report shows what is missing at the end, and where nothing arrives. A node that starts again is no loop."""
    lab = s.lab
    s.idle("start")
    lab.traffic_start([2])
    time.sleep(0.3)
    lab.kill(2)
    lab.boot(2)
    s.idle("node 2 again")
    lab.node(2).ctl("node traffic vlan 10 interval 1")
    time.sleep(0.3)
    lab.traffic_stop([2])
    twice = max(t["duplicates"] for (a, _), t in lab.traffic().items() if a == 2)
    assert twice <= FEW, f"{twice} frames of node 2 came twice, but it has only started again"

    lab.traffic_start([1])
    time.sleep(0.3)
    lab.cut(1, silent=True)
    lab.cut(lab.size, silent=True)
    time.sleep(0.3)
    lab.traffic_stop([1])
    report = erps_lab.report(lab.traffic())
    missing = [int(n) for n in re.findall(r"node 1 to \d: .*, and (\d+) more at the beginning or end", report)]
    assert len(missing) == lab.size - 1 and min(missing) > 100, f"what is missing at the end is not in the report:\n{report}"

    lab.traffic_start([1])
    time.sleep(0.1)
    lab.traffic_stop([1])
    report = erps_lab.report(lab.traffic())
    assert len(re.findall(r"node 1 to \d: nothing of \d+ frames", report)) == lab.size - 1, report


def big(s):
    """16 nodes."""
    s.idle("start")
    s.interruption("cut 8", [1, 9], lambda: s.lab.cut(8))
    s.switched("cut 8")
    s.lab.heal()
    s.idle("heal 8")
    s.interruption("silent cut 5", [1, 9], lambda: s.lab.cut(5, silent=True))
    s.switched("silent cut 5")
    s.lab.heal()
    s.idle("heal 5")


def self_test(s):
    """One node with a cable between its two ports: --self-test, in software and with the simulated chip."""
    for asic in ([], ["--asic"]):
        for _ in range(20):
            port = random.randrange(10000, 32000)
            command = [s.program, f"p0=udp:{port}:{port + 1}", f"p1=udp:{port + 1}:{port}", *asic,
                       "--self-test", "p0,p1,100,10,100ms"]
            done = subprocess.run(command, capture_output=True, text=True, timeout=60, check=False)
            if "Address already in use" not in done.stderr:
                break
        text = done.stdout + done.stderr
        s.busy = max([1000 * int(t) for t in re.findall(r"held up for up to (\d+) ms", text)], default=0)
        assert done.returncode == 0 and "FAIL" not in text and "Sanitizer" not in text, text
        assert ("ccm hardware loss is noticed" in done.stdout) == bool(asic), text
    s.notes.append("software, simulated chip")


SCENARIOS = {
    "self-test": (self_test, None),
    "cables": (cables, {}),
    "cables-hw-raps": (cables, {"hw_raps": True}),
    "silent-software": (silent, {"cc": "software"}),
    "silent-hardware": (silent, {"cc": "hardware"}),
    "silent-mixed": (silent, {"cc": "mixed"}),
    "power": (power, {}),
    "power-mixed": (power, {"cc": "mixed"}),
    "operator": (operator, {"cc": "mixed"}),
    "paused": (paused, {"cc": "mixed"}),
    "bad-asic": (bad_asic, {"cc": "hardware"}),
    "counting": (counting, {}),
    "big": (big, {"nodes": 16, "cc": "mixed"}),
}


def histories(lab):
    """What has happened at up to four nodes that are not in Idle."""
    running = [node for node in lab.nodes if lab.pid(node.number)]
    odd = [node for node in running if node.ring()["state"] != "Idle"][:4]
    return "".join(f"\n--- node {n.number}: show erps ring R1 detail ---\n{n.ctl('show erps ring R1 detail')}" for n in odd)


def standstill(lab):
    """The longest time in us for which a node that is running now was not scheduled."""
    longest = 0
    for node in lab.nodes:
        if lab.pid(node.number):
            of_node = node.json("show node")
            longest = max(longest, node.json("show erps runtime")["late_max_us"], of_node["late_max_us"],
                          of_node.get("asic", {}).get("late_max_us", 0))
    return longest


def run(name, program):
    """Returns the notes, and what went wrong or None."""
    for left in range(TRIES - 1, -1, -1):
        notes, error, busy = attempt(name, program)
        if not error or not left or busy < STANDSTILL_US:
            return name, notes, error
        print(f"once more: {name}: the computer let a node stand still for {busy / 1000:.0f} ms", flush=True)
    raise AssertionError


def attempt(name, program):
    function, options = SCENARIOS[name]
    directory = pathlib.Path(tempfile.mkdtemp(prefix="erps-lab-"))
    lab = erps_lab.Lab(directory)
    s, error = Scenario(name, lab, program), None
    try:
        if options is not None:
            lab.start(program=program, **options)
        function(s)
    except (AssertionError, erps_lab.LabError) as e:
        error = str(e)
    except Exception:  # pylint: disable=broad-except  # a mistake in the test: the others go on
        error = traceback.format_exc()
    busy = s.busy
    try:
        if error and lab.info:
            busy = standstill(lab)
            error += histories(lab)
    except Exception as e:  # pylint: disable=broad-except  # the nodes must be stopped in any case
        error = f"{error}\n{e}"
    try:
        if lab.info:
            lab.stop()
    except erps_lab.LabError as e:
        error = f"{error or ''}\n{e}"
    logs = {p.name: p.read_text(errors="replace") for p in sorted(directory.glob("*.log"))}
    for log, text in logs.items():
        if any(word in text for word in ("Sanitizer", "runtime error:", "there may be a loop", "is there a loop?")):
            error = f"{error or ''}\n{log}:\n{text}"
    if error:
        error += "".join(f"\n--- {log} (end) ---\n" + "\n".join(text.splitlines()[-8:]) for log, text in logs.items())
    shutil.rmtree(directory)
    return s.notes, error, busy


def main():
    program, names = sys.argv[1], sys.argv[2:] or list(SCENARIOS)
    failed = 0
    with concurrent.futures.ThreadPoolExecutor(len(names)) as pool:
        jobs = [pool.submit(run, name, program) for name in names]
        for job in concurrent.futures.as_completed(jobs):
            name, notes, error = job.result()
            print(f"{'FAIL' if error else 'PASS'}: {name}: {'; '.join(notes)}", flush=True)
            if error:
                print(error)
                failed += 1
    print(f"lab: {len(names) - failed} of {len(names)} scenarios passed")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())

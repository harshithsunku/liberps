# liberps — Ethernet ring protection (ITU-T G.8032) for any NOS

[![CI](https://github.com/harshithsunku/liberps/actions/workflows/ci.yml/badge.svg)](https://github.com/harshithsunku/liberps/actions/workflows/ci.yml)
[![Docs](https://img.shields.io/badge/docs-harshithsunku.github.io%2Fliberps-2d5f88?style=flat-square)](https://harshithsunku.github.io/liberps/)
[![License](https://img.shields.io/badge/license-Apache--2.0-2d5f88?style=flat-square)](LICENSE)
[![C11](https://img.shields.io/badge/C11%20%2F%20C%2B%2B17-no%20dependencies-b86e00?style=flat-square)](#what-you-get)

A ring of switches needs one blocked link, or frames circulate for ever. When another link fails, the blocked one must open within
milliseconds, and never before the failed one is out of use. ERPS, ITU-T G.8032/Y.1344 (03/2020), is the protocol for that. liberps
implements it for a **single ring**, complete with everything a network operating system needs around it: threads, timers, link
supervision, commands and debug output.

![A ring of seven switches: a cable breaks, and the frames go the other way round](docs/assets/draw/ring.svg)

You write three functions for your switch and choose who runs the library. The rest is there.

```c
#include <erps/erps_rt.h>

static const erps_platform_t nos = {
    .abi = ERPS_PLATFORM_ABI,
    .tx = nos_tx,                          /* send a frame out of a port        */
    .set_port_state = nos_set_port_state,  /* block or open the VLANs of a ring */
    .flush_fdb = nos_flush_fdb,            /* forget learned MAC addresses      */
};

erps_rt_t *rt;
erps_rt_create(&nos, my_ctx, NULL, &rt);
erps_rt_start(rt);                         /* ERPS now runs in a thread of its own */

/* from any thread, when it happens: */
erps_rt_rx(rt, port, frame, len);          /* R-APS and CCM that your ASIC trapped */
erps_rt_link(rt, port, up);
erps_rt_exec(rt, "show erps", print, session);
```

**[Integrate it in 7 steps →](docs/SEVEN-STEPS.md)** · [Documentation site](https://harshithsunku.github.io/liberps/) ·
[Commands](docs/COMMANDS.md) · [CCM in the ASIC](docs/OFFLOAD.md) · [Simulator and hardware lab](docs/HARDWARE-LAB.md)

## See it work

Four switches as four processes on your Linux PC. No root, no hardware:

```
$ make
$ tools/erps-lab start 4 --cc hardware     # or software: CCM by the library
$ tools/erps-lab status
node 1   Idle           w: blocked                          e: open
node 2   Idle           w: open                             e: open
node 3   Idle           w: open                             e: open
node 4   Idle           w: open                             e: blocked
$ tools/erps-lab traffic 3 --from 2 & sleep 1; tools/erps-lab cut 2 --silent; wait
node 2 to 3: received 2970, lost 30, twice 0, longest interruption 30 frames, 31.1 ms
```

Link 2 lost every frame while both of its ends still showed "up". The continuity check noticed after 3.5 intervals of 10 ms, and
the ring opened its other way.

## What you get

![The pieces: your NOS, the library, your table of functions, your switch](docs/assets/draw/pieces.svg)

**Runs the way your NOS works.** The same table of functions, four ways to run it:

| You want | Call |
|---|---|
| a thread in your process | `erps_rt_start()` |
| your own task or thread | `erps_rt_run()` |
| your event loop, no thread | `erps_rt_process()`, with a file descriptor or a deadline to wait for |
| a separate process | `int main(int c, char **v) { return erps_main(c, v, &nos, ctx); }` with options, configuration file, control socket, clean stop |

**Watches the links, in software or in hardware.** Both ends of a ring link send each other CCM (Y.1731, 802.1ag). One setting for
each ring says who does it: the library, or the ASIC (send and detect loss, with events to the CPU), or the ASIC if it can. The ring
reacts in the same way. [OFFLOAD.md](docs/OFFLOAD.md) shows how to map this to the SDK of your chip.

**Easy to adapt.** Threads, locks, clock, memory, log and assertions are macros in one header,
[erps_port.h](include/erps/erps_port.h). Keep your version of it outside of this repository. The bodies may be C++, since the library
compiles as C++17 too. It fits into one source file if you like (`make amalgamation`), and there is CMake and pkg-config.

**Commands for your CLI.** Configuration, show and debug commands as text lines, with JSON output and a saved configuration that is
again a list of commands:

```
erps ring R1 port0 eth1 port1 eth2 ring-id 1 raps-vid 100 protected-vlans 10-20
erps ring R1 role owner rpl-port 1
erps ring R1 continuity-check port 0 meg-id icc LINK12 mep 1 peer 2
erps ring R1 continuity-check port 1 meg-id icc LINK41 mep 2 peer 1
erps ring R1 continuity-check mode auto interval 10ms
erps ring R1 enable
erps ring R1 force-switch port 0
show erps ring R1 detail json
show erps tech-support
debug erps ring R1 fsm
```

**The whole protocol, for one ring.** All 71 rows of the state table, literally, with their numbers in the code and in the log.
Owner, neighbour and ordinary nodes; revertive or not; forced and manual switch; all timers; the flush logic; FOP alarms; version 1
nodes in the same ring; many rings on the same ports. Not included: sub-rings and interconnected rings.

**Safe when things go wrong.** No port opens before the hardware has confirmed that the other one is blocked. What the hardware refuses is
tried again. A lost SDK event is noticed by asking again. A busy CPU does not look like a broken link.

**Small.** No dependencies. About 160 KB of code and 140 KB of memory on a 64-bit CPU; 130 KB and 10 KB with small settings, and 15 KB for each
ring. To receive an R-APS that says nothing new takes about 30 ns.

## On Linux

`erpsd` runs the protocol on Linux bridges, `erpsctl` sends it commands. The kernel can be its "ASIC": Linux sends and checks CCM by
itself. See [LINUX.md](docs/LINUX.md).

```bash
sudo make install
sudo erpsd -c /etc/erpsd.conf         # the file is a list of commands; systemd unit included
erpsctl show erps
```

## With real switches

Connect a Linux PC or VM to a switch with two cables. `erps-node` is then one node of the ring, with raw frames on the network
interfaces. `erps-hwtest` tests a switch of any make from outside: does it block, open, flush, send the right R-APS, in how many
milliseconds? See [HARDWARE-LAB.md](docs/HARDWARE-LAB.md).

## Quality

| | |
|---|---|
| **Tests** | more than 290 unit tests, 25 scenarios from the Recommendation, 300,000 random rings with failing links, nodes and hardware: never a loop |
| **Compilers and CPUs** | gcc and clang, C11 and C++17; x86-64, 32-bit and 64-bit ARM, PowerPC and s390x (big endian) |
| **Analysis** | AddressSanitizer, UndefinedBehaviorSanitizer, ThreadSanitizer, six fuzzers, gcc `-fanalyzer`, clang-tidy, cppcheck: no findings |
| **Coverage** | core 96 %, continuity check 98 %, runtime 97 %, commands 98 % of the lines |
| **Real systems** | Linux bridges, and the CCM of the Linux kernel at the other end. Not yet a switch ASIC: test yours with `--self-test` |

`make check` runs the most important part; [TESTING.md](docs/TESTING.md) lists everything, with what the tests and reviews have found.

## Documentation

| Document | For |
|---|---|
| [SEVEN-STEPS.md](docs/SEVEN-STEPS.md) | the shortest way into your NOS, step by step |
| [INTEGRATION.md](docs/INTEGRATION.md) | the reference for an integration: every choice, rule and exception |
| [OFFLOAD.md](docs/OFFLOAD.md) | continuity check in the ASIC |
| [HARDWARE-LAB.md](docs/HARDWARE-LAB.md) | virtual rings, and tests of real switches |
| [COMMANDS.md](docs/COMMANDS.md) | every command |
| [LINUX.md](docs/LINUX.md) | `erpsd` and `erpsctl` |
| [API.md](docs/API.md) | the headers; the protocol core alone; changes since 0.1 |
| [DESIGN.md](docs/DESIGN.md) | how it is built, and why |
| [CONFORMANCE.md](docs/CONFORMANCE.md) | each clause of G.8032: code, tests, interpretation |
| [TESTING.md](docs/TESTING.md) | all checks, findings, how to repeat a failure |

The [examples](examples/) are small programs: [examples/nos/](examples/nos/) connects the library to an imaginary switch SDK in all
run modes and is written to be copied.

## The source

```
include/erps/        erps_rt.h runtime · erps_cc.h continuity check · erps_port.h macros to adapt · erps.h protocol core
src/core/            the protocol: fsm.c is Table 10-2. No I/O, no clock, no threads
src/cc/              CCM frames and the state of a MEP
src/rt/  src/cli/    thread, queues, rings, commands
src/platform/        linux/ bridges · node/ simulated switch · sim/ ring simulator
apps/  tools/        erpsd, erpsctl, erps-node, erps-sim · erps-lab, amalgamation
tests/               see TESTING.md
```

## Contribute

[CONTRIBUTING.md](CONTRIBUTING.md) shows how to build, test and extend liberps. [SECURITY.md](SECURITY.md) says how to report a
fault that others could exploit, and what the protocol itself cannot protect against. [CHANGELOG.md](CHANGELOG.md) has the
versions.

## License

Copyright 2026 harshithsunku and liberps contributors. [Apache-2.0](LICENSE): use it in open and in closed products, change it,
ship it; keep the license and the copyright lines with it. It includes a patent license from everyone who contributes.
Each file says who owns it and which license it has ([REUSE](https://reuse.software)).

ITU-T G.8032 is © ITU. This repository contains original notes about it, never the text of the Recommendation.

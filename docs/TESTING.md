# How liberps is tested

A ring protocol can go wrong in many ways: a row of the state table copied wrong, a race that nobody thought of, a switch chip
that refuses a command, a malformed frame, a CPU with another byte order. Each check below looks for a different kind.

Every check is one `make` target and needs no root. The CI of the project runs all of them for each push.

## Checks

| Command | What it proves | Result |
|---|---|---|
| `make test` | More than 290 unit tests and 25 scenarios: every row of Table 10-2 with both branches, timers, priorities, flush logic, runtime, continuity check, commands. Then 300 random rings | pass |
| `make check` | The same with gcc and clang, plain and with AddressSanitizer and UndefinedBehaviorSanitizer; the threads of the runtime under ThreadSanitizer | pass |
| `make check-cxx` | The library compiled as C++17 with g++ and clang++, same tests | pass |
| `make check-cross` | The same tests on PowerPC (32-bit) and s390x (64-bit), both **big endian**, and on 32-bit and 64-bit ARM, under QEMU in Docker | pass |
| `make cov` | Line coverage: core 96 %, continuity check 98 %, runtime 97 %, commands 98 %. Below 95 % (core, continuity check) or 90 % (the others) it fails | pass |
| `make lint` | gcc `-fanalyzer`, clang-tidy (cert, bugprone and others), cppcheck, shellcheck, and `reuse`: every file says who owns it and which license it has. Any finding fails | no findings |
| `make fuzz` | Six libFuzzer targets with sanitizers: both frame decoders, the receive path with failing hardware, the runtime, the commands, the simulator. Each step is checked for loops and broken invariants | no crash |
| `make e2e` | `erpsd` on real Linux bridges in network namespaces: a ring of four; continuity check against the Linux kernel; lost link events; ports that move to another bridge; a mixed ring of `erpsd` and `erps-node` with IP traffic; `erps-hwtest`; `--self-test` | pass |
| `make lab-check` | Rings of up to 16 processes on one computer: cut links, kill nodes, lose CCM in one direction, forced switch. Numbered frames measure how long traffic is interrupted, and find any loop | pass |
| `make check-examples` | Every program in [examples/](../examples) breaks cables in a ring and checks the result | pass |
| `make check-onefile` | The library as one file `liberps.c`, same tests | pass |
| `make check-use` | A small program outside of this repository uses the library as one file, with CMake (subdirectory and installed), with pkg-config, as C++, and with a porting header of its own. The code of the guides compiles, and [Integrate in 7 steps](SEVEN-STEPS.md) is done as it is written, with three simulated switches | pass |
| `make bench` | Prints the cost of the receive, poll and switching paths and the size of the structures | – |

It also runs CodeQL, and more random rings.

## Random rings

The most useful test is `tests/chaos/test_chaos.c`. It makes a ring of 2 to 16 nodes with random roles, timers, delays and frame loss.
Then links and nodes fail and come back, operators type commands, and the switch hardware refuses to block or unblock ports. Two
things must always hold:

- **No loop, at any moment.** This is checked on the state of the simulated hardware, not on what the library believes.
- **When the faults are over, the ring becomes Idle,** and only the ring protection link is blocked. (Rings that lose more than
  10 % of all frames for ever are only checked for loops: there it is a matter of luck how long that takes.)

`make test` runs 300 rings. More of them:

```bash
ERPS_CHAOS_SEEDS=300000 build/cc/test-chaos
```

## One ring, three kinds of continuity check

`tests/unit/test_cc_ring.c` plays the same story of failures in a ring of four switches: with CCM in the library, with CCM in a
simulated switch chip, and with a mix of both. All three rings must do the same things at the same times. The simulated chip has
CCM code of its own, written from the standard, so both also check each other's frames. The Linux kernel is a third, foreign
implementation (`tests/linux/cc.sh`).

## Independent reviews

Two independent AI reviewers from different model families read the code against the Recommendation, without seeing each
other's results. Everything they found was checked and fixed with a regression test, or answered with a reason. For version
0.2, each new part was reviewed by one that had not written it, and at the end the whole library once more.

What the reviews and tests found, by importance:

| Found by | Problem | Now |
|---|---|---|
| Own review | The hardware refused to block a port, and the other port was opened nevertheless: a loop until the next try | A port opens only after the platform has confirmed every block |
| Review of 0.1 | The same fault seen from outside: a port that was not blocked could be reported to the neighbours, and one of them opened its port | New R-APS information waits for the blocks as well |
| Own review | The kernel dropped link events under load, and a failed link stayed "up" for ever | All link states are read again |
| Random rings | Clear at the owner, while another node had a forced switch, left the ring in Pending for ever | Clear is refused there |
| Random rings | Two manual switches at the same moment cancelled each other, and a ring that does not revert stayed in Pending for ever | Clear at the owner is accepted there |
| Rings of processes | Several failures at once: each node with a blocked port kept the owner's message for itself, so the ring needed 5 s for each of them | A message that opens a port is forwarded through it |
| Benchmark | A flood of frames on one port could push the CCM of another port out of the queue: a false failure | CCM are looked at where they arrive, and need no queue |
| Review of 0.2 | A thread was still inside the library while another one destroyed the runtime | Destroying waits for all of them |
| Review of 0.2 | An event of the switch chip that arrived while the library was asking for the state was overwritten by the older answer | The event wins |
| Review of 0.2 | Linux: a protected VLAN that somebody added to a blocked port, or a port moved to another bridge, opened a way around the block | `erpsd` watches both, and blocks again |
| Final review of 0.2 | An R-APS that was cut off was completed with zeros in the queue, and that is a valid message: "no request" | It is dropped and counted, and not completed for the next node either |
| Final review of 0.2 | Linux: two rings with one port in common; the ports of one ring moved to another bridge. The other ring took the port for good and opened its VLANs in the wrong bridge | One port serves rings in one bridge only: the ring that has moved waits, and says for which other ring |
| Final review of 0.2 | Linux: a change of the protected VLANs that failed half way was taken back port by port. For a moment a VLAN could be open on both ports | First all is closed again on both ports, then opened |
| Final review of 0.2 | The self-test said "both ports are blocked" after the switch had refused it | It says that a port may be open |
| Own review | A ring ends while the switch is busy: the last block was tried only once, and nobody repeated it | It is tried several times |
| Final review of 0.2 | A ring gets another port while the switch refuses to block the old one. The ring started with the new port, and the old one stayed open: a loop | The ring ends only when its ports are blocked. This is tried again every 100 ms, and nothing starts before |
| Final review of 0.2 | Linux: exactly 64 link events at once were read, but not acted upon until the next event came | `erpsd` looks whether anything is left, and acts if not |
| Review of 0.2.1 | Linux: a list from the kernel that was not complete looked complete. A port that was missing in it counted as gone, and a change of the protected VLANs that had failed was reported as done | The result at the end of each list is checked |
| Own review | SIGTERM killed a process that had threads before `erps_main()`, and the ports stayed as they were | The stop is always a clean one |
| Test under load | Two rings on the same ports: after a port had moved, one of them watched the old bridge | Both are checked again |
| Test under load | Continuity check in hardware: a healthy ring reported a failure for one second at its start if the platform functions were slow or the CCM interval was 1 s | The start-up wait begins when the session exists, and an answer from before its end is asked for again |
| Review of 0.1 | Proposal: row 71 only for nodes without a role at the ring protection link | Not changed: it leaves two blocks and splits the ring ([interpretation 13](CONFORMANCE.md#interpretations)) |

## Is it easy to connect?

A test for the guide and the headers, not for the code. Two AI agents from different model families each got an imaginary
switch SDK, a small NOS, the library as a binary with its headers, [INTEGRATION.md](INTEGRATION.md) and
[OFFLOAD.md](OFFLOAD.md), but no source code of liberps and no example. The SDK had the traps of real ones: "busy" from time
to time, a default group that forwards, tags removed from frames, 8 sessions for CCM, and no event for the first one. Both
had to connect the library twice, as a thread of the NOS and as a daemon of its own.

Both succeeded without help. Rings of three such switches, with links cut and repaired, passed a check that the two had not
seen: without continuity check, in software, in hardware, and mixed. Where they had to guess or try, the guide now has the
answer.

## What is not proved

These checks can show that no known fault is left, not that there is none. **No switch chip was at hand:** how your chip
behaves, and whether a ring switches in less than 50 ms on it, must be measured on the device. Three tools help:

- `erps_rt_self_test()`, or your daemon with `--self-test`, tests the platform functions with one cable between the two ring ports
  ([INTEGRATION.md](INTEGRATION.md#5-test-it-with-one-cable)).
- `tests/hw/erps-hwtest` tests a switch from outside, with a Linux computer as the rest of the ring
  ([HARDWARE-LAB.md](HARDWARE-LAB.md)).
- `erps-node` is a complete second node for a ring with real switches.

## Reproduce a failure

- **Random rings:** a failure prints its seed. `ERPS_CHAOS_SEED0=<seed> ERPS_CHAOS_SEEDS=1 ERPS_CHAOS_VERBOSE=1 build/cc/test-chaos` plays
  it again with all events.
- **One test:** `build/cc/test-unit <part of the name>`, `-v` for more. For `test-scenario`, `ERPS_TEST_LOG=4` shows all messages and
  `ERPS_TEST_PCAP=file.pcap` writes the frames.
- **Fuzzing:** the input of a crash is saved as `build/fuzz/crash-*`. Start the target with that file: `build/fuzz/fuzz_rx <file>`.
- **On a device:** `show erps tech-support` prints everything at once. `show erps ring <name> history` has the last 128 rows of
  Table 10-2 that were executed, with the reason and the time of each.

## Where the tests are

| Directory | Content |
|---|---|
| `tests/unit/` | `test_fsm`, `test_core`, `test_pdu`, `test_mgr`, `test_audit`, `test_robust`, `test_log`: the core. `test_cc`, `test_cc_ring`, `test_rt_cc`: continuity check. `test_rt`, `test_rt_thread`, `test_rt_contract`, `test_selftest`: runtime. `test_cli`: commands. `test_linux`, `test_lnx_vlans`: Linux |
| `tests/scenario/` | Written from the Recommendation: Appendix III, operator commands, failures of nodes, races |
| `tests/chaos/`, `tests/fuzz/` | Random rings; libFuzzer targets |
| `tests/port/` | An operating system layer of its own, in which every allocation and every object can fail |
| `tests/linux/`, `tests/lab/`, `tests/hw/` | Real processes: `make e2e`, `make lab-check`, and the test of a real switch |
| `tests/build/`, `tests/examples/`, `tests/lint/`, `tests/bench/` | The other targets above |

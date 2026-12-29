# Changelog

What a user notices, newest first. Before 1.0 a new minor version may change the ABI.

## 0.2.1

Corrections only. The interface is that of 0.2.0, so the new library fits programs that were built with the old one.

**Fixed**

- Linux: when the kernel could not list all bridge ports, a port that was missing in the list counted as gone. A change of the
  protected VLANs could then be reported as done although the port had kept its old ones. In the same way, a flush could be
  reported as done although some learned addresses were still there.
- Linux: after a moment without free memory, the answer to one request to the kernel could be in the way of the next one.
- A ring that cannot start again: the log has the reason too, not only `show erps`. The reason why a change was refused is no
  longer shown as the reason of the ring.
- `erps-sim`: with a umask of 0, every user of the computer could write to a capture file.

## 0.2.0

The first release. Version 0.1 was a protocol core with a simulator; you had to write threads, timers and queues around it.
Version 0.2 is ready to connect: a table of functions for your switch, and the library does the rest.

**New**

- **Runtime** ([erps_rt.h](include/erps/erps_rt.h)): the library as a thread, in a task or an event loop of yours, or as a process
  with `erps_main()`. Events may come from any thread.
- **Continuity check (CCM)**, in the library or in the ASIC, chosen per ring: [OFFLOAD.md](docs/OFFLOAD.md).
- **Self-test:** `--self-test` or `erps_rt_self_test()` checks your functions with one cable between two ports.
- **Porting header** ([erps_port.h](include/erps/erps_port.h)): log, memory, threads, clock and assertions are macros that you can
  replace.
- **Debug output** by subject and ring, a log in memory, and `show erps tech-support` with everything at once.
- **Single file:** the whole library as `liberps.c` and `liberps.h`. Also CMake and pkg-config, C11 or C++17.
- **`erps-node` and `erps-lab`:** rings of virtual switches on a PC, also together with real switches.
  **`erps-hwtest`** tests a switch from outside. See [HARDWARE-LAB.md](docs/HARDWARE-LAB.md).
- **`erpsd`:** continuity check by the Linux kernel, and a systemd unit.
- **Documentation:** [Integrate in 7 steps](docs/SEVEN-STEPS.md), and a new [web site](https://harshithsunku.github.io/liberps/).

**Changed**

- `erps_cli.h` is gone; the runtime replaces it. The commands and the configuration files are the same.
  [From 0.1 to 0.2](docs/API.md#from-01-to-02) has the table.
- A port opens only after the platform has confirmed every block, and `set_port_state` must return 0 for a port that is gone.
- With forwarding in software, an R-APS that opens the blocked port is forwarded too.
- Messages without a log callback go to stderr. They were lost before.

**Fixed**

- Several ways to a loop when the switch hardware refuses to block a port.
- Rings that stayed in Pending for ever: a manual switch on two nodes at once, and Clear at the owner.
- `erpsd`: lost link events, and ports that somebody moves to another bridge.

[TESTING.md](docs/TESTING.md) lists every fault that the tests and reviews have found.

**Not proved:** liberps has not run on a switch ASIC yet. How fast yours switches must be measured on the device.

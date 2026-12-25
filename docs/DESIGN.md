# liberps design

How the library is built, and why it is built that way. For those who change it, and for those who want to know what they put into
their switch. To use it, read [INTEGRATION.md](INTEGRATION.md) instead.

## Goals

1. **Correct by construction against G.8032.** The state machine is Table 10-2, transcribed with the
   Recommendation's row numbers, so every behaviour can be traced to a row.
2. **Easy to connect.** A NOS writes one table of functions, of which three are required, and chooses who runs the
   library: its own thread, an event loop, a process. Everything around the protocol is included.
3. **Deterministic and testable.** Time is an input. Given the same inputs, the library produces the same outputs.
   This is what makes property testing over 300k random ring histories practical.
4. **Debuggable in the field.** Every decision is observable: row number, triggering request, actions, counters,
   drop reasons, JSON dumps.
5. **Portable.** C11 or C++17, no assumption about byte order, alignment or the size of types: frames are read and written byte
   by byte. The tests run on big-endian machines. The operating system is behind macros.

## Layers

```
 your NOS: CLI, configuration database, SDK callbacks          erpsctl
        │ erps_rt.h, any thread                                  │ socket
 ┌──────┴────────────────────────────────────────────────────────┴───────┐
 │ src/rt/    runtime: inbox, rings, retries, log, self-test             │   src/rt/linux/  epoll, control
 │ src/cli/   commands: parse, configure, show, debug                    │                  socket, erps_main()
 │ src/cc/    continuity check: CCM codec, software MEP                  │
 ├───────────────────────────────────────────────────────────────────────┤
 │ src/core/  protocol: one erps_t for each ring, no OS, no clock        │   erps_port.h: C library, threads,
 └──────┬────────────────────────────────────────────────────────────────┘   clock, log, as macros
        │ erps_platform_t: tx, set_port_state, flush_fdb, cc_create, ...
 src/platform/linux/  bridges, kernel CCM   (erpsd)
 src/platform/node/   small switch, simulated ASIC   (erps-node)
 examples/nos/        a fake SDK, to copy
 your platform
```

Each layer uses only the public or the internal header of the one below. The core can be used without the rest; the simulator
`erps-sim` does so.

## Runtime

**One thread runs everything, and no lock is held during calls into the platform.** The other solution, one big mutex around the
library, leads to deadlocks as soon as an SDK calls back while it holds a lock of its own, and lets a slow SDK call stop the
packet receive thread. Here, other threads leave a message and go on:

```
 erps_rt_rx (R-APS) ──► queue of frames, fixed size. Full: dropped and counted
 erps_rt_link, _sf  ──► present state per port + "it was down in between" + time of the first failure
 erps_rt_cc_event   ──► present state per session + the same
 erps_rt_rx (CCM)   ──► looked at in the caller's thread, only a change of the state goes on
 erps_rt_exec, ...  ──► list of waiting calls; the caller sleeps until the ERPS thread has done it
                                   │ one short mutex for all of them, one wakeup
                                   ▼
   ERPS thread: read clock ─► states, frames and due timers, in the order of their time ─► calls ─► wait
```

- **States are never dropped,** since they are not queued. Only frames can get lost, as on a wire. Two failures between two rounds
  count as one, but a failure is never missed.
- **The time of the event counts,** not the time at which the thread sees it. So a busy CPU does not make the hold-off time
  longer, and does not look like a loss of CCM: arrived frames are looked at before the timers are judged.
- **A flood of one kind does not block another:** CCM need no queue, and R-APS have one of their own.
- **IDs of CC sessions are never used again,** and a session accepts events before the ASIC is programmed. So there is no moment
  in which an event could be lost, or hit the wrong session.

**Configuration is declarative.** `erps_rt_ring_apply()` compares the wanted configuration with the running one and does what is
needed: nothing, a change while the ring runs, or a restart. The commands only edit such a structure and call this function, so a
CLI and a configuration database cannot behave differently. If a ring cannot start after a change, it stays blocked, says why,
and is tried again.

**The same loop in four run modes.** `erps_rt_start()`, `erps_rt_run()`, `erps_main()` and `erps_rt_process()` share one function
that does a round of work; they differ only in who waits. On Linux the wait is an epoll set, which is itself a file descriptor
that a host can watch.

**Continuity check.** A session in software is a sender and a receiver that work on bytes and times, without any I/O
([ccm_pdu.c](../src/cc/ccm_pdu.c), [cc.c](../src/rt/cc.c)). Sessions in software and in hardware end in the same state word and
the same signal fail, so the core does not know the difference, and one set of scenarios tests both.

## Core data flow (Figure 10-1)

```
 erps_rx_frame ─► Ethernet/VID/EtherType ─► R-APS DA ─► MEL ≥ ring MEL ─► [software R-APS_FF]
                                                                 │
                                    validity check (ring ID, MEL, opcode, TLV offset, request)
                                                                 │
              ┌──── Event flush indication (10 ms) ──────────────┤
              ▼                                                  ▼
          flush logic ◄──────────────────────── (node ID, BPR) pairs, every valid message
                                                                 │
                                                own node ID? ─► ignored
                                                guard running? ─► discarded (counted)
                                                                 ▼
 erps_set_signal_fail ─► hold-off ─► local SF ─────────► PRIORITY LOGIC ◄─── WTR / WTB running, expires
 erps_command ─► compat filter ─► local priority logic ─►   (Table 10-1)
                                                                 │ top-priority request
                                                                 ▼
                                               R-APS REQUEST PROCESSING (Table 10-2)
                                         block/unblock │ Tx R-APS │ timers │ flush
                                                       ▼
                     set_port_state ◄─ port_set   tx ◄─ tx scheduler   flush_fdb ◄─ coalesced at end of input
```

## Key decisions

**Table-driven state machine (fsm.c).**
- `fsm_table` lists rows 2 to 71 in the order of the Recommendation: `{row, state, request, action, next state}`. The
  request type has the same order, so a row is found by arithmetic, and each entry can be read against the standard.
- Action functions are named after the action lists they implement (`fs_switch`, `local_sf`, `owner_revert`, …).
  Rows sharing an action list share the function.
- The primitives mirror spec actions a)–r): `block_failed`, `unblock_non_rpl`, `tx(code, rb, dnf)`, …
- Conditionals are written exactly as the table nests them: "if requested ring port is already blocked", "if RPL
  owner node and revertive".
- A unit test re-derives the (state, request) → row mapping independently and checks it against the table.

**Persistent requests versus events (priority.c).** The priority logic separates two kinds of input:
- Conditions that hold until cleared: latched FS/MS, local SF, WTR/WTB Running.
- One-shot events: commands, local clear SF, Expires signals, R-APS messages.

The top request is max(event, persistent), ordered by Table 10-1. Two refinements keep it faithful to the spec's
model without rerunning rows needlessly:
- An R-APS that loses to an already-signalled persistent request does not re-run its row.
- Persistent requests are re-evaluated after each state change.

**Caller-supplied time.**
- Every input carries `now`. Deadlines are absolute and saturating.
- The host calls `erps_poll` at `erps_next_deadline()`.
- Timer firing order within a poll is by deadline.
- There is no timer wheel, thread or clock dependency. The simulator therefore runs hours of ring time in
  milliseconds, and tests are exact to the microsecond.

**Fail-safe dataplane.**
- The state machine records the port state it wants; `hw_synced` records whether the platform confirmed it.
- Until all requested blocks are confirmed, unblocks are held (`unblock_held`) and so is new R-APS information:
  peers unblock in response to it.
- Failed port changes and flushes are retried every 100 ms, blocks before unblocks.
- `hw_open` remembers the last state the platform confirmed, so the status stays true after a stop.
- `erps_stop(…, true)` blocks both ports and reports a block that failed.
- The runtime does not let go of a ring before its ports are blocked. Until then the platform keeps everything it has reserved,
  the block is retried, and neither this ring with other ports nor another ring with the same VLANs can start.

**Coalesced flushes.** The flush requests produced while processing one input (a row's "Flush FDB" plus the flush
logic's) become a single `flush_fdb()` call. It is issued after all port changes for that input, so relearning
happens on the new topology.

**Debuggability.**
- Each row execution produces an `erps_trace_t` in a ring buffer. It holds the time, the request (node ID, BPR,
  receiving port), the transition, the row, the actions in execution order, and the port state before and after.
- Repeated no-op rows (for example a periodic R-APS(SF) on row 21) fold into one entry with a repeat count. The
  buffer therefore keeps real transitions even after hours in Protection.
- Every dropped frame increments a reason counter.

**Impossible states.** Each input first checks the state, and the state machine checks that the row exists. A failed
check is counted and logged, then the ring restarts from row 1, which blocks a ring port. This is the safe reaction to
memory damaged by other code: a wrong state must not leave both ports open.

**Re-entrancy safety.**
- Callbacks run inside the call that caused them.
- A nested call into the same instance returns `ERPS_E_BUSY`.
- `erps_destroy` from a callback is deferred until the outer call unwinds.

**Memory.**
- One instance is about 12 KB (12,496 bytes on x86-64). Most of that is the 128-entry history; `ERPS_HISTORY_MAX` sets the size.
- `struct erps` is ordered by use: what every frame and poll touches comes first (at most 640 bytes, checked at compile
  time), then configuration and counters, last the history.
- The next deadline is computed only when somebody asks after an input, then kept. Polling 128 idle rings costs about
  75 ns (`make bench`).
- Nothing is allocated after `erps_create`. `erps_init_static` allows fully static allocation.

## Simulator (src/platform/sim)

- **Model.** A discrete-event simulation: a heap of frame deliveries and SSF changes, with each node polled at its
  own deadline.
- **Links.** Per-direction state, delay, jitter (FIFO preserved) and loss.
- **Node failure.** Power-off semantics: frames already on the wire are still delivered.
- **Invariant.** After every simulated instant the checker looks for a forwarding loop in each direction: every
  link up in that direction, with both end ports unblocked on live nodes. A violation is counted and described.
- **pcap.** Every transmitted frame can be captured; Wireshark decodes R-APS.

## Linux platform (src/platform/linux)

How to use it: [LINUX.md](LINUX.md). How it works:
- **Blocking** is VLAN membership: the protected VLANs are taken off the port or put on it. If a change of several VLANs stops half
  way, it is taken back.
- **R-APS** do not go through the bridge. A packet socket with a BPF filter on each ring port receives them, and the library
  forwards them.
- **Flushing** uses the bulk delete of netlink, with many requests in one message.
- **Signal fail** comes from the link events of the kernel. When events are lost, all states are read again, and what was still in
  the queue is ignored, because it is older.
- **CCM in the kernel** use the same `cc_*` functions as an ASIC. This tests the offload interface with an implementation that we
  did not write.

## Node platform (src/platform/node)

A switch in software for `erps-node`: VLANs, MAC learning, blocking, ports over UDP or packet sockets, numbered test frames that
measure interruptions and find loops, and a simulated ASIC. The ASIC runs in its own thread, like the callback of an SDK, and can
be told to refuse sessions and to lose, repeat or delay events.

## Possible extensions

- **Sub-rings / interconnection.**
  - `ERPS_BLOCK_TRAFFIC` and `ERPS_BLOCK_RAPS` are already separate bits for the §10.1.14 R-APS block logic.
  - The flush logic would need its "sub-ring without virtual channel" variant.
  - A Topology_Change output and an interconnection flush input would sit on `erps_mgr`.
- **Appendix VIII flush optimisation.** It needs an RPL next-neighbour port in the config, a DNF status bit, and a
  per-port Tx mask in tx.c.
- **More of CFM** (loopback, link trace, delay and loss measurement) does not belong here; a CFM process of the NOS can report
  its result with `erps_rt_sf()`.

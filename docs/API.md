# C API

The comments in the headers are the reference. This page says which header is for what, and explains the protocol core, which
you need only if you do not use the runtime.

| Header | What it is | Who needs it |
|---|---|---|
| [erps_rt.h](../include/erps/erps_rt.h) | **runtime**: rings, threads, queues, timers, commands, log, `erps_main()` | everybody who connects a NOS: start with [INTEGRATION.md](INTEGRATION.md) |
| [erps_cc.h](../include/erps/erps_cc.h) | continuity check: configuration, sessions for the ASIC, status | included by `erps_rt.h`. See [OFFLOAD.md](OFFLOAD.md) |
| [erps_port.h](../include/erps/erps_port.h) | macros that a NOS may replace | the library sources only |
| [erps.h](../include/erps/erps.h) | **core**: one ring at one node as a state machine; also the configuration and status types | those who have an event loop, timers and a CLI of their own and want only the protocol |
| [erps_mgr.h](../include/erps/erps_mgr.h) | several core instances: who gets a frame, who is due | the same |
| [erps_pdu.h](../include/erps/erps_pdu.h) | encode and decode R-APS | tools, tests |
| [erps_sim.h](../include/erps/erps_sim.h) | the ring simulator, in its own library `liberps-sim.a` | tests |

All headers can be used from C and C++. Functions return `ERPS_OK` or a negative `erps_err_t`; `erps_strerror()` gives a text.

## The runtime at a glance

| Task | Functions | Threads |
|---|---|---|
| begin, end | `erps_rt_create`, `erps_rt_destroy` | one |
| who runs it | `erps_rt_start`/`_stop`, or `erps_rt_run`/`_quit`, or `erps_rt_process` with `erps_rt_fd` or `erps_rt_next_deadline`, or `erps_main` | one |
| events | `erps_rt_rx`, `erps_rt_rx_pdu`, `erps_rt_link`, `erps_rt_sf`, `erps_rt_cc_event`, `erps_rt_resync` | any; never wait |
| rings | `erps_rt_ring_apply`, `_delete`, `_get`, `_list`, `_command`, `_status` | any; wait for the ERPS thread |
| commands | `erps_rt_exec`, `erps_rt_exec_script`, `erps_rt_commands` | any; wait for the ERPS thread |
| look inside | `erps_rt_get_stats`, `erps_rt_log`, `erps_rt_self_test` | see the header |
| Linux | `erps_rt_fd_add`, `_mod`, `_del`, `erps_rt_listen` | the ERPS thread |

## The core

One `erps_t` is one ERP control process of the standard: one ring at one node (Figure 10-1). It has no thread, no clock, no
I/O, and allocates nothing after its creation. You give it frames, signal fail, commands and the time; it calls your functions.
[examples/two_nodes.c](../examples/two_nodes.c) is a complete program.

### Callbacks: `erps_ops_t`

| Callback | When | What to do |
|---|---|---|
| `tx(user, port, frame, len)` | R-APS to send | send the complete tagged Ethernet frame (no FCS) out of the ring port, also if it is blocked |
| `set_port_state(user, port, mask)` | block or open a ring port | `mask` is 0 or `ERPS_BLOCK_TRAFFIC\|ERPS_BLOCK_RAPS`: protected VLANs (§9.4), forwarding of the R-APS VLAN (§9.5) |
| `flush_fdb(user)` | the topology has changed | forget the MAC addresses of both ring ports in the protected VLANs (§9.6) |
| `notify(user, ev)`, optional | state changes, alarms, errors | SNMP traps, state database |
| `log_record(user, rec)` or `log(user, level, msg)`, optional | messages | without either they go to `ERPS_PORT_LOG` |

0 means done. A `set_port_state` that failed is repeated every 100 ms, blocks first; until all blocks are confirmed no other
port opens and no new R-APS information leaves, because either could close a loop. A failed `flush_fdb` is repeated too. A
failed `tx` is counted. Return 0 when asked to block a port that does not exist any more: it forwards nothing.

### Life of an instance

```c
erps_config_t cfg;
erps_config_init(&cfg);                      /* the defaults of G.8032 */
snprintf(cfg.name, sizeof cfg.name, "R1");
cfg.ring_id  = 1;
cfg.raps_vid = 100;
memcpy(cfg.node_id, system_mac, 6);
cfg.role     = ERPS_ROLE_RPL_OWNER;          /* or _RPL_NEIGHBOUR, _NONE */
cfg.rpl_port = ERPS_PORT1;

char why[160];
if (erps_config_validate(&cfg, why, sizeof why) != ERPS_OK)
    puts(why);

erps_t *e;
erps_create(&cfg, &ops, my_ctx, &e);         /* or erps_init_static(): no malloc at all */
erps_start(e, now());                        /* row 1 of Table 10-2: one port blocked, R-APS leave */
...
erps_stop(e, now(), true);                   /* true: leave both ports blocked */
erps_destroy(e);
```

While it runs, `erps_set_timers()`, `erps_set_revertive()`, `erps_set_log_level()` and `erps_set_debug()` change settings. All
others need a new instance.

### Drive it

```c
erps_rx_frame(e, p, frame, len, now());               /* an R-APS has arrived at ring port p */
erps_set_signal_fail(e, p, failed, now());            /* link or CCM: on every change, repeats do no harm */
erps_command(e, ERPS_CMD_FORCED_SWITCH, ERPS_PORT0, now(), &why_not);
if (now() >= erps_next_deadline(e))                   /* set your timer to this time */
    erps_poll(e, now());
```

- **Time** is a monotonic clock in microseconds with any origin. If it goes back, the last value counts, and
  `clock_backwards` is increased.
- **`erps_rx_pdu()`** is for platforms that have removed the Ethernet header.
- `ERPS_E_DROPPED` means that the frame was not valid for this ring. `erps_counters_t.port[p].rx_drop[]` counts the reasons.
- **Several rings:** `erps_mgr_rx_frame()` finds the ring by port, VLAN and ring ID, `erps_mgr_set_signal_fail()` tells all rings
  on a port, `erps_mgr_poll()` polls those that are due.

**Threads.** An instance is not thread-safe: one thread at a time. Different instances are independent. Callbacks run inside the
call that caused them and must not call the same instance; that returns `ERPS_E_BUSY`. `erps_destroy()` is allowed in a
callback, and is carried out when the outer call returns.

### Look inside

```c
erps_status_t st;   erps_get_status(e, &st);                 /* state, ports, timers, what is sent, alarms */
erps_counters_t c;  erps_get_counters(e, &c);                /* messages of each kind, drops by reason, ... */
erps_trace_t h[32]; size_t n = erps_get_history(e, h, 32);   /* the last rows of Table 10-2 */
erps_dump(e, ERPS_DUMP_ALL, ERPS_FMT_JSON, buf, sizeof buf); /* all of it as text or JSON */
```

`erps_get_row_coverage()` tells which of the 71 rows have run since the start, for conformance tests on a target.

If the library finds its own state impossible (a bug, or memory that something else has overwritten), it counts
`internal_errors`, calls `ERPS_PORT_PANIC`, and starts the ring again from row 1 with one port blocked. This counter must stay 0.

## Versions

`ERPS_VERSION_MAJOR`, `_MINOR`, `_PATCH` are those of the headers, `erps_version()` is that of the library. Before 1.0 a new
minor version may change the ABI, so the shared library is called `liberps.so.0.2`. `erps_rt_create()` compares the sizes of
all structures (`ERPS_PLATFORM_ABI`) and refuses a library that does not fit your headers.

### From 0.1 to 0.2

`erps.h`, `erps_mgr.h`, `erps_pdu.h` and `erps_sim.h`: your source compiles without changes. `erps_cli.h` is gone. The runtime
replaces it, together with the event loop, the timers and the queues that you had to write around it:

| 0.1 | 0.2 |
|---|---|
| `erps_cli_create()` with `erps_cli_platform_t` | `erps_rt_create()` with `erps_platform_t` |
| `instance_bind`, `instance_unbind`, `erps_ops_t` | `tx`, `set_port_state`, `flush_fdb`, `ring_up`, `ring_down` in the same table |
| `erps_cli_exec()` | `erps_rt_exec()`, from any thread |
| `erps_cli_commands()` | `erps_rt_commands()` |
| `erps_cli_attach()` for your own instances | none: the runtime owns all its rings |
| your timer, your lock, your frame queue | nothing |

The commands are the same, so configuration files keep working. What behaves differently in the core:

- Without a log callback, messages go to `ERPS_PORT_LOG`, by default stderr. In 0.1 they were lost.
- A port opens only when the platform has confirmed every block, and `set_port_state` must return 0 for a port that is gone.
- With `sw_raps_forwarding`, an R-APS that opens the blocked port is forwarded too. In 0.1 it ended there, and the next node
  waited up to 5 s for the next one.
- Names of rings and ports are visible ASCII characters without spaces, quotes and backslashes.

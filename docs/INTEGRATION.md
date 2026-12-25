# Connect liberps to your NOS

This guide takes you from the source to a ring on your switch: get the library into your build, write one table of
functions for your switch SDK, choose who runs it, test it with one cable, configure a ring.

**First time? Take [the seven steps](SEVEN-STEPS.md) first.** They show the shortest way, with what you should see after each step.
This guide is the reference behind them, with every choice, rule and exception.

The reference for every function is the comment next to it in [erps_rt.h](../include/erps/erps_rt.h). The programs in
[examples/nos/](../examples/nos/) do everything described here with a small imaginary SDK. They run on any PC
(`make examples`), and [nos_platform.c](../examples/nos/nos_platform.c) is written to be copied.

| You want to | Read |
|---|---|
| connect the library, first time | [SEVEN-STEPS.md](SEVEN-STEPS.md) |
| let the ASIC send and check CCM | [OFFLOAD.md](OFFLOAD.md) |
| test with a real switch and a Linux PC | [HARDWARE-LAB.md](HARDWARE-LAB.md) |
| run it on Linux bridges, no code to write | [LINUX.md](LINUX.md) |
| use the protocol core alone, without the runtime | [API.md](API.md) |

## The pieces

![The pieces](assets/draw/pieces.svg)

You write the green part: a table with **three functions that are required** and about a dozen that are optional.

- **From above, any thread may call:** your CLI and configuration database use `erps_rt_exec()` and `erps_rt_ring_apply()`, the
  callbacks of your SDK use `erps_rt_rx()`, `erps_rt_link()` and `erps_rt_cc_event()`.
- **Below, one thread calls you:** the ERPS thread, one function at a time, with no lock held.

## 1. Get it into your build

There is nothing to configure and nothing else to install: C11 (or C++17), and on Linux `-pthread`. Choose one way:

| Your build | Do this |
|---|---|
| Anything | `make amalgamation`, then add `liberps.c`, `liberps.h` and `erps_port.h` from `build/amalgamation/` to your sources. No compiler flags are needed. Include `"liberps.h"` |
| CMake | `add_subdirectory(liberps)`, or install it with CMake (`cmake --install`) and use `find_package(erps)`. Then `target_link_libraries(my_nos PRIVATE erps::erps)` |
| pkg-config | `make install PREFIX=/usr/local`, then `pkg-config --cflags --libs erps` |
| Your own rules | compile `src/core`, `src/cc`, `src/rt`, `src/cli` and, on Linux, `src/rt/linux`, with `-Iinclude -Isrc -DERPS_BUILDING -D_DEFAULT_SOURCE` |

With the last three, include `<erps/erps_rt.h>`. It brings the other headers with it.

**Not Linux?** Threads, mutexes, clock, memory and output are macros in one header; see [section 8](#8-the-porting-header).

## 2. Fill in the platform table

```c
#include <erps/erps_rt.h>

static int nos_tx(void *ctx, uint32_t port, const uint8_t *frame, size_t len)
{
    return sdk_packet_tx(port, frame, len);        /* 0 = sent */
}

static int nos_set_port_state(void *ctx, const erps_ring_t *ring, uint32_t port,
                              unsigned block)
{
    for (unsigned vlan = 1; vlan <= 4094; vlan++)
        if (erps_vlans_has(&ring->config->vlans, vlan))
            if (sdk_vlan_port_forward(vlan, port, !(block & ERPS_BLOCK_TRAFFIC)) != 0)
                return -1;                         /* the library repeats the call */
    return 0;
}

static int nos_flush_fdb(void *ctx, const erps_ring_t *ring)
{
    const erps_port_cfg_t *port = ring->config->cfg.port;
    return sdk_fdb_flush(port[0].handle, port[1].handle, &ring->config->vlans);
}

/* Not required, but useful: configurations can say "eth1" and need no node ID. */

static int nos_port_lookup(void *ctx, const char *name, uint32_t *port, uint8_t mac[6])
{
    return sdk_port_by_name(name, port) == 0 ? sdk_port_mac(*port, mac) : -1;
}

static int nos_port_link(void *ctx, uint32_t port)
{
    return sdk_port_is_up(port);                   /* 1 up, 0 down, negative: unknown */
}

static int nos_system_mac(void *ctx, uint8_t mac[6])
{
    return sdk_base_mac(mac);
}

static const erps_platform_t nos = {
    .abi = ERPS_PLATFORM_ABI,
    .flags = ERPS_PLATFORM_SW_RAPS_FORWARDING,     /* see "Who forwards R-APS" below */
    .tx = nos_tx,
    .set_port_state = nos_set_port_state,
    .flush_fdb = nos_flush_fdb,
    .port_lookup = nos_port_lookup,
    .port_link = nos_port_link,
    .system_mac = nos_system_mac,
};
```

`ctx` is a pointer of yours, given to `erps_rt_create()`. Functions that return `int` return 0 when the work is done;
only `port_link` is different. A port is always the number that `port_lookup` returned: your own port number, an index, a
handle, whatever your SDK uses, in 32 bits.

### The three required functions

**`tx`** sends one complete Ethernet frame out of one port. It has its VLAN tag and its padding; the FCS is yours. Send
it also when the port is blocked. If the link is down the frame is lost, and that is not an error: return 0.

**`set_port_state`** is the function that keeps the network free of loops. Three rules:

1. **Return after the hardware has done it.** The next steps of the protocol rely on it. If your SDK only queues the
   change, wait for the result.
2. **Return an error if it did not work.** The library then opens no other port, tells the neighbours nothing new, and
   repeats the call every 100 ms. Returning 0 for a block that failed can cause a loop. If your SDK is only *busy* for a
   moment, try again inside the function for a few milliseconds: a ring should switch in less than 50.
3. **Block forwarding between ports, not the port.** The CPU must still send and receive R-APS on a blocked port, and an
   ASIC must still send and check its CCM there. A spanning tree state "blocking" for the VLANs of the ring does this on
   most chips.

`block` is 0, or both of these bits: `ERPS_BLOCK_TRAFFIC` for the protected VLANs of the ring, `ERPS_BLOCK_RAPS` for the
forwarding of the R-APS VLAN between the ring ports. The second one matters only if the switch forwards R-APS itself.

![Block, confirm, open](assets/draw/order.svg)

**`flush_fdb`** forgets the MAC addresses learned on the two ring ports in the protected VLANs.

### Who forwards R-APS

R-APS must also travel through a node, from one ring port to the other.

- **The library does it:** set the flag `ERPS_PLATFORM_SW_RAPS_FORWARDING`. Trap the R-APS VLAN to the CPU and do not
  forward it. Easiest, and right for most switches.
- **The switch does it:** leave the flag out. The switch forwards the R-APS VLAN between the ring ports and copies the
  frames to the CPU; `set_port_state` must stop this forwarding when `ERPS_BLOCK_RAPS` is set. Other nodes hear about a
  failure without waiting for the CPUs in between. After several failures at once, recovery can take up to 5 s longer
  for each node with a blocked port (see [OFFLOAD.md](OFFLOAD.md#r-aps-in-hardware)).

### The optional functions

| Function | Without it |
|---|---|
| `port_lookup`: port name to number and MAC address | ports are configured by number: `port0 1` |
| `port_link`: is the link up now? | the library knows only what you reported with `erps_rt_link()` |
| `system_mac`: MAC address of the switch | each ring needs a configured `node-id` |
| `ring_up`, `ring_down`: reserve and release something for a ring | `set_port_state` works VLAN by VLAN |
| `ring_vlans`: change the protected VLANs of a running ring | such a change restarts the ring, and VLANs that leave it stay blocked |
| `open`, `close`: register and remove the callbacks of your SDK | do it yourself, after `erps_rt_create()` and before `erps_rt_destroy()` |
| `notify`: state changes and alarms, for SNMP traps or a state database | poll `erps_rt_ring_status()` |
| `command`: your own commands next to `show erps` | only those of the library |
| `log`: where messages go | `ERPS_PORT_LOG`, by default stderr |
| `now`, `wakeup`: your own clock, and an event loop that cannot watch a file descriptor | `ERPS_PORT_NOW_US`, `erps_rt_fd()` |
| `cc_check`, `cc_create`, `cc_delete`, `cc_set_rdi`, `cc_get`: CCM in the ASIC | CCM in software. See [OFFLOAD.md](OFFLOAD.md) |

**Many VLANs?** Use a spanning tree group (STG) for each ring. Then `set_port_state()` is one SDK call whatever the number of
VLANs, and switching takes the same time for 1 and for 4000. The order keeps the network free of loops:

| | In this order |
|---|---|
| `ring_up()` | 1. create the group. 2. Block both ring ports in it, and check that it worked. 3. Move the protected VLANs into it. 4. If your NOS has not done it: put the ring ports into the VLANs. 5. Keep the number of the group in `ring->user`. After an error undo all that in the opposite order |
| `set_port_state()` | set the state of the port in the group |
| `ring_down()` | 1. `ring->block[0]` and `[1]` say how the ring has left its ports. Take a port that is blocked out of the VLANs, or keep it in a group that is blocked. 2. Only then release the group: on many chips its VLANs fall back into a default group, which forwards |

`ring_down()` is called once for each `ring_up()`, and only when the ports are blocked (or left open as you have configured
it). It does not wait for that in two cases: `erps_rt_destroy()`, and a ring that you delete a second time. If `ring_down()`
cannot release something, return an error, which is logged, and release it later yourself: the library does not call again.

**VLANs that do not exist** in the switch, and customer ports in them, are the business of your NOS. In `ring_up()` create
the VLANs or refuse with a reason, as it suits you. Only the self-test needs a VLAN that nobody uses.

## 3. Choose who runs it

One thread at a time runs the rings, the *ERPS thread*. The table above and the commands are the same in all four cases,
so you can change your mind later.

![Four ways to run it](assets/draw/run-modes.svg)

**A thread of its own, inside your process.** The usual choice.

```c
erps_rt_t *rt;
if (erps_rt_create(&nos, my_ctx, NULL, &rt) != ERPS_OK || erps_rt_start(rt) != ERPS_OK)
    return -1;
...
erps_rt_destroy(rt);                     /* ends its thread too */
```

**A thread or task of yours**, with your own priority, stack and name. 16 KB of stack are enough for the library; add what
your SDK needs.

```c
void *erps_task(void *rt) { erps_rt_run(rt); return NULL; } /* until erps_rt_quit() */
```

**Your event loop, no extra thread.** On Linux the runtime is one file descriptor, timers included:

```c
struct pollfd p = { .fd = erps_rt_fd(rt), .events = POLLIN }; /* or epoll, select */
if (poll(&p, 1, -1) > 0)
    erps_rt_process(rt);
```

Leave out `erps_rt_start()`. The thread of the loop is now the ERPS thread: create the runtime, configure it and process it there.
`erps_rt_exec()` works at once in this thread; from other threads it waits until the loop calls `erps_rt_process()`.

On other systems set `wakeup` in the table. Call `erps_rt_process()` once after `erps_rt_create()`, then whenever `wakeup` was
called, and at the latest at `erps_rt_next_deadline()`.

**A process of its own.** `erps_main()` is a complete daemon: options, configuration file, control socket for `erpsctl`,
signals, clean end, readiness for systemd. Your program is its platform table and one line:

```c
int main(int argc, char **argv) { return erps_main(argc, argv, &nos, my_ctx); }
```

It may have threads already, for example those of your SDK. `erps_main()` exists on Linux only. Your daemon then has these
options:

| Option | |
|---|---|
| `-c`, `--config FILE` | commands to run at the start, as in section 6. After an error the process ends |
| `-s`, `--socket PATH` | control socket for `erpsctl -s PATH` (`/run/erpsd.sock`) |
| `-l`, `--level LEVEL` | log level (`notice`) |
| `-n`, `--keep-ports` | leave the ring ports as they are at the end |
| `-t`, `--self-test PORT0,PORT1[,...]` | [section 5](#5-test-it-with-one-cable), then end |
| `-h`, `--help` | needs no switch: do not open yours before `erps_main()` if this is the option |

| Example | Shows |
|---|---|
| [nos_thread.c](../examples/nos/nos_thread.c) | a thread of its own |
| [nos_eventloop.c](../examples/nos/nos_eventloop.c) | your event loop |
| [nos_process.c](../examples/nos/nos_process.c) | a process, with `erpsctl` and a configuration file |
| [nos_cpp.cpp](../examples/nos/nos_cpp.cpp) | a C++ class that owns the runtime |

## 4. Pass events in

These functions may be called from any thread, also from a callback of your SDK. They never wait.

![Events go up, calls go down](assets/draw/events.svg)

```c
erps_rt_rx(rt, port, frame, len);        /* every 0x8902 frame, with its VLAN tag */
erps_rt_link(rt, port, up);              /* every change of the link state */
erps_rt_cc_event(rt, id, set, clear);    /* CCM in hardware only: see OFFLOAD.md */
erps_rt_sf(rt, port, failed);            /* only for failures that you find yourself */
erps_rt_resync(rt);                      /* your SDK says that events were lost */
```

**Trap to the CPU:** destination `01-19-A7-00-00-xx` (R-APS), and for CCM in software also `01-80-C2-00-00-3x`, both with
EtherType `0x8902`. Give them a CPU queue of high priority: a lost R-APS costs time when the ring switches.

If your SDK has taken the VLAN tag out of the frame and tells the VLAN separately, use `erps_rt_rx_pdu()`. The PDU begins
after the EtherType:

```c
erps_rx_meta_t meta = { .vid = pkt->vlan, .pcp = pkt->priority }; /* vid 0: no tag */
memcpy(meta.dst, pkt->data, 6);
memcpy(meta.src, pkt->data + 6, 6);
erps_rt_rx_pdu(rt, pkt->port, &meta, pkt->data + 14, pkt->len - 14);
```

**Do not call these from a signal handler:** they take a short mutex. Call `erps_rt_quit()` from a normal thread.

## 5. Test it with one cable

Before you configure a ring, let the library test your functions. Connect two ports of the switch with one cable. A second
switch is not needed. Create two VLANs that nobody uses, with both ports in them, and **take the ports out of all other VLANs**:
for those the cable would be a loop.

![The self-test](assets/draw/self-test.svg)

```c
/* ports, VLAN for R-APS, protected VLAN, CCM interval. The VLANs must not be in use. */
const erps_self_test_t t = { "eth1", "eth2", 100, 10, ERPS_CC_10MS };
/* instead of erps_rt_start() */
int failures = erps_rt_self_test(rt, &t, print, NULL);
```

As a process: `my_erpsd --self-test eth1,eth2`. The test checks clock, link state, R-APS on both ports (also the blocked
one), blocking and flushing with their times, and the continuity check in hardware and in software: reception, RDI, how
fast a loss is noticed. One of the two ports is always blocked, so the cable does not make a loop in the protected VLAN. The
test takes from less than a second to half a minute, depending on the interval of the CCM and on your functions.

```
ok    clock        a wait of 20000 us takes 20057 us
ok    link         port0 eth1: handle 1, up; port1 eth2: handle 2, up
ok    r-aps        sent and received on both ports, also on the blocked one, after 0 ms
ok    blocking     set_port_state() takes up to 0.002 ms
ok    flush        flush_fdb() takes 0.002 ms
ok    ccm hardware both ends hear each other after 0 ms
ok    ccm hardware RDI of port0 is seen at port1 after 10 ms
ok    ccm hardware loss is noticed after 35 ms; 3.5 intervals are 35 ms
...
ok    end          both ports are blocked, the ring is deleted
```

Lines with `note` are not failures, but good to know:

- `note  blocking     3 calls reported an error at first`: your SDK was busy, and it worked a moment later. In a ring the next
  try comes only after 100 ms, so try again inside `set_port_state()`.
- `note  time         the test itself was held up for up to 60 ms`: one of your functions, or another program on the CPU, took
  that long. The measured times contain it. In a ring, R-APS and CCM would wait as long.

**What it cannot see:** whether frames of a protected VLAN really stop at a blocked port. Check that once with a traffic
generator, or with `erps-hwtest` from [HARDWARE-LAB.md](HARDWARE-LAB.md).

## 6. Configure a ring

There are two ways with the same effect. Mix them as you like.

**Commands**, for a CLI, a configuration file or a test:

```c
erps_rt_exec(rt, "erps ring R1 ring-id 1 raps-vid 100 port0 eth1 port1 eth2", print, NULL);
erps_rt_exec(rt, "erps ring R1 protected-vlans 10-20", print, NULL);
erps_rt_exec(rt, "erps ring R1 enable", print, NULL);
```

**A structure**, for a configuration database. `erps_rt_ring_apply()` makes the ring exactly like it: it creates the ring,
changes it, enables it or disables it.

```c
erps_ring_config_t c;
char why[160];
erps_ring_config_init(&c);                   /* the defaults of G.8032 */
snprintf(c.cfg.name, sizeof c.cfg.name, "R1");
snprintf(c.cfg.port[0].name, sizeof c.cfg.port[0].name, "eth1");
snprintf(c.cfg.port[1].name, sizeof c.cfg.port[1].name, "eth2");
c.cfg.ring_id = 1;
c.cfg.raps_vid = 100;
c.cfg.role = ERPS_ROLE_RPL_OWNER;            /* on one node of the ring */
c.cfg.rpl_port = ERPS_PORT0;
for (unsigned v = 10; v <= 20; v++)
    erps_vlans_add(&c.vlans, v);
c.enabled = true;
if (erps_rt_ring_apply(rt, &c, ERPS_APPLY_RESTART, why, sizeof why) != ERPS_OK)
    log_error("%s", why);                    /* "there is no port eth2" */
```

What must be the same on all nodes, and what must not:

| Setting | On the nodes of a ring |
|---|---|
| `ring-id`, `raps-vid`, `mel`, `protected-vlans`, revertive or not, `compat-version` | the same on all |
| `role owner` | on exactly one node, `rpl-port` is its port on the ring protection link (RPL) |
| `role neighbour` | on the node at the other end of that link; recommended |
| `node-id` | different on all; by default the MAC address of the switch |

**Changes while the ring runs.** Timers, revertive mode, log settings and the shutdown setting take effect at once.
VLANs do too if you have `ring_vlans()`. Everything else restarts the ring: allow that with `ERPS_APPLY_RESTART`, or you
get `ERPS_E_STATE`. Commands never restart a ring by surprise: they refuse such a change until you `disable` the ring.

**When a ring ends** (disabled, deleted, `erps_rt_destroy()`), both ring ports are blocked by default. That is safe, but
traffic stops. `shutdown-action keep` leaves the ports as they are, for a planned restart of the process; `forward` opens
both. The library first calls `set_port_state()` for what has to change, then `cc_delete()`, then `ring_down()`. If the switch
refuses to block a port, the ring is not over yet: see section 10.

## 7. Show, debug, alarms

**Your CLI.** Pass every line to `erps_rt_exec()` that contains the word `erps`; it calls your output function. That covers all
forms: `erps ring ...`, `no erps ring R1` (delete), `show erps ...`, `show running-config erps`, `show debugging erps`, `clear
erps ...`, `debug erps ...` and `no debug erps ...`. Only `help` and `show version` have no such word: they print the list of
all commands and the version of the library. Or do it the other way round: pass on every line that your CLI does not know.

`erps_rt_commands()` returns the syntax and the help text of every command, if your CLI wants to know them in advance. All
`show erps` commands accept `json`, except `log` and `tech-support`. The commands are described in [COMMANDS.md](COMMANDS.md).

**From your code.** `erps_rt_ring_status()` returns everything that `show erps ring` prints, as numbers. `notify()` is
called for every state change and alarm.

**The log.** Messages go to the first of these that exists: `log()` in the platform table, the macro `ERPS_PORT_LOG`,
stderr. The library also keeps the last 256 in memory for `show erps log`.

**When something is wrong**, these are the commands to look at, in this order:

| Command | Look for |
|---|---|
| `show erps` | the state; `Not running` with a reason; `!` a failed port; `?` a port state that the switch has not confirmed |
| `show erps runtime` | `R-APS that belong to no ring`: the VLAN or ring ID of a neighbour differs, shown below the ring table; `lost: queue full`; `longest platform call` |
| `show erps ring R1 history` | what happened: time, request, row of Table 10-2, actions, port states |
| `show erps continuity-check` | state of each session, and what a wrong CCM contained |
| `debug erps ring R1 rx`, then `show erps log` | every R-APS that arrives |
| `show erps tech-support` | all of this in one output, to send to somebody |

## 8. The porting header

[erps_port.h](../include/erps/erps_port.h) contains every macro that a NOS may want to replace. All have working defaults.
Edit the file, or keep your changes in a header of your own, which makes updates easier:

```
-DERPS_PORT_HEADER='"my_erps_port.h"'          CMake: -DERPS_PORT_HEADER=path/my_erps_port.h
```

[examples/my_erps_port.h](../examples/my_erps_port.h) is a template.

| Macros | Default | Replace them to |
|---|---|---|
| `ERPS_PORT_LOG(level, cat, ring, text)` | stderr | use your logger. The text is finished, there is no format string |
| `ERPS_PORT_LOG_MAX` | 5: everything | leave debug (4) and trace (5) messages out of the binary |
| `ERPS_PORT_PANIC(text)` | nothing | hear about an internal error. The ring has gone into a safe state |
| `ERPS_PORT_DEBUG` | 0 | 1: `abort()` on an internal error, for your test builds |
| `ERPS_PORT_MALLOC`, `_FREE` | libc | use your memory pool. Called when the runtime or a ring begins and ends, and for commands; never for a frame, an event or a timer |
| `ERPS_PORT_MEMCPY`, `_MEMSET`, `_SNPRINTF`, `_VSNPRINTF` | libc | follow rules that forbid the C functions |
| `ERPS_PORT_MUTEX_*`, `_EVENT_*`, `_THREAD_*` | POSIX threads | use your RTOS. Replace all of them together |
| `ERPS_PORT_NOW_US()` | `CLOCK_MONOTONIC` | use your clock |
| `ERPS_HISTORY_MAX`, `ERPS_PORT_LOG_KEEP`, `ERPS_PORT_FRAME_MAX` | 128, 160, 240 | save memory. Give them as options to the compiler, for example `-DERPS_HISTORY_MAX=32`, and the same ones for your own code |

The macro bodies may be C++: the sources of the library also compile as C++17. For example

```cpp
#define ERPS_PORT_LOG(level, cat, ring, text) NOS_LOG_NOTICE("%s: %s", (ring), (text))
```

`make test` compiles the library once with a header that replaces every macro and checks that no function of the C library or
of POSIX is called around them.

## 9. Rules for threads and locks

- **The library holds no lock while it calls your functions,** and it calls them one at a time, all from the ERPS thread.
  Exceptions are `now` and `wakeup`: any thread, and they must not wait.
- **Functions that wait for the ERPS thread:** `erps_rt_exec`, `erps_rt_exec_script`, `erps_rt_ring_*`, `erps_rt_get_stats`.
  Do not call them while you hold a lock that one of your platform functions also takes.
- **Inside a platform function** only the reading calls work: `erps_rt_ring_get`, `_status`, `_list`, `erps_rt_get_stats`. The
  others return `ERPS_E_BUSY`.
- **C++:** exceptions must not leave your platform functions.
- **At the end:** `erps_rt_destroy()` ends the rings and then calls `close()`. Until `close()` returns, callbacks of your SDK
  may still pass events in, that is the functions of section 4. Stop the callbacks in `close()` and wait for one that is
  running. All other calls must not begin any more when `erps_rt_destroy()` has begun.

## 10. When things fail

| What happens | What the library does | What you do |
|---|---|---|
| `set_port_state` returns an error | opens nothing, repeats every 100 ms, shows `?` | return 0 only when it is true |
| ... when a ring ends or starts again | repeats it for 15 ms, then says loudly that there may be a loop, and goes on every 100 ms. Until the port is blocked there is no `ring_down()`, the ring does not start again, and no other ring gets its VLANs | nothing, if the switch recovers. Otherwise block the port yourself and delete the ring twice |
| `ring_down` returns an error | logs it and does not call it again. The ring has ended, and is disabled if you asked for that; the call returns `ERPS_E_PLATFORM` | release the rest yourself later. If you were deleting the ring, delete it once more |
| `flush_fdb` returns an error | repeats it | – |
| `tx` returns an error | counts it; the next periodic R-APS follows within 5 s | – |
| The Rx queue is full | drops R-APS and counts them. Link and CCM events are never dropped | look for a platform function that takes long (`show erps runtime`) |
| Your SDK lost events | asks `port_link` and `cc_get` again | call `erps_rt_resync()` |
| A ring cannot start after a change | keeps its ports blocked, tries again every second, shows the reason | – |
| The ASIC restarted | does not know | `erps_rt_ring_apply()` with `ERPS_APPLY_RESTART_ALWAYS`, or `erps ring R1 restart`, for each ring |
| A ring port was removed and created again | does not know | report it down, restart its rings, report it up |
| Your process ends or crashes | after a crash the switch stays as it was, but no R-APS leave it | start again soon; every ring begins with a blocked port |
| Memory of the library was overwritten | notices impossible states, blocks a port and starts the ring again; `internal_errors` counts it | look for the bug that did it |

## 11. Size and speed

Measured on x86-64 with gcc -O2; `make bench` measures yours.

| | |
|---|---|
| Code | 160 KB with all commands, runtime and CCM; 130 KB with `-Os` and `ERPS_PORT_LOG_MAX 3` |
| Memory | 142 KB for a runtime with default sizes, 10 KB with small ones (`erps_rt_opts_t`: 16 frames, 8 ports, 16 messages), and 15 KB for each ring, of which 11 KB are the history |
| Stack | at most 2 KB for one function; 16 KB for the whole thread are enough |
| Receive one R-APS | 30 ns in the core |
| A failure and the recovery, all rows and frames | 200 ns in the core, plus your platform functions |

Frames, events and timers never allocate memory; only commands and changes of the configuration do. In most switches the time to switch over is the time to notice the failure, plus
the time of `set_port_state()` and `flush_fdb()`. `show erps runtime` shows the longest of these calls.

## 12. Checklist

1. `--self-test` or `erps_rt_self_test()` passes.
2. Frames of a protected VLAN do not pass a blocked port, in both directions, also broadcast and unknown unicast.
3. R-APS (and CCM) arrive at the CPU on a blocked port, and while the CPU queue is full of other traffic.
4. A pulled cable is reported by `erps_rt_link()` within a few milliseconds.
5. `set_port_state()` returns an error when you make the SDK call fail, and `show erps` then shows `?`.
6. All protected VLANs, and no others, are in the configuration, the same on all nodes.
7. The R-APS VLAN carries nothing else.
8. `erps-hwtest` passes against the switch, see [HARDWARE-LAB.md](HARDWARE-LAB.md).
9. The interruption, measured with a traffic generator, is below your limit when a cable is pulled, plugged, and a node
   loses its power.
10. "platform errors" and "internal errors" in `show erps ring R1 counters` are 0 after all tests.

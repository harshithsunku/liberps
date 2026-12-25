# Integrate liberps in 7 steps

From the source to a protected ring on your switch. You write one file, `my_erps.c`, of about a hundred lines. Every step says
what you should see before you go on, and what to do if you see something else.

You need a switch that forwards by VLAN, an SDK that can send a frame, block a VLAN on a port and forget MAC addresses, and a
compiler for C11 or C++17. The functions named `sdk_...` stand for those of your SDK. The code and the commands of this page are
tested: they run in a ring of three simulated switches after every change of the library.

![The pieces](assets/draw/pieces.svg)

| Step | Result |
|---|---|
| [1. Get the library](#1-get-the-library) | it compiles in your build |
| [2. Write your functions](#2-write-your-functions) | the library can control your switch |
| [3. Pass events in](#3-pass-events-in) | it hears frames and link changes |
| [4. Start it](#4-start-it) | it runs in your NOS |
| [5. Test with one cable](#5-test-with-one-cable) | your functions are right |
| [6. Configure the ring](#6-configure-the-ring) | three switches, one ring |
| [7. Go live](#7-go-live) | a cable breaks and traffic goes on |

A few words that you will meet:

| Word | Meaning |
|---|---|
| RPL | ring protection link: the link that is blocked while the ring is whole. Its *owner* is the switch that blocks it |
| R-APS | the control frames in which the switches of a ring tell each other about failures |
| CCM | continuity check messages: both ends of a link send them all the time, so a dead link is noticed even if it looks "up" |
| FDB | the table of MAC addresses that a switch has learned. When the ring changes, it must forget them |
| Idle, Protection, Pending | the ring is whole; a link has failed; it is repaired, and the ring waits before it goes back |

## 1. Get the library

```sh
git clone https://github.com/harshithsunku/liberps && cd liberps
make amalgamation
ls build/amalgamation            # LICENSE  erps_port.h  liberps.c  liberps.h
```

The [releases](https://github.com/harshithsunku/liberps/releases) have the same four files as an archive.

Copy them into your source tree and add `liberps.c` to your build. It needs no compiler flags; on Linux, link with
`-pthread`. You use CMake or pkg-config? See [the other ways](INTEGRATION.md#1-get-it-into-your-build).

**You should see:** `cc -c liberps.c` ends without a warning.

| If not | Then |
|---|---|
| your system has no `pthread.h` | threads, mutexes and clock are macros in `erps_port.h`: [the porting header](INTEGRATION.md#8-the-porting-header) |
| your compiler is older than C11 | compile `liberps.c` as C++17, or with a newer compiler; the header works in both |

## 2. Write your functions

Three functions are required. They run in the thread of the library, one at a time, and no lock is held meanwhile.

```c
/* my_erps.c */
#include <stdio.h>
#include "liberps.h"
#include "sdk.h"                                /* your SDK */

/* Send one complete Ethernet frame, also out of a blocked port. */
static int my_tx(void *ctx, uint32_t port, const uint8_t *frame, size_t len)
{
    return sdk_packet_tx(port, frame, len);     /* 0 = sent */
}

/* Stop or allow forwarding in the VLANs of the ring. Return 0 only when it is done. */
static int my_set_port_state(void *ctx, const erps_ring_t *ring, uint32_t port,
                             unsigned block)
{
    for (unsigned vlan = 1; vlan <= 4094; vlan++)
        if (erps_vlans_has(&ring->config->vlans, vlan))
            if (sdk_vlan_port_forward(vlan, port, !(block & ERPS_BLOCK_TRAFFIC)) != 0)
                return -1;                      /* the library tries again */
    return 0;
}

/* Forget the MAC addresses that were learned on the two ring ports. */
static int my_flush_fdb(void *ctx, const erps_ring_t *ring)
{
    const erps_port_cfg_t *port = ring->config->cfg.port;
    /* the VLANs are an erps_vlans_t: ask it with erps_vlans_has(), as above */
    return sdk_fdb_flush(port[0].handle, port[1].handle, &ring->config->vlans);
}
```

The second one keeps your network free of loops. This is what the library does with its answer:

![Block, confirm, open](assets/draw/order.svg)

Three more are short, and with them your commands can say `eth1`:

```c
static int my_port_lookup(void *ctx, const char *name, uint32_t *port, uint8_t mac[6])
{
    return sdk_port_by_name(name, port) == 0 ? sdk_port_mac(*port, mac) : -1;
}

static int my_port_link(void *ctx, uint32_t port)
{
    return sdk_port_is_up(port);                /* 1 up, 0 down */
}

static int my_system_mac(void *ctx, uint8_t mac[6])
{
    return sdk_base_mac(mac);
}
```

**You should see:** the file compiles.

| Check this now | Why |
|---|---|
| a blocked port still sends and receives control frames | R-APS and CCM must pass it, or the ring cannot recover. Block *forwarding in a VLAN*, for example with a spanning tree state, not the port |
| an error of the SDK becomes a return value that is not 0 | if you report a block that did not happen, the ring opens the other port, and there is a loop |
| the function waits until the hardware is ready | the next steps of the protocol rely on it |

## 3. Pass events in

The library must hear two things from your switch: control frames and link changes. These calls never wait, so you can make them
in any callback of your SDK.

![Events go up, calls go down](assets/draw/events.svg)

```c
static erps_rt_t *rt;

static void on_packet(uint32_t port, const uint8_t *frame, size_t len)
{
    /* the whole frame, with its VLAN tag if it has one, without the FCS */
    erps_rt_rx(rt, port, frame, len);
}

static void on_link(uint32_t port, bool up)
{
    erps_rt_link(rt, port, up);
}

/* Called when the library is ready for events, and when it needs no more. */
static int my_open(void *ctx, erps_rt_t *runtime)
{
    rt = runtime;
    return sdk_register(on_packet, on_link);
}

static void my_close(void *ctx, erps_rt_t *runtime)
{
    sdk_unregister();                           /* waits for running callbacks */
}

static const erps_platform_t my_switch = {
    .abi = ERPS_PLATFORM_ABI,
    .flags = ERPS_PLATFORM_SW_RAPS_FORWARDING,  /* the library forwards R-APS */
    .tx = my_tx,
    .set_port_state = my_set_port_state,
    .flush_fdb = my_flush_fdb,
    .port_lookup = my_port_lookup,
    .port_link = my_port_link,
    .system_mac = my_system_mac,
    .open = my_open,
    .close = my_close,
};
```

The library copies the frame, so the buffer is yours again when `erps_rt_rx()` returns. Make both calls from a normal thread, not
from an interrupt.

Then tell your switch to send these frames to the CPU, in a queue of high priority, and not to forward them:

| Frame | Destination | EtherType | VLAN tag |
|---|---|---|---|
| R-APS | `01-19-A7-00-00-xx` | `0x8902` | the R-APS VLAN, here 100 |
| CCM, if the library checks the links | `01-80-C2-00-00-3x` | `0x8902` | none, unless you configure one |

| If your SDK | Then |
|---|---|
| takes the VLAN tag out of the frame | use `erps_rt_rx_pdu()` and give it the VLAN: [pass events in](INTEGRATION.md#4-pass-events-in) |
| cannot stop forwarding R-APS | leave out the flag in the table: [who forwards R-APS](INTEGRATION.md#who-forwards-r-aps) |
| has no link callback | ask it every few milliseconds, or let the continuity check watch the links |
| controls several switches, for example in a chassis | create one runtime for each. `ctx` is the pointer that you give to `erps_rt_create()`: keep `rt` and the number of the switch there, instead of the global variable |

## 4. Start it

![Four ways to run it](assets/draw/run-modes.svg)

Most systems take the first way, a thread inside their process:

```c
int my_erps_start(void)
{
    erps_rt_t *new_rt;
    if (erps_rt_create(&my_switch, NULL, NULL, &new_rt) != ERPS_OK)
        return -1;
    if (erps_rt_start(new_rt) == ERPS_OK)
        return 0;                               /* its thread is running */
    erps_rt_destroy(new_rt);
    return -1;
}

void my_erps_stop(void)
{
    erps_rt_destroy(rt);                        /* blocks the ports, ends the thread */
}
```

| You prefer | Call instead of `erps_rt_start()` |
|---|---|
| a task of yours, with your priority and stack | `erps_rt_run(rt)` in it |
| your event loop, no thread | `erps_rt_process(rt)` when `erps_rt_fd(rt)` is readable |
| a process of its own | write `int main(int c, char **v) { return erps_main(c, v, &my_switch, NULL); }` instead of these two functions |

Everything else on this page stays the same. More: [choose who runs it](INTEGRATION.md#3-choose-who-runs-it).

**You should see:** `my_erps_start()` returns 0, and nothing else happens. Without a ring, the library is quiet.

## 5. Test with one cable

Before there is a ring, the library tests your functions with two ports of **one** switch and one cable.

1. Choose two VLANs that nobody uses, here 100 for R-APS and 10 as the protected one. Create them in the switch, with both ports
   in them.
2. **Take both ports out of all other VLANs.** For them the cable would be a loop.
3. Connect the two ports with the cable.

![The self-test](assets/draw/self-test.svg)

```c
static void print(void *session, const char *text)
{
    fputs(text, stdout);                        /* or your CLI session */
}

/* Instead of my_erps_start(). Returns the number of failures. */
int my_erps_self_test(const char *port0, const char *port1)
{
    /* ports, a VLAN for R-APS, a protected VLAN, CCM interval. Use free VLANs. */
    const erps_self_test_t test = { port0, port1, 100, 10, ERPS_CC_10MS };
    erps_rt_t *new_rt;
    if (erps_rt_create(&my_switch, NULL, NULL, &new_rt) != ERPS_OK)
        return -1;
    int failures = erps_rt_self_test(new_rt, &test, print, NULL);
    erps_rt_destroy(new_rt);
    return failures;
}
```

**You should see**, for `my_erps_self_test("eth1", "eth2")`:

```
ok    clock        a wait of 20000 us takes 20056 us
ok    link         port0 eth1: handle 1, up; port1 eth2: handle 2, up
ok    r-aps        sent and received on both ports, also on the blocked one, after 0 ms
ok    blocking     set_port_state() takes up to 0.002 ms
ok    flush        flush_fdb() takes 0.002 ms
ok    ccm software both ends hear each other after 0 ms
ok    ccm software RDI of port0 is seen at port1 after 10 ms
ok    ccm software loss is noticed after 35 ms; 3.5 intervals are 35 ms
ok    ccm software and works again after 10 ms
ok    end          both ports are blocked, the ring is deleted
```

The times differ, and so does the duration: less than a second here, up to half a minute with slow CCM. Log messages about failures
are normal during the test, since it causes some.

| If you see | Look at |
|---|---|
| `link ... down` | the cable, `my_port_link()`, and whether `my_port_lookup()` returns the right number |
| `r-aps: nothing from port0 has arrived at port1` | in this order: does `sdk_packet_tx()` send it (look at the port counters)? Does the trap send it to the CPU? Does `on_packet()` get it with its VLAN tag? |
| ... only if the port is blocked | your function blocks the port and not the forwarding |
| `blocking: ... an error again and again` | the return value of `sdk_vlan_port_forward()`; does VLAN 10 exist? |
| `ccm: do CCM leave both ports and arrive?` | the trap for `01-80-C2-00-00-3x`; CCM have no VLAN tag |
| `note blocking: 3 calls reported an error at first` | your SDK was busy. Try again inside `my_set_port_state()` for a few milliseconds |

## 6. Configure the ring

Pass the lines that contain the word `erps` from your CLI, or from a file, to the library:

```c
bool my_cli_line(const char *line)
{
    /* prints the answer, or "% reason" */
    return erps_rt_exec(rt, line, print, NULL) == ERPS_OK;
}
```

Now three switches. In each of them, create VLANs 10 to 20 for your traffic and VLAN 100 for R-APS, with both ring ports in all of
them. No other port may be in VLAN 100. Then connect port `eth2` of each switch with `eth1` of the next, but **leave out the last
cable**, from switch 3 to switch 1, until all three are configured.

![Three switches in a ring](assets/draw/three.svg)

Switch 1 is the owner of the ring protection link (RPL). That is the link which is blocked as long as all is well:

```
erps ring R1 ring-id 1 raps-vid 100 port0 eth1 port1 eth2
erps ring R1 protected-vlans 10-20
erps ring R1 role owner rpl-port 0
erps ring R1 enable
```

Switch 2:

```
erps ring R1 ring-id 1 raps-vid 100 port0 eth1 port1 eth2
erps ring R1 protected-vlans 10-20
erps ring R1 enable
```

Switch 3 is at the other end of the RPL:

```
erps ring R1 ring-id 1 raps-vid 100 port0 eth1 port1 eth2
erps ring R1 protected-vlans 10-20
erps ring R1 role neighbour rpl-port 1
erps ring R1 enable
```

As long as the last cable is missing, `show erps` says `Protection` everywhere. Plug it in now. The ring goes to `Pending`, and
after 5 minutes to `Idle`. To skip that wait, enter `erps ring R1 clear` at the owner. All switches are in `Idle` at most 5 seconds
later.

**You should see**, with `show erps` at switch 1:

```
Ring         ID   VID   Role          State          Port0              Port1              Top request
R1           1    100   rpl-owner     Idle           eth1:B             eth2:F             R-APS(NR) 02:00:00:00:00:03 bpr1 @p1
```

`B` is blocked and `F` forwards. Switch 3 shows `eth2:B`, and switch 2 has no blocked port. The last column is what the ring has
acted on last: a message, a timer or a command, so it can be another one than here. Now a host at one switch reaches the hosts at the
others.

| If you see | Look at |
|---|---|
| `Not running` with a reason | the reason: a port name, a VLAN, a missing node ID |
| two switches in `Idle`, one still in `Pending` after 5 seconds | `show erps runtime` at that one: R-APS that belong to no ring. If the number keeps growing, its ring ID or R-APS VLAN differs. A few from the time before its configuration are normal |
| `?` behind a port state | your `set_port_state()` returns an error |
| frames run in circles | pull a cable, then: is every VLAN that the ring ports carry in `protected-vlans`, on all switches? |

## 7. Go live

Start a ping between two hosts, then pull a cable.

![A failure, step by step](assets/draw/timeline.svg)

**You should see** almost no loss, and `Protection` on all three switches. `show erps ring R1 history` tells the story: what happened, when,
and why. When you plug the cable in again, the ring goes to `Pending`, waits until the link has proved to be stable (5 minutes), and
returns to `Idle`.

**Watch the links.** A cable can be dead while both ends show "up": one fibre of two is broken, or there is a media converter in between. The
continuity check finds that. Give each link a name, and each of its ends a number. At switch 1:

```
erps ring R1 disable
erps ring R1 continuity-check port 0 meg-id icc LINK31 mep 1 peer 2
erps ring R1 continuity-check port 1 meg-id icc LINK12 mep 2 peer 1
erps ring R1 continuity-check interval 100ms mode software
erps ring R1 enable
```

At the other end of a link the name is the same, and the two numbers change places. `show erps continuity-check` shows each link.

If your chip can send and check these messages itself, 3.33 ms or 10 ms are possible: [continuity check in the ASIC](OFFLOAD.md).

**Before you ship:**

1. The self-test passes on each of your switch models.
2. Frames of a protected VLAN do not pass a blocked port, in both directions, also broadcast. The self-test cannot see this;
   [erps-hwtest](HARDWARE-LAB.md) or a traffic generator can.
3. The interruption, measured with traffic, is below your limit when a cable is pulled, plugged, and when a switch loses its
   power.
4. `show erps ring R1 counters` shows 0 platform errors after all that.
5. `show running-config erps` is saved with the configuration of your switch.

**Where to go from here**

| You want to | Read |
|---|---|
| know every function and rule | [INTEGRATION.md](INTEGRATION.md) |
| let the chip check the links | [OFFLOAD.md](OFFLOAD.md) |
| test your switch against a virtual ring | [HARDWARE-LAB.md](HARDWARE-LAB.md) |
| know every command | [COMMANDS.md](COMMANDS.md) |

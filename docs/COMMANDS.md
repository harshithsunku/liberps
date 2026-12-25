# Command reference

The same commands work everywhere: in `erpsctl`, in the configuration file of `erpsd`, in `erps-node` and `erps-sim`, and in
the CLI of your NOS if it calls `erps_rt_exec()`. `help` prints this list, and `erps_rt_commands()` returns it to a program.

- Lines that are empty or begin with `!` or `#` are ignored.
- An error is a line that begins with `%`. A script stops at the first one and says in which line it was.
- `<dur>` is a time: `500ms`, `5s`, `5m`, `1h`; a number alone is in milliseconds.
- `json` at the end of a `show` command gives the same information for programs.

## A first ring

On each node, with other port names if needed:

```
erps ring R1 ring-id 1 raps-vid 100 port0 eth1 port1 eth2
erps ring R1 protected-vlans 10-20,30
erps ring R1 role owner rpl-port 0
erps ring R1 enable
```

The `role` line is for one node only: the one that blocks the ring protection link while all is well. The node at the other
end of that link gets `role neighbour`, all others get none. Several settings may be on one line. An order is not required,
except that the ring must be complete before `enable`.

## Configure a ring

**Always needed**

| Command | Meaning |
|---|---|
| `erps ring <name> ring-id <1-239> raps-vid <1-4094> port0 <port> port1 <port>` | creates the ring. The R-APS VLAN carries only R-APS |
| `erps ring <name> protected-vlans [add\|remove] <list>` | the VLANs that the ring protects, for example `10-20,30`; the same on all nodes |
| `erps ring <name> enable\|disable` | start, stop. `disable` leaves the ports as `shutdown-action` says |
| `no erps ring <name>` | disable and delete |

**Role and identity**

| Command | Meaning |
|---|---|
| `erps ring <name> role owner\|neighbour\|none [rpl-port <0\|1>]` | role on the ring protection link, and which port is on it |
| `erps ring <name> node-id <mac>\|auto` | a MAC address that is unique in the ring. `auto`: the one of the switch |
| `erps ring <name> mel <0-7>` | MEG level of the R-APS (7), the same on all nodes |
| `erps ring <name> pcp <0-7>` | 802.1Q priority of the R-APS (7) |
| `erps ring <name> compat-version <1\|2>` | 1 if the ring has nodes that know only the first edition of G.8032. Then there are no forced and manual switches |

**Behaviour**

| Command | Meaning |
|---|---|
| `erps ring <name> revertive\|non-revertive` | go back to the ring protection link after a repair (default), or stay |
| `erps ring <name> timers [wtr <dur>] [guard <dur>] [holdoff <dur>]` | wait to restore 1 to 12 min (5 min); guard 10 ms to 2 s (500 ms); hold-off 0 to 10 s (0) |
| `erps ring <name> init-timer wtr\|wtb` | timer of the owner after a start. `wtb` is faster when all nodes start together: guard time + 5 s instead of 5 min |
| `erps ring <name> relaxed-timers on\|off` | allow values that the standard does not, for a lab |
| `erps ring <name> sw-forwarding on\|off` | the library forwards R-APS between the ring ports. Platforms that need it for all rings switch it on themselves |
| `erps ring <name> shutdown-action block\|keep\|forward` | ring ports after `disable`, delete and the end of the process: `block` (default) is always safe; `keep` leaves them as they are, for a planned restart; `forward` opens both, which is a loop unless something else prevents it |
| `erps ring <name> fop-pm on\|off \| fop-to on\|off \| fop-timeout <dur>` | alarms "failure of protocol": two owners in the ring (on), no R-APS arrive for the time `fop-timeout` (off, 17.5 s) |

**Continuity check** of the two ring links with CCM. Reference: [OFFLOAD.md](OFFLOAD.md).

| Command | Meaning |
|---|---|
| `erps ring <name> continuity-check mode off\|software\|hardware\|auto` | who sends and checks CCM (`off`) |
| `erps ring <name> continuity-check [port <0\|1>] meg-id icc <text>\|ieee [<domain>/]<name>\|hex <digits>` | name of the link, the same at both ends: 1 to 13 letters and digits, a name as in 802.1ag, or all 48 octets |
| `erps ring <name> continuity-check port <0\|1> mep <1-8191> peer <1-8191>` | our number on this link and that of the other end; exchanged there |
| `erps ring <name> continuity-check [port <0\|1>] interval 3.33ms\|10ms\|100ms\|1s\|10s\|1min\|10min` | the same at both ends (`10ms`). A loss is noticed after 3.5 intervals |
| `erps ring <name> continuity-check [port <0\|1>] level <0-7> \| vlan <1-4094\|untagged> \| priority <0-7>` | MEG level and tag of the CCM (`0`, `untagged`, `7`) |

Without `port` a setting is for both links. Its words may follow each other, but nothing else may follow them on the line.

**While the ring runs** these change at once: `timers`, `revertive`, `shutdown-action`, `debug`, and `protected-vlans` if the
platform can (`erpsd` can). For everything else, `disable` the ring first; the command tells you so.

## Operate

| Command | Meaning |
|---|---|
| `erps ring <name> force-switch port <0\|1>` | block this port, open the others in the ring, even if a link has failed. Can cut the ring |
| `erps ring <name> manual-switch port <0\|1>` | the same, but a failure has priority |
| `erps ring <name> clear` | end a forced or manual switch of this node; at the owner also: go back now, without waiting for the timer |
| `erps ring <name> flush-event` | tell all nodes to forget their MAC addresses |
| `erps ring <name> restart` | stop and start with both ports blocked in between, to program the switch again |

A command that cannot have an effect now is refused with the reason, for example
`% manual-switch rejected: a higher-priority local request is active`.

## Show

| Command | Shows |
|---|---|
| `show erps [summary] [json]` | one line for each ring |
| `show erps ring <name> [detail\|status\|config\|counters\|history\|continuity-check] [json]` | one ring; `detail` is all of it |
| `show erps continuity-check [json]` | the CCM sessions: state, where they run, what the last wrong CCM contained |
| `show erps log [<count>]` | the last messages, wherever the log goes |
| `show erps runtime [json]` | queues, lost frames, delays, the slowest platform function |
| `show erps tech-support` | everything, to send to somebody who can help |
| `show debugging erps` | log levels, and which debug messages are on |
| `show running-config erps [ring <name>]` | the configuration as commands. Saved to a file, it is a configuration file |
| `show version` | version of the library |

```
> show erps
Ring         ID   VID   Role          State          Port0              Port1              Top request
R1           1    100   rpl-owner     Idle           eth1:B             eth2:F             WTR-expires
B = blocked, F = forwarding, ? = not confirmed by the switch yet, ! = failed
```

![The states of a ring](assets/draw/states.svg)

These are the usual ways. A failure or a forced switch may also come while the ring is pending, or during a manual switch. A ring
starts in `Pending`.

- **State:** one of these, or `Disabled`, or `Not running`: the ring is enabled but could not start. The reason
  follows, its ports are blocked, and the library tries again every second. `cannot end` with a reason means that a ring was
  disabled or restarted, but the switch has not blocked its ports: there may be a loop. The library tries again every 100 ms.
- **`?`** The platform has not confirmed this port state, usually because the SDK returned an error. The call is repeated.
- **`!`** The port has failed: link down, continuity check, or reported by your NOS. `show erps ring <name>` says which.
- **`stale`** in the continuity check: the hardware does not answer any more, and the state is the last one known.

The history is the best tool to find out why a ring did something. Each line is a row of Table 10-2 of the standard: time,
state before and after, what triggered it, what was done, ports before and after (`B` blocked, `-` open):

```
> show erps ring R1 history
#3 t=300.000000 E->A row 66 WTR-expires [tx] ports -B->-B tx=R-APS(NR,RB,DNF) 02:00:00:00:00:04 bpr1
#4 t=360.001050 A->B row 7 R-APS(SF) 02:00:00:00:00:03 bpr0 @p0 [unblock-p1 stop-tx] ports -B->--
#5 t=360.001100 B->B row 21 R-APS(SF) 02:00:00:00:00:02 bpr1 @p1 [] ports --->-- (x4 more, last t=360.007766)
```

Read #4: at 360 s the owner was in Idle (A). An R-APS "signal fail" from the node with the ID ...03 arrived at port 0. The
owner opened its port 1 and stopped sending. It is in Protection (B) now.

| In the history | Meaning |
|---|---|
| `A` `B` `C` `D` `E` | Idle, Protection, Manual-switch, Forced-switch, Pending |
| `R-APS(SF)`, `(FS)`, `(MS)` | another node reports a failed link (signal fail), a forced switch, a manual switch |
| `R-APS(NR)` | no request: the node has nothing to report any more |
| `RB`, `DNF` | the ring protection link is blocked; do not flush the MAC addresses |
| `bpr0`, `bpr1` | the port that the sender has blocked |
| `@p0`, `@p1` | the port at which the message arrived |

## Debug

| Command | Meaning |
|---|---|
| `debug erps [ring <name>] fsm\|prio\|rx\|tx\|timer\|flush\|port\|cc\|platform\|cli\|all` | messages of one part of the library, whatever the log level is. Each command adds one |
| `no debug erps [ring <name>] [<category>\|all]` | switch them off |
| `debug erps [ring <name>] level error\|warning\|notice\|info\|debug\|trace` | log level (`notice`) |
| `clear erps [ring <name>] counters\|history` | counters to 0, forget the history |
| `clear erps log` | forget the kept messages |

Without a ring name the command is for all rings that exist, for new ones, and for the runtime itself.

| Category | Shows |
|---|---|
| `fsm`, `prio` | each executed row of the state machine; which request has won |
| `rx`, `tx` | each R-APS |
| `timer`, `flush`, `port` | timers; flushing; blocking and signal fail |
| `cc` | the continuity check |
| `platform` | each call of a platform function and its result |
| `cli` | commands and changes of the configuration |

## erpsctl

```
erpsctl [-s socket] [command]
```

- `erpsctl show erps` runs one command; the exit code is 0 if it worked.
- `erpsctl < file` runs a script, `erpsctl` alone reads commands from the terminal.
- `erpsctl monitor` prints all messages as they come, until Ctrl-C.
- The default socket is `/run/erpsd.sock`.

**The protocol of the socket**, for your own client: a Unix stream socket. Send one command per line, at most 2047 octets. The
answer is the output of the command, then the octet `0x1E`, the result as a decimal number (0 or a negative `erps_err_t`) and a
newline. A connection can carry any number of commands. Whoever may write to the socket may do everything; its mode is
0660.

## help

| Command | Meaning |
|---|---|
| `help` | all commands, also those of your platform |

`erps-node` adds commands for its simulated switch ([HARDWARE-LAB.md](HARDWARE-LAB.md#2-one-node-by-hand)).

## erps-sim

The simulator runs a whole ring in virtual time. The rings of the nodes are called `n0`, `n1`, ..., and all commands above
work on them. In addition:

| Command | Meaning |
|---|---|
| `sim create <nodes> [option]...` | build a ring. Link *i* goes from port 1 of node *i* to port 0 of the next node; the last node owns the ring protection link. Options: `owner <n>`, `no-neighbour`, `non-revertive`, `compat <1\|2>`, `wtr`, `guard`, `holdoff <dur>`, `delay`, `jitter <us>`, `loss <0..1>`, `seed <n>`, `id <node> <octet>` |
| `run <dur>` | let time pass |
| `link <i> down\|up [cw\|ccw]` | break or repair a link, in both directions or one |
| `node <i> down\|up` | power off, power on |
| `node <i> fs <0\|1> \| ms <0\|1> \| clear` | operator commands |
| `show` | the ring in one line: `n2:B[-B]` is node 2 in Protection (B) with port 1 blocked |
| `events on\|off`, `log <level>\|off` | what is printed while time passes |
| `pcap <file>\|off` | write all R-APS for Wireshark |
| `expect state <node> <A-E>`, `expect blocked <node> <0\|1> yes\|no`, `expect no-loops` | for scripts: the exit code is not 0 if this is wrong |

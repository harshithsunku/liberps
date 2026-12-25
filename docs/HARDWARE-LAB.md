# Simulator and hardware lab

Three programs, from no hardware at all to a real switch:

| Program | What it is | Use it to |
|---|---|---|
| `erps-lab` | a ring of processes on one computer, with one command | see a ring work, break links, measure interruptions |
| `erps-node` | one node of a ring as a process: protocol, switch, ports | build your own topology; put a virtual node next to a real switch |
| `erps-hwtest` | plays the rest of the ring for one real switch | test a switch of any make, with pass or fail |

`erps-node` runs the same runtime and the same commands as `erpsd` and your NOS. Only its platform table is different: a small
switch with VLANs, MAC learning and blocking, and a simulated ASIC that can send and check CCM.

There is a fourth one, `erps-sim`, which simulates rings in virtual time inside one process: hours in milliseconds. It is
for tests of the protocol, not of integrations.

## 1. A ring on your PC

Needs Linux and Python 3, no root.

```
$ make
$ tools/erps-lab start 4 --cc hardware
$ tools/erps-lab status
node 1   Idle           w: blocked                          e: open
node 2   Idle           w: open                             e: open
node 3   Idle           w: open                             e: open
node 4   Idle           w: open                             e: blocked
```

Link *i* goes from port `e` of node *i* to port `w` of the next node. The last link, from node 4 to node 1, is the ring
protection link: blocked at both ends while the ring is whole.

Now a link that loses everything while both ends still show "up", with test frames running (one per millisecond):

```
$ tools/erps-lab traffic 3 --from 2 & sleep 1; tools/erps-lab cut 2 --silent; wait
node 2 to 1: received 3000, lost 0, twice 0, longest interruption 0 frames, 0.0 ms
node 2 to 3: received 2970, lost 30, twice 0, longest interruption 30 frames, 31.1 ms
node 2 to 4: received 2970, lost 30, twice 0, longest interruption 30 frames, 31.0 ms
```

31 ms are the 3.5 intervals of 10 ms that the continuity check needs. "Twice" is a frame that arrived two times: with a loop
this number explodes. Frames missing before the first one or after the last one that arrived are named separately, and a node
that has received nothing says so.

| Command | |
|---|---|
| `cut 2`, `heal 2`, `heal` | pull out the cable of link 2, repair it, repair all |
| `cut 2 --silent --from 3` | only the frames that node 3 sends into it are lost |
| `kill 3`, `boot 3` | power off, power on |
| `ctl 1 show erps ring R1 history` | any command, at node 1 |
| `start 4 --cc mixed` | software at one end of each link, ASIC at the other |
| `start 4 --capture` | write the frames of each node for Wireshark |

`make lab-check` runs 4 and 16 nodes through many failures and checks that nothing is lost for longer than allowed.

## 2. One node by hand

```
erps-node [--asic] <port>=<link> <port>=<link> [options of erpsd]
```

| Link | Connects to |
|---|---|
| `e=udp:40001:40002` | another `erps-node` on this computer: we receive on UDP port 40001 and send to 40002 |
| `e=udp:40001:192.0.2.7:40001` | an `erps-node` on another computer or VM |
| `e=if:eth1` | a network interface with real frames: a cable, a switch. Needs root or `CAP_NET_RAW` |

All options of `erpsd` work: `-c` for a configuration file, `-s` for the control socket, `--self-test`. `--host h=if:eth3`
adds a port that is not part of the ring, for a computer that uses the network. `help` shows the additional commands:

```
node port e down                          pull out the cable
node port e loss 100 0                    lose everything that arrives; the link stays up
node traffic vlan 10                      send test frames
node asic refuse on                       the chip refuses sessions
node asic lose 3                          it loses the next three events
node asic delay 200                       it delivers events 200 ms late
show node
```

`show node` counts the frames, and says for how long the computer did not let the node run. If that is many milliseconds, a
slow reaction is the computer's fault, not that of the ring.

## 3. A real switch in a virtual ring

A PC or a VM with two network ports becomes the rest of the ring:

```
            ┌───────────── real switch ─────────────┐
            │ ring port 1               ring port 2 │
            └─────┬───────────────────────────┬─────┘
                  │ cable                     │ cable
                 eth1                        eth2
        node B:  w ─── e ──── udp ──── w ─── e  : node C (RPL owner)
                     Linux PC or VM
```

```sh
# node B
erps-node w=if:eth1 e=udp:40001:40002 -s /tmp/b.sock -c b.conf
# node C
erps-node w=udp:40002:40001 e=if:eth2 -s /tmp/c.sock -c c.conf
```

`b.conf`, and `c.conf` with another `node-id` and the role line:

```
erps ring R1 ring-id 1 raps-vid 100 port0 w port1 e protected-vlans 10
erps ring R1 node-id 02:00:00:00:00:0b
! only in c.conf:  erps ring R1 role owner rpl-port 0
erps ring R1 enable
```

**The network ports of the PC**

- Give them no IP address and put them in no bridge: `ip addr flush dev eth1; ip link set eth1 up promisc on`.
- Switch off what combines or changes frames: `ethtool -K eth1 gro off lro off rxvlan off txvlan off`.
- NetworkManager or systemd-networkd must leave them alone.
- Between virtual interfaces (veth), frames of a program may have unfinished checksums: `ethtool -K <veth> tx off` at the
  computer that sends them.

**In a VM** the hypervisor has to pass everything on:

- Best is a network card that belongs to the VM (PCI passthrough, SR-IOV with a trusted virtual function).
- With a Linux bridge on the host: one bridge for each cable, with only the physical port and the port of the VM in it,
  and `vlan_filtering` 0. Then it forwards R-APS and CCM; with VLAN filtering it would drop the R-APS VLAN.
- With another virtual switch on the host: allow promiscuous mode and foreign source addresses ("forged transmits", "MAC
  address changes") for the port of the VM, and pass all VLANs with their tags.
- The link state of the cable does not reach the VM in most setups. Use the continuity check.
- Look first whether both kinds of frames arrive: `erps-hwtest listen`, or `tcpdump -e -i eth1 ether proto 0x8902 or vlan`.

**Times.** A VM is not a real-time system. With 10 ms CCM a pause of 35 ms looks like a failure; use 100 ms for functional
tests. The simulated ASIC of `erps-node --asic` tells late timers apart from lost CCM and is less sensitive. For times
that you want to quote, measure with a traffic generator.

## 4. Test a switch: erps-hwtest

The same cables, but instead of real nodes a test program that knows what the switch has to do. It needs only Python 3 and
`CAP_NET_RAW`; copy the one file [erps-hwtest](../tests/hw/erps-hwtest) to the PC.

**Only listen**, which is safe in a network in use:

```
$ erps-hwtest listen --west eth1 --east eth2
    0.0020 west  R-APS(NR,RB) ring 1 node 02:00:00:00:ee:01 level 7 version 1 VLAN 100 priority 7
    0.0395 west  CCM MEP 2 MEG b'\x01 \rWEST' interval 100ms level 0 no VLAN
```

**Test.** Configure the switch as a node without a role, with the ring ID, R-APS VLAN and protected VLAN that you give to the
program (defaults 1, 100, 10), and with a continuity check named as in the options:

```
erps ring R1 ring-id 1 raps-vid 100 port0 eth1 port1 eth2 protected-vlans 10
erps ring R1 continuity-check port 0 meg-id icc WEST mep 2 peer 1 interval 100ms
erps ring R1 continuity-check port 1 meg-id icc EAST mep 4 peer 3 interval 100ms
erps ring R1 continuity-check mode hardware
erps ring R1 enable
```

```
$ erps-hwtest run --west eth1 --east eth2 --allow-inject --ccm-west WEST:1:2 --ccm-east EAST:3:4
ok    idle
ok    forward
ok    switch     SF after: west 269 ms, east 338 ms
ok    format     version 1, priority 7, burst in 6.6 ms
ok    recover
ok    foreign
ok    forced
ok    ccm        one every 100.0 ms, 100.0 ms
ok    rdi
ok    wrong-meg
ok    wrong-mep
erps-hwtest: 11 of 11 tests passed
```

The time after "SF after" contains the 3.5 intervals that the switch needs to notice the failure. `--limit` (default 50 ms) is
what it may need after that. `erps-hwtest list` says what each test does. Name some at the end of the line to run only these.

Without a continuity check, leave out `--ccm-west` and `--ccm-east`: the test then switches its own network port off to break
the link, which needs `CAP_NET_ADMIN`. If this computer is so slow at that that the time of the switch cannot be measured, the
test says so.

> **Never run it in a network in use.** It says that links have failed, and other switches of the ring would open their ports.
> That is why nothing is sent without `--allow-inject`.

The program does not use liberps, so it also tests switches with other implementations of G.8032, before you connect them to
yours.

## 5. Order of a test on new hardware

1. `--self-test` on the switch with one cable ([INTEGRATION.md](INTEGRATION.md#5-test-it-with-one-cable)).
2. `erps-hwtest run` against it, first without CCM, then with.
3. The virtual ring of section 3: forced and manual switch, cable out and in, power off, all with traffic. Look at
   `show erps ring R1 history` on both sides.
4. A ring of real switches, and a traffic generator for the interruption times.

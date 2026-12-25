# Linux: erpsd

`erpsd` runs rings on Linux bridges. It is a complete daemon and needs no code from you: a bridge, a configuration file,
`erpsctl` to look at it. `erpsd` is also the reference for writing a platform: it uses only the public interface
([lnx.c](../src/platform/linux/lnx.c)).

## Install

```sh
make && sudo make install PREFIX=/usr/local
sudo cp /usr/local/share/doc/liberps/erpsd.conf /etc/erpsd.conf     # then edit it
sudo systemctl daemon-reload && sudo systemctl enable --now erpsd
```

This installs `erpsd`, `erpsctl`, a systemd unit and a sample configuration. The unit gives the daemon the two capabilities that
it needs, `CAP_NET_ADMIN` and `CAP_NET_RAW`, and nothing else. systemd waits until the configuration is in effect
(`Type=notify`). A ring that cannot start is an error, and the daemon is started again.

## The bridge

![ERPS on a Linux bridge](assets/draw/linux.svg)

```sh
ip link add br0 type bridge vlan_filtering 1 vlan_default_pvid 0
ip link set eth1 master br0
ip link set eth2 master br0
ip link set br0 up; ip link set eth1 up; ip link set eth2 up
```

- Both ring ports are in the same bridge, and it has `vlan_filtering 1`.
- **Do not put the protected VLANs on the ring ports.** `erpsd` does it as soon as there can be no loop, and takes them away to
  block a port. If someone else adds one to a blocked port, `erpsd` removes it and says so in the log.
- **Do not put the R-APS VLAN into the bridge at all.** `erpsd` receives and forwards R-APS itself.
- **No other VLAN on both ring ports, and no PVID.** The ring blocks only its protected VLANs, so any other VLAN that all nodes
  forward is a loop. A new bridge port is in VLAN 1: avoid that with `vlan_default_pvid 0`, or remove it with `bridge vlan del dev
  eth1 vid 1`. `continuity-check mode software` refuses ring ports with a PVID, because the bridge would forward the CCM.
- Leave spanning tree off on this bridge (the default). It does not know about the ring.

## Configure and run

```
erps ring R1 ring-id 1 raps-vid 100 port0 eth1 port1 eth2
erps ring R1 protected-vlans 10,20-29
erps ring R1 role owner rpl-port 0
erps ring R1 enable
```

```
$ erpsctl show erps
Ring         ID   VID   Role          State          Port0              Port1              Top request
R1           1    100   rpl-owner     Idle           eth1:B             eth2:F             WTR-expires
```

All commands: [COMMANDS.md](COMMANDS.md). Options of the daemon:

| Option | |
|---|---|
| `-c`, `--config FILE` | commands to run at the start |
| `-s`, `--socket PATH` | control socket (`/run/erpsd.sock`, mode 0660: use `erpsctl` as root, or give the group of the socket to your operators) |
| `-l`, `--level LEVEL` | log level (`notice`). The log goes to stderr |
| `-n`, `--keep-ports` | leave the ring ports as they are at the end |
| `-t`, `--self-test PORT0,PORT1[,...]` | test this computer with one cable between two ports, then end. The ports must be in no VLAN that is in use: the cable would be a loop |

**At the end** (SIGTERM, SIGINT) `erpsd` blocks the ring ports, so that nothing can loop while nobody watches. For a restart
that traffic survives, use `-n` or `shutdown-action keep`: the ports stay as they are, and the new process takes over.

**The node ID** is the MAC address of the bridge unless you set `node-id`.

## Continuity check

Without it, `erpsd` sees only failures that change the link state. `continuity-check mode auto` finds the others:

| Mode | Who sends and checks CCM |
|---|---|
| `software` | `erpsd` |
| `hardware` | the kernel: bridge CFM, since Linux 5.11, if it was built with `CONFIG_BRIDGE_CFM` |
| `auto` | the kernel if it can, otherwise `erpsd` |

**Which interval?** Begin with 100 ms. With 10 ms a loss is noticed after 35 ms, but a computer that is busy for that long looks
like a broken link. `erpsd` needs real-time priority for it: there is a commented line in the systemd unit.

What the kernel can and cannot do:

- One session for each port, only without a VLAN tag. Other wishes: `software`, or `auto`.
- It keeps every CFM frame of our level and below that arrives on this port, in all VLANs, and does not forward it. If others
  use CFM through this bridge, stay with level 0, the default.
- It does not say when a wrong CCM arrives (another MEG ID or MEP ID) as long as the right ones come too. `erpsd` in mode
  `software` does.
- If `erpsd` dies, the kernel stops sending after 10 s, so the neighbours notice. A new `erpsd` removes what the dead one has
  left.
- If another program has a CFM instance on the port, `hardware` refuses.

## What happens when

| Event | Result |
|---|---|
| A port is deleted, or taken out of the bridge | the port has failed, and counts as blocked: it forwards nothing |
| It comes back into the bridge | `erpsd` gives it the right VLANs, then uses it |
| An interface with the same name is created again | the rings on it start again with the new one |
| Both ports move to another bridge | the same. If another ring still has one of them in the old bridge, the ring waits until that has moved too or is deleted |
| Somebody switches off `vlan_filtering` | the bridge forwards everything then, also on blocked ports. `erpsd` cannot stop that; it writes the error `there may be a loop` |
| A ring cannot start with the new interfaces | it stays enabled, `show erps` says why, and it is tried again every second |
| The kernel drops link events under load | `erpsd` notices, says `lost link events`, and reads all states again |
| Sending fails because the port is down or its queue is full | the frame is lost, as on a wire. Not an error |

## Limits

- Linux bridges only. For a switch chip that the kernel does not drive, see [INTEGRATION.md](INTEGRATION.md). Bridges with
  `switchdev` drivers were not tested.
- To forget MAC addresses, `erpsd` asks the kernel once per VLAN and port, with many requests in one message. Kernels before
  6.0 cannot do this: `erpsd` lists the addresses and deletes them one by one, at most 8192 at a time.
- `erpsd` waits for answers of the kernel, at most 5 s.
- The normal scheduler gives no guarantee for 50 ms. For products use an ASIC that forwards, and measure.

## Tests

`make e2e` needs no root: each script builds its own network namespaces.

| Script | Tests |
|---|---|
| [ring4.sh](../tests/linux/ring4.sh) | four `erpsd` on four bridges: Idle, no storm, failure, recovery, end |
| [node.sh](../tests/linux/node.sh) | one `erpsd` and a neighbour that is played: commands, VLAN tags, lost link events, vanishing interfaces, the sample configuration |
| [cc.sh](../tests/linux/cc.sh) | continuity check: the kernel at one end, `erpsd` at the other; failures in one direction, a killed daemon |
| [move.sh](../tests/linux/move.sh) | two rings whose ports move between bridges again and again |
| [mixed.sh](../tests/linux/mixed.sh) | `erpsd` and two kinds of `erps-node` in one ring, with hosts that send traffic |
| [hw.sh](../tests/linux/hw.sh) | `erps-hwtest` against our own nodes, and against a bridge without ERPS, which must fail |
| [selftest.sh](../tests/linux/selftest.sh) | `erpsd --self-test` |

They need `ip`, `bridge`, Python 3, and a kernel that allows user namespaces without root.

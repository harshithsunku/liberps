# Security

## Report a fault

**Please do not open a public issue for it.** Use
[Report a vulnerability](https://github.com/harshithsunku/liberps/security/advisories/new): only the maintainers can read it.

Say which version you use, what an attacker sends or does, and what happens. A capture file, or an input for one of the
fuzzers, helps most. You get an answer there, and your name in the changelog if you like.

**What counts:** a frame, a command or an answer of the hardware that crashes the library, reads or writes foreign memory,
stops it, or makes it open a loop.

## Supported versions

The latest release gets fixes. Before 1.0 there are no fixes for older ones.

## What liberps protects against, and what it cannot

| | |
|---|---|
| Malformed R-APS and CCM | every field is checked before it is used; the decoders and the receive path are fuzzed |
| Floods of control frames | the queues have fixed sizes, and the work per frame is limited |
| Commands to `erpsd` | everybody who may write to the control socket may change the ring. It belongs to the user of `erpsd`, with mode 0660 |
| **Valid, but forged R-APS and CCM** | **no protection.** G.8032 and CCM have no authentication: whoever can send into the R-APS VLAN can open and close ports. liberps raises an alarm for a second RPL owner and for CCM from a wrong neighbour, but it cannot tell a forged frame from a real one |

So keep strangers out of the control VLAN. On a real switch:

- Let the R-APS VLAN exist on the two ring ports only.
- Drop frames to `01-19-A7-00-00-xx` and `01-80-C2-00-00-3x` that arrive at ports for customers.
- Limit the rate of these frames towards the CPU, per port.

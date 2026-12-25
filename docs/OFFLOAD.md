# Continuity check: in software or in the ASIC

A ring switches when a link fails. The link state shows most failures, but not all: a fibre broken in one direction, a
broken path through a transmission system, a port that is up and forwards nothing. The **continuity check** finds these.
Both ends of a link send each other a CCM (ITU-T G.8013/Y.1731, IEEE 802.1ag) at a fixed interval; when they stop, the link
has failed.

This guide is for those who connect liberps to a switch chip that can send and check CCM by itself. The reference is
[erps_cc.h](../include/erps/erps_cc.h) and the part "continuity check in hardware" of
[erps_rt.h](../include/erps/erps_rt.h).

![A failure, step by step](assets/draw/timeline.svg)

## What runs where

![Continuity check in software or in the ASIC](assets/draw/ccm.svg)

| Message | Mode `software` | Mode `hardware` |
|---|---|---|
| **CCM**: send, watch for loss | the library | **the ASIC**. The CPU hears only about changes |
| **R-APS**: tell the other nodes | the library | the library: what it says comes from the state machine |

The mode is a setting of each ring. The state machine gets the same signal fail in all modes, and the tests run the same
failures in both to prove that the ring does the same.

| `continuity-check mode` | Meaning |
|---|---|
| `off` (default) | link state only, and what your own CFM process reports with `erps_rt_sf()` |
| `software` | the library sends and checks |
| `hardware` | the ASIC does. If it refuses, the ring does not start, and the reason is shown. Nothing changes silently |
| `auto` | the ASIC if it can, otherwise the library; decided for each port. `show erps continuity-check` says which |

**Which interval?** A loss is noticed after 3.5 intervals, so 35 ms with the default of 10 ms and 12 ms with 3.33 ms. In
software use 100 ms or more, unless the ERPS thread has real-time priority: if it does not get the CPU for 25 ms or more, the
*neighbour* may see a loss. Both ends must use the same interval.

```
erps ring R1 continuity-check port 0 meg-id icc LINK12 mep 1 peer 2
erps ring R1 continuity-check port 1 meg-id icc LINK41 mep 2 peer 1
erps ring R1 continuity-check interval 10ms mode auto
```

Each link has a name of its own (the MEG ID), the same at both ends, and two MEP IDs, exchanged at the other end. A cable in
the wrong port is then found at once.

## The functions you write

| Function | Task |
|---|---|
| `cc_create(ctx, session)` | start a session: send CCM, watch the peer. An error means "this chip cannot"; undo everything first |
| `cc_delete(ctx, id)` | end it: no more CCM when this returns |
| `cc_set_rdi(ctx, id, on)` | set or clear the RDI flag in the CCM that are sent: "I have a problem with this link" |
| `cc_get(ctx, id, &state)` | read the state now. Asked once a second and after lost events |
| `cc_check(ctx, session)` | optional: could this session run? For chips on which a failed attempt disturbs others |

`cc_create` and `cc_delete` are required for offload, the others are strongly recommended: without `cc_set_rdi` the peer does
not hear about a port that failed for another reason, and without `cc_get` an event that the SDK loses is lost for good.

`erps_cc_session_t` has everything the hardware needs: the port, the 48 octets of the MEG ID as they are in the frame, level,
both MEP IDs, interval (also in microseconds), VLAN and priority, both MAC addresses, and the **session ID** that you give
back with each event.

Your SDK callback passes changes on, from any thread:

```c
erps_rt_cc_event(rt, id, ERPS_CC_LOC, 0);            /* CCM stopped */
erps_rt_cc_event(rt, id, 0, ERPS_CC_LOC);            /* CCM are back */
erps_rt_cc_event(rt, id, state, ERPS_CC_ALL);        /* or: the complete state */
```

| Bit | Meaning | Signal fail |
|---|---|---|
| `ERPS_CC_LOC` | loss of continuity: no valid CCM for 3.5 intervals | yes |
| `ERPS_CC_WRONG_LEVEL`, `_WRONG_MEG`, `_WRONG_MEP` | CCM of somebody else: wrong cable or configuration | yes |
| `ERPS_CC_WRONG_INTERVAL`, `_WRONG_PRIORITY` | the peer is configured differently | no, only shown. But CCM with a wrong interval are not valid, so `LOC` follows |
| `ERPS_CC_RDI` | the peer has a problem | no: the peer sends R-APS itself |
| `ERPS_CC_PENDING` | the hardware does not know yet | keeps what was before |

If the chip cannot tell the `WRONG_` bits apart, or does not report them at all, that is good enough, as long as wrong CCM do
not count as received.

## Six things that go wrong

**1. "No defect" is not "ok".** After a session is created, most chips report no defect until the first CCM has arrived, or
until the first timeout. Report `ERPS_CC_PENDING`, or nothing, until a CCM has really come. If your chip has no event for the
first CCM, let `cc_get` find out: a counter of received CCM, or a flag "peer seen". Then the library knows it after 1 s at
the latest, since it asks once a second; that happens only at the start of a session. A session that is pending for 3.5
intervals, and at least 1 s, counts as failed. The library does not believe an early "no defect" from `cc_get` before that.

**2. Session ID and SDK handle are different numbers.** Keep a table with both. The library never uses an ID twice, so an
event that comes too late, for a session that is gone, is recognised and ignored. That only works if you do not give a new
session the entry of an old one before the old callbacks have ended. Fill in the entry *before* you create the endpoint:
the first event may come before `cc_create` returns, and the library accepts it. If your SDK chooses the handle itself, you
learn it only afterwards. Then hold a lock of yours around the creation and the entry, and take it in the callback too; or
let the callback say only "something has changed" with `erps_rt_resync(rt)`, and give the answer in `cc_get`. That is always
right, and costs one question for each session. A loss that is over before the question is then not seen, and needs no
switch any more.

**3. States that stay set.** Some SDKs keep a defect until it is read, or have an event for its begin but none for its end.
Then clear it in `cc_get`: read, clear, read again after an interval, and report what is there now.

**4. Blocked ports.** The CCM belong to the link, not to the traffic. They must pass a blocked port in both directions, or a
ring cannot recover. The self-test shows this: one of its ports is always blocked.

**5. CCM without a VLAN tag** are the usual ones on a link, and the default. Many chips look for the MEP after the frame has
got the VLAN of the port, so the MEP must be created in the port VLAN (PVID). And the switch must not forward them to
other ports: a CCM that travels around the ring reaches a MEP that does not expect it.

A trap that sends CCM to the CPU is needed only for ports on which the *library* checks. If your chip looks at the trap first,
and its OAM engine then gets nothing, set the trap for each port and not for the whole switch: in `ring_up()` if
`ring->config->cc.mode` is `ERPS_CC_SOFTWARE`, and in mode `ERPS_CC_AUTO` when your `cc_create` refuses.

**6. The chip or the port starts again.** After a restart of the ASIC, sessions and blocking are gone: restart each ring with
`erps_rt_ring_apply(..., ERPS_APPLY_RESTART_ALWAYS, ...)`. If your own code creates a session again, for example because
the port was reconfigured, report `ERPS_CC_PENDING` and set the last RDI again.

## Map it to your SDK

Most chips with OAM functions have the same model: one session is a **group** (the maintenance association) with two
**endpoints**, a local one that sends and a remote one that is watched. The names below belong to an imaginary SDK. Find
their counterparts in yours. What a chip supports differs: check it with the documentation of your SDK, and run the
[self-test](INTEGRATION.md#5-test-it-with-one-cable).

| liberps | Group | Local endpoint | Remote endpoint |
|---|---|---|---|
| `meg_id` | its name, 48 octets | | |
| `mep`, `peer` | | its MEP ID is `mep` | its MEP ID is `peer`; belongs to the local one |
| direction | | towards the cable: a *down* MEP | |
| `level`, `port` | | both | the same |
| `vid`, `pcp` | | VLAN and priority. No tag (`vid` 0): see point 5 above | the VLAN |
| `interval` | | CCM period, often in ms: 3, 10, 100, 1000, ... | the same: the timeout is based on it |
| `src_mac`, `dst_mac` | | both | |

```c
static int nos_cc_create(void *ctx, const erps_cc_session_t *s)
{
    struct my_session *m = my_session_add(ctx, s->id);   /* id, group, local, remote */
    sdk_oam_endpoint_t local = { 0 }, remote;
    if (m == NULL)
        return -1;
    if (sdk_oam_group_create(s->meg_id, sizeof s->meg_id, &m->group) != 0)
        goto fail;

    local.group = m->group;
    local.mep_id = s->mep;
    local.level = s->level;
    local.port = s->port;
    local.vlan = s->vid != 0 ? s->vid : my_port_vlan(s->port);
    local.priority = s->pcp;
    local.ccm_period_ms = s->interval_us / 1000;         /* 3 stands for 3.33 ms */
    memcpy(local.src_mac, s->src_mac, 6);
    memcpy(local.dst_mac, s->dst_mac, 6);
    if (sdk_oam_endpoint_create(&local, &m->local) != 0)
        goto fail;

    remote = local;
    remote.mep_id = s->peer;
    remote.is_remote = true;
    remote.local = m->local;
    if (sdk_oam_endpoint_create(&remote, &m->remote) != 0)
        goto fail;
    return 0;
fail:
    my_session_remove(ctx, s->id);                       /* the group and its endpoints */
    return -1;
}
```

Register for the events of your SDK once, in `open()`:

| The SDK reports | Pass on |
|---|---|
| the remote endpoint has timed out | set `ERPS_CC_LOC` |
| its CCM are back | clear `ERPS_CC_LOC` |
| RDI received, RDI gone | set, clear `ERPS_CC_RDI` |
| cross-connect ("xcon") begins, ends | set, clear `ERPS_CC_WRONG_MEG`. In 802.1ag this defect is "wrong MEG ID or lower level" |
| CCM error begins, ends | set, clear `ERPS_CC_WRONG_MEP`. In 802.1ag this is "unknown MEP or wrong interval"; both end in a signal fail |

- The callback has the *group* and the *endpoint* of the SDK: find the session ID in your table.
- **`cc_get`:** ask the remote endpoint for "timed out" and "RDI", and the group for the rest. Some SDKs have the present
  faults and, next to them, faults that stay set until you clear them. Use the present ones.
- **First CCM:** find out whether your chip has an event for it. If not, many can copy the first CCM to the CPU: when it
  comes, report `erps_rt_cc_event(rt, id, 0, ERPS_CC_LOC)`.
- **`cc_set_rdi`:** a flag of the local endpoint, or of the group. Some chips can set RDI themselves after a timeout, but
  they do not know about the other reasons for a failure, so you need `cc_set_rdi` as well.

## What to ask your chip vendor

| liberps | Usually called | Ask |
|---|---|---|
| a session | MEP and remote MEP; OAM entry; "keepalive" with its aging table | one per port, per port and VLAN, or per port, VLAN and level? How many? |
| `meg_id` | MAID, MEG ID, sometimes a hash of it | all 48 octets? If only a hash or a short form is checked, find out which formats work |
| `interval` | CCM period, transmission rate | is 3.33 ms possible, or only 10 ms and more? If not, refuse in `cc_create` |
| `ERPS_CC_LOC` | aging, keepalive loss, dLOC | after 3.5 intervals, or a multiple that you set? Does it need a second threshold? |
| CCM are back | keepalive recovered, timein | after how many CCM? One is right; more only makes the recovery slower |
| `ERPS_CC_RDI` | RDI changed | one event for each change? |
| `ERPS_CC_WRONG_*` | exception, mismatch, trap to CPU | if such CCM go to the CPU: do they stop to count as received? |
| sending | packet generator, "TX queue loop" | who writes the RDI bit into the frame, and can it change while it is sent? |

**No CCM in the chip, but a coprocessor?** Then write the same five functions as messages to it. Return from `cc_create` when
it has accepted the session.

**An SDK or an abstraction layer without CCM?** Then `software` is the mode, unless you may call the SDK of the chip below
it. If its port handles have more than 32 bits, use the index in a table of your ports.

**A CFM process that you already have** can keep its job: leave the mode `off` and report its result with
`erps_rt_sf(rt, port, failed)`.

**Linux.** The kernel can do it for bridge ports since 5.11, and `erpsd` uses it through the same functions: see
[LINUX.md](LINUX.md#continuity-check). [lnx_cfm.c](../src/platform/linux/lnx_cfm.c) is therefore a complete example of an
offload that is not a simulation.

## LAG as a ring port

A handle may stand for a LAG. Decide where the CCM run:

- **On the LAG**, if the chip can: it sends on one member, and accepts them from all.
- **In software** they leave through your `tx()`, which chooses a member.
- In both cases a check of the LAG does not find the failure of a single member: that is the task of LACP or of a check for
  each member. Report the LAG with `erps_rt_link()` as down when it has no member left.

## R-APS in hardware

R-APS always come from the library. The ASIC can *forward* those of other nodes between the ring ports, without the flag
`ERPS_PLATFORM_SW_RAPS_FORWARDING` (see [INTEGRATION.md](INTEGRATION.md#who-forwards-r-aps)).

| | The library forwards | The ASIC forwards |
|---|---|---|
| Time per node | a trap to the CPU and a transmission from there | that of any other frame |
| Works while the process restarts | no | yes |
| Several failures repaired at once | the message that opens a port is passed on | a blocked port stops the message that opens it, so the next node waits for the next one, up to 5 s for each blocked node |

For one failure at a time, the normal case, both are equal except for the time per node.

## Test it

1. **One cable:** `--self-test eth1,eth2,100,10,10ms` tests your five functions: reception, RDI, how long until a loss is
   noticed, and recovery.
2. **Simulated chip:** `erps-node --asic` has the same interface and can be told to refuse sessions, to lose, repeat or delay
   events: `node asic lose 3`. Your NOS can be the other end of its link. See [HARDWARE-LAB.md](HARDWARE-LAB.md).
3. **Real switch from outside:** `erps-hwtest` stops its CCM, sends wrong ones, sends RDI, and measures how the switch reacts.
4. **Lost event:** drop one `ERPS_CC_LOC` in your callback on purpose. The port must fail within a second, because `cc_get`
   finds out.

`show erps continuity-check` shows each session: state, where it runs, MEG ID, number of failures. For software sessions it
also shows what the last wrong CCM contained, and how many of our CCM left too late.

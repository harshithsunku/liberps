# G.8032 (03/2020) conformance — single ring

For each clause: where it is implemented and which tests exercise it. "Out of scope" items belong to the
interconnection (multi-ring / sub-ring) part of the Recommendation, which liberps does not implement. The
continuity check that watches the ring links comes from two other Recommendations, G.8013/Y.1731 and G.8021. It
has [a part of its own](#continuity-check).

Names of the test files in the tables:

| Name | File | What it tests |
|---|---|---|
| FSM, CORE, PDU, MGR | `tests/unit/test_fsm.c`, `test_core.c`, `test_pdu.c`, `test_mgr.c` | the state machine row by row, the control process, the R-APS codec, several instances |
| AUDIT, ROBUST, LOG | `tests/unit/test_audit.c`, `test_robust.c`, `test_log.c` | findings of the reviews, failures of the hardware, messages and internal errors |
| CC, CCRING, RTCC | `tests/unit/test_cc.c`, `test_cc_ring.c`, `test_rt_cc.c` | continuity check: frames and defects, a ring in all modes, sessions in the runtime |
| APP3, SW, MISC, REVIEW | `tests/scenario/test_app3.c`, `test_switch.c`, `test_misc.c`, `test_review.c` | Appendix III, operator commands, failures of nodes and races, disputed rows |
| CHAOS | `tests/chaos/test_chaos.c` | random rings, faults and hardware failures; no loop at any time |
| FUZZ | `tests/fuzz/` | decoders, receive path, commands, runtime, simulator |

The files that test the runtime, the commands and the platforms do not belong to a clause of the standard:
[TESTING.md](TESTING.md#where-the-tests-are) lists them.

## Clause matrix

| Clause | Requirement | Implementation | Tests |
|---|---|---|---|
| 7.1 | SF / OK per ring link, monitoring method agnostic | `erps_set_signal_fail` (erps.c); link state, continuity check or the NOS (runtime) | CORE, APP3, CCRING |
| 7.3 | < 50 ms switching (no congestion, < 16 nodes, < 1200 km) | Immediate Tx on change, 3-message burst at 3.33 ms, row actions synchronous with input | sim timestamps (APP3: protection completes within ~1 ms of SF in the sim) |
| 8 | SF, NR; FS, MS, Clear commands | `erps_command`, priority.c | CORE, SW |
| 9.1 | revertive / non-revertive | `revertive`; rows 20/29/30/36/43/44/57 | APP3 2/3, SW, AUDIT3 |
| 9.2 | protection switching triggers | priority.c `evaluate()` | CORE |
| 9.4 | traffic channel blocking per instance VIDs | `set_port_state` contract (`ERPS_BLOCK_TRAFFIC`) | FSM, `make e2e` |
| 9.5 | R-APS channel blocking; Rx delivered to control even when blocked; local Tx on both ports; ring-ID filtering | `ERPS_BLOCK_RAPS`, `sw_forward()` (erps.c), tx.c `send_both` | CORE `rx_pdu_api_and_sw_forwarding`, AUDIT9 |
| 9.6 | FDB flush per instance VIDs | `flush_fdb` contract, flush.c coalescing | CORE, APP3 1/5 |
| 9.7 | interconnection, sub-rings | **out of scope** | — |
| 10 | loop avoidance: unblock only if another block remains | the whole state machine; tx and unblocks held until the blocks are confirmed | CHAOS (300,000 seeds, no loop ever), ROBUST `hwfail_*`, AUDIT, invariant of the simulator in every scenario |
| 10.1 | RPL owner / neighbour MI; not both | `role`, `rpl_port` (config.c) | FSM row 1 |
| 10.1.1 | priority logic, Table 10-1; local SF ignored in FS; local clear SF vs other port; R-APS not stored; own node ID ignored; ring ID 1..239 | priority.c, `erps_req_type_t` order | CORE `prio_*`, FSM |
| 10.1.2 | Table 10-2, all 71 rows; actions a)–r); NodeState / PortState | fsm.c `fsm_table` (row numbers), `erps_get_status` | FSM (every row and both branches; `all_71_rows_reachable`) |
| 10.1.3 | Tx: burst of 3 on change, then every 5 s; Stop Tx; event messages parallel, burst only | tx.c | CORE `tx_*`, AUDIT7 |
| 10.1.4 | WTR 1–12 min (default 5); WTB = guard + 5 s; start does not restart; stop resets, no Expires; Clear stops | fsm.c `start_wtr/stop_wtr/...`, config.c | CORE `timer_*`, SW 7/9 |
| 10.1.5 | guard 10 ms–2 s (default 500 ms); blocks R-APS except Event | erps.c `rx_common`, fsm.c `start_guard` | CORE `timer_guard_*`, MISC guard race |
| 10.1.6 | validity check: request/state values, ring ID; Event+0000+0x00 = flush indication (10 ms) | pdu.c `erps_pdu_decode`, erps.c `rx_common` | PDU, CORE `rx_validity_drops`, AUDIT11 |
| 10.1.7 | local defect logic | erps.c `declare_sf/clear_sf` | CORE |
| 10.1.8 | hold-off 0–10 s (default 0), report if still present | erps.c `start_holdoff_or_declare`, `fire_one_timer` | CORE `timer_holdoff`, MISC hold-off |
| 10.1.9 | local priority logic: Clear validity; command forgotten when overridden | priority.c `erpsi_prio_command`, fsm.c `set_state` latch clearing | CORE `cmd_*`, SW 8/11/12 |
| 10.1.10 | flush logic: (node ID, BPR) pairs, NR deletes, DNF / own ID, clear on block | flush.c | CORE `flush_logic_*`, APP3 1/5 |
| 10.1.11 | interconnection flush logic | **out of scope** | — |
| 10.1.12 | topology change propagation | **out of scope** | — |
| 10.1.13 | compatible version 1/2: FS/MS filtered, revertive forced | priority.c, `erpsi_revertive()` | CORE `cmd_fs_rules_and_compat_v1`, SW 13 |
| 10.1.14 | R-APS block logic | single ring: traffic and R-APS channels always blocked together; sub-ring branch out of scope | FSM |
| 10.2.1 | link SF behaviour (detecting and accepting nodes) | rows 5/7/19/… | APP3 1, MISC |
| 10.2.2 | recovery; revertive (WTR) / non-revertive (Clear at owner) | rows 20/29/66/58/70/71 | APP3 2/3/4 |
| 10.2.3 | MS: rules 1–3, clearing, WTB reversion | rows 9/30/36/43/65; reject on rows 23/37/51 | SW 7/8/11, CORE `cmd_ms_rules` |
| 10.2.4 | FS: multiple FS allowed, clearing, WTB reversion | rows 3/17/31/45/59/44/57 | SW 9/10, CORE |
| 10.3 | R-APS PDU: OpCode 40, Version 1, Flags 0, TLV offset 32, R-APS info, End TLV, DA with ring ID | pdu.c | PDU (golden vector, round trip, every drop), fuzz_pdu |
| 10.4 | FOP-PM (owner receives foreign NR,RB); FOP-TO (no R-APS for K cycles) | fop.c | CORE `fop_*`, MISC FOP-PM |
| App. III | scenarios A–D | — | APP3 (all, incl. DNF / no-flush of scenario C) |
| App. IV | timers, guard against outdated R-APS | — | MISC guard race, CHAOS |
| App. VIII | flush optimisation; Table VIII.1 row 1 (WTB at start-up) | flush optimisation **not implemented** (non-normative); row 1 variant available as `init_wtb` | `review_cold_start_wtr_vs_init_wtb`, CHAOS |

## Continuity check

liberps implements the part of G.8013 (ETH-CC) and G.8021 that a ring link needs: one MEP at each end of the link, and
one peer for each MEP. The defects below have their names in the show commands.

| Source | Requirement | Implementation | Tests |
|---|---|---|---|
| G.8013 §7.1 | seven transmission periods, 3.33 ms to 10 min; both ends the same | `erps_cc_interval_t` (erps_cc.h) | CC `cc_names`, `cc_transmission` |
| G.8013 §9.2 | CCM PDU: OpCode 1, Version 0, RDI and period in Flags, TLV offset 70, MEP ID, MEG ID, zero counters, End TLV | ccm_pdu.c `erpsi_ccm_encode` | CC `cc_frame_golden`; CCRING and the Linux kernel decode it too |
| G.8013 §9.2 | on receipt: reserved bits, a higher version and TLVs after the fixed part are ignored; a truncated CCM does not count | ccm_pdu.c `erpsi_ccm_decode` | CC `cc_decode`, FUZZ |
| G.8013 §10 | group address 01-80-C2-00-00-3x with the MEG level in x; a CCM to the address of the MEP is accepted as well | cc.c `is_for` | RTCC `rt_cc_address_and_tags` |
| G.8013 Annex A, IEEE 802.1Q §21.6.5 | MEG ID: ICC-based, or maintenance domain and association name; any 48 octets as hexadecimal digits | ccm_pdu.c `erps_meg_id_*` | CC `cc_meg_id` |
| G.8021, dLOC | no CCM from the peer for 3.5 periods | cc.c `erpsi_mep_check` → `loc` | CC `cc_loss_after_3_5_intervals`, RTCC |
| G.8021, dUNL, dMMG, dUNM | CCM with a lower level, another MEG ID, another MEP ID; ends 3.5 periods after the last one | cc.c `raise_wrong` → `wrong-level`, `wrong-meg`, `wrong-mep` | CC `cc_wrong_ccm` |
| G.8021, dUNP, dUNPr | CCM with another period or priority | `wrong-interval`, `wrong-priority` | CC `cc_wrong_priority_is_only_reported` |
| G.8021, dRDI | the peer sees a defect | `rdi` | RTCC `rt_cc_rdi_for_every_reason` |
| G.8021, aTSF | signal fail: dLOC, dUNL, dMMG or dUNM | `ERPS_CC_SF_MASK` | CC, RTCC, CCRING |
| G.8032 §7.1 | the ring reacts in the same way, wherever the continuity check runs | rt/cc.c | CCRING: software, hardware and mixed rings do the same things at the same times |

Choices in this part:

1. **RDI does not switch the ring.** It is shown and counted. The peer that sends it has a signal fail itself and says so by
   R-APS(SF), which opens the RPL.
2. **A wrong period is no signal fail of its own,** but such CCM do not count as CCM of the peer, so after 3.5 periods the
   session reports a loss as well. A wrong priority changes nothing: those CCM count.
3. **RDI is sent for every reason** for which the port is failed, also for a link that is down or a failure reported by the
   NOS, so that the other end can show it.
4. **CCM of a higher level** belong to somebody else and pass through. They only count in `show erps runtime`.
5. **A second look before a loss.** If the thread itself was held up for more than half a period, it waits one more period
   before it declares a loss: the frames may have been held up too. On a system that keeps up this never happens.
6. **A new session has some time to start.** Until the first CCM, or for 3.5 periods, the state is `pending`, and nothing
   changes for the ring. In hardware this time is at least one second. A session that says nothing until then has failed.

Not implemented: on-demand and performance functions (loopback, link trace, delay, frame loss), AIS and LCK, more than one
peer for a MEP, and MIPs.

## Interpretations

The Recommendation leaves these points open. Each choice and its reason (also in [the notes](spec/NOTES.md), section 10):

1. **When the state machine runs.** It runs for every local event and for every R-APS that passes the validity
   check and the guard timer and outranks the persistent local requests. A persistent local request (latched
   FS/MS, SF, WTR/WTB running) that outranks a received R-APS, and has already been signalled, does not re-run its
   row. Re-running row 19 on every received R-APS(SF) would turn a stable (SF) into (SF,DNF), which contradicts
   Appendix III. The R-APS is counted as `rx_suppressed`.
2. **Command latches.** FS/MS are latched while the node is in state D/C and are forgotten when it leaves (§10.1.9).
   An MS that would hit a no-action row (23/37/51) is rejected with a notification rather than latched.
3. **Re-evaluation.** Persistent requests are re-evaluated after every state change. For example, an SF ignored in
   state D becomes the top request after Clear (row 44 → row 61).
4. **Dual SF.** Two failed ports are one "failed ring port" set.
5. **BPR.** BPR is the port the row is about if that port is blocked; otherwise the single blocked port; otherwise 0.
6. **Tx Version** follows `compatible_version`: 0x00 for 1, 0x01 for 2. `tx_version` overrides it.
   - §10.3 says this edition transmits 0x01. The compatibility MI exists so that 2008-only nodes, which send and
     expect version 0, can share the ring. Set `tx_version = 1` to follow §10.3 literally.
7. **Receive leniency.** Any Version is accepted, Flags and the reserved fields are ignored, and TLV offset ≥ 32 is
   accepted. An End TLV is not required: only the 32 octets of R-APS information are read. This keeps
   forward-compatibility, as G.8013 asks of receivers.
8. **Clear at the RPL owner** without a local command is rejected in states C/D, and otherwise while a received
   R-APS(MS) or R-APS(FS) is the top request. In Pending it is always accepted.
   - States C/D exist only while an MS/FS is in effect. Otherwise a periodic R-APS(SF) on no-op row 49 would make
     Clear "valid", row 44 would leave the owner Pending without WTB, and the ring would never revert.
   - Pending means that no MS/FS is in effect any more, even if one was the last request received. Two manual
     switches issued at the same time cancel each other (row 36) and leave a non-revertive ring in Pending. Only a
     Clear at the owner ends that, so refusing it would leave the ring there for good.
   - The chaos test found both cases.
9. **Software R-APS forwarding** forwards like a hardware R-APS_FF: independently of the local validity check,
   subject to MEG-level filtering (MEL ≥ ring MEL) and to channel blocking. Own frames are never forwarded.
   A frame that arrives at a blocked port and opens it, usually R-APS(NR,RB), is forwarded after that, as if it had
   arrived a moment later. Otherwise each node with a blocked port would stop one such frame, and after several
   failures at once the next node would wait 5 s for the next one. No other node can tell the difference.
10. **Fail-safe dataplane.** Until the platform confirms every block the state machine asked for, no other port is
    opened and no new R-APS information is transmitted. A failed block is retried every 100 ms. Opening the other
    port, or advertising (NR,RB) or (SF) so that a peer opens one, could close a loop. The FDB is flushed again after
    a late port change. The table assumes that port actions always succeed, so this is an addition to it.
11. **FOP-TO is off by default.**
    - With an RPL neighbour configured, the owner's (NR,RB) is stopped at both RPL ends, so in Idle the ports facing
      the RPL legitimately receive nothing.
    - §10.4 excludes "when both ends are RB", but the detailed rule is in G.8021.
    - When enabled, FOP-TO is suppressed for SF ports and for the RPL port of the owner/neighbour in Idle.
12. **Restart (row 1)** stops the guard timer, per the table. A node must therefore stay down longer than the
    ring's R-APS propagation time before restarting, as any real reboot does. The simulator and chaos test model
    this.
13. **Row 71 applies to every node in Pending**, including the RPL owner and neighbour. The table
    gives row 71 no role condition, unlike row 15, and Appendix III scenario C step E has the owner
    unblock on a higher node ID.
    - The node with the highest node ID therefore keeps the only block. A second independent
      review proposed restricting row 71 to non-RPL nodes. That would keep the owner's RPL block
      *and* the highest node's block, which segments the ring. The literal row is kept and pinned
      by `tests/scenario/test_review.c`.
14. **Cold start.** Row 1 starts WTR at a revertive owner.
    - On a ring powered up together, the owner's RPL block plus the init block of the
      highest-ID node can split the ring for the whole WTR (5 min by default). This happens when
      that node is not the owner.
    - `init_wtb` (CLI `init-timer wtb`) starts WTB instead, as in Appendix VIII Table VIII.1 row 1,
      so convergence takes guard + 5 s. It is off by default, to stay with normative Table 10-2.
    - A single node rebooting in a running ring is unaffected.
15. **Clear at the owner in Idle or Protection** is accepted and runs no-action rows 2 / 16. Those
    rows exist for exactly this input (§10.1.9 b).

## Known limitations

- Sub-rings and interconnection (§9.7, §10.1.11, §10.1.12, sub-ring R-APS block logic) are not implemented.
- Appendix VIII flush optimisation is not implemented (non-normative); only its row 1 start-up timer is offered, as `init_wtb`.
- FOP-TO approximates G.8021's dFOP-TO (see interpretation 11).
- Performance (§7.3, < 50 ms) depends on the platform's SF detection, CPU trap latency and timer resolution. The
  library's processing is synchronous and O(1) per input.

/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Continuity check in software: the CCM codec and one maintenance end point (MEP). Pure functions like
 * the core: no I/O, no clock, no memory allocation. The runtime (src/rt/cc.c) calls them. Not installed.
 *
 * Which CCM raises which defect, and for how long, follows ITU-T G.8021.
 */
#ifndef ERPS_CC_INTERNAL_H
#define ERPS_CC_INTERNAL_H

#include "core/erps_internal.h"
#include "erps/erps_cc.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- codec ----------------------------------------------------------------------------------- */

#define ERPS_CCM_PDU_LEN 75u
#define ERPS_CCM_FRAME_MAX (ERPS_ETH_HDR_LEN + ERPS_VLAN_TAG_LEN + ERPS_CCM_PDU_LEN)

struct erps_ccm {
    uint8_t level;    /* 0..7 */
    uint8_t interval; /* as in the frame: 0..7, 0 is invalid */
    bool rdi;
    uint16_t mep; /* 0..8191 */
    uint8_t meg_id[ERPS_MEG_ID_LEN];
};

/* The frame that session @s sends. Returns its length, or 0 if @len is less than ERPS_CCM_FRAME_MAX. */
size_t erps__ccm_encode(const erps_cc_session_t *s, bool rdi, uint8_t *buf, size_t len);
/* @pdu begins behind the EtherType. False: not a complete CCM. */
bool erps__ccm_decode(const uint8_t *pdu, size_t len, struct erps_ccm *out);

/* ---- MEP ------------------------------------------------------------------------------------- */

#define ERPS_CC_WRONG_KINDS 5 /* the bits ERPS_CC_WRONG_LEVEL << 0..4 */

struct erps_mep {
    erps_cc_session_t cfg;
    unsigned state; /* ERPS_CC_*, at first ERPS_CC_PENDING */
    bool rdi;       /* we send RDI */
    bool second_look;
    erps_time_t tx_at;
    erps_time_t loss_at;                       /* loss of continuity unless a CCM comes before */
    erps_time_t wrong_until[ERPS_CC_WRONG_KINDS]; /* end of the WRONG_* defects that are set */
    uint64_t rx, rx_wrong, late;
    struct erps_ccm last_wrong;
    uint8_t frame[ERPS_CCM_FRAME_MAX];
    size_t frame_len;
};

void erps__mep_start(struct erps_mep *m, const erps_cc_session_t *cfg, erps_time_t now);
/* A CCM of this level or a lower one has arrived at @when. @pcp: priority in its tag, negative without. */
void erps__mep_rx(struct erps_mep *m, const struct erps_ccm *c, int pcp, erps_time_t when);
/* Every CCM that arrived until @now has been given to erps__mep_rx(): find out what is missing. */
void erps__mep_check(struct erps_mep *m, erps_time_t now);
/* Is it time to send m->frame? If so, set the time for the next one. */
bool erps__mep_tx_due(struct erps_mep *m, erps_time_t now);
void erps__mep_set_rdi(struct erps_mep *m, bool rdi);
/* When erps__mep_check() or erps__mep_tx_due() has something to do. */
erps_time_t erps__mep_next(const struct erps_mep *m);

/* 3.5 intervals, the time after which a silent peer is lost. */
static inline erps_time_t erps__cc_loss_time(erps_time_t interval_us)
{
    return interval_us * 7u / 2u;
}

#ifdef __cplusplus
}
#endif

#endif /* ERPS_CC_INTERNAL_H */

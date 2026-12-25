/* SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors */
/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Continuity check of the ring links (CCM of ITU-T G.8013/Y.1731, also IEEE 802.1ag).
 *
 * Each ring link can have a pair of MEPs, one at each end, that send each other a CCM at a fixed interval.
 * If they stop arriving, or the wrong ones arrive, the ring port has failed. This finds failures
 * that the link state does not show: a broken path through a transmission system or another
 * switch, or a fibre broken in one direction only.
 *
 * Who sends CCM and watches for loss is a setting of the ring (erps_cc_mode_t):
 *   software   this library. CCM leave on time only if the CPU and the platform functions allow it;
 *              below 100 ms prefer hardware.
 *   hardware   the switch ASIC, programmed with cc_create() of the platform (erps_rt.h). Its CPU
 *              only hears about changes, through erps_rt_cc_event().
 * The protocol sees the same signal fail in both cases. R-APS is always sent by the library.
 *
 * Which defects are a signal fail follows ITU-T G.8021 (ETHx_FT_Sk): loss of continuity, wrong MEG level,
 * wrong MEG ID, wrong MEP ID. A wrong interval or priority and a remote defect (RDI) are only
 * reported; but CCM with a wrong interval do not count as received, so they end in loss of continuity.
 *
 * The MEPs are "down" MEPs: they face the link, and blocking a ring port does not affect them.
 * Numbers in all structures are in host byte order; MEG IDs and MAC addresses are as in the frame.
 */
#ifndef ERPS_CC_H
#define ERPS_CC_H

#include "erps.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- configuration --------------------------------------------------------------------------- */

typedef enum {
    ERPS_CC_OFF = 0,  /**< no continuity check: link state and erps_rt_sf() only (default) */
    ERPS_CC_SOFTWARE, /**< the library sends and checks CCM */
    ERPS_CC_HARDWARE, /**< the ASIC does; if it cannot, the ring does not start */
    ERPS_CC_AUTO      /**< the ASIC if it can, otherwise the library */
} erps_cc_mode_t;

/** CCM interval, as coded in the frame. Both ends must use the same. */
typedef enum {
    ERPS_CC_3_33MS = 1, /**< 300 per second, the value of G.8013 for protection switching */
    ERPS_CC_10MS,       /**< default. A loss is found after 3.5 intervals, here 35 ms */
    ERPS_CC_100MS,
    ERPS_CC_1S,
    ERPS_CC_10S,
    ERPS_CC_1MIN,
    ERPS_CC_10MIN
} erps_cc_interval_t;

#define ERPS_MEG_ID_LEN 48

/** The MEP pair of one ring link. Both ends need the same values, with mep and peer exchanged. */
typedef struct {
    uint8_t meg_id[ERPS_MEG_ID_LEN]; /**< exactly as in the frame; see erps_meg_id_icc() */
    uint16_t mep;                    /**< our MEP ID on this link, 1..8191 */
    uint16_t peer;                   /**< MEP ID of the other end, 1..8191, different from ours */
    erps_cc_interval_t interval;
    uint8_t level; /**< MEG level 0..7 (default 0, the level of a link) */
    uint16_t vid;  /**< VLAN tag of the CCM; 0 = no tag (default), as usual for a single link. The switches
                        must not forward this VLAN between the ring ports. If it is the R-APS VLAN,
                        level must be lower than the MEL of the ring */
    uint8_t pcp;   /**< priority in the tag, 0..7 (default 7) */
} erps_cc_port_config_t;

typedef struct {
    erps_cc_mode_t mode;
    erps_cc_port_config_t port[2]; /**< ring port 0 and 1 */
} erps_cc_config_t;

/* ---- MEG ID ---------------------------------------------------------------------------------- */

/** MEG ID in the ICC-based format of G.8013 Annex A: @p text is the carrier code (ICC) and the code that
 *  the carrier gave to the MEG (UMC), together 1 to 13 characters A-Z, a-z, 0-9. Encoded as 01 20 0D,
 *  then the characters, then zeros. */
ERPS_API erps_err_t erps_meg_id_icc(const char *text, uint8_t out[ERPS_MEG_ID_LEN]);
/** MEG ID as IEEE 802.1ag builds it from two names: maintenance domain (NULL or "": none) and
 *  maintenance association, both as character strings, together at most 44 characters. */
ERPS_API erps_err_t erps_meg_id_ieee(const char *domain, const char *association,
                                     uint8_t out[ERPS_MEG_ID_LEN]);
/** Readable form of any MEG ID: "icc ABC123", "ieee domain/link1", otherwise "hex 0120...".
 *  snprintf-style length. */
ERPS_API int erps_meg_id_format(const uint8_t meg_id[ERPS_MEG_ID_LEN], char *buf, size_t len);

/* ---- offload --------------------------------------------------------------------------------- */

/** One session: a local MEP and its peer on one port. Everything the hardware needs. Rings that share a
 *  link, and configure the same MEPs for it, share the session. */
typedef struct {
    uint32_t id;           /**< pass it back in erps_rt_cc_event(), which knows it even before
                                cc_create() has returned. Never 0, and never used again, so a late
                                event of a deleted session does no harm */
    const char *ring;      /**< the ring that created it, for messages */
    erps_port_t ring_port; /**< its ring port */
    uint32_t port;         /**< port handle: CCM leave and arrive here */
    uint8_t meg_id[ERPS_MEG_ID_LEN];
    uint8_t level;
    uint16_t mep;
    uint16_t peer;
    erps_cc_interval_t interval;
    uint32_t interval_us;  /**< the same in microseconds, rounded: 3333, 10000, ... */
    uint16_t vid;          /**< 0 = send and expect CCM without VLAN tag */
    uint16_t tpid;         /**< 0x8100 */
    uint8_t pcp;
    uint8_t src_mac[6];    /**< MAC of the port, or the node ID if the port has none */
    uint8_t dst_mac[6];    /**< 01-80-C2-00-00-3x, x = level */
} erps_cc_session_t;

/*
 * State of a session, a combination of these bits; 0 = CCM of the peer arrive, no defect.
 *
 * Report the first state too, also when it is 0. Many ASICs show no defect until the first CCM has
 * arrived; that is not the same as "no defect". Report nothing, or ERPS_CC_PENDING, until the hardware
 * knows. If it has no event for the first CCM, let cc_get() find out, for example from the counter of
 * received CCM. A session that is still pending 3.5 intervals after its creation, but at least 1 s,
 * counts as failed (loss of continuity).
 *
 * The hardware must find loss of continuity. If it cannot tell the WRONG_* defects apart, that is good
 * enough: wrong CCM must just not count as received.
 */
#define ERPS_CC_LOC 0x01u          /**< loss of continuity                       signal fail */
#define ERPS_CC_WRONG_LEVEL 0x02u  /**< CCM with a lower MEG level               signal fail */
#define ERPS_CC_WRONG_MEG 0x04u    /**< CCM with another MEG ID (mismerge)       signal fail */
#define ERPS_CC_WRONG_MEP 0x08u    /**< CCM with an unexpected MEP ID            signal fail */
#define ERPS_CC_WRONG_INTERVAL 0x10u /**< CCM with another interval              reported */
#define ERPS_CC_WRONG_PRIORITY 0x20u /**< CCM with another priority              reported */
#define ERPS_CC_RDI 0x40u          /**< the peer reports a defect of its own     reported */
#define ERPS_CC_PENDING 0x80u      /**< hardware: not decided yet, nothing received so far */
#define ERPS_CC_SF_MASK 0x0Fu      /**< the defects that are a signal fail */
#define ERPS_CC_ALL 0xFFu          /**< all of them, for erps_rt_cc_event() */

/** "ok", or the names of the set bits: "loc,rdi", "pending". snprintf-style length. */
ERPS_API int erps_cc_state_format(unsigned state, char *buf, size_t len);

/* ---- status ---------------------------------------------------------------------------------- */

typedef struct {
    erps_cc_mode_t runs_in;  /**< ERPS_CC_OFF, _SOFTWARE or _HARDWARE */
    uint32_t id;
    bool known;              /**< a state has been found or reported */
    bool stale;              /**< hardware: cc_get() has failed several times, state is the last known */
    unsigned state;          /**< ERPS_CC_* */
    bool signal_fail;        /**< what the ring is told */
    bool tx_rdi;             /**< we tell the peer about a defect */
    erps_time_t since;       /**< time of the last change of the state */
    uint64_t failures;       /**< times signal_fail was raised */
    /* software only */
    uint64_t tx, rx;         /**< CCM sent, valid CCM received */
    uint64_t tx_errors;      /**< CCM that the platform could not send */
    uint64_t rx_wrong;       /**< CCM received that raised a WRONG_* defect */
    uint64_t late;           /**< our CCM sent more than half an interval late: CPU too busy */
    uint8_t wrong_meg_id[ERPS_MEG_ID_LEN]; /**< from the last wrong CCM: the fastest way to find a */
    uint16_t wrong_mep;                    /**< configuration mistake or a wrong cable */
    uint8_t wrong_level;
    uint8_t wrong_interval;
    int8_t wrong_priority; /**< negative: it had no VLAN tag */
} erps_cc_status_t;

ERPS_API const char *erps_cc_mode_str(erps_cc_mode_t m);         /**< "off", "software", ... */
ERPS_API const char *erps_cc_interval_str(erps_cc_interval_t i); /**< "3.33ms", "10ms", ... */
/** 0 for an invalid value. */
ERPS_API uint32_t erps_cc_interval_us(erps_cc_interval_t i);

#ifdef __cplusplus
}
#endif

#endif /* ERPS_CC_H */

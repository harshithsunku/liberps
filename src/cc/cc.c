/* SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors */
/* SPDX-License-Identifier: Apache-2.0 */
/*
 * A maintenance end point (MEP) in software: sends CCM, and finds out from the received ones whether the
 * link works. The two halves share nothing, so one thread can receive while another one sends.
 *
 * A busy CPU must not look like a broken link. So a loss is not declared by a timer alone, but only after
 * every frame that has arrived was looked at. And who notices much too late that a CCM is missing has been
 * held up; the frames may have been too, so it looks a second time one interval later.
 */
#include "cc_internal.h"

/* ---- names --------------------------------------------------------------------------------------- */

const char *erps_cc_mode_str(erps_cc_mode_t m)
{
    static const char *const name[] = { "off", "software", "hardware", "auto" };
    return (unsigned)m < sizeof name / sizeof name[0] ? name[m] : "?";
}

static const struct {
    const char *name;
    uint32_t us;
} intervals[] = {
    { "?", 0u },           { "3.33ms", 3333u },      { "10ms", 10000u },       { "100ms", 100000u },
    { "1s", 1000000u },    { "10s", 10000000u },     { "1min", 60000000u },    { "10min", 600000000u },
};

static bool valid_interval(unsigned i)
{
    return i >= ERPS_CC_3_33MS && i <= ERPS_CC_10MIN;
}

const char *erps_cc_interval_str(erps_cc_interval_t i)
{
    return intervals[valid_interval((unsigned)i) ? i : 0].name;
}

uint32_t erps_cc_interval_us(erps_cc_interval_t i)
{
    return intervals[valid_interval((unsigned)i) ? i : 0].us;
}

int erps_cc_state_format(unsigned state, char *buf, size_t len)
{
    static const char *const name[] = { "loc",         "wrong-level",    "wrong-meg", "wrong-mep",
                                        "wrong-interval", "wrong-priority", "rdi",       "pending" };
    char text[96] = "ok";
    size_t n = 0;
    if (!buf && len)
        return -1;
    for (unsigned i = 0; i < sizeof name / sizeof name[0]; i++) {
        if (!(state & (1u << i)))
            continue;
        const int more = ERPS_PORT_SNPRINTF(text + n, sizeof text - n, "%s%s", n ? "," : "", name[i]);
        if (more < 0 || (size_t)more >= sizeof text - n) {
            text[n] = '\0';
            break;
        }
        n += (size_t)more;
    }
    return ERPS_PORT_SNPRINTF(buf, len, "%s", text);
}

/* ---- receiving -------------------------------------------------------------------------------------- */

void erpsi_mep_start(struct erps_mep *m, const erps_cc_session_t *cfg, erps_time_t now)
{
    ERPS_PORT_MEMSET(m, 0, sizeof *m);
    m->cfg = *cfg;
    m->state = ERPS_CC_PENDING;
    m->loss_at = erpsi_tadd(now, erpsi_cc_loss_time(cfg->interval_us));
}

/* The defect lasts until no such CCM has come for 3.5 of its intervals (its own: it may be longer). */
static void raise_wrong(struct erps_mep *m, unsigned kind, const struct erps_ccm *c, int pcp,
                        erps_time_t when)
{
    uint32_t interval = erps_cc_interval_us((erps_cc_interval_t)c->interval);
    if (interval < m->cfg.interval_us)
        interval = m->cfg.interval_us;
    erps_time_t until = erpsi_tadd(when, erpsi_cc_loss_time(interval));
    unsigned bit = ERPS_CC_WRONG_LEVEL << kind;
    if (!(m->state & bit) || until > m->wrong_until[kind])
        m->wrong_until[kind] = until;
    m->state |= bit;
    m->last_wrong = *c;
    m->last_wrong_pcp = (int8_t)pcp;
    m->rx_wrong++;
}

void erpsi_mep_rx(struct erps_mep *m, const struct erps_ccm *c, int pcp, erps_time_t when)
{
    enum { LEVEL, MEG, MEP, INTERVAL, PRIORITY };
    const erps_cc_session_t *s = &m->cfg;
    if (c->level != s->level) {
        raise_wrong(m, LEVEL, c, pcp, when);
    } else if (memcmp(c->meg_id, s->meg_id, ERPS_MEG_ID_LEN) != 0) {
        raise_wrong(m, MEG, c, pcp, when);
    } else if (c->mep != s->peer) {
        raise_wrong(m, MEP, c, pcp, when);
    } else if (c->interval != (uint8_t)s->interval) {
        raise_wrong(m, INTERVAL, c, pcp, when);
    } else {
        if (pcp >= 0 && pcp != s->pcp)
            raise_wrong(m, PRIORITY, c, pcp, when);
        m->rx++;
        m->loss_at = erpsi_tadd(when, erpsi_cc_loss_time(s->interval_us));
        m->second_look = false;
        m->state &= ~(ERPS_CC_LOC | ERPS_CC_PENDING | ERPS_CC_RDI);
        if (c->rdi)
            m->state |= ERPS_CC_RDI;
    }
}

void erpsi_mep_check(struct erps_mep *m, erps_time_t now)
{
    if (m->loss_at <= now) {
        if (now - m->loss_at > m->cfg.interval_us / 2u && !m->second_look) {
            m->second_look = true;
            m->loss_at = erpsi_tadd(now, m->cfg.interval_us);
        } else {
            m->state = (m->state & ~(ERPS_CC_PENDING | ERPS_CC_RDI)) | ERPS_CC_LOC;
            m->loss_at = ERPS_TIME_NEVER;
        }
    }
    for (unsigned kind = 0; kind < ERPS_CC_WRONG_KINDS; kind++)
        if (m->wrong_until[kind] <= now)
            m->state &= ~(ERPS_CC_WRONG_LEVEL << kind);
}

erps_time_t erpsi_mep_next(const struct erps_mep *m)
{
    erps_time_t t = m->loss_at;
    for (unsigned kind = 0; kind < ERPS_CC_WRONG_KINDS; kind++)
        if ((m->state & (ERPS_CC_WRONG_LEVEL << kind)) && m->wrong_until[kind] < t)
            t = m->wrong_until[kind];
    return t;
}

/* ---- sending ----------------------------------------------------------------------------------------- */

void erpsi_ccm_tx_start(struct erps_ccm_tx *t, const erps_cc_session_t *cfg, erps_time_t now)
{
    ERPS_PORT_MEMSET(t, 0, sizeof *t);
    t->at = now;
    t->interval_us = cfg->interval_us;
    t->len = erpsi_ccm_encode(cfg, false, t->frame, sizeof t->frame);
}

bool erpsi_ccm_tx_due(struct erps_ccm_tx *t, erps_time_t now)
{
    if (now < t->at)
        return false;
    if (now - t->at > t->interval_us / 2u)
        t->late++;
    /* At multiples of the interval, so that all sessions send in one go and the CPU wakes up once. What was
     * missed is not sent later: the peer wants to know that we are there now. */
    t->at = erpsi_tadd(now - now % t->interval_us, t->interval_us);
    return true;
}

void erpsi_ccm_tx_set_rdi(struct erps_ccm_tx *t, const erps_cc_session_t *cfg, bool rdi)
{
    if (t->rdi == rdi)
        return;
    t->rdi = rdi;
    t->len = erpsi_ccm_encode(cfg, rdi, t->frame, sizeof t->frame);
}

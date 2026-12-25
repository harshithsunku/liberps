/* SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors */
/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Continuity check in the kernel: since Linux 5.11 a bridge can send CCM and watch those of the peer
 * (CONFIG_BRIDGE_CFM). For the runtime this is the hardware of a Linux system.
 *
 *   - One MEP for each interface, so we use the interface index to number them; CCM without a VLAN tag. The
 *     runtime can do the rest in software.
 *   - The kernel keeps all CFM frames of our level and below that arrive on this interface, in whatever VLAN:
 *     they are not forwarded. So use level 0, the default, if others use CFM through this bridge.
 *   - It tells us when CCM stop and when they come back, but not when the first one comes, and nothing about
 *     RDI: lnx_cfm_get() finds out, once a second. (Its flag "seen" is of no use: whoever reads it clears
 * it.)
 *   - It stops sending after SEND_FOR unless it is asked again. So if this process dies, the neighbours
 * notice.
 */
#include "lnx_priv.h"

#include <errno.h>
#include <linux/if_bridge.h>
#include <linux/if_link.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>

#ifdef RTEXT_FILTER_CFM_STATUS

#define SEND_FOR 10u              /* seconds */
#define SEND_AGAIN 3000000u       /* microseconds after the last request */
#define KEEP 500000u              /* one answer of the kernel is good for all sessions of a round */
#define SURE_AFTER 900000u        /* at least; the runtime gives a new session 1 s or 3.5 intervals */
#define OUR_INSTANCES 0xE5000000u /* the upper octet of our numbers: other programs begin with 1 */

/* ---- requests ----------------------------------------------------------------------------------------- */

struct request {
    struct nlmsghdr n;
    struct ifinfomsg ifi;
    uint8_t attrs[512];
};

static uint32_t instance_on(uint32_t port)
{
    return OUR_INSTANCES | (port & 0xFFFFFFu);
}

static size_t begin(struct request *r, unsigned type)
{
    size_t at = NLMSG_ALIGN(r->n.nlmsg_len);
    (void)lnx_nl_attr(&r->n, sizeof *r, type | NLA_F_NESTED, NULL, 0); /* the buffer is big enough for all */
    return at;
}

static void end(struct request *r, size_t at)
{
    ((struct rtattr *)(void *)((uint8_t *)r + at))->rta_len = (unsigned short)(r->n.nlmsg_len - at);
}

static void put_u32(struct request *r, unsigned type, uint32_t v)
{
    (void)lnx_nl_attr(&r->n, sizeof *r, type, &v, sizeof v);
}

static void change_request(struct request *r, int ifindex)
{
    memset(r, 0, sizeof *r);
    r->n.nlmsg_len = NLMSG_LENGTH(sizeof r->ifi);
    r->n.nlmsg_type = RTM_SETLINK;
    r->n.nlmsg_flags = NLM_F_REQUEST | NLM_F_ACK;
    r->ifi.ifi_family = AF_BRIDGE;
    r->ifi.ifi_index = ifindex;
}

/* Send the request, whose last part is in IFLA_AF_SPEC { IFLA_BRIDGE_CFM { ... } }. */
static int change(lnx_t *l, struct request *r, size_t spec, size_t cfm)
{
    end(r, cfm);
    end(r, spec);
    return lnx_nl_request(l, &r->n, r->n.nlmsg_len, NL_ACK, NULL, NULL);
}

static void put_rdi(struct request *r, const lnx_mep_t *m)
{
    size_t at = begin(r, IFLA_BRIDGE_CFM_CC_RDI);
    put_u32(r, IFLA_BRIDGE_CFM_CC_RDI_INSTANCE, instance_on(m->cc.port));
    put_u32(r, IFLA_BRIDGE_CFM_CC_RDI_RDI, m->rdi);
    end(r, at);
}

static void put_transmission(struct request *r, const lnx_mep_t *m)
{
    size_t at = begin(r, IFLA_BRIDGE_CFM_CC_CCM_TX);
    const uint8_t none = 0;
    put_u32(r, IFLA_BRIDGE_CFM_CC_CCM_TX_INSTANCE, instance_on(m->cc.port));
    (void)lnx_nl_attr(&r->n, sizeof *r, IFLA_BRIDGE_CFM_CC_CCM_TX_DMAC, m->cc.dst_mac, 6);
    put_u32(r, IFLA_BRIDGE_CFM_CC_CCM_TX_SEQ_NO_UPDATE, 0);
    put_u32(r, IFLA_BRIDGE_CFM_CC_CCM_TX_PERIOD, SEND_FOR);
    put_u32(r, IFLA_BRIDGE_CFM_CC_CCM_TX_IF_TLV, 0);
    (void)lnx_nl_attr(&r->n, sizeof *r, IFLA_BRIDGE_CFM_CC_CCM_TX_IF_TLV_VALUE, &none, 1);
    put_u32(r, IFLA_BRIDGE_CFM_CC_CCM_TX_PORT_TLV, 0);
    (void)lnx_nl_attr(&r->n, sizeof *r, IFLA_BRIDGE_CFM_CC_CCM_TX_PORT_TLV_VALUE, &none, 1);
    end(r, at);
}

/* The kernel numbers the intervals like the frames do. */
_Static_assert((int)ERPS_CC_3_33MS == 1 && (int)ERPS_CC_10MIN == 7, "intervals of G.8013");

static int program(lnx_t *l, lnx_mep_t *m)
{
    struct request r;
    change_request(&r, (int)m->cc.port);
    size_t spec = begin(&r, IFLA_AF_SPEC), cfm = begin(&r, IFLA_BRIDGE_CFM);

    size_t at = begin(&r, IFLA_BRIDGE_CFM_MEP_CREATE);
    put_u32(&r, IFLA_BRIDGE_CFM_MEP_CREATE_INSTANCE, instance_on(m->cc.port));
    put_u32(&r, IFLA_BRIDGE_CFM_MEP_CREATE_DOMAIN, 0);    /* BR_CFM_PORT */
    put_u32(&r, IFLA_BRIDGE_CFM_MEP_CREATE_DIRECTION, 0); /* BR_CFM_MEP_DIRECTION_DOWN: to the link */
    put_u32(&r, IFLA_BRIDGE_CFM_MEP_CREATE_IFINDEX, m->cc.port);
    end(&r, at);

    at = begin(&r, IFLA_BRIDGE_CFM_MEP_CONFIG);
    put_u32(&r, IFLA_BRIDGE_CFM_MEP_CONFIG_INSTANCE, instance_on(m->cc.port));
    (void)lnx_nl_attr(&r.n, sizeof r, IFLA_BRIDGE_CFM_MEP_CONFIG_UNICAST_MAC, m->cc.src_mac, 6);
    put_u32(&r, IFLA_BRIDGE_CFM_MEP_CONFIG_MDLEVEL, m->cc.level);
    put_u32(&r, IFLA_BRIDGE_CFM_MEP_CONFIG_MEPID, m->cc.mep);
    end(&r, at);

    at = begin(&r, IFLA_BRIDGE_CFM_CC_CONFIG);
    put_u32(&r, IFLA_BRIDGE_CFM_CC_CONFIG_INSTANCE, instance_on(m->cc.port));
    put_u32(&r, IFLA_BRIDGE_CFM_CC_CONFIG_ENABLE, 1);
    put_u32(&r, IFLA_BRIDGE_CFM_CC_CONFIG_EXP_INTERVAL, (uint32_t)m->cc.interval);
    (void)lnx_nl_attr(&r.n, sizeof r, IFLA_BRIDGE_CFM_CC_CONFIG_EXP_MAID, m->cc.meg_id, ERPS_MEG_ID_LEN);
    end(&r, at);

    at = begin(&r, IFLA_BRIDGE_CFM_CC_PEER_MEP_ADD);
    put_u32(&r, IFLA_BRIDGE_CFM_CC_PEER_MEP_INSTANCE, instance_on(m->cc.port));
    put_u32(&r, IFLA_BRIDGE_CFM_CC_PEER_MEPID, m->cc.peer);
    end(&r, at);

    put_rdi(&r, m);
    put_transmission(&r, m);
    int rc = change(l, &r, spec, cfm);
    if (rc < 0)
        return rc; /* if it is there already: with the state that we know */
    uint64_t wait = (uint64_t)m->cc.interval_us * 7u / 2u;
    m->present = true;
    m->told_loss = false;
    m->state = ERPS_CC_PENDING;
    m->sending_from = lnx_now_us();
    m->sure_from = m->sending_from + (wait > SURE_AFTER ? wait : SURE_AFTER);
    return 0;
}

static int remove_from_kernel(lnx_t *l, uint32_t port)
{
    struct request r;
    change_request(&r, (int)port);
    size_t spec = begin(&r, IFLA_AF_SPEC), cfm = begin(&r, IFLA_BRIDGE_CFM);
    size_t at = begin(&r, IFLA_BRIDGE_CFM_MEP_DELETE);
    put_u32(&r, IFLA_BRIDGE_CFM_MEP_DELETE_INSTANCE, instance_on(port));
    end(&r, at);
    return change(l, &r, spec, cfm);
}

/* ---- answers ------------------------------------------------------------------------------------------- */

/* The values v[1..max] of the attributes in @a, a value of 4 octets each; those that are missing stay 0. */
static void read_u32s(const struct rtattr *a, uint32_t *v, unsigned max)
{
    const uint8_t *cur = (const uint8_t *)a + RTA_LENGTH(0);
    size_t len = RTA_PAYLOAD(a);
    const struct rtattr *x;
    while (lnx_nl_next(&cur, &len, &x))
        if (lnx_nl_type(x) <= max && RTA_PAYLOAD(x) == sizeof *v)
            memcpy(&v[lnx_nl_type(x)], (const uint8_t *)x + RTA_LENGTH(0), sizeof *v);
}

/* "No defect" is also what the kernel says before the first CCM, for up to 3.25 intervals. */
static void peer_status(lnx_t *l, const struct rtattr *a)
{
    uint32_t v[IFLA_BRIDGE_CFM_CC_PEER_STATUS_MAX + 1] = { 0 };
    read_u32s(a, v, IFLA_BRIDGE_CFM_CC_PEER_STATUS_MAX);
    for (lnx_mep_t *m = l->meps; m; m = m->next) {
        if (instance_on(m->cc.port) != v[IFLA_BRIDGE_CFM_CC_PEER_STATUS_INSTANCE])
            continue;
        m->present = true;
        if (v[IFLA_BRIDGE_CFM_CC_PEER_STATUS_CCM_DEFECT] != 0u)
            m->state = ERPS_CC_LOC;
        else if (v[IFLA_BRIDGE_CFM_CC_PEER_STATUS_RDI] != 0u)
            m->state = ERPS_CC_RDI;
        else
            m->state = lnx_now_us() < m->sure_from && !m->told_loss ? ERPS_CC_PENDING : 0u;
    }
}

/* RTM_NEWLINK of a bridge: IFLA_AF_SPEC { IFLA_BRIDGE_CFM { IFLA_BRIDGE_CFM_CC_PEER_STATUS_INFO ... } } */
static int read_bridge(const struct nlmsghdr *msg, void *ctx)
{
    static const unsigned path[2] = { IFLA_AF_SPEC, IFLA_BRIDGE_CFM };
    if (msg->nlmsg_type != RTM_NEWLINK || msg->nlmsg_len < NLMSG_LENGTH(sizeof(struct ifinfomsg)))
        return -EPROTO;
    const uint8_t *cur = (const uint8_t *)msg + NLMSG_SPACE(sizeof(struct ifinfomsg));
    size_t len = msg->nlmsg_len - NLMSG_LENGTH(sizeof(struct ifinfomsg));
    const struct rtattr *a;
    for (unsigned depth = 0; depth < 2; depth++) {
        do {
            if (!lnx_nl_next(&cur, &len, &a))
                return 0;
        } while (lnx_nl_type(a) != path[depth]);
        cur = (const uint8_t *)a + RTA_LENGTH(0);
        len = RTA_PAYLOAD(a);
    }
    while (lnx_nl_next(&cur, &len, &a))
        if (lnx_nl_type(a) == IFLA_BRIDGE_CFM_CC_PEER_STATUS_INFO)
            peer_status(ctx, a);
    return 0;
}

/* Read the state of all sessions. The kernel can only list all bridges. */
static int read_kernel(lnx_t *l)
{
    int rc = -EINTR;
    for (int i = 0; i < 3 && rc == -EINTR; i++) { /* the list has changed while we were reading */
        for (lnx_mep_t *m = l->meps; m; m = m->next)
            m->present = false;
        struct request r;
        change_request(&r, 0);
        r.n.nlmsg_type = RTM_GETLINK;
        r.n.nlmsg_flags = NLM_F_REQUEST | NLM_F_DUMP;
        put_u32(&r, IFLA_EXT_MASK, RTEXT_FILTER_CFM_STATUS);
        rc = lnx_nl_request(l, &r.n, r.n.nlmsg_len, NL_DUMP, read_bridge, l);
    }
    l->meps_read = rc == 0 ? lnx_now_us() : 0u;
    return rc;
}

/* ---- sessions ------------------------------------------------------------------------------------- */

static lnx_mep_t *with_id(const lnx_t *l, uint32_t id)
{
    lnx_mep_t *m = l->meps;
    while (m && m->cc.id != id)
        m = m->next;
    return m;
}

static void forget(lnx_t *l, lnx_mep_t *m)
{
    lnx_mep_t **at = &l->meps;
    while (*at != m)
        at = &(*at)->next;
    *at = m->next;
    free(m);
}

/* Kernels before 5.11 ignore the request without an error: look whether the session is there. */
static int program_and_look(lnx_t *l, lnx_mep_t *m)
{
    int rc = program(l, m);
    if (rc == 0)
        rc = read_kernel(l);
    return rc < 0 ? rc : m->present ? 0 : -EOPNOTSUPP;
}

/* 0, or why not. */
static const char *create(lnx_t *l, lnx_mep_t *m, const char *ring)
{
    if (m->cc.vid)
        return "it cannot send them with a VLAN tag";
    for (const lnx_mep_t *other = m->next; other; other = other->next)
        if (other->cc.port == m->cc.port)
            return "it takes one session for each port, and there is one";
    int rc = program_and_look(l, m);
    if (rc == -EEXIST) { /* our number, but not our session */
        lnx_log(l, ERPS_LOG_NOTICE, "%s: ring port %d: removing the CCM session of an erpsd that has died",
                ring, (int)m->cc.ring_port);
        (void)remove_from_kernel(l, m->cc.port);
        rc = program_and_look(l, m);
    }
    if (rc < 0)
        (void)remove_from_kernel(
            l, m->cc.port); /* if only a part has worked. Not the session of another program */
    return rc == 0           ? NULL
         : rc == -EINVAL     ? "another program has a CFM instance on this port"
         : rc == -EOPNOTSUPP ? "it needs Linux 5.11 with CONFIG_BRIDGE_CFM"
                             : strerror(-rc);
}

int lnx_cfm_create(void *ctx, const erps_cc_session_t *s)
{
    lnx_t *l = ctx;
    lnx_mep_t *m = calloc(1, sizeof *m);
    if (!m)
        return -ENOMEM;
    m->cc = *s;
    m->cc.ring = NULL;
    m->next = l->meps;
    l->meps = m;
    const char *why = create(l, m, s->ring);
    if (!why)
        return 0;
    lnx_log(l, ERPS_LOG_NOTICE, "%s: ring port %d: no CCM in the kernel: %s", s->ring, (int)s->ring_port,
            why);
    forget(l, m);
    return -EOPNOTSUPP;
}

void lnx_cfm_delete(void *ctx, uint32_t id)
{
    lnx_t *l = ctx;
    lnx_mep_t *m = with_id(l, id);
    if (!m)
        return;
    int rc = remove_from_kernel(l, m->cc.port);
    /* If the interface has left its bridge, or is gone, the kernel has deleted the session. */
    if (rc < 0 && rc != -ENODEV && rc != -EOPNOTSUPP && rc != -EEXIST && rc != -ENOENT)
        lnx_log(l, ERPS_LOG_WARN, "end CCM in the kernel on ifindex %u: %s", m->cc.port, strerror(-rc));
    forget(l, m);
}

int lnx_cfm_set_rdi(void *ctx, uint32_t id, bool rdi)
{
    lnx_t *l = ctx;
    lnx_mep_t *m = with_id(l, id);
    if (!m)
        return -ENOENT;
    m->rdi = rdi;
    struct request r;
    change_request(&r, (int)m->cc.port);
    size_t spec = begin(&r, IFLA_AF_SPEC), cfm = begin(&r, IFLA_BRIDGE_CFM);
    put_rdi(&r, m);
    return change(l, &r, spec, cfm);
}

static int keep_sending(lnx_t *l, lnx_mep_t *m, uint64_t now)
{
    struct request r;
    change_request(&r, (int)m->cc.port);
    size_t spec = begin(&r, IFLA_AF_SPEC), cfm = begin(&r, IFLA_BRIDGE_CFM);
    put_transmission(&r, m);
    int rc = change(l, &r, spec, cfm);
    if (rc == 0)
        m->sending_from = now;
    return rc;
}

int lnx_cfm_get(void *ctx, uint32_t id, unsigned *state)
{
    lnx_t *l = ctx;
    lnx_mep_t *m = with_id(l, id);
    uint64_t now = lnx_now_us();
    if (!m)
        return -ENOENT;
    /* The runtime asks once more at the end of the wait of a new session, and what the kernel said before
     * that does not help it. */
    const bool wait_is_over = m->state == ERPS_CC_PENDING && now >= m->sure_from;
    if (now - l->meps_read >= KEEP || (wait_is_over && l->meps_read < m->sure_from)) {
        int rc = read_kernel(l);
        if (rc < 0)
            return rc;
    }
    const lnx_port_t *p = lnx_port_find(l, (int)m->cc.port);
    int rc = 0;
    if (!m->present && (!p || p->out))
        m->state = ERPS_CC_PENDING; /* it cannot exist now; see lnx_cfm_port_is_back() */
    else if (!m->present)
        rc = program(l, m); /* somebody has deleted it */
    else if (now - m->sending_from >= SEND_AGAIN)
        rc = keep_sending(l, m, now);
    m->told_loss = m->state == ERPS_CC_LOC;
    *state = m->state;
    return rc;
}

void lnx_cfm_news(lnx_t *l)
{
    if (!l->meps || read_kernel(l) < 0)
        return; /* lnx_cfm_get() will find out */
    for (lnx_mep_t *m = l->meps; m; m = m->next) {
        bool loss = m->state == ERPS_CC_LOC;
        if (!m->present || loss == m->told_loss)
            continue;
        m->told_loss = loss;
        (void)erps_rt_cc_event(l->rt, m->cc.id, m->state, ERPS_CC_ALL);
    }
}

void lnx_cfm_port_is_back(lnx_t *l, int ifindex)
{
    for (lnx_mep_t *m = l->meps; m; m = m->next) {
        if (m->cc.port != (uint32_t)ifindex)
            continue;
        int rc = program(l, m);
        if (rc == 0)
            (void)erps_rt_cc_event(l->rt, m->cc.id, ERPS_CC_PENDING, ERPS_CC_ALL);
        else if (rc != -EEXIST) /* it had not really been away */
            lnx_log(l, ERPS_LOG_ERR, "CCM in the kernel on ifindex %d: %s", ifindex, strerror(-rc));
    }
}

#else /* kernel headers before Linux 5.11 */

int lnx_cfm_create(void *ctx, const erps_cc_session_t *s)
{
    lnx_log(ctx, ERPS_LOG_NOTICE, "%s: erpsd was built without CCM in the kernel", s->ring);
    return -EOPNOTSUPP;
}
void lnx_cfm_delete(void *ctx, uint32_t id)
{
    (void)ctx, (void)id;
}
int lnx_cfm_set_rdi(void *ctx, uint32_t id, bool rdi)
{
    (void)ctx, (void)id, (void)rdi;
    return -EOPNOTSUPP;
}
int lnx_cfm_get(void *ctx, uint32_t id, unsigned *state)
{
    (void)ctx, (void)id, (void)state;
    return -EOPNOTSUPP;
}
void lnx_cfm_port_is_back(lnx_t *l, int ifindex)
{
    (void)l, (void)ifindex;
}
void lnx_cfm_news(lnx_t *l)
{
    (void)l;
}
#endif

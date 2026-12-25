/* SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors */
/* SPDX-License-Identifier: Apache-2.0 */

/* R-APS PDU codec (§10.3, Figure 10-2). Octet by octet, so it does not depend on byte order. */
#include "erps_internal.h"

const uint8_t erps_raps_dmac_prefix[5] = {0x01, 0x19, 0xA7, 0x00, 0x00};

void erps_raps_dmac(uint8_t ring_id, uint8_t out[6])
{
    if (!out)
        return;
    ERPS_PORT_MEMCPY(out, erps_raps_dmac_prefix, sizeof(erps_raps_dmac_prefix));
    out[5] = ring_id;
}

bool erps_is_raps_dmac(const uint8_t dst[6], uint8_t *ring_id)
{
    if (!dst || memcmp(dst, erps_raps_dmac_prefix, sizeof(erps_raps_dmac_prefix)) != 0)
        return false;

    if (ring_id != NULL)
        *ring_id = dst[5];
    return true;
}

static uint16_t get_be16(const uint8_t *p)
{
    return (uint16_t)(((unsigned)p[0] << 8) | p[1]);
}

/* On error *eth is left untouched. */
erps_drop_t erps_eth_parse(const uint8_t *frame, size_t len, erps_eth_t *eth)
{
    if (!frame || !eth || len < ERPS_ETH_HDR_LEN)
        return ERPS_DROP_SHORT;

    size_t offset = ERPS_ETH_HDR_LEN;
    uint16_t type = get_be16(frame + 12);
    uint16_t tpid = 0, tci = 0; /* of the outer tag */
    uint8_t tags = 0;
    while ((type == ERPS_ETHERTYPE_VLAN || type == ERPS_ETHERTYPE_QINQ) && tags < 2u) {
        if (len - offset < ERPS_VLAN_TAG_LEN)
            return ERPS_DROP_SHORT;
        if (tags++ == 0u) {
            tpid = type;
            tci = get_be16(frame + offset);
        }
        type = get_be16(frame + offset + 2);
        offset += ERPS_VLAN_TAG_LEN;
    }

    ERPS_PORT_MEMCPY(eth->dst, frame, sizeof eth->dst);
    ERPS_PORT_MEMCPY(eth->src, frame + 6, sizeof eth->src);
    eth->tagged = tags != 0u;
    eth->tags = tags;
    eth->tpid = tpid;
    eth->pcp = (uint8_t)(tci >> 13);
    eth->vid = (uint16_t)(tci & 0x0FFFu);
    eth->ethertype = type;
    eth->hdr_len = offset;
    return ERPS_DROP_NONE;
}

erps_drop_t erps_pdu_decode(const uint8_t *pdu, size_t len, erps_pdu_t *out)
{
    uint8_t status;

    /* A truncated common header leaves the caller's output untouched. */
    if (!pdu || !out || len < ERPS_PDU_HDR_LEN)
        return ERPS_DROP_SHORT;

    ERPS_PORT_MEMSET(out, 0, sizeof(*out));
    out->mel = (uint8_t)(pdu[0] >> 5);
    out->version = (uint8_t)(pdu[0] & 0x1Fu);
    out->opcode = pdu[1];
    out->flags = pdu[2];
    out->tlv_offset = pdu[3];

    if (out->opcode != ERPS_OPCODE_RAPS)
        return ERPS_DROP_OPCODE;
    if (out->tlv_offset < ERPS_TLV_OFFSET)
        return ERPS_DROP_TLV_OFFSET;
    if (len < ERPS_PDU_HDR_LEN + ERPS_RAPS_INFO_LEN)
        return ERPS_DROP_SHORT;

    /* G.8032 §10.3: the first 12 octets carry the information; Reserved2 is ignored. */
    out->msg.req = (uint8_t)(pdu[4] >> 4);
    out->msg.subcode = (uint8_t)(pdu[4] & 0x0Fu);
    status = pdu[5];
    out->msg.status = status;
    out->msg.rb = (status & ERPS_STATUS_RB) != 0u;
    out->msg.dnf = (status & ERPS_STATUS_DNF) != 0u;
    out->msg.bpr = (uint8_t)((status & ERPS_STATUS_BPR) != 0u);
    ERPS_PORT_MEMCPY(out->msg.node_id, pdu + 6, sizeof(out->msg.node_id));

    /* G.8032 §10.1.6: only these Request/State values are assigned. */
    switch (out->msg.req) {
    case ERPS_RAPS_NR:
    case ERPS_RAPS_MS:
    case ERPS_RAPS_SF:
    case ERPS_RAPS_FS:
        return ERPS_DROP_NONE;
    case ERPS_RAPS_EVENT:
        if (out->msg.subcode != 0u || status != 0u)
            return ERPS_DROP_EVENT_SUBCODE;
        return ERPS_DROP_NONE;
    default:
        return ERPS_DROP_REQ_RESERVED;
    }
}

uint8_t erps_status_octet(bool rb, bool dnf, uint8_t bpr)
{
    return (uint8_t)((rb ? ERPS_STATUS_RB : 0u) |
                     (dnf ? ERPS_STATUS_DNF : 0u) |
                     (bpr != 0u ? ERPS_STATUS_BPR : 0u));
}

size_t erps_pdu_encode(uint8_t mel, uint8_t version, const erps_raps_msg_t *msg,
                       uint8_t *buf, size_t len)
{
    if (!msg || !buf || len < ERPS_PDU_LEN)
        return 0;

    ERPS_PORT_MEMSET(buf, 0, ERPS_PDU_LEN);
    buf[0] = (uint8_t)(((mel & 0x07u) << 5) | (version & 0x1Fu));
    buf[1] = ERPS_OPCODE_RAPS;
    buf[3] = ERPS_TLV_OFFSET;
    buf[4] = (uint8_t)(((msg->req & 0x0Fu) << 4) |
                       (msg->req == ERPS_RAPS_EVENT ? (msg->subcode & 0x0Fu) : 0u));
    buf[5] = erps_status_octet(msg->rb, msg->dnf, msg->bpr);
    ERPS_PORT_MEMCPY(buf + 6, msg->node_id, sizeof(msg->node_id));
    return ERPS_PDU_LEN;
}

size_t erps_frame_encode(const erps_frame_params_t *p, const erps_raps_msg_t *msg,
                         uint8_t *buf, size_t len)
{
    if (!p || !msg || !buf || len < ERPS_FRAME_MIN_LEN)
        return 0;

    ERPS_PORT_MEMSET(buf, 0, ERPS_FRAME_MIN_LEN);
    erps_raps_dmac(p->ring_id, buf);
    ERPS_PORT_MEMCPY(buf + 6, p->src, sizeof(p->src));
    buf[12] = (uint8_t)(ERPS_ETHERTYPE_VLAN >> 8);
    buf[13] = (uint8_t)ERPS_ETHERTYPE_VLAN;
    {
        uint16_t tci = (uint16_t)((((uint16_t)p->pcp & 0x07u) << 13) |
                                  (p->vid & 0x0FFFu));

        buf[14] = (uint8_t)(tci >> 8);
        buf[15] = (uint8_t)tci;
    }
    buf[16] = (uint8_t)(ERPS_ETHERTYPE_CFM >> 8);
    buf[17] = (uint8_t)ERPS_ETHERTYPE_CFM;
    (void)erps_pdu_encode(p->mel, p->version, msg, buf + 18, len - 18);
    return ERPS_FRAME_MIN_LEN;
}

erps_msg_kind_t erps_msg_kind(const erps_raps_msg_t *m)
{
    if (!m)
        return ERPS_MSG_COUNT;
    switch (m->req) {
    case ERPS_RAPS_NR:
        return m->rb ? ERPS_MSG_NR_RB : ERPS_MSG_NR;
    case ERPS_RAPS_SF:
        return ERPS_MSG_SF;
    case ERPS_RAPS_MS:
        return ERPS_MSG_MS;
    case ERPS_RAPS_FS:
        return ERPS_MSG_FS;
    case ERPS_RAPS_EVENT:
        return ERPS_MSG_EVENT;
    default:
        return ERPS_MSG_COUNT;
    }
}

int erps_node_id_cmp(const uint8_t a[6], const uint8_t b[6])
{
    size_t i;

    if (!a || !b)
        return (a != NULL) - (b != NULL);
    for (i = 0; i < 6; ++i) {
        if (a[i] < b[i])
            return -1;
        if (a[i] > b[i])
            return 1;
    }
    return 0;
}

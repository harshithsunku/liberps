/* SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors */
/* SPDX-License-Identifier: Apache-2.0 */
/*
 * CCM PDU (ITU-T G.8013/Y.1731 §9.2) and MEG IDs (Annex A). Octet by octet, so it does not depend on byte
 * order.
 *
 *   octet  0      MEG level (3 bits), version (5 bits)
 *          1      opcode: 1
 *          2      RDI (0x80), interval (0x07)
 *          3      TLV offset: 70
 *          4      sequence number (4 octets): 0
 *          8      MEP ID (2 octets)
 *         10      MEG ID (48 octets)
 *         58      counters for loss measurement and reserved (16 octets): 0
 *         74      End TLV: 0
 */
#include "cc_internal.h"

#define OPCODE_CCM 1u
#define FLAG_RDI 0x80u
#define TLV_OFFSET 70u
#define OAM_HDR_LEN 4u
#define MEP_ID_AT 8u
#define MEG_ID_AT 10u

static size_t put_be16(uint8_t *p, unsigned v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
    return 2;
}

size_t erpsi_ccm_encode(const erps_cc_session_t *s, bool rdi, uint8_t *buf, size_t len)
{
    if (len < ERPS_CCM_FRAME_MAX)
        return 0;
    ERPS_PORT_MEMSET(buf, 0, ERPS_CCM_FRAME_MAX);
    ERPS_PORT_MEMCPY(buf, s->dst_mac, 6);
    ERPS_PORT_MEMCPY(buf + 6, s->src_mac, 6);
    size_t n = 12;
    if (s->vid) {
        n += put_be16(buf + n, s->tpid);
        n += put_be16(buf + n, ((unsigned)(s->pcp & 7u) << 13) | (s->vid & 0x0FFFu));
    }
    n += put_be16(buf + n, ERPS_ETHERTYPE_CFM);

    uint8_t *pdu = buf + n;
    pdu[0] = (uint8_t)(s->level << 5);
    pdu[1] = OPCODE_CCM;
    pdu[2] = (uint8_t)((rdi ? FLAG_RDI : 0u) | ((unsigned)s->interval & 7u));
    pdu[3] = TLV_OFFSET;
    (void)put_be16(pdu + MEP_ID_AT, s->mep);
    ERPS_PORT_MEMCPY(pdu + MEG_ID_AT, s->meg_id, ERPS_MEG_ID_LEN);
    return n + ERPS_CCM_PDU_LEN;
}

/* Reserved bits, the version and TLVs behind the fixed part are ignored, as the standard asks. The fixed part
 * must be there, so that a frame that was cut off does not count. */
bool erpsi_ccm_decode(const uint8_t *pdu, size_t len, struct erps_ccm *out)
{
    if (len < OAM_HDR_LEN + TLV_OFFSET || pdu[1] != OPCODE_CCM || pdu[3] < TLV_OFFSET ||
        len - OAM_HDR_LEN < pdu[3])
        return false;
    out->level = (uint8_t)(pdu[0] >> 5);
    out->rdi = (pdu[2] & FLAG_RDI) != 0;
    out->interval = pdu[2] & 7u;
    out->mep = (uint16_t)((((unsigned)pdu[MEP_ID_AT] << 8) | pdu[MEP_ID_AT + 1u]) & 0x1FFFu);
    ERPS_PORT_MEMCPY(out->meg_id, pdu + MEG_ID_AT, ERPS_MEG_ID_LEN);
    return true;
}

/* ---- MEG ID ------------------------------------------------------------------------------------ */

/* Formats of the two names in the ID, IEEE 802.1Q §21.6.5; 32 is the ICC-based one of G.8013. */
#define MD_NONE 1u
#define MD_STRING 4u
#define MA_STRING 2u
#define MA_ICC 32u
#define ICC_LEN 13u

static bool alphanumeric(char c)
{
    return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

/* Characters that a command line can carry in one word. */
static bool visible(char c)
{
    return c > ' ' && c <= '~' && c != '"' && c != '\\';
}

/* Length of @s if it has at most @max characters, all of them ok(); else a larger number. */
static size_t text_len(const char *s, size_t max, bool (*ok)(char))
{
    size_t n = 0;
    while (n <= max && s[n] && ok(s[n]))
        n++;
    return n <= max && s[n] == '\0' ? n : max + 1u;
}

erps_err_t erps_meg_id_icc(const char *text, uint8_t out[ERPS_MEG_ID_LEN])
{
    if (!text || !out)
        return ERPS_E_INVAL;
    size_t n = text_len(text, ICC_LEN, alphanumeric);
    if (n == 0 || n > ICC_LEN)
        return ERPS_E_INVAL;
    ERPS_PORT_MEMSET(out, 0, ERPS_MEG_ID_LEN);
    out[0] = MD_NONE;
    out[1] = MA_ICC;
    out[2] = ICC_LEN;
    ERPS_PORT_MEMCPY(out + 3, text, n);
    return ERPS_OK;
}

erps_err_t erps_meg_id_ieee(const char *domain, const char *association, uint8_t out[ERPS_MEG_ID_LEN])
{
    enum { MAX = ERPS_MEG_ID_LEN - 4 };
    if (!association || !out)
        return ERPS_E_INVAL;
    size_t d = domain ? text_len(domain, MAX, visible) : 0;
    size_t a = text_len(association, MAX, visible);
    if (a == 0 || d > MAX || a > MAX - d)
        return ERPS_E_INVAL;
    ERPS_PORT_MEMSET(out, 0, ERPS_MEG_ID_LEN);
    size_t n = 0;
    if (d) {
        out[n++] = MD_STRING;
        out[n++] = (uint8_t)d;
        ERPS_PORT_MEMCPY(out + n, domain, d);
        n += d;
    } else {
        out[n++] = MD_NONE;
    }
    out[n++] = MA_STRING;
    out[n++] = (uint8_t)a;
    ERPS_PORT_MEMCPY(out + n, association, a);
    return ERPS_OK;
}

/* If @id is what @text gives, which the caller has read out of it, then @text says everything. */
static bool same_id(erps_err_t rc, const uint8_t *again, const uint8_t *id)
{
    return rc == ERPS_OK && memcmp(again, id, ERPS_MEG_ID_LEN) == 0;
}

int erps_meg_id_format(const uint8_t meg_id[ERPS_MEG_ID_LEN], char *buf, size_t len)
{
    char domain[ERPS_MEG_ID_LEN + 1] = "", text[ERPS_MEG_ID_LEN + 1] = "";
    uint8_t again[ERPS_MEG_ID_LEN];
    if (!meg_id || (!buf && len))
        return -1;
    if (meg_id[0] == MD_NONE && meg_id[1] == MA_ICC && meg_id[2] == ICC_LEN) {
        ERPS_PORT_MEMCPY(text, meg_id + 3, ICC_LEN);
        if (same_id(erps_meg_id_icc(text, again), again, meg_id))
            return ERPS_PORT_SNPRINTF(buf, len, "icc %s", text);
    }
    size_t at = 1, d = 0;
    if (meg_id[0] == MD_STRING && meg_id[1] >= 1u && meg_id[1] <= ERPS_MEG_ID_LEN - 4u) {
        d = meg_id[1];
        ERPS_PORT_MEMCPY(domain, meg_id + 2, d);
        at = 2u + d;
    }
    if ((d || meg_id[0] == MD_NONE) && meg_id[at] == MA_STRING && meg_id[at + 1u] <= ERPS_MEG_ID_LEN - at - 2u) {
        ERPS_PORT_MEMCPY(text, meg_id + at + 2u, meg_id[at + 1u]);
        /* the first slash separates the names */
        bool clear = strchr(d ? domain : text, '/') == NULL;
        if (clear && same_id(erps_meg_id_ieee(domain, text, again), again, meg_id))
            return ERPS_PORT_SNPRINTF(buf, len, "ieee %s%s%s", domain, d ? "/" : "", text);
    }

    char hex[2 * ERPS_MEG_ID_LEN + 1];
    size_t used = ERPS_MEG_ID_LEN; /* without the zeros at the end */
    while (used > 1u && meg_id[used - 1u] == 0)
        used--;
    for (size_t i = 0; i < used; i++) {
        hex[2u * i] = "0123456789abcdef"[meg_id[i] >> 4];
        hex[2u * i + 1u] = "0123456789abcdef"[meg_id[i] & 15u];
    }
    hex[2u * used] = '\0';
    return ERPS_PORT_SNPRINTF(buf, len, "hex %s", hex);
}

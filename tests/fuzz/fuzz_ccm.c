/* SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors */
/* SPDX-License-Identifier: Apache-2.0 */
/*
 * CCM decoder, MEG IDs and the software MEP. Besides "no crash":
 *   - a decoded CCM, encoded again, is decoded to the same
 *   - a MEP that hears nothing valid for 3.5 intervals (and a second look) has lost its peer
 *   - its next deadline is never in the past, so the runtime cannot spin
 */
#include "cc/cc_internal.h"

#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

static void check_round_trip(const struct erps_ccm *c)
{
    erps_cc_session_t s;
    struct erps_ccm again;
    uint8_t buf[ERPS_CCM_FRAME_MAX];
    char text[128];
    memset(&s, 0, sizeof s);
    s.level = c->level;
    s.mep = c->mep;
    s.interval = (erps_cc_interval_t)c->interval;
    memcpy(s.meg_id, c->meg_id, sizeof s.meg_id);
    size_t len = erpsi_ccm_encode(&s, c->rdi, buf, sizeof buf);
    if (len != ERPS_ETH_HDR_LEN + ERPS_CCM_PDU_LEN || !erpsi_ccm_decode(buf + 14, len - 14u, &again) ||
        again.level != c->level || again.mep != c->mep || again.interval != c->interval ||
        again.rdi != c->rdi || memcmp(again.meg_id, c->meg_id, sizeof again.meg_id) != 0)
        abort();
    int n = erps_meg_id_format(c->meg_id, text, sizeof text);
    if (n < 5 || (size_t)n != strlen(text))
        abort();
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    struct erps_ccm c;
    if (erpsi_ccm_decode(data, size, &c))
        check_round_trip(&c);

    erps_cc_session_t s;
    struct erps_mep m;
    struct erps_ccm_tx tx;
    memset(&s, 0, sizeof s);
    s.meg_id[0] = 1;
    s.mep = 1;
    s.peer = 2;
    s.interval = ERPS_CC_10MS;
    s.interval_us = 10000;
    s.level = 2;
    erps_time_t now = ERPS_SEC(1), last_good = now;
    erpsi_mep_start(&m, &s, now);
    erpsi_ccm_tx_start(&tx, &s, now);
    for (size_t i = 0; i + 1 < size; i += 2) {
        uint8_t op = data[i], arg = data[i + 1];
        if (op & 0x80) {
            memset(&c, 0, sizeof c);
            c.level = 2 - (op & 1);
            c.meg_id[0] = 1 + ((op >> 1) & 1);
            c.mep = 2 + ((op >> 2) & 1);
            c.interval = op & 8 ? arg & 7 : ERPS_CC_10MS;
            c.rdi = arg >> 7;
            erpsi_mep_rx(&m, &c, (int)(arg & 7) - 1, now);
            if (!(op & 7) && c.interval == ERPS_CC_10MS) {
                last_good = now;
                if (m.state & (ERPS_CC_LOC | ERPS_CC_PENDING))
                    abort();
            }
        } else {
            now += (erps_time_t)op * arg;
        }
        erpsi_mep_check(&m, now);
        (void)erpsi_ccm_tx_due(&tx, now);
        if (erpsi_mep_next(&m) <= now || tx.at <= now)
            abort();
        if (now - last_good < 35000 && (m.state & ERPS_CC_LOC) && m.rx && last_good != ERPS_SEC(1))
            abort();
    }
    erpsi_mep_check(&m, now + 35000);
    erpsi_mep_check(&m, now + 45000);
    erpsi_mep_check(&m, now + 45001);
    if (!(m.state & ERPS_CC_LOC))
        abort();
    return 0;
}

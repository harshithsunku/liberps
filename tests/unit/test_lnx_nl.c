/* SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors */
/* SPDX-License-Identifier: Apache-2.0 */
/* What a netlink request makes of each answer. The kernel here is the other end of a socket pair, and its
 * answer is there before the question. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "harness.h"

#ifdef __linux__
/* test_lnx_watch.c has functions with these names too */
#define lnx_log n_log
#define lnx_now_us n_now_us
#define lnx_nl_open n_open
#define lnx_nl_close n_close
#define lnx_nl_get_link n_get_link
#define lnx_nl_link_up n_link_up
#define lnx_nl_bridge_filtering n_bridge_filtering
#define lnx_nl_vlan n_vlan
#define lnx_nl_port_vlans n_port_vlans
#define lnx_nl_flush n_flush
#define lnx_nl_receive n_receive
#define lnx_nl_step n_step
#define lnx_nl_parse_link n_parse_link
#include "../../src/platform/linux/lnx_nl.c"

#include <sys/un.h>

void lnx_log(lnx_t *l, erps_log_level_t level, const char *fmt, ...)
{
    (void)l, (void)level, (void)fmt;
}

enum { SEQ = 42, DATA = RTM_NEWLINK };

static struct {
    lnx_t l;
    int kernel;
    uint8_t answer[512];
    size_t length;
    int calls, fail_at, error; /* of the callback */
} t;

static void begin(void)
{
    int s[2];
    memset(&t, 0, sizeof t);
    REQUIRE(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, s) == 0);
    t.l.nl_fd = s[0];
    t.l.link_fd = -1;
    t.l.nl_seq = SEQ - 1;
    t.kernel = s[1];
}

/* Append a message to the datagram. @length 0: the right one. */
static struct nlmsghdr *add(unsigned type, unsigned flags, size_t body, unsigned length)
{
    struct nlmsghdr *m = (struct nlmsghdr *)(t.answer + t.length);
    REQUIRE(t.length + NLMSG_SPACE(body) <= sizeof t.answer);
    m->nlmsg_len = length ? length : (unsigned)NLMSG_LENGTH(body);
    m->nlmsg_type = (uint16_t)type;
    m->nlmsg_flags = (uint16_t)flags;
    m->nlmsg_seq = SEQ;
    t.length += NLMSG_SPACE(body);
    return m;
}

/* The answer to one request; @flags are those of the request that it is about. */
static void add_result(int error, unsigned flags)
{
    struct nlmsgerr *e = NLMSG_DATA(add(NLMSG_ERROR, 0, sizeof *e, 0));
    e->error = error;
    e->msg.nlmsg_flags = (uint16_t)flags;
}

static void send_answer(void)
{
    CHECK_EQ(send(t.kernel, t.answer, t.length, 0), t.length);
    memset(t.answer, 0, sizeof t.answer);
    t.length = 0;
}

static int on_message(const struct nlmsghdr *m, void *ctx)
{
    CHECK(m->nlmsg_type == DATA && ctx == &t);
    return ++t.calls == t.fail_at ? t.error : 0;
}

/* Ask, and forget the socket pair. */
static int ask(enum lnx_nl_mode mode)
{
    struct {
        struct nlmsghdr h;
        struct ifinfomsg i;
    } q;
    memset(&q, 0, sizeof q);
    q.h.nlmsg_len = sizeof q;
    if (t.length)
        send_answer();
    const int rc = lnx_nl_request(&t.l, &q.h, sizeof q, mode, on_message, &t);
    CHECK_EQ(q.h.nlmsg_seq, SEQ);
    uint8_t got[64];
    CHECK_EQ(recv(t.kernel, got, sizeof got, MSG_DONTWAIT), sizeof q);
    lnx_nl_close(&t.l);
    close(t.kernel);
    return rc;
}

TEST(lnx_nl_acknowledgement)
{
    begin();
    add_result(0, NLM_F_ACK);
    CHECK_EQ(ask(NL_ACK), 0);
    begin();
    add_result(-EPERM, NLM_F_ACK);
    CHECK_EQ(ask(NL_ACK), -EPERM);
    CHECK_EQ(t.calls, 0);
}

TEST(lnx_nl_one_message)
{
    begin();
    add(DATA, 0, 16, 0);
    CHECK_EQ(ask(NL_SINGLE), 0);
    CHECK_EQ(t.calls, 1);
    begin();
    add(DATA, 0, 16, 0);
    t.fail_at = 1;
    t.error = -EBADMSG;
    CHECK_EQ(ask(NL_SINGLE), -EBADMSG);
    begin();
    add_result(-ENODEV, 0);
    CHECK_EQ(ask(NL_SINGLE), -ENODEV);
    CHECK_EQ(t.calls, 0);
}

/* Only the last request of a batch asks for an acknowledgement; each other one that fails tells so. */
TEST(lnx_nl_batch)
{
    begin();
    add_result(0, NLM_F_ACK);
    CHECK_EQ(ask(NL_BATCH), 0);
    begin();
    add_result(-ENODEV, 0); /* an interface that is gone has nothing to do */
    add_result(-EEXIST, 0);
    send_answer();
    add_result(-EPERM, 0);
    add_result(0, NLM_F_ACK);
    CHECK_EQ(ask(NL_BATCH), -EEXIST); /* the first one that counts */
    begin();
    add_result(-ENODEV, 0);
    add_result(0, NLM_F_ACK);
    CHECK_EQ(ask(NL_BATCH), 0);
    begin();
    add_result(-ENODEV, 0);
    add_result(-ENOMEM, NLM_F_ACK);
    CHECK_EQ(ask(NL_BATCH), -ENOMEM);
}

TEST(lnx_nl_dump)
{
    begin();
    add(DATA, NLM_F_MULTI, 17, 0);
    add(DATA, NLM_F_MULTI, 16, 0);
    send_answer();
    add(DATA, NLM_F_MULTI, 0, 0);
    add(NLMSG_DONE, NLM_F_MULTI, 4, 0);
    CHECK_EQ(ask(NL_DUMP), 0);
    CHECK_EQ(t.calls, 3);
    /* The rest of the answer is read all the same: it would be in the way of the next one. */
    begin();
    add(DATA, NLM_F_MULTI, 16, 0);
    add(DATA, NLM_F_MULTI, 16, 0);
    add(NLMSG_DONE, NLM_F_MULTI, 4, 0);
    t.fail_at = 1;
    t.error = -ENOMEM;
    CHECK_EQ(ask(NL_DUMP), -ENOMEM);
    CHECK_EQ(t.calls, 1);
    begin(); /* something has changed meanwhile: not complete */
    add(NLMSG_DONE, NLM_F_MULTI | NLM_F_DUMP_INTR, 4, 0);
    CHECK_EQ(ask(NL_DUMP), -EINTR);
    begin();
    add_result(-EOPNOTSUPP, 0);
    CHECK_EQ(ask(NL_DUMP), -EOPNOTSUPP);
}

TEST(lnx_nl_malformed_answers)
{
    begin();
    add(DATA, 0, 16, 0)->nlmsg_seq = SEQ - 1; /* of an older request */
    CHECK_EQ(ask(NL_SINGLE), -EPROTO);
    static const unsigned bad[] = { 1, NLMSG_HDRLEN - 1, NLMSG_LENGTH(16) + 1, UINT32_MAX };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        begin();
        add(DATA, 0, 16, bad[i]);
        CHECK_EQ(ask(NL_DUMP), -EPROTO);
    }
    begin(); /* an error without its number */
    add(NLMSG_ERROR, 0, 2, 0);
    CHECK_EQ(ask(NL_ACK), -EPROTO);
    begin(); /* half a header at the end */
    add(DATA, 0, 16, 0);
    t.length += 8;
    CHECK_EQ(ask(NL_DUMP), -EPROTO);
    CHECK_EQ(t.calls, 1);
}

TEST(lnx_nl_no_answer)
{
    begin();
    add(DATA, 0, 16, 0);
    send_answer();
    CHECK_EQ(shutdown(t.kernel, SHUT_WR), 0);
    CHECK(ask(NL_DUMP) == -EIO);

    /* An answer of another process: the name of its socket is at the place of the port number. */
    begin();
    const struct sockaddr_un other = { .sun_family = AF_UNIX,
                                       .sun_path = "\0\0somebody" }; /* as long as a netlink address */
    CHECK_EQ(bind(t.kernel, (const struct sockaddr *)&other, sizeof(struct sockaddr_nl)), 0);
    add_result(0, NLM_F_ACK);
    CHECK_EQ(ask(NL_ACK), -EPROTO);
}
/* Each run of VLANs without a gap is one request with its first and last one. */
TEST(lnx_nl_vlan_runs)
{
    static const uint16_t wanted[][2] = { { 1, 1 }, { 3, 5 }, { 7, 7 }, { 4092, 4094 } };
    enum { RUNS = sizeof wanted / sizeof wanted[0] };
    erps_vlans_t vlans;
    memset(&vlans, 0, sizeof vlans);
    begin();
    CHECK_EQ(lnx_nl_vlan(&t.l, 7, &vlans, true), 0); /* none: no request */
    for (unsigned i = 0; i < RUNS; i++) {
        for (unsigned v = wanted[i][0]; v <= wanted[i][1]; v++)
            erps_vlans_add(&vlans, v);
        add_result(0, NLM_F_ACK);
        ((struct nlmsghdr *)t.answer)->nlmsg_seq = SEQ + i;
        send_answer();
    }
    CHECK_EQ(lnx_nl_vlan(&t.l, 7, &vlans, true), 0);
    for (unsigned i = 0; i < RUNS; i++) {
        union {
            struct nlmsghdr h;
            uint8_t octets[128];
        } got;
        const ssize_t n = recv(t.kernel, &got, sizeof got, MSG_DONTWAIT);
        REQUIRE(n >= (ssize_t)NLMSG_LENGTH(sizeof(struct ifinfomsg)));
        CHECK_EQ(got.h.nlmsg_type, RTM_SETLINK);
        const struct rtattr *nest = (const struct rtattr *)(got.octets +
                                                            NLMSG_SPACE(sizeof(struct ifinfomsg)));
        uint16_t seen[2] = { 0, 0 };
        for (size_t at = RTA_LENGTH(0); at < nest->rta_len;
             at += RTA_SPACE(sizeof(struct bridge_vlan_info))) {
            struct bridge_vlan_info v;
            memcpy(&v, (const uint8_t *)nest + at + RTA_LENGTH(0), sizeof v);
            if (!seen[0])
                seen[0] = v.vid;
            seen[1] = v.vid;
        }
        CHECK_EQ(seen[0], wanted[i][0]);
        CHECK_EQ(seen[1], wanted[i][1]);
    }
    CHECK(recv(t.kernel, t.answer, sizeof t.answer, MSG_DONTWAIT) < 0);
    lnx_nl_close(&t.l);
    close(t.kernel);
}

#endif

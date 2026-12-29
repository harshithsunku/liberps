/* SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors */
/* SPDX-License-Identifier: Apache-2.0 */
/* What a netlink request makes of each answer. The kernel here is the other end of a socket pair, and its
 * answer is there before the question. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "harness.h"

#ifdef __linux__
#include <stdbool.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <sys/un.h>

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

static bool no_memory;

static void *get_memory(size_t size)
{
    return no_memory ? NULL : malloc(size);
}

/* A socket that is opened again leads to our kernel too. */
static int new_socket(void);

#define malloc(size) get_memory(size)
#define socket(domain, type, protocol) ((void)(type), new_socket())
#define bind(fd, address, length) ((void)(address), 0)
#include "../../src/platform/linux/lnx_nl.c"
#undef malloc
#undef socket
#undef bind

void lnx_log(lnx_t *l, erps_log_level_t level, const char *fmt, ...)
{
    (void)l, (void)level, (void)fmt;
}

enum { SEQ = 42, DATA = RTM_NEWLINK };

static struct {
    lnx_t l;
    int kernel, again; /* the other end; the same after the socket was opened again, or -1 */
    uint8_t answer[512];
    size_t length;
    int calls, fail_at, error; /* of the callback */
} t;

static int new_socket(void)
{
    int s[2];
    REQUIRE(t.again < 0 && socketpair(AF_UNIX, SOCK_SEQPACKET, 0, s) == 0);
    t.again = s[1];
    return s[0];
}

static void begin(void)
{
    memset(&t, 0, sizeof t);
    t.again = -1;
    t.l.nl_fd = new_socket();
    t.kernel = t.again;
    t.again = -1;
    t.l.link_fd = -1;
    t.l.nl_seq = SEQ - 1;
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

/* The last message of a list. @error is the result of all of it. */
static void add_done(int error, unsigned flags)
{
    memcpy(NLMSG_DATA(add(NLMSG_DONE, NLM_F_MULTI | flags, sizeof error, 0)), &error, sizeof error);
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

/* Nothing is left that would be in the way of the next answer. Forget the socket pair. */
static void end(void)
{
    uint8_t rest[64];
    CHECK(recv(t.l.nl_fd, rest, sizeof rest, MSG_DONTWAIT) < 0 && errno == EAGAIN);
    lnx_nl_close(&t.l);
    close(t.kernel);
}

static int request_it(enum lnx_nl_mode mode)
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
    CHECK_EQ(q.h.nlmsg_seq, t.l.nl_seq);
    uint8_t got[64];
    ssize_t n = recv(t.kernel, got, sizeof got, MSG_DONTWAIT);
    if (n < 0 && errno == ECONNRESET) /* first of all: the other end was closed before it had read all */
        n = recv(t.kernel, got, sizeof got, MSG_DONTWAIT);
    CHECK_EQ(n, sizeof q);
    if (t.again >= 0) {
        close(t.kernel);
        t.kernel = t.again;
        t.again = -1;
    }
    return rc;
}

static int ask(enum lnx_nl_mode mode)
{
    const int rc = request_it(mode);
    end();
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
    add_done(0, 0);
    CHECK_EQ(ask(NL_DUMP), 0);
    CHECK_EQ(t.calls, 3);
    /* The rest of the answer is read all the same: it would be in the way of the next one. */
    begin();
    add(DATA, NLM_F_MULTI, 16, 0);
    send_answer();
    add(DATA, NLM_F_MULTI, 16, 0);
    send_answer();
    add(DATA, NLM_F_MULTI, 16, 0);
    add_done(-ENOBUFS, 0);
    t.fail_at = 1;
    t.error = -EBADMSG;
    CHECK_EQ(ask(NL_DUMP), -EBADMSG); /* the first error */
    CHECK_EQ(t.calls, 1);
    begin();
    add_result(-EOPNOTSUPP, 0);
    CHECK_EQ(ask(NL_DUMP), -EOPNOTSUPP);
}

/* A port that is missing in a list which is not complete is not gone. */
TEST(lnx_nl_incomplete_list)
{
    static const struct {
        int error;
        unsigned flags[2]; /* of a message with a port, and of the last one */
        int result;
    } list[] = {
        { 0, { 0, 0 }, 0 },
        { -ENOBUFS, { 0, 0 }, -ENOBUFS },
        { 0, { 0, NLM_F_DUMP_INTR }, -EINTR }, /* something has changed meanwhile */
        { 0, { NLM_F_DUMP_INTR, 0 }, -EINTR },
    };
    for (size_t i = 0; i < sizeof list / sizeof list[0]; i++) {
        for (int ifindex = 7; ifindex <= 8; ifindex++) {
            lnx_link_info_t info;
            begin();
            struct nlmsghdr *m = add(DATA, NLM_F_MULTI | list[i].flags[0], sizeof(struct ifinfomsg), 0);
            ((struct ifinfomsg *)NLMSG_DATA(m))->ifi_index = 7;
            send_answer();
            add_done(list[i].error, list[i].flags[1]);
            send_answer();
            CHECK_EQ(lnx_nl_port_vlans(&t.l, ifindex, &info),
                     list[i].result ? list[i].result : ifindex == 7 ? 0 : -ENODEV);
            end();
        }
    }
    begin(); /* no result at all */
    add(NLMSG_DONE, NLM_F_MULTI, 2, 0);
    CHECK_EQ(ask(NL_DUMP), -EPROTO);
}

/* An answer that cannot be read must not be taken for that to the next request. */
TEST(lnx_nl_out_of_memory)
{
    begin();
    add(DATA, NLM_F_MULTI, 16, 0);
    send_answer();
    add_done(0, 0);
    no_memory = true;
    CHECK_EQ(request_it(NL_DUMP), -ENOMEM);
    no_memory = false;
    CHECK_EQ(t.calls, 0);
    add_result(-EPERM, NLM_F_ACK);
    ((struct nlmsghdr *)t.answer)->nlmsg_seq = SEQ + 1;
    CHECK_EQ(ask(NL_ACK), -EPERM);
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
        const bool many = wanted[i][0] != wanted[i][1];
        CHECK_EQ(nest->rta_type, IFLA_AF_SPEC);
        REQUIRE(nest->rta_len == RTA_LENGTH((many ? 2 : 1) * RTA_SPACE(sizeof(struct bridge_vlan_info))));
        REQUIRE(n == (ssize_t)(NLMSG_SPACE(sizeof(struct ifinfomsg)) + nest->rta_len));
        for (int k = 0; k <= many; k++) {
            struct {
                struct rtattr a;
                struct bridge_vlan_info v;
            } got_vlan;
            memcpy(&got_vlan, (const uint8_t *)nest + RTA_LENGTH(0) + (size_t)k * sizeof got_vlan, sizeof got_vlan);
            CHECK_EQ(got_vlan.a.rta_type, IFLA_BRIDGE_VLAN_INFO);
            CHECK_EQ(got_vlan.a.rta_len, sizeof got_vlan);
            CHECK_EQ(got_vlan.v.vid, wanted[i][k]);
            CHECK_EQ(got_vlan.v.flags, !many ? 0 : k ? BRIDGE_VLAN_INFO_RANGE_END : BRIDGE_VLAN_INFO_RANGE_BEGIN);
        }
    }
    CHECK(recv(t.kernel, t.answer, sizeof t.answer, MSG_DONTWAIT) < 0);
    end();
}

#endif

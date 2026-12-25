/* SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors */
/* SPDX-License-Identifier: Apache-2.0 */
/* The Linux part of the runtime: file descriptors, the control socket, erps_main(). */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "nos.h"

#ifdef __linux__
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

/* ---- file descriptors of the platform ------------------------------------------------------- */

struct watch {
    struct nos *n;
    int other; /* removed when this one is served */
    unsigned calls, events;
};

static void on_ready(void *ctx, int fd, unsigned events)
{
    struct watch *w = ctx;
    char ch;
    w->calls++;
    w->events = events;
    if (events & ERPS_FD_READ)
        CHECK_EQ(read(fd, &ch, 1), 1);
    /* everything works here, except to end the runtime under our feet */
    CHECK_EQ(run(w->n, "show version"), ERPS_OK);
    CHECK_EQ(erps_rt_process(w->n->rt), ERPS_E_BUSY);
    CHECK_EQ(erps_rt_run(w->n->rt), ERPS_E_BUSY);
    CHECK_EQ(erps_rt_start(w->n->rt), ERPS_E_BUSY);
    CHECK_EQ(erps_rt_destroy(w->n->rt), ERPS_E_BUSY);
    if (w->other >= 0)
        CHECK_EQ(erps_rt_fd_del(w->n->rt, w->other), ERPS_OK);
}

TEST(linux_file_descriptors)
{
    struct nos *n = nos_new(NULL, NULL);
    int a[2], b[2];
    REQUIRE(pipe(a) == 0 && pipe(b) == 0);
    struct watch wa = { n, -1, 0, 0 }, wb = { n, -1, 0, 0 };
    CHECK_EQ(erps_rt_fd_add(n->rt, a[0], ERPS_FD_READ, on_ready, &wa), ERPS_OK);
    CHECK_EQ(erps_rt_fd_add(n->rt, a[0], ERPS_FD_READ, on_ready, &wa), ERPS_E_EXISTS);
    CHECK_EQ(erps_rt_fd_add(n->rt, b[0], ERPS_FD_READ, on_ready, &wb), ERPS_OK);
    CHECK_EQ(erps_rt_process(n->rt), ERPS_OK);
    CHECK_EQ(wa.calls, 0);
    CHECK_EQ(write(a[1], "xy", 2), 2);
    CHECK_EQ(erps_rt_process(n->rt), ERPS_OK);
    CHECK_EQ(erps_rt_process(n->rt), ERPS_OK);
    CHECK_EQ(erps_rt_process(n->rt), ERPS_OK);
    CHECK_EQ(wa.calls, 2);
    CHECK_EQ(wb.calls, 0);

    /* one function removes the other descriptor in the same round: no call for it any more */
    CHECK_EQ(write(a[1], "x", 1), 1);
    CHECK_EQ(write(b[1], "x", 1), 1);
    wa.other = b[0];
    wb.other = a[0];
    CHECK_EQ(erps_rt_process(n->rt), ERPS_OK);
    CHECK_EQ(wa.calls + wb.calls, 3);
    int left = wb.calls ? b[0] : a[0], left_w = wb.calls ? b[1] : a[1], gone = wb.calls ? a[0] : b[0];
    struct watch *w = wb.calls ? &wb : &wa;
    w->other = -1;
    CHECK_EQ(erps_rt_fd_del(n->rt, gone), ERPS_E_NOTFOUND);
    CHECK_EQ(erps_rt_fd_mod(n->rt, gone, ERPS_FD_READ), ERPS_E_NOTFOUND);

    CHECK_EQ(erps_rt_fd_mod(n->rt, left, 0), ERPS_OK); /* not now */
    CHECK_EQ(write(left_w, "x", 1), 1);
    CHECK_EQ(erps_rt_process(n->rt), ERPS_OK);
    CHECK_EQ(wa.calls + wb.calls, 3);
    CHECK_EQ(erps_rt_fd_mod(n->rt, left, ERPS_FD_READ), ERPS_OK);
    CHECK_EQ(erps_rt_process(n->rt), ERPS_OK);
    CHECK_EQ(wa.calls + wb.calls, 4);
    close(left_w);
    CHECK_EQ(erps_rt_process(n->rt), ERPS_OK);
    CHECK_EQ(w->events, ERPS_FD_ERROR);

    CHECK_EQ(erps_rt_fd_add(n->rt, -1, ERPS_FD_READ, on_ready, w), ERPS_E_INVAL);
    CHECK_EQ(erps_rt_fd_add(n->rt, 1023, ERPS_FD_READ, on_ready, w), ERPS_E_PLATFORM);
    CHECK_EQ(erps_rt_fd_add(n->rt, 0, ERPS_FD_READ, NULL, w), ERPS_E_INVAL);
    CHECK_EQ(erps_rt_fd_del(n->rt, -1), ERPS_E_INVAL);
    CHECK_EQ(erps_rt_fd_mod(n->rt, -1, 0), ERPS_E_INVAL);
    CHECK_EQ(erps_rt_fd_mod(NULL, 0, 0), ERPS_E_INVAL);
    nos_end(n); /* the last one is still being watched */
    close(a[0]);
    close(b[0]);
    close(gone == a[0] ? a[1] : b[1]);
}

struct served {
    erps_rt_t *rt;
    unsigned calls, writable;
};

/* Removes its own descriptor and closes it. */
static void serve_once(void *ctx, int fd, unsigned events)
{
    struct served *s = ctx;
    s->calls++;
    s->writable += (events & ERPS_FD_WRITE) != 0;
    CHECK_EQ(erps_rt_fd_del(s->rt, fd), ERPS_OK);
    close(fd);
}

/* More than are fetched from the kernel at once; and one that waits until it can write. */
TEST(linux_many_file_descriptors)
{
    enum { MANY = 40 };
    struct nos *n = nos_new(NULL, NULL);
    struct served s = { n->rt, 0, 0 };
    int w[MANY];
    for (int i = 0; i < MANY; i++) {
        int p[2];
        REQUIRE(pipe(p) == 0);
        w[i] = p[1];
        CHECK_EQ(write(p[1], "x", 1), 1);
        CHECK_EQ(erps_rt_fd_add(n->rt, p[0], ERPS_FD_READ, serve_once, &s), ERPS_OK);
    }
    CHECK_EQ(erps_rt_process(n->rt), ERPS_OK);
    CHECK_EQ(erps_rt_process(n->rt), ERPS_OK);
    CHECK_EQ(s.calls, MANY);
    int pair[2];
    REQUIRE(socketpair(AF_UNIX, SOCK_STREAM, 0, pair) == 0);
    CHECK_EQ(erps_rt_fd_add(n->rt, pair[0], ERPS_FD_WRITE, serve_once, &s), ERPS_OK);
    CHECK_EQ(erps_rt_process(n->rt), ERPS_OK);
    CHECK_EQ(s.writable, 1);
    close(pair[1]);
    for (int i = 0; i < MANY; i++)
        close(w[i]);
    nos_end(n);
}

/* ---- control socket ---------------------------------------------------------------------------- */

static char dir[64], sock[96];

static void new_dir(void)
{
    snprintf(dir, sizeof dir, "/tmp/erps-test-XXXXXX");
    REQUIRE(mkdtemp(dir) != NULL);
    snprintf(sock, sizeof sock, "%s/sock", dir);
}

static int client(void)
{
    struct sockaddr_un a;
    memset(&a, 0, sizeof a);
    a.sun_family = AF_UNIX;
    snprintf(a.sun_path, sizeof a.sun_path, "%.90s", sock);
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    REQUIRE(fd >= 0);
    if (connect(fd, (const struct sockaddr *)&a, sizeof a) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static void say(int fd, const char *text)
{
    CHECK_EQ(send(fd, text, strlen(text), MSG_NOSIGNAL), strlen(text));
}

/* Run the runtime until the client has received @n trailers, or the connection is closed. */
static const char *hear(struct nos *n, int fd, int trailers)
{
    static char buf[300000];
    size_t len = 0;
    for (int i = 0; i < 20000 && trailers > 0; i++) {
        CHECK_EQ(erps_rt_process(n->rt), ERPS_OK);
        ssize_t got = recv(fd, buf + len, sizeof buf - 1 - len, MSG_DONTWAIT);
        if (got == 0 || (got < 0 && errno != EAGAIN))
            break;
        for (ssize_t k = 0; k < got; k++)
            trailers -= buf[len + (size_t)k] == '\x1e';
        len += got > 0 ? (size_t)got : 0;
    }
    buf[len] = '\0';
    return buf;
}

TEST(linux_control_socket)
{
    struct nos *n = nos_new(NULL, NULL);
    new_dir();
    CHECK_EQ(erps_rt_listen(n->rt, NULL), ERPS_E_INVAL);
    CHECK_EQ(erps_rt_listen(n->rt, ""), ERPS_E_INVAL);
    char longer[200];
    memset(longer, 'x', sizeof longer);
    longer[199] = '\0';
    CHECK_EQ(erps_rt_listen(n->rt, longer), ERPS_E_INVAL);
    CHECK_EQ(erps_rt_listen(n->rt, "/nonexistent/sock"), ERPS_E_PLATFORM);
    mode_t old = umask(0);
    CHECK_EQ(erps_rt_listen(n->rt, sock), ERPS_OK);
    umask(old);
    CHECK_EQ(erps_rt_listen(n->rt, sock), ERPS_E_EXISTS);
    struct stat st;
    CHECK_EQ(stat(sock, &st), 0);
    CHECK_EQ(st.st_mode & 0777, 0660);

    int fd = client();
    REQUIRE(fd >= 0);
    say(fd, "show erps\n");
    CHECK(strstr(hear(n, fd, 1), "(no rings configured)\n\x1e" "0\n") != NULL);
    say(fd, "erps ring R1 ring-id 1\r\nnonsense\n\nshow ver"); /* several, an empty one, half of one */
    CHECK_STREQ(hear(n, fd, 3), "\x1e" "0\n% unknown command 'nonsense' (try 'help')\n\x1e-1\n\x1e" "0\n");
    say(fd, "sion\n");
    CHECK(strncmp(hear(n, fd, 1), "liberps ", 8) == 0);

    /* a second daemon must not take the socket of the first */
    struct nos *n2 = nos_new(NULL, NULL);
    CHECK_EQ(erps_rt_listen(n2->rt, sock), ERPS_E_PLATFORM);
    nos_end(n2);
    CHECK_EQ(stat(sock, &st), 0);

    /* a client that has ended its input still gets the answers */
    say(fd, "show erps json\nshow erps json\n");
    shutdown(fd, SHUT_WR);
    CHECK(strstr(hear(n, fd, 3), "\x1e" "0\n{\"rings\"") != NULL);
    CHECK_EQ(recv(fd, longer, 1, MSG_DONTWAIT), 0); /* closed by the other side */
    close(fd);

    /* one that leaves without waiting still gets its command done */
    fd = client();
    say(fd, "erps ring R2 ring-id 2\n");
    close(fd);
    for (int i = 0; i < 5; i++)
        CHECK_EQ(erps_rt_process(n->rt), ERPS_OK);
    CHECK_EQ(run(n, "show erps ring R2"), ERPS_OK);

    int gone = client(); /* still there at the end */
    CHECK_EQ(erps_rt_process(n->rt), ERPS_OK);
    nos_end(n);
    CHECK_EQ(recv(gone, longer, 1, 0), 0);
    close(gone);
    CHECK_EQ(stat(sock, &st), -1);
    CHECK_EQ(rmdir(dir), 0);
}

TEST(linux_control_socket_limits)
{
    struct nos *n = nos_new(NULL, NULL);
    new_dir();
    REQUIRE(erps_rt_listen(n->rt, sock) == ERPS_OK);
    int fd = client();
    REQUIRE(fd >= 0);

    /* lines that are too long, by little and by much */
    static char line[20001];
    memset(line, 'x', sizeof line);
    static const size_t lengths[] = { 2047, 2048, 4095, 4096, 4097, 20000 };
    for (size_t i = 0; i < sizeof lengths / sizeof lengths[0]; i++) {
        line[lengths[i]] = '\n';
        for (size_t sent = 0; sent < lengths[i] + 1;) {
            ssize_t k = send(fd, line + sent, lengths[i] + 1 - sent, MSG_DONTWAIT | MSG_NOSIGNAL);
            sent += k > 0 ? (size_t)k : 0;
            CHECK_EQ(erps_rt_process(n->rt), ERPS_OK);
        }
        line[lengths[i]] = 'x';
        say(fd, "show version\n");
        const char *answer = hear(n, fd, 2);
        CHECK(strstr(answer, i == 0 ? "unknown command" : "% line too long\n\x1e-1\n") != NULL);
        CHECK(strstr(answer, "\nliberps ") != NULL);
        CHECK(strstr(answer, "xxxx\x1e") == NULL);
    }

    /* many commands at once from a client that reads nothing for a while */
    int asked = 0;
    for (int refused = 0; refused < 20 && asked < 100000;) {
        ssize_t k = send(fd, "help\n", 5, MSG_DONTWAIT | MSG_NOSIGNAL);
        CHECK(k == 5 || (k < 0 && errno == EAGAIN));
        asked += k == 5;
        refused = k == 5 ? 0 : refused + 1;
        CHECK_EQ(erps_rt_process(n->rt), ERPS_OK);
    }
    CHECK(asked < 100000); /* the daemon does not collect answers without end */
    static char buf[1 << 20];
    size_t len = 0;
    int answers = 0;
    for (int idle = 0; idle < 50;) {
        CHECK_EQ(erps_rt_process(n->rt), ERPS_OK);
        ssize_t k = recv(fd, buf, sizeof buf, MSG_DONTWAIT);
        idle = k > 0 ? 0 : idle + 1;
        for (ssize_t j = 0; j < k; j++)
            answers += buf[j] == '\x1e';
        len += k > 0 ? (size_t)k : 0;
    }
    CHECK_EQ(answers, asked);
    CHECK_EQ(len % (size_t)answers, 0); /* all of them complete */
    close(fd);

    /* no more than 64 clients, and a place is free again when one leaves */
    int many[64], extra;
    CHECK_EQ(erps_rt_process(n->rt), ERPS_OK);
    for (int i = 0; i < 64; i++) {
        many[i] = client();
        REQUIRE(many[i] >= 0);
        CHECK_EQ(erps_rt_process(n->rt), ERPS_OK);
    }
    extra = client();
    REQUIRE(extra >= 0);
    CHECK_EQ(erps_rt_process(n->rt), ERPS_OK);
    char ch;
    CHECK_EQ(recv(extra, &ch, 1, MSG_DONTWAIT), 0);
    close(extra);
    say(many[63], "show version\n");
    CHECK(strncmp(hear(n, many[63], 1), "liberps ", 8) == 0);
    close(many[0]);
    CHECK_EQ(erps_rt_process(n->rt), ERPS_OK);
    many[0] = client();
    say(many[0], "show version\n");
    CHECK(strncmp(hear(n, many[0], 1), "liberps ", 8) == 0);
    for (int i = 0; i < 64; i++)
        close(many[i]);
    nos_end(n);
    CHECK_EQ(rmdir(dir), 0);
}

/* A client that comes when the process has no file descriptors left is sent away. If it stayed in the queue,
 * the runtime would never sleep again. */
TEST(linux_control_socket_without_descriptors)
{
    struct nos *n = nos_new(NULL, NULL);
    new_dir();
    REQUIRE(erps_rt_listen(n->rt, sock) == ERPS_OK);
    CHECK_EQ(erps_rt_process(n->rt), ERPS_OK);
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    struct rlimit old, few;
    REQUIRE(fd >= 0 && getrlimit(RLIMIT_NOFILE, &old) == 0);
    few = old;
    few.rlim_cur = 128;
    REQUIRE(setrlimit(RLIMIT_NOFILE, &few) == 0);
    int fill[128], filled = 0;
    while (filled < 128 && (fill[filled] = dup(0)) >= 0)
        filled++;
    struct sockaddr_un a;
    memset(&a, 0, sizeof a);
    a.sun_family = AF_UNIX;
    snprintf(a.sun_path, sizeof a.sun_path, "%.90s", sock);
    REQUIRE(connect(fd, (const struct sockaddr *)&a, sizeof a) == 0);
    CHECK_EQ(erps_rt_process(n->rt), ERPS_OK);
    char ch;
    CHECK_EQ(recv(fd, &ch, 1, MSG_DONTWAIT), 0);
    struct pollfd p = { .fd = erps_rt_fd(n->rt), .events = POLLIN };
    CHECK_EQ(poll(&p, 1, 0), 0);
    while (filled)
        close(fill[--filled]);
    close(fd);
    REQUIRE(setrlimit(RLIMIT_NOFILE, &old) == 0);
    fd = client();
    REQUIRE(fd >= 0);
    say(fd, "show version\n");
    CHECK(strncmp(hear(n, fd, 1), "liberps ", 8) == 0);
    close(fd);
    nos_end(n);
    CHECK_EQ(rmdir(dir), 0);
}

/* Commands wait because the client does not read the answers; then it goes. They are still carried out. */
TEST(linux_control_socket_client_goes_with_commands_waiting)
{
    struct nos *n = nos_new(NULL, NULL);
    new_dir();
    REQUIRE(erps_rt_listen(n->rt, sock) == ERPS_OK);
    int fd = client();
    REQUIRE(fd >= 0);
    int small = 4096;
    REQUIRE(setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &small, sizeof small) == 0);
    for (int i = 0; i < 200; i++) {
        (void)send(fd, "help\n", 5, MSG_DONTWAIT | MSG_NOSIGNAL);
        CHECK_EQ(erps_rt_process(n->rt), ERPS_OK);
    }
    char lines[8001]; /* more than the input buffer holds, in one piece: many small ones fill the socket */
    memset(lines, '#', sizeof lines);
    for (size_t i = 99; i < sizeof lines; i += 100)
        lines[i] = '\n';
    lines[sizeof lines - 1] = '\0';
    say(fd, lines);
    say(fd, "erps ring LAST ring-id 9\n");
    for (int i = 0; i < 5; i++)
        CHECK_EQ(erps_rt_process(n->rt), ERPS_OK);
    CHECK_EQ(run(n, "show erps ring LAST"), ERPS_E_NOTFOUND); /* it really waits */
    close(fd);
    CHECK_EQ(erps_rt_process(n->rt), ERPS_OK);
    CHECK_EQ(run(n, "show erps ring LAST"), ERPS_OK);
    nos_end(n);
    CHECK_EQ(rmdir(dir), 0);
}

static int listen_and_fail(void *ctx, erps_rt_t *rt)
{
    (void)ctx;
    CHECK_EQ(erps_rt_listen(rt, sock), ERPS_OK);
    return -1;
}

TEST(linux_control_socket_when_open_fails)
{
    new_dir();
    erps_platform_t p = nos_platform();
    p.open = listen_and_fail;
    struct nos *n = calloc(1, sizeof *n);
    REQUIRE(n);
    erps_rt_t *rt = NULL;
    CHECK_EQ(erps_rt_create(&p, n, NULL, &rt), ERPS_E_PLATFORM);
    CHECK(rt == NULL);
    CHECK_EQ(access(sock, F_OK), -1);
    free(n);
    CHECK_EQ(rmdir(dir), 0);
}

TEST(linux_monitor)
{
    struct nos *n = nos_new(NULL, NULL);
    new_dir();
    REQUIRE(erps_rt_listen(n->rt, sock) == ERPS_OK);
    int a = client(), b = client();
    REQUIRE(a >= 0 && b >= 0);
    say(a, "monitor\n");
    say(b, "monitor\n");
    for (int i = 0; i < 4; i++)
        CHECK_EQ(erps_rt_process(n->rt), ERPS_OK);
    erps_rt_log(n->rt, ERPS_LOG_ERR, "R7", "one");
    char buf[512];
    ssize_t len = recv(a, buf, sizeof buf - 1, MSG_DONTWAIT);
    REQUIRE(len > 0); /* at once, without another round */
    buf[len] = '\0';
    CHECK_STREQ(buf, "100.000000 error platform R7: one\n");
    /* any line ends it; the messages before it are complete */
    erps_rt_log(n->rt, ERPS_LOG_ERR, "R7", "two");
    say(a, "\nshow version\n");
    const char *text = hear(n, a, 2);
    CHECK(strstr(text, "R7: two\n\x1e" "0\nliberps ") != NULL);
    erps_rt_log(n->rt, ERPS_LOG_ERR, "R7", "three");
    CHECK_EQ(recv(a, buf, sizeof buf, MSG_DONTWAIT), -1);

    /* b does not read: messages are lost and counted, nothing else happens */
    memset(buf, 'y', 200);
    buf[200] = '\0';
    for (int i = 0; i < 5000; i++)
        erps_rt_log(n->rt, ERPS_LOG_ERR, "R7", buf);
    CHECK_EQ(run(n, "show erps"), ERPS_OK);
    static char all[1 << 20];
    size_t got = 0;
    for (int idle = 0; idle < 50;) {
        CHECK_EQ(erps_rt_process(n->rt), ERPS_OK);
        ssize_t k = recv(b, all + got, sizeof all - 1 - got, MSG_DONTWAIT);
        idle = k > 0 ? 0 : idle + 1;
        got += k > 0 ? (size_t)k : 0;
    }
    erps_rt_log(n->rt, ERPS_LOG_ERR, "R7", "four");
    ssize_t k = recv(b, all + got, sizeof all - 1 - got, MSG_DONTWAIT);
    REQUIRE(k > 0);
    all[got + (size_t)k] = '\0';
    CHECK(strstr(all, " messages lost)\n") != NULL && strstr(all, "R7: four\n") != NULL);
    close(b); /* in the middle of it */
    erps_rt_log(n->rt, ERPS_LOG_ERR, "R7", "five");
    erps_rt_log(n->rt, ERPS_LOG_ERR, "R7", "six");
    CHECK_EQ(erps_rt_process(n->rt), ERPS_OK);
    say(a, "monitor\n");
    CHECK_EQ(erps_rt_process(n->rt), ERPS_OK);

    /* one that says nothing more, as in: echo monitor | socat - UNIX:... */
    b = client();
    REQUIRE(b >= 0);
    say(b, "monitor\n");
    shutdown(b, SHUT_WR);
    for (int i = 0; i < 4; i++)
        CHECK_EQ(erps_rt_process(n->rt), ERPS_OK);
    erps_rt_log(n->rt, ERPS_LOG_ERR, "R7", "seven");
    len = recv(b, buf, sizeof buf - 1, MSG_DONTWAIT);
    REQUIRE(len > 0);
    buf[len] = '\0';
    CHECK(strstr(buf, "R7: seven\n") != NULL);
    struct pollfd idle = { .fd = erps_rt_fd(n->rt), .events = POLLIN };
    CHECK_EQ(poll(&idle, 1, 0), 0); /* and it does not keep us awake */
    close(b);
    CHECK_EQ(erps_rt_process(n->rt), ERPS_OK);
    nos_end(n); /* while a is watching */
    close(a);
    CHECK_EQ(rmdir(dir), 0);
}

TEST(linux_stale_socket)
{
    struct nos *n = nos_new(NULL, NULL);
    new_dir();
    /* left behind by a daemon that was killed */
    struct sockaddr_un a;
    memset(&a, 0, sizeof a);
    a.sun_family = AF_UNIX;
    snprintf(a.sun_path, sizeof a.sun_path, "%.90s", sock);
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    REQUIRE(bind(fd, (const struct sockaddr *)&a, sizeof a) == 0);
    close(fd);
    CHECK_EQ(erps_rt_listen(n->rt, sock), ERPS_OK);
    nos_end(n);

    /* something else has this name: leave it alone */
    fd = open(sock, O_CREAT | O_WRONLY, 0600);
    REQUIRE(fd >= 0);
    close(fd);
    n = nos_new(NULL, NULL);
    CHECK_EQ(erps_rt_listen(n->rt, sock), ERPS_E_PLATFORM);
    nos_end(n);
    CHECK_EQ(unlink(sock), 0);
    CHECK_EQ(rmdir(dir), 0);
}

/* ---- erps_main() ----------------------------------------------------------------------------------- */

static int (*open_function)(void *ctx, erps_rt_t *rt); /* NULL: that of the switch */
static void (*close_function)(void *ctx, erps_rt_t *rt);

/* A thread that the process has before it calls erps_main(), and that knows nothing about signals. */
static bool thread_before;
static void *other_thread(void *arg)
{
    for (;;)
        (void)pause();
    return arg;
}

static bool call_twice;

/* erps_main() in a child process, on a fake switch. Its output goes to dir/log. */
static pid_t daemon_start(struct nos *n, const char *const *args)
{
    char *argv[12] = { (char *)(uintptr_t)"/usr/sbin/test-erpsd" };
    int argc = 1;
    for (; args[argc - 1]; argc++)
        argv[argc] = (char *)(uintptr_t)args[argc - 1];
    (void)fflush(NULL);
    pid_t pid = fork();
    REQUIRE(pid >= 0);
    if (pid == 0) {
        char log[96];
        snprintf(log, sizeof log, "%.80s/log", dir);
        if (!freopen(log, "w", stderr) || !freopen(log, "a", stdout))
            _exit(99);
        erps_platform_t p = nos_platform();
        p.now = NULL;
        p.log = NULL;
        p.open = open_function ? open_function : p.open;
        p.close = close_function ? close_function : p.close;
        pthread_t other;
        if (thread_before && pthread_create(&other, NULL, other_thread, NULL) != 0)
            _exit(98);
        if (call_twice) {
            if (erps_main(argc, argv, &p, n) != 0)
                _exit(97);
            p.open = nos_open;
            p.close = nos_close;
        }
        exit(erps_main(argc, argv, &p, n));
    }
    return pid;
}

static int daemon_end(pid_t pid)
{
    int st = -1;
    CHECK_EQ(waitpid(pid, &st, 0), pid);
    return WIFEXITED(st) ? WEXITSTATUS(st) : 1000 + WTERMSIG(st);
}

static bool log_has(const char *text)
{
    static char buf[65536];
    char log[96];
    snprintf(log, sizeof log, "%.80s/log", dir);
    FILE *f = fopen(log, "r");
    REQUIRE(f != NULL);
    size_t len = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[len] = '\0';
    th_log("%s", buf);
    return strstr(buf, text) != NULL;
}

static void write_config(const char *text)
{
    char path[96];
    snprintf(path, sizeof path, "%.80s/conf", dir);
    FILE *f = fopen(path, "w");
    REQUIRE(f != NULL);
    REQUIRE(fputs(text, f) >= 0);
    fclose(f);
}

static void clean_dir(void)
{
    static const char *const names[] = { "log", "conf" };
    for (int i = 0; i < 2; i++) {
        char path[96];
        snprintf(path, sizeof path, "%.80s/%s", dir, names[i]);
        (void)unlink(path);
    }
    CHECK_EQ(rmdir(dir), 0);
}

TEST(linux_daemon)
{
    struct nos *n = calloc(1, sizeof *n);
    REQUIRE(n);
    for (int i = 0; i < NOS_PORTS; i++)
        n->link[i] = 1;
    new_dir();
    char conf[96];
    snprintf(conf, sizeof conf, "%.80s/conf", dir);
    static const int signals[] = { SIGTERM, SIGINT };
    for (int i = 0; i < 2; i++) {
        write_config("# comment\nerps ring R1 raps-vid 100 port0 eth1 port1 eth2 protected-vlans 10\n"
                     "erps ring R1 enable\n");
        const char *args[] = { "-c", conf, "-s", sock, "-l", "info", i ? "-n" : NULL, NULL };
        pid_t pid = daemon_start(n, args);
        int fd = -1;
        for (int k = 0; k < 500 && fd < 0; k++) {
            usleep(10000);
            fd = client();
        }
        REQUIRE(fd >= 0);
        say(fd, "show erps\n");
        char buf[1024];
        size_t len = 0;
        while (len < sizeof buf - 1 && !memchr(buf, '\x1e', len)) {
            ssize_t k = recv(fd, buf + len, sizeof buf - 1 - len, 0);
            REQUIRE(k > 0);
            len += (size_t)k;
        }
        buf[len] = '\0';
        CHECK(strstr(buf, "R1") && strstr(buf, "Pending"));
        CHECK_EQ(kill(pid, signals[i]), 0);
        CHECK_EQ(daemon_end(pid), 0);
        close(fd);
        CHECK(log_has("] notice  fsm      R1: start"));
        CHECK_EQ(access(sock, F_OK), -1);
    }

    static const struct {
        const char *args[5], *conf, *says;
        int code;
    } bad[] = {
        { { "-c", "CONF" }, "erps ring R1 raps-vid 100\n\nfrobnicate\n", "conf:3: ", 1 },
        { { "-c", "CONF" }, NULL, "No such file", 1 },
        { { "-c", "/tmp" }, "", "Is a directory", 1 },
        { { "-l", "loud" }, "", "usage: test-erpsd", 2 },
        { { "-x" }, "", "usage: test-erpsd", 2 },
        { { "word" }, "", "usage: test-erpsd", 2 },
        { { "-h" }, "", "usage: test-erpsd", 0 },
        { { "-s", "/nonexistent/x" }, "", "/nonexistent/x: No such file", 1 },
        { { "-s", "" }, "", "must have 1..107 characters", 1 },
    };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        const char *args[8] = { "-s", sock };
        for (int k = 0; k < 4 && bad[i].args[k]; k++)
            args[2 + k] = strcmp(bad[i].args[k], "CONF") == 0 ? conf : bad[i].args[k];
        if (bad[i].conf)
            write_config(bad[i].conf);
        else
            CHECK_EQ(unlink(conf), 0);
        CHECK_EQ(daemon_end(daemon_start(n, args)), bad[i].code);
        CHECK(log_has(bad[i].says));
    }

    /* the switch does not start, or does not confirm the end */
    const char *args[] = { "-s", sock, NULL };
    n->fail_open = true;
    CHECK_EQ(daemon_end(daemon_start(n, args)), 1);
    CHECK(log_has("cannot start"));
    free(n);
    clean_dir();
}

/* The daemon is asked to end when it has not begun yet, or while it is ending. It is not killed: its exit code
 * is that of the work it has done. */
static int open_fails_after_a_signal(void *ctx, erps_rt_t *rt)
{
    (void)ctx, (void)rt;
    (void)kill(getpid(), SIGTERM);
    return -1;
}
static void signals_during_the_end(void *ctx, erps_rt_t *rt)
{
    nos_close(ctx, rt);
    (void)kill(getpid(), SIGTERM);
    (void)kill(getpid(), SIGINT);
}
static int open_with_a_signal(void *ctx, erps_rt_t *rt)
{
    (void)kill(getpid(), SIGTERM);
    return nos_open(ctx, rt);
}

TEST(linux_daemon_signals_at_the_wrong_time)
{
    struct nos *n = calloc(1, sizeof *n);
    REQUIRE(n);
    new_dir();
    const char *args[] = { "-s", sock, NULL };
    open_function = open_fails_after_a_signal;
    CHECK_EQ(daemon_end(daemon_start(n, args)), 1);
    open_function = open_with_a_signal;
    close_function = signals_during_the_end;
    CHECK_EQ(daemon_end(daemon_start(n, args)), 0);
    thread_before = true;
    CHECK_EQ(daemon_end(daemon_start(n, args)), 0);
    thread_before = false;

    /* a second call in the same process: the signals of the first one do not end it, and it reads its options
     */
    call_twice = true;
    pid_t pid = daemon_start(n, args);
    int fd = -1;
    for (int k = 0; k < 500 && fd < 0; k++) {
        usleep(10000);
        fd = client();
    }
    CHECK(fd >= 0);
    say(fd, "show version\n");
    struct pollfd answer = { fd, POLLIN, 0 };
    char text[64] = "";
    CHECK(poll(&answer, 1, 5000) == 1 && recv(fd, text, sizeof text - 1, 0) > 0);
    CHECK(strstr(text, "liberps") != NULL);
    (void)close(fd);
    CHECK_EQ(waitpid(pid, NULL, WNOHANG), 0);
    CHECK_EQ(kill(pid, SIGTERM), 0);
    CHECK_EQ(daemon_end(pid), 0);
    call_twice = false;
    open_function = NULL;
    close_function = NULL;
    free(n);
    clean_dir();
}

/* A ring whose ports are in an unknown state at the end: the exit code says so. */
static void fail_later(struct nos *n, const char *where, const erps_ring_t *ring)
{
    (void)ring;
    if (strcmp(where, "notify") == 0)
        n->fail_state = true;
}

TEST(linux_daemon_reports_an_unconfirmed_end)
{
    struct nos *n = calloc(1, sizeof *n);
    REQUIRE(n);
    for (int i = 0; i < NOS_PORTS; i++)
        n->link[i] = 1;
    n->hook = fail_later;
    new_dir();
    char conf[96];
    snprintf(conf, sizeof conf, "%.80s/conf", dir);
    write_config("erps ring R1 raps-vid 100 port0 eth1 port1 eth2 protected-vlans 10\nerps ring R1 enable\n");
    const char *args[] = { "-c", conf, "-s", sock, NULL };
    pid_t pid = daemon_start(n, args);
    int fd = -1;
    for (int k = 0; k < 500 && fd < 0; k++) {
        usleep(10000);
        fd = client();
    }
    REQUIRE(fd >= 0);
    say(fd, "show version\n");
    char buf[64];
    CHECK(recv(fd, buf, sizeof buf, 0) > 0); /* so the configuration has been read */
    CHECK_EQ(kill(pid, SIGTERM), 0);
    CHECK_EQ(daemon_end(pid), 1);
    CHECK(log_has("there may be a loop"));
    close(fd);
    free(n);
    clean_dir();
}
#endif

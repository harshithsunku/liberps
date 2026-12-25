/* SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors */
/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Control socket: commands from other processes (erpsctl).
 *
 * The client sends one command per line. The answer is the output of the command and a last line
 * "\x1e<rc>\n": the character RS and the erps_err_t in decimal. "monitor" has no end: it sends every message
 * of the rings and of the runtime until the client sends another line or closes the connection.
 *
 * Whoever may write to the socket may do everything; its file mode is 0660.
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "../rt_internal.h"

#if ERPS_PORT_LINUX_LOOP
#include <errno.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#define TRAILER "\x1e"
#define MAX_CLIENTS 64u
#define MAX_REQUEST 2048u
#define PAUSE_READING (64u * 1024u)  /* more output than this is waiting: no further commands */
#define MONITOR_MAX (256u * 1024u)   /* for messages: what is more is lost, but counted */

struct client {
    struct client *next;
    struct rt_ctl *ctl;
    int fd;
    char in[2u * MAX_REQUEST];
    size_t in_len;
    bool skip_line;   /* too long: ignore the rest of it */
    bool read_closed; /* the client sends nothing more */
    bool broken;      /* sending failed, or no memory for the answer */
    bool monitoring;
    struct rt_monitor monitor;
    unsigned long lost; /* messages */
    char *out;
    size_t out_off, out_len, out_cap; /* waiting: out[out_off .. out_len - 1] */
};

struct rt_ctl {
    erps_rt_t *rt;
    int fd;
    int spare; /* to be able to refuse a client when there are no descriptors left */
    bool bound;
    struct client *clients;
    unsigned n_clients;
    struct sockaddr_un addr;
};

/* ---- output --------------------------------------------------------------------------------------- */

static size_t waiting(const struct client *cl)
{
    return cl->out_len - cl->out_off;
}

static void append(struct client *cl, const char *data, size_t len)
{
    if (cl->broken || len == 0)
        return;
    if (cl->out_off) {
        memmove(cl->out, cl->out + cl->out_off, waiting(cl));
        cl->out_len -= cl->out_off;
        cl->out_off = 0;
    }
    if (len > cl->out_cap - cl->out_len) {
        size_t cap = cl->out_cap ? cl->out_cap : 4096u;
        while (len > cap - cl->out_len)
            cap *= 2u;
        char *out = (char *)ERPS_PORT_MALLOC(cap);
        if (!out) {
            cl->broken = true; /* better no answer than half of one */
            return;
        }
        if (cl->out_len)
            ERPS_PORT_MEMCPY(out, cl->out, cl->out_len);
        ERPS_PORT_FREE(cl->out);
        cl->out = out;
        cl->out_cap = cap;
    }
    ERPS_PORT_MEMCPY(cl->out + cl->out_len, data, len);
    cl->out_len += len;
}

static void append_text(void *ctx, const char *text)
{
    append((struct client *)ctx, text, strlen(text));
}

static void append_result(struct client *cl, erps_err_t rc)
{
    char line[32];
    (void)ERPS_PORT_SNPRINTF(line, sizeof line, TRAILER "%d\n", (int)rc);
    append_text(cl, line);
}

/* Send as much as the socket takes. */
static void send_kept(struct client *cl)
{
    while (!cl->broken && waiting(cl)) {
        ssize_t n = send(cl->fd, cl->out + cl->out_off, waiting(cl), MSG_DONTWAIT | MSG_NOSIGNAL);
        if (n > 0)
            cl->out_off += (size_t)n;
        else if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
            return;
        else if (n >= 0 || errno != EINTR)
            cl->broken = true;
    }
    if (!waiting(cl))
        cl->out_off = cl->out_len = 0;
}

static void watch(struct client *cl)
{
    unsigned events = !cl->read_closed && waiting(cl) < PAUSE_READING ? ERPS_FD_READ : 0u;
    if (waiting(cl))
        events |= ERPS_FD_WRITE;
    if (erps_rt_fd_mod(cl->ctl->rt, cl->fd, events) != ERPS_OK)
        cl->broken = true;
}

/* ---- monitor ----------------------------------------------------------------------------------------- */

/* Called for each message, perhaps in the middle of a command of this very client. So the client is not
 * closed here; a broken connection shows up again in client_event(). */
static void on_message(void *ctx, const erps_log_record_t *rec)
{
    struct client *cl = (struct client *)ctx;
    if (waiting(cl) > MONITOR_MAX) {
        cl->lost++;
        return;
    }
    char line[ERPS_PORT_LOG_LEN + 96];
    if (cl->lost) {
        (void)ERPS_PORT_SNPRINTF(line, sizeof line, "(%lu messages lost)\n", cl->lost);
        append_text(cl, line);
        cl->lost = 0;
    }
    (void)ERPS_PORT_SNPRINTF(line, sizeof line, "%llu.%06llu %s %s %s: %s\n",
                             (unsigned long long)(rec->time / 1000000u),
                             (unsigned long long)(rec->time % 1000000u), erps_log_level_str(rec->level),
                             erps_cat_str(rec->category), rec->ring, rec->text);
    append_text(cl, line);
    send_kept(cl);
    watch(cl);
}

static void monitor_start(struct client *cl)
{
    erps_rt_t *rt = cl->ctl->rt;
    cl->monitor.fn = on_message;
    cl->monitor.ctx = cl;
    cl->monitor.next = rt->monitors;
    rt->monitors = &cl->monitor;
    cl->monitoring = true;
}

static void monitor_stop(struct client *cl)
{
    struct rt_monitor **it = &cl->ctl->rt->monitors;
    if (!cl->monitoring)
        return;
    while (*it != &cl->monitor)
        it = &(*it)->next;
    *it = cl->monitor.next;
    cl->monitoring = false;
}

/* ---- input --------------------------------------------------------------------------------------------- */

static void command(struct client *cl, char *line)
{
    if (cl->monitoring) { /* any line ends it */
        monitor_stop(cl);
        append_result(cl, ERPS_OK);
        return;
    }
    size_t len = strlen(line);
    if (len && line[len - 1u] == '\r')
        line[len - 1u] = '\0';
    if (strcmp(line, "monitor") == 0) {
        monitor_start(cl);
        return;
    }
    append_result(cl, erps_rt_exec(cl->ctl->rt, line, append_text, cl));
}

/* Carry out the complete lines in the input buffer. */
static void run_lines(struct client *cl)
{
    size_t done = 0;
    char *end;
    while (waiting(cl) < PAUSE_READING &&
           (end = (char *)memchr(cl->in + done, '\n', cl->in_len - done)) != NULL) {
        char *line = cl->in + done;
        *end = '\0';
        done = (size_t)(end - cl->in) + 1u;
        if (cl->skip_line || end - line >= (ptrdiff_t)MAX_REQUEST) {
            append_text(cl, "% line too long\n");
            append_result(cl, ERPS_E_INVAL);
            cl->skip_line = false;
        } else {
            command(cl, line);
        }
    }
    memmove(cl->in, cl->in + done, cl->in_len - done);
    cl->in_len -= done;
    if (cl->in_len == sizeof cl->in && !memchr(cl->in, '\n', cl->in_len)) {
        cl->skip_line = true;
        cl->in_len = 0;
    }
}

/* Read once. Returns false when there is nothing more to read now. */
static bool read_socket(struct client *cl)
{
    if (cl->in_len == sizeof cl->in)
        return false;
    ssize_t n;
    do {
        n = recv(cl->fd, cl->in + cl->in_len, sizeof cl->in - cl->in_len, MSG_DONTWAIT);
    } while (n < 0 && errno == EINTR);
    if (n > 0)
        cl->in_len += (size_t)n;
    else if (n == 0 || (errno != EAGAIN && errno != EWOULDBLOCK))
        cl->read_closed = true;
    return n > 0;
}

static void client_close(struct client *cl)
{
    struct rt_ctl *ctl = cl->ctl;
    struct client **it = &ctl->clients;
    while (*it != cl)
        it = &(*it)->next;
    *it = cl->next;
    ctl->n_clients--;
    monitor_stop(cl);
    (void)erps_rt_fd_del(ctl->rt, cl->fd);
    (void)close(cl->fd);
    ERPS_PORT_FREE(cl->out);
    ERPS_PORT_FREE(cl);
}

static bool has_line(const struct client *cl)
{
    return memchr(cl->in, '\n', cl->in_len) != NULL;
}

/* The client is gone. What it sent before is still carried out; nobody reads the answers. */
static void finish_lines(struct client *cl)
{
    do {
        cl->out_off = cl->out_len = 0;
        run_lines(cl);
    } while (has_line(cl));
}

static void client_event(void *ctx, int fd, unsigned events)
{
    struct client *cl = (struct client *)ctx;
    (void)fd;
    if (events & ERPS_FD_ERROR) {
        finish_lines(cl);
        for (unsigned i = 0; i < 1024u && read_socket(cl); i++)
            finish_lines(cl);
        client_close(cl);
        return;
    }
    send_kept(cl);
    if ((events & ERPS_FD_READ) && waiting(cl) < PAUSE_READING)
        (void)read_socket(cl);
    do {
        run_lines(cl); /* also those that had to wait for the output to go */
        send_kept(cl);
    } while (!cl->broken && waiting(cl) < PAUSE_READING && has_line(cl));
    if (cl->broken || (cl->read_closed && !cl->monitoring && !waiting(cl)))
        client_close(cl);
    else
        watch(cl);
}

/* ---- the socket ---------------------------------------------------------------------------------------- */

static void accept_client(void *ctx, int listen_fd, unsigned events)
{
    struct rt_ctl *ctl = (struct rt_ctl *)ctx;
    (void)events;
    int fd = accept4(listen_fd, NULL, NULL, SOCK_NONBLOCK | SOCK_CLOEXEC);
    if (fd < 0 && (errno == EMFILE || errno == ENFILE)) {
        /* No descriptors left. A client that stays in the queue would wake us again and again. */
        if (ctl->spare >= 0)
            (void)close(ctl->spare);
        fd = accept4(listen_fd, NULL, NULL, SOCK_CLOEXEC);
        if (fd >= 0)
            (void)close(fd);
        ctl->spare = open("/dev/null", O_RDONLY | O_CLOEXEC);
        return;
    }
    if (fd < 0)
        return; /* gone already */
    struct client *cl = ctl->n_clients < MAX_CLIENTS ? (struct client *)ERPS_PORT_MALLOC(sizeof *cl) : NULL;
    if (!cl) {
        (void)close(fd);
        return;
    }
    ERPS_PORT_MEMSET(cl, 0, sizeof *cl);
    cl->fd = fd;
    cl->ctl = ctl;
    if (erps_rt_fd_add(ctl->rt, fd, ERPS_FD_READ, client_event, cl) != ERPS_OK) {
        (void)close(fd);
        ERPS_PORT_FREE(cl);
        return;
    }
    cl->next = ctl->clients;
    ctl->clients = cl;
    ctl->n_clients++;
}

/* Remove the file that a daemon left when it was killed. Never one that is in use, or that is not a
 * socket. Returns 0, or an errno. */
static int remove_stale(const struct sockaddr_un *addr)
{
    struct stat st;
    if (lstat(addr->sun_path, &st) != 0)
        return errno == ENOENT ? 0 : errno;
    if (!S_ISSOCK(st.st_mode))
        return EEXIST;
    int probe = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (probe < 0)
        return errno;
    int rc;
    do {
        rc = connect(probe, (const struct sockaddr *)addr, sizeof *addr);
    } while (rc < 0 && errno == EINTR);
    int error = rc < 0 ? errno : 0;
    (void)close(probe);
    if (error == 0 || error == EINPROGRESS || error == EAGAIN)
        return EADDRINUSE;
    if (error != ECONNREFUSED)
        return error;
    return unlink(addr->sun_path) == 0 || errno == ENOENT ? 0 : errno;
}

/* Returns 0, or an errno. */
static int open_socket(struct rt_ctl *ctl)
{
    int error = remove_stale(&ctl->addr);
    if (error)
        return error;
    ctl->fd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (ctl->fd < 0)
        return errno;
    /* bind() creates the file with the mode of the socket, less the umask. Without this, other users
     * could connect until the chmod() below. */
    if (fchmod(ctl->fd, 0660) != 0 ||
        bind(ctl->fd, (const struct sockaddr *)&ctl->addr, sizeof ctl->addr) != 0)
        return errno;
    ctl->bound = true;
    if (chmod(ctl->addr.sun_path, 0660) != 0 || listen(ctl->fd, 32) != 0)
        return errno;
    return erps_rt_fd_add(ctl->rt, ctl->fd, ERPS_FD_READ, accept_client, ctl) == ERPS_OK ? 0 : ENOMEM;
}

erps_err_t erps_rt_listen(erps_rt_t *rt, const char *path)
{
    if (!rt || !path)
        return ERPS_E_INVAL;
    const size_t max = sizeof((struct sockaddr_un *)NULL)->sun_path - 1u;
    if (!path[0] || strlen(path) > max) {
        erpsi_rt_log(rt, ERPS_LOG_ERR, ERPS_CAT_CLI, NULL,
                     "the path of the control socket must have 1..%u characters", (unsigned)max);
        return ERPS_E_INVAL;
    }
    if (rt->ctl)
        return ERPS_E_EXISTS;
    struct rt_ctl *ctl = (struct rt_ctl *)ERPS_PORT_MALLOC(sizeof *ctl);
    if (!ctl)
        return ERPS_E_NOMEM;
    ERPS_PORT_MEMSET(ctl, 0, sizeof *ctl);
    ctl->rt = rt;
    ctl->fd = -1;
    ctl->spare = open("/dev/null", O_RDONLY | O_CLOEXEC);
    ctl->addr.sun_family = AF_UNIX;
    ERPS_PORT_MEMCPY(ctl->addr.sun_path, path, strlen(path));
    rt->ctl = ctl;
    int error = open_socket(ctl);
    if (!error)
        return ERPS_OK;
    erpsi_rt_log(rt, ERPS_LOG_ERR, ERPS_CAT_CLI, NULL, "control socket %s: %s", path, strerror(error));
    erpsi_rt_ctl_close(rt);
    return ERPS_E_PLATFORM;
}

void erpsi_rt_ctl_close(erps_rt_t *rt)
{
    struct rt_ctl *ctl = rt->ctl;
    if (!ctl)
        return;
    while (ctl->clients)
        client_close(ctl->clients); // NOLINT(clang-analyzer-unix.Malloc): it takes the client out of the list
    if (ctl->fd >= 0) {
        (void)erps_rt_fd_del(rt, ctl->fd);
        (void)close(ctl->fd);
    }
    if (ctl->spare >= 0)
        (void)close(ctl->spare);
    if (ctl->bound)
        (void)unlink(ctl->addr.sun_path);
    ERPS_PORT_FREE(ctl);
    rt->ctl = NULL;
}
#else
typedef int erps_rt_no_ctl; /* C does not allow an empty source file */
#endif

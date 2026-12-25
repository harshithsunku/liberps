/* SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors */
/* SPDX-License-Identifier: Apache-2.0 */
/* erps_main(): a complete daemon around a platform table. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "cli/cli.h"

#if ERPS_PORT_LINUX_LOOP
#include <errno.h>
#include <getopt.h>
#include <signal.h>
#include <stddef.h>
#include <stdlib.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#define MAX_CONFIG (16u * 1024u * 1024u)
#define DEFAULT_SOCKET "/run/erpsd.sock"

struct options {
    const char *program, *config, *socket, *level;
    bool keep_ports;
    const char *self_test;
};

static void usage(FILE *out, const char *program)
{
    fprintf(
        out,
        "usage: %s [option]...\n"
        "  -c, --config FILE    commands to run before serving requests\n"
        "  -s, --socket PATH    control socket (default " DEFAULT_SOCKET ")\n"
        "  -l, --level LEVEL    error|warning|notice|info|debug|trace\n"
        "  -n, --keep-ports     leave the ring ports as they are on exit, whatever shutdown-action says\n"
        "  -t, --self-test PORT0,PORT1[,RAPS-VLAN[,VLAN[,INTERVAL]]]\n"
        "                       test this switch, then end: the two ports are connected with one cable, the\n"
        "                       VLANs (default 100 and 10) are not in use; CCM interval (default 10ms)\n"
        "  -h, --help           show this help\n",
        program);
}

/* The whole file as text; free() it. NULL: see errno. */
static char *read_file(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    size_t cap = 4096, len = 0, n;
    char *text = (char *)malloc(cap);
    while (text && !feof(f) && !ferror(f) && (n = fread(text + len, 1, cap - len - 1u, f)) > 0) {
        len += n;
        if (len + 1u < cap)
            continue;
        cap *= 2u;
        char *grown = cap <= MAX_CONFIG ? (char *)realloc(text, cap) : NULL;
        if (!grown) {
            free(text);
            errno = cap <= MAX_CONFIG ? ENOMEM : EFBIG;
        }
        text = grown;
    }
    int error = errno; /* also the reason if fread() has failed */
    if (text && ferror(f)) {
        free(text);
        text = NULL;
    }
    (void)fclose(f);
    if (text && memchr(text, '\0', len)) {
        free(text);
        text = NULL;
        error = EINVAL;
    }
    if (text)
        text[len] = '\0'; // NOLINT(clang-analyzer-security.ArrayBound): len + 1 < cap, see above
    errno = error;
    return text;
}

static void to_stderr(void *ctx, const char *text)
{
    (void)ctx;
    (void)fputs(text, stderr);
}

static bool load_config(erps_rt_t *rt, const struct options *o)
{
    char *text = read_file(o->config);
    if (!text) {
        fprintf(stderr, "%s: %s: %s\n", o->program, o->config, strerror(errno));
        return false;
    }
    int line = 0;
    erps_err_t rc = erps_rt_exec_script(rt, text, to_stderr, NULL, &line);
    free(text);
    if (rc != ERPS_OK)
        fprintf(stderr, "%s: %s:%d: %s\n", o->program, o->config, line, erps_strerror(rc));
    return rc == ERPS_OK;
}

/* SIGINT and SIGTERM. A handler works in whatever thread the signal arrives, also in one that the process had
 * before it called erps_main(): a signalfd would need all of them to block the signals. */
static volatile sig_atomic_t signal_event = -1;

static void on_signal(int number)
{
    const uint64_t one = 1;
    int saved = errno;
    (void)number;
    ssize_t n = write(signal_event, &one, sizeof one);
    (void)n; /* it can only fail when the event is there already */
    errno = saved;
}

static void on_signal_event(void *ctx, int fd, unsigned events)
{
    (void)fd;
    (void)events;
    erps_rt_quit((erps_rt_t *)ctx);
}

static void log_line(void *ctx, const erps_log_record_t *rec)
{
    (void)ctx;
    fprintf(stderr, "[%llu.%06llu] %-7s %-8s %s: %s\n", (unsigned long long)(rec->time / 1000000u),
            (unsigned long long)(rec->time % 1000000u), erps_log_level_str(rec->level),
            erps_cat_str(rec->category), rec->ring, rec->text);
}

/* For systemd (Type=notify), or whoever else has started us: the rings of the configuration file run, and the
 * control socket is open. See sd_notify(3). */
static void report_ready(void)
{
    static const char text[] = "READY=1";
    const char *path = getenv("NOTIFY_SOCKET");
    struct sockaddr_un to;
    size_t len = path ? strlen(path) : 0u;
    if (len < 2u || len >= sizeof to.sun_path || (path[0] != '/' && path[0] != '@'))
        return;
    memset(&to, 0, sizeof to);
    to.sun_family = AF_UNIX;
    memcpy(to.sun_path, path, len);
    if (path[0] == '@')
        to.sun_path[0] = '\0'; /* an abstract name */
    int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd < 0)
        return;
    (void)sendto(fd, text, sizeof text - 1u, MSG_NOSIGNAL | MSG_DONTWAIT, (const struct sockaddr *)&to,
                 (socklen_t)(offsetof(struct sockaddr_un, sun_path) + len));
    (void)close(fd);
}

static void to_stdout(void *ctx, const char *text)
{
    (void)ctx;
    (void)fputs(text, stdout);
    (void)fflush(stdout);
}

/* Returns whether all is well. */
static bool self_test(erps_rt_t *rt, const struct options *o)
{
    char *copy = strdup(o->self_test), *word[5] = { NULL, NULL, NULL, NULL, NULL }, *next = copy;
    unsigned vid[2] = { 100, 10 };
    erps_self_test_t t = { NULL, NULL, 0, 0, ERPS_CC_10MS };
    bool ok = true;
    for (int i = 0; i < 5; i++)
        word[i] = strsep(&next, ",");
    for (int i = 0; i < 2 && word[2 + i]; i++)
        ok = ok && erpsi_cli_parse_uint(word[2 + i], 1, 4094, &vid[i]);
    if (word[4])
        ok = ok && erpsi_cli_parse_cc_interval(word[4], &t.interval);
    t.port0 = word[0];
    t.port1 = word[1];
    t.raps_vid = (uint16_t)vid[0];
    t.vlan = (uint16_t)vid[1];
    int failed = copy && ok && !next ? erps_rt_self_test(rt, &t, to_stdout, NULL) : -1;
    free(copy);
    if (failed < 0)
        fprintf(stderr, "%s: wrong argument of --self-test; see --help\n", o->program);
    else
        printf("%s: %s\n", o->program, failed ? "the self-test has failed" : "the self-test has passed");
    return failed == 0;
}

static int serve(const struct options *o, const erps_platform_t *platform, void *ctx)
{
    erps_rt_opts_t opts;
    ERPS_PORT_MEMSET(&opts, 0, sizeof opts);
    opts.keep_ports = o->keep_ports;
    erps_platform_t p = *platform;
    if (!p.log)
        p.log = log_line;
    erps_rt_t *rt = NULL;
    erps_err_t rc = erps_rt_create(&p, ctx, &opts, &rt);
    if (rc != ERPS_OK) {
        fprintf(stderr, "%s: cannot start: %s\n", o->program, erps_strerror(rc));
        return EXIT_FAILURE;
    }
    char level[64];
    (void)ERPS_PORT_SNPRINTF(level, sizeof level, "debug erps level %s", o->level);
    bool ok = erps_rt_exec(rt, level, to_stderr, NULL) == ERPS_OK &&
              erps_rt_fd_add(rt, signal_event, ERPS_FD_READ, on_signal_event, rt) == ERPS_OK &&
              (o->self_test || erps_rt_listen(rt, o->socket) == ERPS_OK) &&
              (!o->config || load_config(rt, o));
    if (ok && o->self_test) {
        ok = self_test(rt, o);
    } else if (ok) {
        report_ready();
        ok = erps_rt_run(rt) == ERPS_OK;
    }
    (void)erps_rt_fd_del(rt, signal_event);
    rc = erps_rt_destroy(rt);
    if (rc != ERPS_OK)
        fprintf(stderr, "%s: the state of a ring port is not confirmed: there may be a loop\n", o->program);
    return ok && rc == ERPS_OK ? EXIT_SUCCESS : EXIT_FAILURE;
}

int erps_main(int argc, char **argv, const erps_platform_t *platform, void *ctx)
{
    static const struct option names[] = {
        { "config", required_argument, NULL, 'c' },
        { "socket", required_argument, NULL, 's' },
        { "level", required_argument, NULL, 'l' },
        { "keep-ports", no_argument, NULL, 'n' },
        { "self-test", required_argument, NULL, 't' },
        { "help", no_argument, NULL, 'h' },
        { NULL, 0, NULL, 0 },
    };
    struct options o = { "erpsd", NULL, DEFAULT_SOCKET, "notice", false, NULL };
    if (argc > 0 && argv[0]) {
        const char *slash = strrchr(argv[0], '/');
        o.program = slash ? slash + 1 : argv[0];
    }
    int opt;
    optind = 1; /* the program may have used getopt() before */
    while ((opt = getopt_long(argc, argv, "c:s:l:nt:h", names, NULL)) != -1) {
        switch (opt) {
        case 'c':
            o.config = optarg;
            break;
        case 's':
            o.socket = optarg;
            break;
        case 'l':
            o.level = optarg;
            break;
        case 'n':
            o.keep_ports = true;
            break;
        case 't':
            o.self_test = optarg;
            break;
        case 'h':
            usage(stdout, o.program);
            return EXIT_SUCCESS;
        default:
            usage(stderr, o.program);
            return 2;
        }
    }
    erps_log_level_t level;
    if (optind != argc || !erpsi_cli_parse_level(o.level, &level) || !platform) {
        usage(stderr, o.program);
        return 2;
    }
    struct sigaction stop, ignore, old[3];
    memset(&stop, 0, sizeof stop);
    stop.sa_handler = on_signal;
    stop.sa_flags = SA_RESTART;
    ignore = stop;
    ignore.sa_handler = SIG_IGN;
    if (signal_event < 0)
        signal_event = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    uint64_t last_time;
    if (signal_event >= 0)
        (void)!read(signal_event, &last_time, sizeof last_time);
    if (signal_event < 0) {
        fprintf(stderr, "%s: signals: %s\n", o.program, strerror(errno));
        return EXIT_FAILURE;
    }
    (void)sigaction(SIGINT, &stop, &old[0]);
    (void)sigaction(SIGTERM, &stop, &old[1]);
    (void)sigaction(SIGPIPE, &ignore, &old[2]);
    int rc = serve(&o, platform, ctx);
    /* Signals until here have been answered: everything has ended. */
    (void)sigaction(SIGINT, &old[0], NULL);
    (void)sigaction(SIGTERM, &old[1], NULL);
    (void)sigaction(SIGPIPE, &old[2], NULL);
    /* signal_event stays open for the next call: a handler may still be running in another thread */
    return rc;
}
#else
typedef int erps_rt_no_main; /* C does not allow an empty source file */
#endif

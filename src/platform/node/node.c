/* SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors */
/* SPDX-License-Identifier: Apache-2.0 */
/* Options, platform table, commands and clock of erps-node. See node.h. */
#include "node.h"

#include <errno.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <sys/timerfd.h>
#include <time.h>
#include <unistd.h>

erps_time_t node_now(void)
{
    struct timespec t;
    (void)clock_gettime(CLOCK_MONOTONIC, &t);
    return (erps_time_t)t.tv_sec * 1000000u + (erps_time_t)t.tv_nsec / 1000u;
}

void node_log(struct node *n, erps_log_level_t level, const char *fmt, ...)
{
    char text[256];
    va_list ap;
    va_start(ap, fmt);
    (void)vsnprintf(text, sizeof text, fmt, ap);
    va_end(ap);
    erps_rt_log(n->rt, level, NULL, text);
}

struct node_port *node_port(struct node *n, uint32_t number)
{
    return number >= 1u && number <= n->n_ports ? &n->port[number - 1u] : NULL;
}

bool node_parse_number(const char *s, unsigned long max, unsigned long *out)
{
    char *end;
    errno = 0;
    *out = strtoul(s, &end, 10);
    return *s >= '0' && *s <= '9' && *end == '\0' && errno == 0 && *out <= max;
}

/* ---- platform --------------------------------------------------------------------------------------- */

static int port_lookup(void *ctx, const char *name, uint32_t *port, uint8_t mac[6])
{
    struct node *n = ctx;
    for (unsigned i = 0; i < n->n_ports; i++) {
        if (strcmp(n->port[i].name, name) != 0 || n->port[i].host)
            continue;
        *port = n->port[i].number;
        memcpy(mac, n->port[i].mac, 6);
        return 0;
    }
    return -1;
}

static int port_link(void *ctx, uint32_t port)
{
    const struct node_port *p = node_port(ctx, port);
    return p ? p->up : -1;
}

static int system_mac(void *ctx, uint8_t mac[6])
{
    memcpy(mac, ((const struct node *)ctx)->mac, 6);
    return 0;
}

static int tx(void *ctx, uint32_t port, const uint8_t *frame, size_t len)
{
    struct node_port *p = node_port(ctx, port);
    return p ? node_port_send(p, frame, len) : -1;
}

static int set_port_state(void *ctx, const erps_ring_t *ring, uint32_t port, unsigned block)
{
    struct node *n = ctx;
    struct node_port *p = node_port(n, port);
    if (!p)
        return -1;
    node_switch_set(p, &ring->config->vlans, !(block & ERPS_BLOCK_TRAFFIC));
    if (n->hw_raps) {
        erps_vlans_t raps;
        memset(&raps, 0, sizeof raps);
        erps_vlans_add(&raps, ring->config->cfg.raps_vid);
        node_switch_set(p, &raps, !(block & ERPS_BLOCK_RAPS));
    }
    return 0;
}

static int flush_fdb(void *ctx, const erps_ring_t *ring)
{
    struct node *n = ctx;
    for (int i = 0; i < 2; i++) {
        const struct node_port *p = node_port(n, ring->config->cfg.port[i].handle);
        if (p)
            node_switch_flush(n, p, &ring->config->vlans);
    }
    return 0;
}

/* How long ago has the timer @fd expired for the first time, if it has expired @times times? */
void node_late(struct node *n, int fd, uint64_t times)
{
    struct itimerspec t;
    if (timerfd_gettime(fd, &t) != 0)
        return;
    const uint64_t interval = (uint64_t)t.it_interval.tv_sec * 1000000u +
                              (uint64_t)t.it_interval.tv_nsec / 1000u;
    const uint64_t left = (uint64_t)t.it_value.tv_sec * 1000000u + (uint64_t)t.it_value.tv_nsec / 1000u;
    const uint64_t late = times * interval > left ? times * interval - left : 0u;
    n->late_max = late > n->late_max ? late : n->late_max;
}

static void on_tick(void *ctx, int fd, unsigned events)
{
    struct node *n = ctx;
    uint64_t times = 0;
    (void)events;
    if (read(fd, &times, sizeof times) != (ssize_t)sizeof times)
        return;
    node_late(n, fd, times);
    n->sw.budget = 5000; /* 50000 flooded frames a second: a loop must not take all of the CPU */
    for (unsigned i = 0; i < n->n_ports; i++)
        if (n->port[i].link->tick)
            n->port[i].link->tick(&n->port[i], node_now());
}

static void close_all(struct node *n)
{
    node_asic_stop(n);
    node_probe_close(n);
    for (unsigned i = 0; i < n->n_ports; i++) {
        struct node_port *p = &n->port[i];
        if (atomic_exchange(&p->cut, false) && p->fd >= 0)
            p->link->cut(p); /* leave the interface as it was */
        for (int j = 0; j < 2; j++) {
            int *fd = j ? &p->event_fd : &p->fd;
            if (*fd >= 0) {
                (void)erps_rt_fd_del(n->rt, *fd);
                close(*fd);
            }
            *fd = -1;
        }
    }
    if (n->tick_fd >= 0) {
        (void)erps_rt_fd_del(n->rt, n->tick_fd);
        close(n->tick_fd);
    }
    n->tick_fd = -1;
}

static int open_ports(struct node *n)
{
    for (unsigned i = 0; i < n->n_ports; i++) {
        struct node_port *p = &n->port[i];
        char why[160] = "";
        if (p->link->open(p, p->spec, why, sizeof why) != 0 ||
            erps_rt_fd_add(n->rt, p->fd, ERPS_FD_READ, p->link->read, p) != ERPS_OK) {
            node_log(n, ERPS_LOG_ERR, "port %s: %s", p->name, why[0] ? why : "the runtime cannot watch it");
            return -1;
        }
    }
    return 0;
}

static int open_platform(void *ctx, erps_rt_t *rt)
{
    struct node *n = ctx;
    const struct itimerspec every = { { 0, (long)NODE_TICK * 1000 }, { 0, 1 } };
    n->rt = rt;
    n->tick_fd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
    if (n->tick_fd >= 0 && timerfd_settime(n->tick_fd, 0, &every, NULL) == 0 &&
        erps_rt_fd_add(rt, n->tick_fd, ERPS_FD_READ, on_tick, n) == ERPS_OK && node_probe_open(n) == 0 &&
        open_ports(n) == 0 && (!n->has_asic || node_asic_start(n) == 0))
        return 0;
    close_all(n);
    return -1;
}

static void close_platform(void *ctx, erps_rt_t *rt)
{
    (void)rt;
    close_all(ctx);
}

/* ---- commands ------------------------------------------------------------------------------------------ */

static const char help[] =
    "  node port <name> up|down                                    put the cable in, or pull it out\n"
    "  node port <name> loss <rx %> <tx %>                         lose frames; the link stays up\n"
    "  node traffic vlan <1-4094> [interval <ms>]                  send numbered test frames (default 1 ms)\n"
    "  no node traffic                                             stop\n"
    "  node asic refuse|twice|mute on|off | lose <n> | delay <ms>  faults of the switch chip: refuse "
    "sessions;\n"
    "                                                              deliver events twice; do not tell the "
    "state;\n"
    "                                                              lose the next n events; deliver them "
    "late\n"
    "  show node [json]                                            ports, test traffic, switch chip\n"
    "  clear node                                                  forget what was counted\n";

static erps_err_t cmd_port(struct node *n, int argc, char **argv)
{
    struct node_port *p = NULL;
    unsigned long rx, tx_percent;
    for (unsigned i = 0; argc >= 2 && i < n->n_ports; i++)
        if (strcmp(n->port[i].name, argv[0]) == 0)
            p = &n->port[i];
    if (!p)
        return ERPS_E_INVAL;
    if (argc == 2 && (strcmp(argv[1], "up") == 0 || strcmp(argv[1], "down") == 0)) {
        atomic_store(&p->cut, argv[1][0] == 'd');
        p->link->cut(p);
        return ERPS_OK;
    }
    if (argc != 4 || strcmp(argv[1], "loss") != 0 || !node_parse_number(argv[2], 100u, &rx) ||
        !node_parse_number(argv[3], 100u, &tx_percent))
        return ERPS_E_INVAL;
    atomic_store(&p->loss_rx, (unsigned)rx);
    atomic_store(&p->loss_tx, (unsigned)tx_percent);
    return ERPS_OK;
}

static erps_err_t cmd_traffic(struct node *n, int argc, char **argv)
{
    unsigned long vid, interval = 1;
    if ((argc != 2 && argc != 4) || strcmp(argv[0], "vlan") != 0 ||
        !node_parse_number(argv[1], 4094u, &vid) || vid == 0u ||
        (argc == 4 && (strcmp(argv[2], "interval") != 0 || !node_parse_number(argv[3], 60000u, &interval) ||
                       interval == 0u)))
        return ERPS_E_INVAL;
    return node_probe_send(n, (unsigned)vid, (unsigned)interval);
}

static void clear(struct node *n)
{
    n->probe.n_sources = 0;
    n->probe.sent = 0;
    n->sw.flooded = n->sw.forwarded = n->sw.blocked = n->sw.dropped = 0;
    for (unsigned i = 0; i < n->n_ports; i++) {
        atomic_store(&n->port[i].rx, 0u);
        atomic_store(&n->port[i].tx, 0u);
        atomic_store(&n->port[i].lost, 0u);
    }
}

static void show(struct node *n, FILE *out, bool json)
{
    fprintf(
        out,
        json ? "{\"mac\":\"%02x:%02x:%02x:%02x:%02x:%02x\",\"flooded\":%llu,\"forwarded\":%llu,"
               "\"blocked\":%llu,\"dropped\":%llu,\"late_max_us\":%llu,\"ports\":["
             : "Node %02x:%02x:%02x:%02x:%02x:%02x: frames flooded %llu, forwarded %llu, stopped by blocked "
               "ports %llu, dropped %llu; held up by the computer for up to %llu us\n",
        n->mac[0], n->mac[1], n->mac[2], n->mac[3], n->mac[4], n->mac[5], n->sw.flooded, n->sw.forwarded,
        n->sw.blocked, n->sw.dropped, (unsigned long long)n->late_max);
    for (unsigned i = 0; i < n->n_ports; i++) {
        struct node_port *p = &n->port[i];
        fprintf(
            out,
            json ? "%s{\"name\":\"%s\",\"link\":\"%s%s\",\"up\":%s,\"cut\":%s,\"loss_rx\":%u,\"loss_tx\":%u,"
                   "\"rx\":%lu,\"tx\":%lu,\"lost\":%lu}"
                 : "%sPort %s (%s%s): up %s, cable out %s, losing %u %% rx, %u %% tx; frames received %lu, "
                   "sent %lu, lost by command %lu\n",
            json && i ? "," : "", p->name, p->link->prefix, p->spec, p->up ? "true" : "false",
            atomic_load(&p->cut) ? "true" : "false", atomic_load(&p->loss_rx), atomic_load(&p->loss_tx),
            atomic_load(&p->rx), atomic_load(&p->tx), atomic_load(&p->lost));
    }
    if (json)
        fputs("]", out);
    node_probe_show(n, out, json);
    node_asic_show(n, out, json);
    if (json)
        fputs("}\n", out);
}

static erps_err_t cmd_show(struct node *n, bool json, erps_rt_out_fn out, void *out_ctx)
{
    char *text = NULL;
    size_t len;
    FILE *f = open_memstream(&text, &len);
    if (!f)
        return ERPS_E_NOMEM;
    show(n, f, json);
    if (fclose(f) == 0)
        out(out_ctx, text);
    free(text);
    return ERPS_OK;
}

static erps_err_t command(void *ctx, int argc, char **argv, erps_rt_out_fn out, void *out_ctx)
{
    struct node *n = ctx;
    erps_err_t rc = ERPS_E_NOTFOUND;
    const char *second = argc >= 2 ? argv[1] : "";
    if (argc == 1 && (strcmp(argv[0], "help") == 0 || strcmp(argv[0], "?") == 0)) {
        out(out_ctx, help);
        return ERPS_OK;
    }
    if (strcmp(argv[0], "node") == 0) {
        rc = strcmp(second, "port") == 0    ? cmd_port(n, argc - 2, argv + 2)
           : strcmp(second, "traffic") == 0 ? cmd_traffic(n, argc - 2, argv + 2)
           : strcmp(second, "asic") == 0    ? node_asic_command(n, argc - 2, argv + 2)
                                            : ERPS_E_INVAL;
    } else if (strcmp(second, "node") == 0) {
        bool json = argc == 3 && strcmp(argv[2], "json") == 0;
        if (strcmp(argv[0], "show") == 0 && (argc == 2 || json)) {
            rc = cmd_show(n, json, out, out_ctx);
        } else if (strcmp(argv[0], "clear") == 0 && argc == 2) {
            clear(n);
            rc = ERPS_OK;
        } else {
            rc = strcmp(argv[0], "no") == 0 && argc == 3 && strcmp(argv[2], "traffic") == 0
                   ? node_probe_send(n, 0, 0)
                   : ERPS_E_INVAL;
        }
    }
    if (rc != ERPS_OK && rc != ERPS_E_NOTFOUND)
        out(out_ctx, rc == ERPS_E_INVAL ? "% wrong command for this node: see 'help'\n" : "% failed\n");
    return rc;
}

/* ---- program ------------------------------------------------------------------------------------------- */

static void usage(FILE *out, const char *program)
{
    fprintf(
        out,
        "usage: %s [option]... <port>=<link>... [options of erpsd]\n"
        "One node of an Ethernet ring as a process.\n"
        "  <port>=udp:<local port>:[<remote host>:]<remote port>   link to another %s\n"
        "  <port>=if:<interface>                                   a network interface (needs root)\n"
        "  --host <port>=<link>   not a ring port: a computer, or a network behind the node\n"
        "  --asic                 a switch chip that sends and checks CCM (continuity-check mode hardware)\n"
        "  --hw-raps              the switch forwards R-APS itself, not the library\n"
        "  --mac <address>        MAC address of the node (default: random)\n"
        "  --capture <file>       write all frames to a file for Wireshark (pcapng)\n",
        program, program);
}

static const struct node_link *link_of(const char *text)
{
    static const struct node_link *const kinds[] = { &node_link_udp, &node_link_packet };
    for (unsigned i = 0; i < sizeof kinds / sizeof kinds[0]; i++)
        if (strncmp(text, kinds[i]->prefix, strlen(kinds[i]->prefix)) == 0)
            return kinds[i];
    return NULL;
}

/* "west=udp:7001:7002" */
static bool add_port(struct node *n, const char *text, bool host)
{
    const char *equals = strchr(text, '=');
    size_t len = equals ? (size_t)(equals - text) : 0u;
    const struct node_link *link = equals ? link_of(equals + 1) : NULL;
    if (!link || len == 0u || len >= sizeof n->port[0].name || n->n_ports == NODE_PORTS)
        return false;
    for (size_t i = 0; i < len; i++)
        if (!strchr("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_./", text[i]))
            return false; /* it appears in JSON and in commands */
    struct node_port *p = &n->port[n->n_ports];
    memcpy(p->name, text, len);
    for (unsigned i = 0; i < n->n_ports; i++)
        if (strcmp(n->port[i].name, p->name) == 0)
            return false;
    p->node = n;
    p->link = link;
    p->spec = equals + 1 + strlen(link->prefix);
    p->number = ++n->n_ports;
    p->host = host;
    p->fd = p->event_fd = -1;
    return true;
}

static bool parse_mac(const char *text, uint8_t mac[6])
{
    char more;
    // NOLINTNEXTLINE(bugprone-unchecked-string-to-number-conversion,cert-err34-c): two digits always fit
    return sscanf(text, "%2hhx:%2hhx:%2hhx:%2hhx:%2hhx:%2hhx%c", &mac[0], &mac[1], &mac[2], &mac[3], &mac[4],
                  &mac[5], &more) == 6 &&
           !(mac[0] & 1u);
}

/* An option of erps_main() whose value is the next argument. */
static bool has_value(const char *option)
{
    static const char *const all[] = { "-c",       "-s",       "-l",      "-t",
                                       "--config", "--socket", "--level", "--self-test" };
    for (size_t i = 0; i < sizeof all / sizeof all[0]; i++)
        if (strcmp(option, all[i]) == 0)
            return true;
    return false;
}

/* Take the options that are ours out of argv. False: one is wrong. */
static bool take_options(struct node *n, int *argc, char **argv, const char **capture)
{
    int kept = 1, i = 1;
    while (i < *argc) {
        const char *a = argv[i++], *value = i < *argc ? argv[i] : NULL;
        // NOLINTNEXTLINE(clang-analyzer-core.NonNullParamChecker): only argv[argc] is NULL
        if (strcmp(a, "--asic") == 0) {
            n->has_asic = true;
        } else if (strcmp(a, "--hw-raps") == 0) {
            n->hw_raps = true;
        } else if (strcmp(a, "--host") == 0 || strcmp(a, "--mac") == 0 || strcmp(a, "--capture") == 0) {
            if (!value || (a[2] == 'h' && !add_port(n, value, true)) ||
                (a[2] == 'm' && !parse_mac(value, n->mac)))
                return false;
            *capture = a[2] == 'c' ? value : *capture;
            i++;
        } else if (a[0] == '-') { /* for erps_main() */
            argv[kept++] = argv[i - 1];
            if (value && has_value(a))
                argv[kept++] = argv[i++];
        } else if (!add_port(n, a, false)) {
            return false;
        }
    }
    argv[kept] = NULL;
    *argc = kept;
    return n->n_ports > 0u;
}

int node_main(int argc, char **argv)
{
    static struct node n; /* large */
    erps_platform_t p;
    const char *capture = NULL;
    memset(&p, 0, sizeof p);
    n.tick_fd = n.probe.fd = -1;
    if (getrandom(n.mac, sizeof n.mac, 0) != (ssize_t)sizeof n.mac)
        n.mac[5] = (uint8_t)getpid();
    n.mac[0] = 0x02; /* local */
    if (argc == 2 && (strcmp(argv[1], "-h") == 0 || strcmp(argv[1], "--help") == 0)) {
        usage(stdout, "erps-node");
        argv[1][1] = 'h';
        argv[1][2] = '\0';
        return erps_main(argc, argv, &p, NULL);
    }
    if (!take_options(&n, &argc, argv, &capture)) {
        usage(stderr, "erps-node");
        return 2;
    }
    for (unsigned i = 0; i < n.n_ports; i++) {
        memcpy(n.port[i].mac, n.mac, 6);
        n.port[i].mac[0] = (uint8_t)(0x06u + 4u * i); /* another local address for each port */
    }
    int rc = capture ? node_capture_open(&n, capture) : 0;
    if (rc < 0) {
        fprintf(stderr, "erps-node: %s: %s\n", capture, strerror(-rc));
        return 1;
    }
    p.abi = ERPS_PLATFORM_ABI;
    p.flags = n.hw_raps ? 0u : ERPS_PLATFORM_SW_RAPS_FORWARDING;
    p.tx = tx;
    p.set_port_state = set_port_state;
    p.flush_fdb = flush_fdb;
    p.port_lookup = port_lookup;
    p.port_link = port_link;
    p.system_mac = system_mac;
    p.open = open_platform;
    p.close = close_platform;
    p.command = command;
    if (n.has_asic) {
        p.cc_create = node_asic_create;
        p.cc_delete = node_asic_delete;
        p.cc_set_rdi = node_asic_set_rdi;
        p.cc_get = node_asic_get;
    }
    rc = erps_main(argc, argv, &p, &n);
    node_capture_close(&n);
    return rc;
}

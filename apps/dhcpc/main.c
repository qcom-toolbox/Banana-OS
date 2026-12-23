/* SPDX-License-Identifier: GPL-3.0-or-later */
/* dhcpc: the DHCP client, a service of init's (apps/init/dhcpc.svc). The
 * kernel says which card wants an address, in /dev/dhcp (net/dhcpdev.h);
 * this asks the server for one over a UDP socket, gives the lease to the
 * kernel, and renews it. net/dhcp.c is the client itself (RFC 2131): what
 * it calls - the clock, UDP, the card - is here.
 *
 * Ended and started again, it goes on with the lease the card has: the
 * network does not stop for it. */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <time.h>
#include <unistd.h>
#include "net.h"
#include "sock.h"

static netdev_t      g_dev;
static netif_t       g_if;
static int           g_fd = -1, g_sock = -1, g_link;
static uint32_t      g_run;
static udp_handler_t g_handler;

static void say(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
static void say(const char* fmt, ...) {
    char when[32];
    time_t t = time(NULL);
    struct tm tm;
    va_list ap;
    localtime_r(&t, &tm);
    strftime(when, sizeof(when), "%Y-%m-%d %H:%M:%S", &tm);
    printf("%s ", when);
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    fflush(stdout);
}

/* an order to the kernel. ESTALE: it wants something else by now - the next
 * read says what */
static void order(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
static void order(const char* fmt, ...) {
    char b[200];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(b, sizeof(b), fmt, ap);
    va_end(ap);
    if (write(g_fd, b, (size_t)n) < 0 && errno != ESTALE) say("/dev/dhcp: %s: %s\n", b, strerror(errno));
}

/* ── what net/dhcp.c calls ── */

netif_t* net_if(void) { return &g_if; }
static int link_up(netdev_t* d) { (void)d; return g_link; }

uint32_t timer_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint32_t)((uint64_t)t.tv_sec * 1000 + (uint64_t)t.tv_nsec / 1000000);
}

uint32_t random_u32(void) {
    uint32_t v = 0;
    if (getrandom(&v, sizeof(v), 0) != sizeof(v)) v = timer_ms() * 2654435761u ^ (uint32_t)getpid();
    return v;
}

const char* hostname_get(void) {
    static char h[64];
    if (gethostname(h, sizeof(h)) != 0) h[0] = 0;
    h[sizeof(h) - 1] = 0;
    return h[0] ? h : "banana-os";
}

void ip4_to_str(ip4_t ip, char out[16]) { snprintf(out, 16, "%u.%u.%u.%u", ip >> 24, (ip >> 16) & 255, (ip >> 8) & 255, ip & 255); }

void klog(const char* fmt, ...) { (void)fmt; }                     /* (the lease: said below, each time) */
int  udp_bind(uint16_t port, udp_handler_t h, void* ctx) { (void)port; (void)ctx; g_handler = h; return 0; }
void udp_unbind(uint16_t port) { (void)port; g_handler = NULL; }
int  udp_send(ip4_t to, uint16_t from, uint16_t port, const void* p, uint32_t len) { (void)from; return sock_send(g_sock, to, port, p, len); }

/* the lease ended, or the server took it back */
void arp_flush(void) {
    say("%s: the lease is over\n", g_dev.ifname);
    order("lost %u", g_run);
}

/* a lease came: dhcp.c announces the address then (and warms the gateway's
 * entry) - the kernel does both when it takes it */
void arp_request(ip4_t ip) {
    char a[5][16];
    if (ip != g_if.ip) return;
    ip4_to_str(g_if.ip, a[0]);
    ip4_to_str(g_if.netmask, a[1]);
    ip4_to_str(g_if.gateway, a[2]);
    ip4_to_str(g_if.dns, a[3]);
    ip4_to_str(g_if.dhcp_server, a[4]);
    order("bound %u %s %s %s %s %s %u", g_run, a[0], a[1], a[2], a[3], a[4], g_if.lease_s);
    say("%s: %s, gateway %s, DNS %s, for %u s (from %s)\n", g_dev.ifname, a[0], a[2], a[3], g_if.lease_s, a[4]);
}

/* ── the kernel's side changed ── */

static ip4_t address(const char* s) {
    unsigned a, b, c, d;
    return sscanf(s, "%u.%u.%u.%u", &a, &b, &c, &d) == 4 ? IP4(a & 255, b & 255, c & 255, d & 255) : 0;
}

static void news(void) {
    static int first = 1;
    char b[512], v[7][20], ifname[8] = "";
    unsigned run = 0, m[6] = { 0 }, link = 0, on = 0, lease = 0, age = 0;
    ssize_t n = read(g_fd, b, sizeof(b) - 1);
    if (n <= 0) return;
    b[n] = 0;
    int have = 0;
    for (char *l = b, *e; l && *l; l = e) {
        e = strchr(l, '\n');
        if (e) *e++ = 0;
        if (sscanf(l, "run %u", &run) == 1 || sscanf(l, "on %u", &on) == 1 || sscanf(l, "link %u", &link) == 1 || sscanf(l, "if %7s", ifname) == 1) continue;
        if (sscanf(l, "mac %x:%x:%x:%x:%x:%x", &m[0], &m[1], &m[2], &m[3], &m[4], &m[5]) == 6) continue;
        if (sscanf(l, "lease %19s %19s %19s %19s %19s %u %u", v[0], v[1], v[2], v[3], v[4], &lease, &age) == 7) have = 1;
    }
    int plugged = link && !g_link, same = run == g_run && !first;
    g_link = (int)link;
    g_run = run;
    if (same) {
        /* a cable plugged in while an address is looked for: at once */
        if (on && plugged && !g_if.configured) dhcp_start();
        return;
    }
    if (!on) { dhcp_stop(); first = 0; return; }
    memset(&g_if, 0, sizeof(g_if));
    snprintf(g_dev.ifname, sizeof(g_dev.ifname), "%s", ifname);
    for (int i = 0; i < 6; i++) g_dev.mac[i] = (uint8_t)m[i];
    g_dev.link_up = link_up;
    g_if.dev = &g_dev;
    if (first && have && lease) {                                  /* (the last client's) */
        g_if.ip = address(v[0]);
        g_if.netmask = address(v[1]);
        g_if.gateway = address(v[2]);
        g_if.dns = address(v[3]);
        g_if.dhcp_server = address(v[4]);
        g_if.lease_s = lease;
        g_if.configured = g_if.dhcp = 1;
        dhcp_resume(age);
        say("%s: goes on with %s, %u s old\n", ifname, v[0], age);
    } else {
        say("%s: asks for an address\n", ifname);
        dhcp_start();
    }
    first = 0;
}

int main(void) {
    static uint8_t p[1500];
    char state[16] = "";
    uint32_t state_run = 0;
    g_fd = open("/dev/dhcp", O_RDWR | O_CLOEXEC);
    if (g_fd < 0) { fprintf(stderr, "dhcpc: /dev/dhcp: %s\n", errno == EBUSY ? "another client has it" : strerror(errno)); return 1; }
    g_sock = sock_open();
    if (g_sock < 0) { fprintf(stderr, "dhcpc: UDP port 68: %s\n", strerror(errno)); return 1; }
    int fd = open("/run/dhcpc.pid", O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd >= 0) { dprintf(fd, "%d\n", (int)getpid()); close(fd); }
    for (;;) {
        const char* s = dhcp_state_str();
        if (g_run && strcmp(s, "idle") && (strcmp(s, state) || state_run != g_run)) {
            snprintf(state, sizeof(state), "%s", s);
            state_run = g_run;
            order("state %u %s", g_run, s);
        }
        struct pollfd f[2] = { { g_fd, POLLIN, 0 }, { g_sock, POLLIN, 0 } };
        if (poll(f, 2, (int)dhcp_wait_ms()) < 0 && errno != EINTR) { perror("dhcpc: poll"); return 1; }
        if (f[0].revents) news();
        for (int k = 0; k < 16; k++) {
            uint32_t from;
            uint16_t port;
            int n = sock_recv(g_sock, &from, &port, p, sizeof(p));
            if (n < 0) break;
            if (g_handler) g_handler(from, port, p, (uint32_t)n, NULL);
        }
        dhcp_timer();
    }
}

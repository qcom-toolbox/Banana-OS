/* SPDX-License-Identifier: GPL-3.0-or-later */
/* /dev/dhcp (dhcpdev.h), and net.h's dhcp_* calls on the 64-bit system: they
 * only say what is wanted - the client is a program. */
#ifdef __x86_64__
#include "dhcpdev.h"
#include "net.h"
#include "netlock.h"
#include "kstring.h"
#include "kfile.h"
#include "timer.h"
#include "serial.h"

static uint32_t g_run = 1;            /* moves with every start and stop */
static int      g_on, g_link, g_open, g_bound_once;
static uint32_t g_change = 1, g_seen; /* changes; the one the program read last */
static uint32_t g_look_ms;
static char     g_state[16] = "idle";

static void changed(void) {
    g_change++;
    kfile_changed();                  /* (whoever polls looks again) */
}

static int link_of(netdev_t* d) { return d && (!d->link_up || d->link_up(d)); }

void dhcp_start(void) {
    NET_GUARD;
    netif_t* nif = net_if();
    if (!nif->dev) return;
    nif->configured = 0;
    nif->dhcp = 1;
    g_on = 1;
    g_run++;
    g_link = link_of(nif->dev);
    kstrlcpy(g_state, "discovering", sizeof(g_state));
    changed();
}

void dhcp_stop(void) {
    NET_GUARD;
    g_on = 0;
    g_run++;
    kstrlcpy(g_state, "idle", sizeof(g_state));
    changed();
}

/* (from net_poll: a cable plugged in or out is news) */
void dhcp_timer(void) {
    uint32_t now = timer_ms();
    if (!g_on || now - g_look_ms < 500) return;
    g_look_ms = now;
    int l = link_of(net_if()->dev);
    if (l != g_link) { g_link = l; changed(); }
}

const char* dhcp_state_str(void) {
    return g_on && !g_open ? "its client does not run (service dhcpc)" : g_state;
}

int dhcpdev_open(void) {
    NET_GUARD;
    if (g_open) return -16;
    g_open = 1;
    g_seen = g_change - 1;            /* (the first read: how it is now) */
    return 0;
}

void dhcpdev_close(void) {
    NET_GUARD;
    g_open = 0;
}

int dhcpdev_news(void) { return g_seen != g_change; }

int dhcpdev_read(char* out, int cap) {
    NET_GUARD;
    if (g_seen == g_change) return 0;
    g_seen = g_change;
    netif_t* nif = net_if();
    netdev_t* d = nif->dev;
    int n = ksnprintf(out, (size_t)cap, "run %u\non %d\n", g_run, g_on && d ? 1 : 0);
    if (d) n += ksnprintf(out + n, (size_t)(cap - n), "if %s\nmac %02x:%02x:%02x:%02x:%02x:%02x\nlink %d\n", d->ifname,
                          d->mac[0], d->mac[1], d->mac[2], d->mac[3], d->mac[4], d->mac[5], g_link);
    if (d && g_on && nif->configured) {
        char a[5][16];
        ip4_to_str(nif->ip, a[0]);
        ip4_to_str(nif->netmask, a[1]);
        ip4_to_str(nif->gateway, a[2]);
        ip4_to_str(nif->dns, a[3]);
        ip4_to_str(nif->dhcp_server, a[4]);
        n += ksnprintf(out + n, (size_t)(cap - n), "lease %s %s %s %s %s %u %u\n", a[0], a[1], a[2], a[3], a[4], nif->lease_s,
                       (timer_ms() - nif->bound_ms) / 1000u);
    }
    return n;
}

/* the next word of *p; its length */
static int word(const char** p, char* w, int cap) {
    int n = 0;
    while (**p == ' ') (*p)++;
    while (**p && **p != ' ' && **p != '\n') { if (n < cap - 1) w[n++] = **p; (*p)++; }
    w[n] = 0;
    return n;
}

int dhcpdev_write(const char* p) {
    NET_GUARD;
    char what[8], w[24];
    uint32_t run = 0, lease = 0;
    ip4_t a[5];
    netif_t* nif = net_if();
    word(&p, what, sizeof(what));
    if (!word(&p, w, sizeof(w)) || !k_parse_u32(w, &run)) return -22;
    int bound = !strcmp(what, "bound");
    if (!bound && strcmp(what, "lost") && strcmp(what, "state")) return -22;
    if (bound) {
        for (int i = 0; i < 5; i++) if (!word(&p, w, sizeof(w)) || !str_to_ip4(w, &a[i])) return -22;
        if (!word(&p, w, sizeof(w)) || !k_parse_u32(w, &lease)) return -22;
        /* (what no card can have for an address: none, 127.x, a group's) */
        if (!a[0] || (a[0] >> 24) == 127 || (a[0] >> 28) >= 14 || !lease) return -22;
    }
    if (run != g_run || !g_on || !nif->dev) return -116;
    if (!strcmp(what, "state")) {
        if (!word(&p, w, sizeof(w))) return -22;
        kstrlcpy(g_state, w, sizeof(g_state));
        return 0;
    }
    if (!bound) {
        nif->configured = 0;
        arp_flush();
        return 0;
    }
    nif->ip = a[0];
    nif->netmask = a[1] ? a[1] : IP4(255, 255, 255, 0);
    nif->gateway = a[2];
    if (a[3]) nif->dns = a[3];
    nif->dhcp_server = a[4];
    nif->lease_s = lease;
    nif->dhcp = 1;
    nif->configured = 1;
    nif->bound_ms = timer_ms();
    kstrlcpy(g_state, "bound", sizeof(g_state));       /* (whoever sees the address sees this too; the client's "state" comes after) */
    if (!g_bound_once) {
        char ip[16], gw[16], dns[16];
        ip4_to_str(nif->ip, ip);
        ip4_to_str(nif->gateway, gw);
        ip4_to_str(nif->dns, dns);
        klog("dhcp: bound %s gw %s dns %s lease %us\n", ip, gw, dns, lease);
    }
    g_bound_once = 1;
    arp_request(nif->ip);             /* announces us (gratuitous ARP), and warms the gateway's entry */
    if (nif->gateway) arp_request(nif->gateway);
    kfile_changed();
    return 0;
}
#endif

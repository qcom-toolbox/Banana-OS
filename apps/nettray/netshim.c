/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * The network as the panel (panel.c, kernel/nettray.c) reads it in the
 * kernel - net_if(), the adapters, the Wi-Fi radios - rebuilt from
 * /proc/nettray; and what it changes, through sysconf as the desktop's
 * user: the adapter in use (sysconf net use), Wi-Fi scan / connect /
 * disconnect (the password in a file only this user reads, which the
 * command wipes and deletes, as Settings does).
 */
#include <banana.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "kport.h"
#include "kstring.h"
#include "../../net/net.h"
#include "../../net/wifi.h"
#include "netshim.h"

#define ND_MAX 16
#define WR_MAX 4

static netif_t       g_nf;
static netdev_t      g_nd[ND_MAX];
static netdev_t*     g_ndp[ND_MAX];
static int           g_link[ND_MAX], g_nnd;
static char          g_model[ND_MAX][64];
static wifi_radio_t* g_wr;                   /* WR_MAX of them (big: their networks) */
static int           g_nwr;
static char          g_wr_state[WR_MAX][24];

/* the i-th field after the tabs (1 = the first text) */
static const char* tabf(const char* l, int k, char* out, int cap) {
    const char* p = l;
    for (int i = 0; i < k && p; i++) { p = strchr(p, '\t'); if (p) p++; }
    int n = 0;
    if (p) while (p[n] && p[n] != '\t' && p[n] != '\n' && n < cap - 1) { out[n] = p[n]; n++; }
    out[n] = 0;
    return out;
}
static int hexbytes(const char* s, uint8_t* out, int max) {
    int n = 0;
    while (n < max && s[0] && s[1]) {
        unsigned v;
        if (sscanf(s, "%2x", &v) != 1) break;
        out[n++] = (uint8_t)v;
        s += 2;
    }
    return n;
}
static ip4_t ip(const char* s) {
    unsigned a, b, c, d;
    return sscanf(s, "%u.%u.%u.%u", &a, &b, &c, &d) == 4 ? (ip4_t)(a << 24 | b << 16 | c << 8 | d) : 0;
}
static int link_cb(struct netdev* d) { return g_link[d - g_nd]; }

int netshim_refresh(void) {
    static char buf[16384];
    static uint32_t last;
    int fd = open("/proc/nettray", O_RDONLY);
    if (fd < 0) return 0;
    int n = 0, r;
    while (n < (int)sizeof(buf) - 1 && (r = (int)read(fd, buf + n, sizeof(buf) - 1 - n)) > 0) n += r;
    close(fd);
    buf[n] = 0;
    uint32_t h = 2166136261u;
    for (int i = 0; i < n; i++) h = (h ^ (uint8_t)buf[i]) * 16777619u;
    if (h == last) return 0;
    last = h;

    if (!g_wr) g_wr = (wifi_radio_t*)calloc(WR_MAX, sizeof(wifi_radio_t));
    char active[16] = "";
    int nnd = 0, nwr = 0;
    for (char* l = buf; l && *l; ) {
        char* nl = strchr(l, '\n');
        if (nl) *nl = 0;
        if (!strncmp(l, "net ", 4)) {
            int conf = 0, dhcp = 0;
            unsigned lease = 0;
            char a[16] = "", m[16] = "", g[16] = "", d[16] = "";
            sscanf(l + 4, "%d %d %15s %15s %15s %15s %u", &conf, &dhcp, a, m, g, d, &lease);
            memset(&g_nf, 0, sizeof(g_nf));
            g_nf.configured = conf; g_nf.dhcp = dhcp; g_nf.lease_s = lease;
            g_nf.ip = ip(a); g_nf.netmask = ip(m); g_nf.gateway = ip(g); g_nf.dns = ip(d);
            tabf(l, 1, active, sizeof(active));
        } else if (!strncmp(l, "nd ", 3) && nnd < ND_MAX) {
            int i = 0, act = 0, wifi = 0, usb = 0, link = 0;
            unsigned rx = 0, tx = 0;
            char mac[16] = "";
            sscanf(l + 3, "%d %d %d %d %d %u %u %15s", &i, &act, &wifi, &usb, &link, &rx, &tx, mac);
            netdev_t* nd = &g_nd[nnd];
            /* (the same entry for the same adapter: the panel keeps pointers) */
            memset(nd, 0, sizeof(*nd));
            tabf(l, 1, nd->ifname, sizeof(nd->ifname));
            tabf(l, 2, g_model[nnd], sizeof(g_model[0]));
            nd->model = nd->name = g_model[nnd];
            nd->present = 1; nd->is_wifi = wifi; nd->is_usb = usb;
            nd->rx_bytes = rx; nd->tx_bytes = tx;
            hexbytes(mac, nd->mac, 6);
            g_link[nnd] = link;
            nd->link_up = link < 0 ? NULL : link_cb;
            g_ndp[nnd] = nd;
            nnd++;
        } else if (!strncmp(l, "wr ", 3) && g_wr && nwr < WR_MAX) {
            int k = 0, st = 0, rssi = 0, nap = 0;
            sscanf(l + 3, "%d %d %d %d", &k, &st, &rssi, &nap);
            wifi_radio_t* w = &g_wr[nwr];
            w->state = st; w->ap.rssi = rssi; w->nap = 0;
            tabf(l, 1, w->nd.ifname, sizeof(w->nd.ifname));
            tabf(l, 2, g_wr_state[nwr], sizeof(g_wr_state[0]));
            w->nd.present = 1; w->nd.is_wifi = 1;
            nwr++;
        } else if (!strncmp(l, "wap ", 4) && g_wr) {
            int rr = 0, k = 0, rssi = 0, wpa2 = 0, priv = 0;
            char bs[16] = "", ss[72] = "";
            if (sscanf(l + 4, "%d %d %d %d %d %15s %71s", &rr, &k, &rssi, &wpa2, &priv, bs, ss) >= 6 && rr >= 0 && rr < nwr &&
                g_wr[rr].nap < WIFI_AP_MAX) {
                wifi_ap_t* ap = &g_wr[rr].aps[g_wr[rr].nap++];
                memset(ap, 0, sizeof(*ap));
                ap->rssi = rssi; ap->wpa2 = wpa2; ap->privacy = priv;
                hexbytes(bs, ap->bssid, 6);
                ap->ssid_len = strcmp(ss, "-") ? (uint8_t)hexbytes(ss, ap->ssid, 32) : 0;
            }
        }
        l = nl ? nl + 1 : NULL;
    }
    g_nnd = nnd;
    g_nwr = nwr;
    g_nf.dev = NULL;
    for (int i = 0; i < g_nnd; i++) if (active[0] && !strcmp(g_nd[i].ifname, active)) g_nf.dev = &g_nd[i];
    return 1;
}

/* ── what the panel calls ─────────────────────────────────────────── */

netif_t*  net_if(void) { return &g_nf; }
int       net_device_count(void) { return g_nnd; }
netdev_t* net_device_at(int i) { return i >= 0 && i < g_nnd ? g_ndp[i] : NULL; }
void      ip4_to_str(ip4_t a, char out[16]) {
    snprintf(out, 16, "%u.%u.%u.%u", (unsigned)(a >> 24) & 255, (unsigned)(a >> 16) & 255, (unsigned)(a >> 8) & 255, (unsigned)a & 255);
}

static int ok(const char* out) { return !strncmp(out, "ok", 2); }

void net_select_device(netdev_t* d) {
    char out[160];
    kport_cmd_out(out, sizeof(out), "sysconf net use %s", d->ifname);
    netshim_refresh();
}

static int radio_no(const wifi_radio_t* r) { return g_wr && r >= g_wr && r < g_wr + g_nwr ? (int)(r - g_wr) : 0; }
wifi_radio_t* wifi_from_device(netdev_t* d) {
    if (!d || !d->is_wifi || !g_wr) return NULL;
    for (int i = 0; i < g_nwr; i++) if (!strcmp(g_wr[i].nd.ifname, d->ifname)) return &g_wr[i];
    return NULL;
}
const char* wifi_state_name(const wifi_radio_t* r) { return g_wr_state[radio_no(r)]; }

int wifi_scan(wifi_radio_t* r) {
    char out[160];
    kport_cmd_out(out, sizeof(out), "sysconf wifi scan %d", radio_no(r));
    if (!ok(out)) return -1;
    r->state = WIFI_SCAN;                       /* (until the next read says how it goes) */
    r->nap = 0;
    return 0;
}

void wifi_disconnect(wifi_radio_t* r) {
    char out[160];
    kport_cmd_out(out, sizeof(out), "sysconf wifi disconnect %d", radio_no(r));
    r->state = WIFI_DOWN;
}

/* (the panel passes one of r->aps' names: the network is that one's BSSID) */
int wifi_connect(wifi_radio_t* r, const uint8_t* ssid, uint32_t len, const char* pass, int open_net) {
    (void)len; (void)open_net;
    int k = -1;
    for (int i = 0; i < r->nap; i++) if (ssid == r->aps[i].ssid) k = i;
    if (k < 0) return -1;
    static unsigned seq;
    const char* home = getenv("HOME");
    char path[160];
    snprintf(path, sizeof(path), "%s/.nettray-%u-%u", home && *home ? home : "/tmp", (unsigned)__banana->ticks_ms(), ++seq);
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) return -1;
    char buf[80];
    int n = snprintf(buf, sizeof(buf), "%s\n", pass ? pass : "");
    int w = (int)write(fd, buf, (size_t)n);
    volatile char* v = buf;
    for (unsigned i = 0; i < sizeof(buf); i++) v[i] = 0;
    close(fd);
    if (w != n) { unlink(path); return -1; }
    const uint8_t* b = r->aps[k].bssid;
    char out[160];
    kport_cmd_out(out, sizeof(out), "sysconf wifi connect %d %02x%02x%02x%02x%02x%02x %s", radio_no(r), b[0], b[1], b[2], b[3], b[4], b[5], path);
    unlink(path);                               /* (the command deleted it - unless it never read it) */
    if (!ok(out)) return -1;
    r->state = WIFI_AUTH;
    return 0;
}

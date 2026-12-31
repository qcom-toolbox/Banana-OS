/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ifconfig, dhcp, ipv6, toggle6, firewall and wifi: the network's settings, read
 * from /proc/net/interfaces, ipv6, firewall and wifi, and changed by writing an
 * order there (kernel/netctl.h), which only root may: run by another user,
 * a change goes through doas (the password, if one is needed). */
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "fwport.h"

#define FW_USAGE "firewall [status|on|off|log|reload|reset] | ping on|off | default in|out allow|deny |\n" \
                 "                [insert N] RULE | delete N|RULE\n" \
                 "RULE: allow|deny|limit [in|out] [tcp|udp|ping] [PORT[-PORT]] [from|to ADDRESS[/BITS]] [app NAME]\n" \
                 "  firewall allow tcp 22 from 192.168.1.0/24     let the local network in by SSH\n" \
                 "  firewall limit tcp 22                         six tries in 30 seconds from one address\n" \
                 "  firewall deny out app java                    keep a program off the network"

static const char* me;
static int g_argc;
static char** g_argv;

static int fail(const char* msg) { fprintf(stderr, "%s: %s\n", me, msg); return 1; }
static int usage(const char* s) { fprintf(stderr, "usage: %s\n", s); return 2; }

/* the order written to /proc/net/<name>; 0, or 1 (said why). Not root: the
 * whole command again, by doas - it does not come back */
static int order(const char* name, const char* fmt, ...) {
    char p[40], b[200];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(b, sizeof(b), fmt, ap);
    va_end(ap);
    if (n < 0 || n >= (int)sizeof(b)) return fail("too long");
    if (geteuid() != 0) {
        char** a = calloc((size_t)g_argc + 2, sizeof(*a));
        char self[40];
        if (!a) return fail("out of memory");
        snprintf(self, sizeof(self), "/bin/%s", me);
        a[0] = "doas";
        a[1] = self;
        for (int i = 1; i < g_argc; i++) a[i + 1] = g_argv[i];
        fflush(stdout);
        execv("/bin/doas", a);
        return fail("cannot run doas");
    }
    snprintf(p, sizeof(p), "/proc/net/%s", name);
    int fd = open(p, O_WRONLY);
    if (fd < 0) { fprintf(stderr, "%s: %s: %s\n", me, p, strerror(errno)); return 1; }
    ssize_t r = write(fd, b, (size_t)n);
    int e = errno;
    close(fd);
    if (r == n) return 0;
    if (r < 0 && e == ENODEV) return fail("no such network card");
    if (!strcmp(name, "firewall") && r < 0) {
        if (e == EINVAL) { fprintf(stderr, "usage: %s\n", FW_USAGE); return 1; }
        return fail(e == ENOSPC ? "there are too many rules" : e == ENOENT ? "there is no such rule" :
                    e == EIO ? "done, but it could not be saved: it lasts until the computer restarts" : strerror(e));
    }
    if (r < 0 && e == EBUSY) return fail("disconnect before scanning, or wait for the current operation");
    if (r < 0 && e == EAGAIN) return fail("join could not start; scan first and select WPA2-CCMP or an explicitly open network");
    return fail(r < 0 && e != EINVAL ? strerror(e) : "the system refused these settings");
}

static char g_text[32768];

static int load(const char* name) {
    char p[40];
    snprintf(p, sizeof(p), "/proc/net/%s", name);
    FILE* f = fopen(p, "r");
    if (!f) { fprintf(stderr, "%s: %s: %s\n", me, p, strerror(errno)); return -1; }
    size_t n = fread(g_text, 1, sizeof(g_text) - 1, f);
    g_text[n] = 0;
    fclose(f);
    return 0;
}

/* ── ifconfig, dhcp ── */

/* the value of "key: ..." in the head of /proc/net/interfaces (loaded) */
static const char* head(const char* key) {
    static char v[4][64];
    static int k;
    char* out = v[k++ & 3];
    size_t len = strlen(key);
    out[0] = 0;
    for (const char* l = g_text; *l && *l != '\n';) {
        size_t n = strcspn(l, "\n");
        if (!strncmp(l, key, len) && l[len] == ':') { snprintf(out, 64, "%.*s", (int)(n - len - 2), l + len + 2); break; }
        l += n + (l[n] != 0);
    }
    return out;
}

/* the cards (only: this one alone); 1 if it was there */
static int cards(const char* only) {
    char* l = strstr(g_text, "\n\n");
    int show = 0, found = 0;
    for (l = l ? l + 2 : g_text; *l;) {
        size_t n = strcspn(l, "\n"), w = strcspn(l, ":\n");
        if (*l != ' ') {
            show = !only || (strlen(only) == w && !strncmp(l, only, w));
            found |= show;
        }
        if (show) {
            if (isatty(1) && *l != ' ' && !strncmp(l + w, ": flags=<UP", 11)) printf("\033[92m%.*s\033[0m%.*s\n", (int)w, l, (int)(n - w), l + w);
            else printf("%.*s\n", (int)n, l);
        }
        l += n + (l[n] != 0);
    }
    return found;
}

static int is_card(const char* name) {
    char k[40];
    snprintf(k, sizeof(k), "\n%s: flags=", name);
    return strstr(g_text, k) != NULL;
}

/* where the setting was saved, and whether it outlives a reboot */
static void saved(void) {
    int s = atoi(head("saved"));
    if (s < 0) puts("(could not save /etc/network.conf)");
    else if (s == 1) puts("(saved in /etc/network.conf and written to disk - kept after reboot)");
    else if (atoi(head("installed"))) puts("(saved in /etc/network.conf - could not write the disk now, `sync` retries)");
    else puts("(saved in /etc/network.conf - kept after reboot once Banana OS is installed: `install`)");
}

static int wait_address(int ms) {
    for (;; ms -= 100) {
        if (load("interfaces")) return 0;
        if (atoi(head("configured"))) return 1;
        if (ms <= 0) return 0;
        usleep(100000);
    }
}

static int dhcp(int argc) {
    if (argc > 1) return usage("dhcp");
    if (load("interfaces")) return 1;
    if (!atoi(head("cards"))) return fail("no network card found (QEMU: -nic user,model=e1000)");
    if (order("interfaces", "dhcp") || load("interfaces")) return 1;
    if (strstr(head("dhcp"), "does not run")) return fail("the DHCP client does not run (doas service dhcpc start)");
    puts("dhcp: requesting a lease...");
    fflush(stdout);
    if (!wait_address(15000)) return fail("no answer from a DHCP server (still trying in the background)");
    cards(NULL);
    saved();
    return 0;
}

static int priority(int argc, char** argv) {
    const char* u = "ifconfig priority [auto|ethernet|wifi]";
    if (argc > 3) return usage(u);
    if (argc == 3) {
        if (strcmp(argv[2], "auto") && strcmp(argv[2], "ethernet") && strcmp(argv[2], "wifi")) return usage(u);
        if (order("interfaces", "priority %s", argv[2]) || load("interfaces")) return 1;
        saved();
        puts("Priority applied; DHCP enabled and explicit interface pin removed.");
    }
    printf("Network priority: %s; active: %s; cards: %s\n", head("priority"), head("active"), head("cards"));
    if (*head("pinned")) printf("Explicit interface: %s\n", head("pinned"));
    return 0;
}

static int ifconfig(int argc, char** argv) {
    const char* u = "ifconfig [<if> up] | [<if> <ip> [netmask <mask>] [gw <gateway>] [dns <server>]] | reset | priority [auto|ethernet|wifi]";
    if (load("interfaces")) return 1;
    if (argc > 1 && !strcmp(argv[1], "priority")) return priority(argc, argv);
    if (argc == 1) { cards(NULL); return 0; }
    const char* name = is_card(argv[1]) ? argv[1] : NULL;
    if (argc == 2 && (name || !strcmp(argv[1], "lo"))) { cards(argv[1]); return 0; }
    if (argc == 2 && !strcmp(argv[1], "reset")) {
        if (order("interfaces", "reset") || load("interfaces")) return 1;
        printf("ifconfig: saved settings removed (/etc/network.conf)%s - back to DHCP\n", atoi(head("saved")) ? ", disk updated" : "");
        return 0;
    }
    if (name && argc == 3 && !strcmp(argv[2], "up")) {
        if (order("interfaces", "up %s", name)) return 1;
        printf("%s is now the active interface; waiting for its address...\n", name);
        fflush(stdout);
        if (!wait_address(10000)) return fail("no DHCP answer yet (still trying in the background)");
        cards(name);
        saved();
        return 0;
    }
    if (!atoi(head("cards"))) return fail("no network card found (QEMU: -nic user,model=e1000)");
    /* ifconfig [<if>] <ip> [netmask <m>] [gw <g>] [dns <d>] */
    int i = name ? 2 : 1;
    const char *ip = i < argc ? argv[i] : "", *mask = "255.255.255.0", *gw = "0.0.0.0", *dns = "0.0.0.0";
    struct in_addr a;
    if (inet_pton(AF_INET, ip, &a) != 1) {
        if (!name && argc > 2 && inet_pton(AF_INET, argv[2], &a) == 1) return fail("no such network card");
        return usage(u);
    }
    for (i++; i < argc; i += 2) {
        if (i + 1 >= argc) return usage(u);
        if (inet_pton(AF_INET, argv[i + 1], &a) != 1) return fail("bad address");
        if (!strcmp(argv[i], "netmask")) mask = argv[i + 1];
        else if (!strcmp(argv[i], "gw")) gw = argv[i + 1];
        else if (!strcmp(argv[i], "dns")) dns = argv[i + 1];
        else return fail("unknown option");
    }
    if (order("interfaces", "static %s %s %s %s %s", name ? name : "-", ip, mask, gw, dns) || load("interfaces")) return 1;
    cards(NULL);
    saved();
    return 0;
}

/* ── ipv6, toggle6 ── */

static int ipv6(int argc, char** argv, int toggle) {
    int on = argc == 2 && !strcmp(argv[1], "on"), off = argc == 2 && !strcmp(argv[1], "off");
    if (argc > 1 && !on && !off) return usage(toggle ? "toggle6 [on|off] (without an argument, toggles IPv6)" : "ipv6 [on|off]");
    if (load("ipv6")) return 1;
    if (toggle && argc == 1) on = !(off = !strncmp(g_text, "IPv6: on", 8));
    if (on || off) {
        if (order("ipv6", on ? "on" : "off") || load("ipv6")) return 1;
        if (!toggle) { puts(on ? "IPv6 on (kept for the next start) - addresses in a few seconds: ipv6" : "IPv6 off"); return 0; }
    }
    fputs(g_text, stdout);
    return 0;
}

/* ── firewall ── */

/* (what an order means is the kernel's to say: net/firewall.c) */
static int firewall(int argc, char** argv) {
    const char* c = argc > 1 ? argv[1] : "status";
    int log = !strcmp(c, "log") && argc == 2;
    if (!strcmp(c, "help") || !strcmp(c, "-h") || !strcmp(c, "--help")) { puts("usage: " FW_USAGE); return 0; }
    if (!log && !(argc < 2 || (argc == 2 && !strcmp(c, "status")))) {
        char o[200] = "";
        size_t n = 0;
        for (int i = 1; i < argc; i++) {
            n += (size_t)snprintf(o + n, sizeof(o) - n, i > 1 ? " %s" : "%s", argv[i]);
            if (n >= sizeof(o)) return fail("too long");
        }
        const char* ssh = getenv("SSH_CONNECTION");         /* (its last word: the port here) */
        if (order("firewall", "%s", o)) return 1;
        if (ssh && (ssh = strrchr(ssh, ' ')) && !load("firewall") && !fw_port_open(g_text, atoi(ssh + 1)))
            printf("note: this SSH session goes on, but no new one can come in - `firewall allow tcp %d` lets them\n", atoi(ssh + 1));
    }
    if (load("firewall")) return 1;
    int n = 0, more = 0;
    for (char* l = g_text; *l;) {
        size_t k = strcspn(l, "\n");
        int blocked = !strncmp(l, "blocked: ", 9);
        if (blocked && !log && more++ >= 5) { puts("(more: firewall log)"); break; }
        if (blocked || !log) { printf("%.*s\n", (int)k, l); n++; }
        l += k + (l[k] != 0);
    }
    if (!n) puts("Nothing blocked yet.");
    return 0;
}

/* ── wifi ── */

#define RADIO "radio\t"
#define STATE_UP 5                                   /* (net/wifi.h: down, scan, auth, assoc, keys, up) */

/* field k of a line of /proc/net/wifi (tabs between) */
static const char* field(const char* l, int k) {
    static char v[4][160];
    static int at;
    char* out = v[at++ & 3];
    size_t n = strcspn(l, "\n");
    const char* e = l + n;
    for (; k > 0 && l < e; k--) { const char* t = memchr(l, '\t', (size_t)(e - l)); l = t ? t + 1 : e; }
    snprintf(out, sizeof(v[0]), "%.*s", (int)strcspn(l, "\t\n"), l);
    return out;
}
static char* next_line(char* l) { l += strcspn(l, "\n"); return *l ? l + 1 : l; }

/* the radio named (NULL: the first) of g_text; NULL */
static char* radio(const char* name) {
    for (char* l = g_text; *l; l = next_line(l))
        if (!strncmp(l, RADIO, sizeof(RADIO) - 1) && (!name || !strcmp(field(l, 1), name))) return l;
    return NULL;
}

/* until the radio leaves the states before `until` (or falls down): its state, -1 */
static int wait_radio(const char* name, int scanning) {
    for (int ms = 0; ms < 15000; ms += 100) {
        char* l = load("wifi") ? NULL : radio(name);
        int s = l ? atoi(field(l, 3)) : -1;
        if (s < 0 || (scanning ? s != 1 : s == 0 || s == STATE_UP)) return s;
        usleep(100000);
    }
    return -1;
}

static void hex(char* out, const char* s, size_t n) { for (size_t i = 0; i < n; i++) sprintf(out + 2 * i, "%02x", (unsigned char)s[i]); out[2 * n] = 0; }

/* the password in a file: 8 to 64 characters, one line. Its length, or 0 */
static size_t password(const char* path, char* pw, size_t cap) {
    int fd = open(path, O_RDONLY);
    ssize_t n = fd < 0 ? -1 : read(fd, pw, cap - 1);
    if (fd >= 0) close(fd);
    while (n > 0 && (pw[n - 1] == '\n' || pw[n - 1] == '\r')) n--;
    if (n < 8 || n > 64 || memchr(pw, 0, (size_t)n)) return 0;
    pw[n] = 0;
    return (size_t)n;
}

static int wifi(int argc, char** argv) {
    const char* u = "wifi | wifi scan [IF] | wifi networks [IF] | wifi disconnect IF\n"
                    "       wifi connect IF SSID --password-file FILE | --open";
    const char* w = argc > 1 ? argv[1] : "";
    int scan = !strcmp(w, "scan"), open_net = argc == 5 && !strcmp(argv[4], "--open");
    if (load("wifi")) return 1;
    if (argc == 1) {
        for (char* l = g_text; *l; l = next_line(l))
            if (!strncmp(l, RADIO, sizeof(RADIO) - 1)) printf("%s: %s (%s)\n", field(l, 1), field(l, 2), field(l, 4));
        if (!radio(NULL)) puts("wifi: no supported radio detected (initial experimental driver: MT7601U)");
        return 0;
    }
    char* r = radio(argc > 2 ? argv[2] : NULL);
    char name[16];
    if (!r) return fail("radio not found; run wifi to list interfaces");
    snprintf(name, sizeof(name), "%s", field(r, 1));
    if ((scan || !strcmp(w, "networks")) && argc <= 3) {
        if (scan) {
            if (order("wifi", "scan %s", name)) return 1;
            wait_radio(name, 1);
        }
        int n = 0;
        for (char* l = g_text; *l; l = next_line(l)) {
            if (strncmp(l, "ap\t", 3) || strcmp(field(l, 1), name)) continue;
            char s[33];
            const char* h = field(l, 2);
            size_t k = 0;
            unsigned c;
            for (; k < 32 && sscanf(h + 2 * k, "%2x", &c) == 1; k++) s[k] = c >= 32 && c != 127 ? (char)c : '?';
            s[k] = 0;
            printf("%-32s  channel %s  %s dBm  %s\n", s, field(l, 3), field(l, 4), field(l, 5));
            n++;
        }
        if (!n) puts("wifi: no visible network found");
        return 0;
    }
    if (!strcmp(w, "disconnect") && argc == 3) return order("wifi", "disconnect %s", name);
    if (strcmp(w, "connect") || !(open_net || (argc == 6 && !strcmp(argv[4], "--password-file")))) return usage(u);
    char id[65], pw[80] = "", key[130] = "open";
    size_t len = strlen(argv[3]);
    if (!len || len > 32) return fail("a network's name has 1 to 32 characters");
    hex(id, argv[3], len);
    if (!open_net) {
        size_t n = password(argv[5], pw, sizeof(pw));
        if (!n) return fail("cannot read an 8-64 character password/PSK from that file");
        hex(key, pw, n);
        memset(pw, 0, sizeof(pw));
    }
    int bad = order("wifi", "connect %s %s %s", name, id, key);
    memset(key, 0, sizeof(key));
    if (bad) return bad;
    int s = wait_radio(name, 0);
    r = radio(name);
    printf("%s: %s\n", name, r ? field(r, 4) : "gone");
    if (s == STATE_UP) puts("Wi-Fi link ready; ifconfig priority wifi selects it over Ethernet.");
    return s != STATE_UP;
}

int main(int argc, char** argv) {
    me = strrchr(argv[0], '/');
    me = me ? me + 1 : argv[0];
    g_argc = argc;
    g_argv = argv;
    if (argc > 1 && !strcmp(argv[1], "--help")) { execl("/bin/help", "help", me, (char*)NULL); perror("/bin/help"); return 1; }
    if (!strcmp(me, "ifconfig")) return ifconfig(argc, argv);
    if (!strcmp(me, "dhcp")) return dhcp(argc);
    if (!strcmp(me, "ipv6")) return ipv6(argc, argv, 0);
    if (!strcmp(me, "toggle6")) return ipv6(argc, argv, 1);
    if (!strcmp(me, "firewall")) return firewall(argc, argv);
    if (!strcmp(me, "wifi")) return wifi(argc, argv);
    fprintf(stderr, "netconf: ifconfig, dhcp, ipv6, toggle6, firewall, wifi\n");
    return 2;
}

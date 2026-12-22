/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ifconfig, dhcp, ipv6, toggle6 and firewall: the network's settings, read
 * from /proc/net/interfaces, ipv6 and firewall, and changed by writing an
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
    if (r < 0 && e == ENOSPC) return fail("too many ports allowed");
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
    if (order("interfaces", "dhcp")) return 1;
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

static int firewall(int argc, char** argv) {
    const char* u = "firewall [on|off] | allow|deny tcp|udp PORT | ping on|off | log";
    const char* c = argc > 1 ? argv[1] : "status";
    int log = !strcmp(c, "log") && argc == 2, bad = 0;
    if ((!strcmp(c, "on") || !strcmp(c, "off")) && argc == 2) bad = order("firewall", "%s", c);
    else if (!strcmp(c, "ping") && argc == 3 && (!strcmp(argv[2], "on") || !strcmp(argv[2], "off"))) bad = order("firewall", "ping %s", argv[2]);
    else if ((!strcmp(c, "allow") || !strcmp(c, "deny")) && argc == 4 && (!strcmp(argv[2], "tcp") || !strcmp(argv[2], "udp"))) {
        char* end;
        long port = strtol(argv[3], &end, 10);
        if (*end || port < 1 || port > 65535) return usage(u);
        bad = order("firewall", "%s %s %ld", c, argv[2], port);
    } else if (!log && (strcmp(c, "status") || argc > 2)) return usage(u);
    if (bad || load("firewall")) return 1;
    int n = 0;
    for (char* l = g_text; *l;) {
        size_t k = strcspn(l, "\n");
        if ((strncmp(l, "blocked: ", 9) == 0) == log) { printf("%.*s\n", (int)k, l); n++; }
        l += k + (l[k] != 0);
    }
    if (!n) puts("Nothing blocked yet.");
    return 0;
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
    fprintf(stderr, "netconf: ifconfig, dhcp, ipv6, toggle6, firewall\n");
    return 2;
}

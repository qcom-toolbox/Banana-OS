/* SPDX-License-Identifier: GPL-3.0-or-later */
/* netstat, arp, route, nslookup and host, from /proc/net (as Linux has it)
 * and the C library's name lookup. The kernel printed these itself before.
 *   netstat [-t] [-u] [-l]    connections and ports (-l: those listening)
 *   netstat -r, route         the routes;  netstat -i   the network cards
 *   arp                       the neighbours' hardware addresses
 *   nslookup [-6] NAME, host NAME */
#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static FILE* net_file(const char* name) {
    char p[40];
    snprintf(p, sizeof(p), "/proc/net/%s", name);
    FILE* f = fopen(p, "r");
    if (!f) perror(p);
    return f;
}

/* "0100007F:0016" (or 32 digits) as an address; *port_out its port */
static void address(const char* s, char* out, size_t cap, unsigned* port_out) {
    const char* c = strchr(s, ':');
    unsigned port = c ? (unsigned)strtoul(c + 1, NULL, 16) : 0;
    char ip[INET6_ADDRSTRLEN] = "?", ps[8];
    uint32_t w[4] = { 0 };
    int n = c && c - s == 32 ? 4 : 1;
    for (int i = 0; i < n; i++) { char h[9]; snprintf(h, sizeof(h), "%.8s", s + i * 8); w[i] = (uint32_t)strtoul(h, NULL, 16); }
    inet_ntop(n == 4 ? AF_INET6 : AF_INET, w, ip, sizeof(ip));
    if (port) snprintf(ps, sizeof(ps), "%u", port); else strcpy(ps, "*");
    snprintf(out, cap, n == 4 ? "[%s]:%s" : "%s:%s", ip, ps);
    if (port_out) *port_out = port;
}

static int sockets(const char* proto, int listening, int* any) {
    static const char* const ST[] = { "", "ESTABLISHED", "SYN_SENT", "SYN_RECV", "FIN_WAIT1", "FIN_WAIT2", "TIME_WAIT", "CLOSE",
                                      "CLOSE_WAIT", "LAST_ACK", "LISTEN", "CLOSING" };
    char b[256], l[64], r[64], ls[64], rs[64];
    unsigned st, tx, rx;
    int udp = !strncmp(proto, "udp", 3);
    FILE* f = net_file(proto);
    if (!f) return 1;
    if (!fgets(b, sizeof(b), f)) b[0] = 0;
    while (fgets(b, sizeof(b), f)) {
        if (sscanf(b, "%*d: %63s %63s %x %x:%x", l, r, &st, &tx, &rx) != 5) continue;
        if (listening && !udp && st != 10) continue;
        address(l, ls, sizeof(ls), NULL);
        address(r, rs, sizeof(rs), NULL);
        if (!(*any)++) printf("Proto Recv-Q Send-Q Local Address          Foreign Address        State\n");
        printf("%-5s %6u %6u %-22s %-22s %s\n", proto, rx, tx, ls, rs, udp ? "" : st < 12 ? ST[st] : "?");
    }
    fclose(f);
    return 0;
}

static const char* v4(unsigned hex, char* out) {
    struct in_addr a = { .s_addr = hex };
    return inet_ntop(AF_INET, &a, out, INET_ADDRSTRLEN);
}

static int routes(void) {
    char b[256], dev[16], d[20], g[20], m[20];
    unsigned dst, gw, fl, mask;
    FILE* f = net_file("route");
    if (!f) return 1;
    printf("Destination     Gateway         Genmask         Flags Iface\n");
    if (!fgets(b, sizeof(b), f)) b[0] = 0;
    while (fgets(b, sizeof(b), f))
        if (sscanf(b, "%15s %x %x %x %*d %*d %*d %x", dev, &dst, &gw, &fl, &mask) == 5)
            printf("%-15s %-15s %-15s %-5s %s\n", v4(dst, d), v4(gw, g), v4(mask, m), fl & 2 ? "UG" : "U", dev);
    fclose(f);
    return 0;
}

static int cards(void) {
    char b[300], dev[16];
    unsigned long long rb, rp, re, rd, tb, tp, te, td;
    FILE* f = net_file("dev");
    if (!f) return 1;
    printf("Iface       RX-OK RX-ERR RX-DRP    RX-bytes      TX-OK TX-ERR    TX-bytes\n");
    while (fgets(b, sizeof(b), f)) {
        char* c = strchr(b, ':');
        if (!c) continue;
        *c = ' ';
        if (sscanf(b, "%15s %llu %llu %llu %llu %*u %*u %*u %*u %llu %llu %llu %llu", dev, &rb, &rp, &re, &rd, &tb, &tp, &te, &td) == 9)
            printf("%-8s %8llu %6llu %6llu %11llu   %8llu %6llu %11llu\n", dev, rp, re, rd, rb, tp, te, tb);
    }
    fclose(f);
    return 0;
}

static int netstat(int argc, char** argv) {
    int t = 0, u = 0, l = 0, any = 0, rc = 0;
    for (int i = 1; i < argc; i++) {
        const char* o = argv[i];
        if (*o != '-' || !o[1]) goto usage;
        while (*++o) switch (*o) {
            case 't': t = 1; break;
            case 'u': u = 1; break;
            case 'l': l = 1; break;
            case 'a': case 'n': break;                  /* (all, as numbers: always) */
            case 'r': return routes();
            case 'i': return cards();
            default: goto usage;
        }
    }
    if (!t && !u) t = u = 1;
    if (t) rc |= sockets("tcp", l, &any) | sockets("tcp6", l, &any);
    if (u) rc |= sockets("udp", l, &any);
    if (!any && !rc) puts("(no connections)");
    return rc;
usage:
    fprintf(stderr, "usage: netstat [-t] [-u] [-l] | netstat -r | netstat -i\n");
    return 2;
}

static int arp(void) {
    char b[256], ip[48], mac[24], dev[16];
    unsigned fl;
    int n = 0;
    FILE* f = net_file("arp");
    if (!f) return 1;
    if (!fgets(b, sizeof(b), f)) b[0] = 0;
    while (fgets(b, sizeof(b), f)) {
        if (sscanf(b, "%47s %*s %x %23s %*s %15s", ip, &fl, mac, dev) != 4) continue;
        if (!n++) printf("Address          HWaddress          Iface\n");
        printf("%-16s %-18s %s\n", ip, fl & 2 ? mac : "(incomplete)", dev);
    }
    fclose(f);
    if (!n) puts("(empty)");
    return 0;
}

static int lookup(const char* me, int argc, char** argv) {
    int six = argc > 2 && !strcmp(argv[1], "-6"), n = 0;
    if (argc != 2 + six || argv[1 + six][0] == '-') { fprintf(stderr, "usage: %s [-6] NAME\n", me); return 2; }
    const char* name = argv[1 + six];
    struct addrinfo h = { .ai_family = six ? AF_INET6 : AF_INET, .ai_socktype = SOCK_STREAM }, *r = NULL;
    int full = strcmp(me, "host") != 0;
    if (full) {                                         /* the server asked: Linux's /proc/net/pnp */
        char b[80], s[48];
        FILE* f = net_file("pnp");
        while (f && fgets(b, sizeof(b), f)) if (sscanf(b, "nameserver %47s", s) == 1) printf("Server:  %s\n", s);
        if (f) fclose(f);
    }
    int e = getaddrinfo(name, NULL, &h, &r);
    if (e) { fflush(stdout); fprintf(stderr, "%s: %s: %s\n", me, name, gai_strerror(e)); return 1; }
    if (full) printf("Name:    %s\n", name);
    for (struct addrinfo* a = r; a; a = a->ai_next) {
        char ip[INET6_ADDRSTRLEN];
        const void* p = a->ai_family == AF_INET6 ? (const void*)&((struct sockaddr_in6*)(void*)a->ai_addr)->sin6_addr
                                                 : (const void*)&((struct sockaddr_in*)(void*)a->ai_addr)->sin_addr;
        if (a->ai_family != h.ai_family || !inet_ntop(a->ai_family, p, ip, sizeof(ip))) continue;
        n++;
        if (full) printf(six ? "AAAA:    %s\n" : "Address: %s\n", ip);
        else printf(six ? "%s has IPv6 address %s\n" : "%s has address %s\n", name, ip);
    }
    freeaddrinfo(r);
    return !n;
}

int main(int argc, char** argv) {
    const char* me = strrchr(argv[0], '/');
    me = me ? me + 1 : argv[0];
    if (argc > 1 && !strcmp(argv[1], "--help")) { execl("/bin/help", "help", me, (char*)NULL); perror("/bin/help"); return 1; }
    if (!strcmp(me, "netstat")) return netstat(argc, argv);
    if (!strcmp(me, "route")) return routes();
    if (!strcmp(me, "arp")) return arp();
    if (!strcmp(me, "nslookup") || !strcmp(me, "host")) return lookup(me, argc, argv);
    fprintf(stderr, "nettools: netstat, route, arp, nslookup, host\n");
    return 2;
}

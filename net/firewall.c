/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "firewall.h"
#include "tcp.h"
#include "netlock.h"
#include "kstring.h"
#include "kheap.h"
#include "timer.h"
#include "serial.h"
#include "settings.h"
#include "app.h"
#include "fs.h"

/*
 * What is followed, so that the rules are asked once for each connection:
 *  - TCP: the TCP layer knows its connections (tcp_known). A segment of none
 *    of them that does not open one is dropped without an answer: a closed
 *    port and one behind the firewall look the same from outside.
 *  - UDP: a table of flows (address, port, our port), kept 3 minutes after the
 *    last datagram. What is sent to a group or to everybody is answered by
 *    addresses not known before: those may answer that port for 30 seconds.
 *  - ICMP: only echo requests are looked at. Errors, replies and what IPv6
 *    needs to work at all (neighbors, routers) pass.
 * Loopback and this computer's own addresses never come here. DHCP always
 * passes, for without an address there is nothing to protect.
 *
 * Programs are told apart by the file that runs, which they cannot change (a
 * name they could). A rule that lets one out by its name means the installed
 * one: a file of that name in somebody's home folder is not it.
 */

#define CONF "/etc/firewall.conf"
#define HEADER "# Banana OS: the firewall, an order a line, the first rule that fits decides.\n" \
               "# `firewall` shows and changes it; changed by hand: `doas firewall reload`\n"

enum { DENY, ALLOW, LIMIT };
static const char* const ACT[3] = { "deny", "allow", "limit" };

typedef struct {
    uint8_t  act, out, proto;
    uint8_t  addr;                 /* 0: any address, 4 or 6 */
    uint8_t  bits;                 /* of `ip`, IPv4 as ::ffff:a.b.c.d */
    ip6_t    ip;
    uint16_t lo, hi;               /* our port (in) or theirs (out); 0: any */
    char     app[56];              /* out: a program's name or path */
    uint32_t hits;
} rule_t;

static rule_t   g_rules[FW_RULES];
static int      g_nrules;
static int      g_on, g_ping, g_in_allow, g_out_allow = 1;
static uint32_t g_blocked, g_strays;

/* ── addresses: all as IPv6 ones ── */

static ip6_t addr_of(ip4_t ip4, const ip6_t* ip6) {
    if (ip6) return *ip6;
    ip6_t a;
    memset(&a, 0, sizeof(a));
    a.b[10] = a.b[11] = 0xFF;
    wr32(a.b + 12, ip4);
    return a;
}

static int is_v4(const ip6_t* a) {
    for (int i = 0; i < 10; i++) if (a->b[i]) return 0;
    return a->b[10] == 0xFF && a->b[11] == 0xFF;
}

static int same_net(const ip6_t* a, const ip6_t* b, int bits) {
    int n = bits / 8, r = bits % 8;
    if (memcmp(a->b, b->b, (size_t)n)) return 0;
    return !r || !((a->b[n] ^ b->b[n]) & (uint8_t)(0xFF00 >> r));
}

static void addr_text(const ip6_t* a, char* out, int cap) {
    if (is_v4(a)) {
        char t[16];
        ip4_to_str(rd32(a->b + 12), t);
        kstrlcpy(out, t, (size_t)cap);
    } else ip6_format(a, out, cap);
}

/* ── what was refused ── */

#define LOG_N 32
static struct {
    uint32_t ms, times;
    ip6_t    ip;
    uint16_t port;
    uint8_t  proto, out, rule;     /* rule: its number then, 0: the default */
    char     app[24];
} g_log[LOG_N];
static int g_log_at, g_log_n;

static void refused(int out, const ip6_t* ip, int proto, uint16_t port, int rule, const char* app) {
    g_blocked++;
    for (int i = 0; i < g_log_n; i++)
        if (g_log[i].out == out && g_log[i].proto == proto && g_log[i].port == port && !memcmp(&g_log[i].ip, ip, 16) && !strncmp(g_log[i].app, app, sizeof(g_log[i].app) - 1)) {
            g_log[i].times++;
            g_log[i].rule = (uint8_t)rule;
            g_log[i].ms = timer_ms();
            return;
        }
    int k = g_log_at;
    g_log_at = (g_log_at + 1) % LOG_N;
    if (g_log_n < LOG_N) g_log_n++;
    g_log[k].ms = timer_ms();
    g_log[k].times = 1;
    g_log[k].ip = *ip;
    g_log[k].port = port;
    g_log[k].proto = (uint8_t)proto;
    g_log[k].out = (uint8_t)out;
    g_log[k].rule = (uint8_t)rule;
    kstrlcpy(g_log[k].app, app, sizeof(g_log[k].app));
}

/* ── UDP flows ── */

#define FLOW_SETS 64
#define FLOW_WAYS 4
#define FLOW_MS   (3u * 60u * 1000u)
#define GROUP_MS  (30u * 1000u)
typedef struct { ip6_t ip; uint16_t rport, lport; uint32_t ms; uint8_t used, group; } flow_t;
/* [0]: began here; [1]: began outside and let in by a rule (what we answer passes the
 * rules for what goes out). Apart, so that outsiders cannot push ours out of the table */
static flow_t g_flows[2][FLOW_SETS][FLOW_WAYS];

static flow_t* flow_set(int side, uint16_t lport) { return g_flows[side][(lport ^ (lport >> 6)) % FLOW_SETS]; }

static int flow_live(const flow_t* f, uint32_t now) { return f->used && now - f->ms < (f->group ? GROUP_MS : FLOW_MS); }

static int flow_find(int side, const ip6_t* ip, uint16_t rport, uint16_t lport) {
    flow_t* s = flow_set(side, lport);
    uint32_t now = timer_ms();
    for (int i = 0; i < FLOW_WAYS; i++)
        if (s[i].lport == lport && flow_live(&s[i], now) && (s[i].group || (s[i].rport == rport && !memcmp(&s[i].ip, ip, 16)))) {
            if (!s[i].group) s[i].ms = now;
            return 1;
        }
    return 0;
}

static void flow_add(int side, const ip6_t* ip, uint16_t rport, uint16_t lport, int group) {
    flow_t* s = flow_set(side, lport);
    uint32_t now = timer_ms();
    int k = 0;
    for (int i = 0; i < FLOW_WAYS; i++) {
        if (s[i].used && s[i].lport == lport && s[i].group == group && (group || (s[i].rport == rport && !memcmp(&s[i].ip, ip, 16)))) { k = i; break; }
        if (!flow_live(&s[k], now)) continue;
        if (!flow_live(&s[i], now) || now - s[i].ms > now - s[k].ms) k = i;
    }
    s[k].ip = *ip;
    s[k].rport = rport;
    s[k].lport = lport;
    s[k].ms = now;
    s[k].group = (uint8_t)group;
    s[k].used = 1;
}

static int is_group(const ip6_t* a) {
    if (!is_v4(a)) return a->b[0] == 0xFF;
    ip4_t ip = rd32(a->b + 12);
    netif_t* nif = net_if();
    return ip == IP4_BROADCAST || (ip >> 28) == 0xE || (nif->netmask && ip == ((nif->ip & nif->netmask) | ~nif->netmask));
}

/* ── limit: six new connections in 30 seconds from one address (IPv6: a /64) ── */

#define LIMIT_N  6
#define LIMIT_MS 30000u
static struct { ip6_t ip; uint32_t ms; int n; } g_tries[64];

static int too_often(const ip6_t* from) {
    ip6_t a = *from;
    if (!is_v4(&a)) memset(a.b + 8, 0, 8);
    uint32_t now = timer_ms();
    int k = 0;
    for (int i = 0; i < 64; i++) {
        if (g_tries[i].n && !memcmp(&g_tries[i].ip, &a, 16)) { k = i; break; }
        if (!g_tries[k].n) continue;
        if (!g_tries[i].n || now - g_tries[i].ms > now - g_tries[k].ms) k = i;
    }
    if (!g_tries[k].n || memcmp(&g_tries[k].ip, &a, 16) || now - g_tries[k].ms >= LIMIT_MS) {
        g_tries[k].ip = a;
        g_tries[k].ms = now;
        g_tries[k].n = 0;
    }
    if (g_tries[k].n >= LIMIT_N) { g_tries[k].ms = now; return 1; }     /* (it has to stay away for the 30 seconds) */
    g_tries[k].n++;
    return 0;
}

/* ── the rules ── */

static int is_program(const rule_t* r, const char* exe) {
    if (!exe[0]) return 0;
    if (r->app[0] == '/') return !strcmp(r->app, exe);
    int apps = !strncmp(exe, "/apps/", 6);
    if (r->act != DENY && !apps && strncmp(exe, "/bin/", 5) && strncmp(exe, "/usr/", 5) && strncmp(exe, "/system/", 8)) return 0;
    const char* base = strrchr(exe, '/');
    if (!strcmp(r->app, base ? base + 1 : exe)) return 1;
    size_t n = strlen(r->app);
    return apps && !strncmp(exe + 6, r->app, n) && exe[6 + n] == '/';
}

/* what the rules say: 1 it may pass, *which: the rule's number (0: the default) */
static int ask(int out, const ip6_t* ip, int proto, uint16_t port, const char* exe, int* which) {
    for (int i = 0; i < g_nrules; i++) {
        rule_t* r = &g_rules[i];
        if (r->out != out || (r->proto && r->proto != proto)) continue;
        if (r->lo && (proto == FW_PING || port < r->lo || port > r->hi)) continue;
        if (r->addr && (is_v4(ip) != (r->addr == 4) || !same_net(ip, &r->ip, r->bits))) continue;
        if (r->app[0] && !is_program(r, exe)) continue;
        r->hits++;
        *which = i + 1;
        return r->act == ALLOW || (r->act == LIMIT && !too_often(ip));
    }
    *which = 0;
    return out ? g_out_allow : proto == FW_PING ? g_ping || g_in_allow : g_in_allow;
}

int fw_in(ip4_t ip4, const ip6_t* ip6, int proto, uint16_t sport, uint16_t dport, int opens) {
    if (!g_on) return 1;
    NET_GUARD;
    ip6_t from = addr_of(ip4, ip6);
    int which;
    if (proto == FW_TCP) {
        if (tcp_known(ip4, ip6, sport, dport)) return 1;
        if (ask(0, &from, proto, dport, "", &which)) return 1;       /* (a stray one to an open port is answered, with a reset) */
        if (!opens) { g_strays++; return 0; }
    } else if (proto == FW_UDP) {
        if (dport == 68 && sport == 67) return 1;
        if (flow_find(0, &from, sport, dport)) return 1;
        if (ask(0, &from, proto, dport, "", &which)) { flow_add(1, &from, sport, dport, 0); return 1; }
    } else if (ask(0, &from, proto, 0, "", &which)) return 1;
    refused(0, &from, proto, dport, which, "");
    return 0;
}

int fw_out(ip4_t ip4, const ip6_t* ip6, int proto, uint16_t sport, uint16_t dport) {
    if (!g_on) return 1;
    if (ip6 ? ipv6_is_ours(ip6) : (ip4 >> 24) == 127 || (net_if()->configured && ip4 == net_if()->ip)) return 1;
    NET_GUARD;
    ip6_t to = addr_of(ip4, ip6);
    if (proto == FW_UDP && ((sport == 68 && dport == 67) || flow_find(1, &to, dport, sport))) return 1;
    char exe[128];
    exe[0] = 0;
    app_cur_exe(exe, sizeof(exe));
    int which;
    if (!ask(1, &to, proto, dport, exe, &which)) {
        char* name = strrchr(exe, '/');
        name = name ? name + 1 : exe;
        if (!strncmp(exe, "/apps/", 6)) {                       /* (/apps/curl/bin/curl: curl) */
            name = exe + 6;
            char* e = strchr(name, '/');
            if (e) *e = 0;
        }
        refused(1, &to, proto, dport, which, name);
        return 0;
    }
    if (proto == FW_UDP) flow_add(0, &to, dport, sport, is_group(&to));
    return 1;
}

/* ── orders ── */

static int word(const char** s, char* out, int cap) {
    const char* p = *s;
    while (*p == ' ' || *p == '\t') p++;
    int n = 0;
    while (*p && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n') {
        if (n >= cap - 1) return -1;
        out[n++] = *p++;
    }
    out[n] = 0;
    *s = p;
    return n;
}

static int on_off(const char* s) { return !strcmp(s, "on") ? 1 : !strcmp(s, "off") ? 0 : -1; }
static int act_of(const char* s) { for (int i = 0; i < 3; i++) if (!strcmp(s, ACT[i])) return i; return -1; }

static int number(const char* s, uint32_t max, uint32_t* v) {
    int n = k_parse_u32(s, v);
    return n && n <= 5 && !s[n] && *v <= max;
}

static int parse_addr(char* s, rule_t* r) {
    char* slash = strchr(s, '/');
    uint32_t bits = 0;
    if (slash) *slash = 0;
    ip4_t v4;
    if (str_to_ip4(s, &v4)) {
        if (slash && !number(slash + 1, 32, &bits)) return 0;
        r->ip = addr_of(v4, NULL);
        r->addr = 4;
        r->bits = (uint8_t)(96 + (slash ? bits : 32));
    } else if (ip6_parse(s, &r->ip) && !is_v4(&r->ip)) {
        if (slash && !number(slash + 1, 128, &bits)) return 0;
        r->addr = 6;
        r->bits = (uint8_t)(slash ? bits : 128);
    } else return 0;
    for (int i = 0; i < 16; i++) {                     /* (192.168.1.7/24 is 192.168.1.0/24) */
        int left = r->bits - i * 8;
        if (left < 8) r->ip.b[i] &= left <= 0 ? 0 : (uint8_t)(0xFF00 >> left);
    }
    return 1;
}

/* a rule from its words; `act` was read already */
static int parse_rule(int act, const char* s, rule_t* r) {
    char w[64];
    int dir = -1, side = -1, n;
    memset(r, 0, sizeof(*r));
    r->act = (uint8_t)act;
    while ((n = word(&s, w, sizeof(w))) > 0) {
        if (!strcmp(w, "in") || !strcmp(w, "out")) {
            if (dir >= 0) return 0;
            dir = w[0] == 'o';
        } else if (!strcmp(w, "tcp") || !strcmp(w, "udp") || !strcmp(w, "ping")) {
            if (r->proto) return 0;
            r->proto = w[0] == 't' ? FW_TCP : w[0] == 'u' ? FW_UDP : FW_PING;
        } else if (!strcmp(w, "from") || !strcmp(w, "to")) {
            if (r->addr || side >= 0) return 0;
            side = w[0] == 't';
            if (word(&s, w, sizeof(w)) <= 0) return 0;
            if (!strcmp(w, "any")) continue;
            if (!parse_addr(w, r)) return 0;
        } else if (!strcmp(w, "app")) {
            if (r->app[0] || (side == 0)) return 0;
            side = 1;
            if (word(&s, r->app, sizeof(r->app)) <= 0) return 0;
            if (r->app[0] != '/' && strchr(r->app, '/')) return 0;
        } else {
            char* dash = strchr(w, '-');
            uint32_t lo, hi;
            if (r->lo) return 0;
            if (dash) *dash = 0;
            if (!number(w, 65535, &lo) || !lo) return 0;
            hi = lo;
            if (dash && (!number(dash + 1, 65535, &hi) || hi < lo)) return 0;
            r->lo = (uint16_t)lo;
            r->hi = (uint16_t)hi;
        }
    }
    if (n < 0) return 0;
    if (dir < 0) dir = side == 1;
    if (side >= 0 && side != dir) return 0;            /* (from: in; to, app: out) */
    r->out = (uint8_t)dir;
    if (r->lo && r->proto == FW_PING) return 0;
    if (act == LIMIT && (dir || r->proto != FW_TCP)) return 0;
    return r->proto || r->lo || r->addr || r->app[0];  /* (everything: that is `default`) */
}

static int same_match(const rule_t* a, const rule_t* b) {
    return a->out == b->out && a->proto == b->proto && a->addr == b->addr && a->bits == b->bits && !memcmp(&a->ip, &b->ip, 16) &&
           a->lo == b->lo && a->hi == b->hi && !strcmp(a->app, b->app);
}

static void rule_text(const rule_t* r, char* out, int cap) {
    int o = ksnprintf(out, (size_t)cap, "%s %s", ACT[r->act], r->out ? "out" : "in");
    if (r->proto) o += ksnprintf(out + o, (size_t)(cap - o), " %s", r->proto == FW_TCP ? "tcp" : r->proto == FW_UDP ? "udp" : "ping");
    if (r->lo) o += ksnprintf(out + o, (size_t)(cap - o), r->hi != r->lo ? " %u-%u" : " %u", r->lo, r->hi);
    if (r->addr) {
        char a[48];
        addr_text(&r->ip, a, sizeof(a));
        int bits = r->addr == 4 ? r->bits - 96 : r->bits;
        o += ksnprintf(out + o, (size_t)(cap - o), bits == (r->addr == 4 ? 32 : 128) ? " %s %s" : " %s %s/%d", r->out ? "to" : "from", a, bits);
    }
    if (r->app[0]) ksnprintf(out + o, (size_t)(cap - o), " app %s", r->app);
}

static void drop_rule(int i) {
    memmove(&g_rules[i], &g_rules[i + 1], (size_t)(g_nrules - i - 1) * sizeof(rule_t));
    g_nrules--;
}

static void forget_all(void) {
    g_on = g_ping = g_in_allow = g_nrules = 0;
    g_out_allow = 1;
}

/* one order, but reload; what is saved is written by the caller */
static int apply(const char* s) {
    char w[16], x[16], y[16];
    int n = word(&s, w, sizeof(w)), act;
    if (n <= 0) return -22;
    if (on_off(w) >= 0 || !strcmp(w, "reset") || !strcmp(w, "ping") || !strcmp(w, "default")) {
        const char* rest = s;
        if (on_off(w) >= 0) { if (word(&rest, x, sizeof(x))) return -22; g_on = on_off(w); return 0; }
        if (!strcmp(w, "reset")) { if (word(&rest, x, sizeof(x))) return -22; forget_all(); return 0; }
        if (word(&s, x, sizeof(x)) <= 0) return -22;
        if (!strcmp(w, "ping")) {
            if (on_off(x) < 0 || word(&s, y, sizeof(y))) return -22;
            g_ping = on_off(x);
            return 0;
        }
        if (word(&s, y, sizeof(y)) <= 0 || word(&s, w, sizeof(w))) return -22;
        int may = !strcmp(y, "allow") ? 1 : !strcmp(y, "deny") ? 0 : -1;
        if (may < 0 || (strcmp(x, "in") && strcmp(x, "out"))) return -22;
        if (x[0] == 'i') g_in_allow = may; else g_out_allow = may;
        return 0;
    }
    uint32_t at = 0;
    int del = !strcmp(w, "delete");
    if (del || !strcmp(w, "insert")) {
        if (word(&s, w, sizeof(w)) <= 0) return -22;
        if (number(w, FW_RULES, &at)) {
            if (!at) return -22;
            n = word(&s, w, sizeof(w));
            if (del) {
                if (n) return -22;
                if ((int)at > g_nrules) return -2;
                drop_rule((int)at - 1);
                return 0;
            }
        } else if (!del) return -22;
    }
    if ((act = act_of(w)) < 0) return -22;
    rule_t r;
    if (!parse_rule(act, s, &r)) return -22;
    int there = -1;
    for (int i = 0; i < g_nrules; i++) if (same_match(&g_rules[i], &r)) there = i;
    if (del) {
        if (there < 0 || g_rules[there].act != act) return -2;
        drop_rule(there);
        return 0;
    }
    if (there >= 0 && !at) { g_rules[there].act = (uint8_t)act; g_rules[there].hits = 0; return 0; }   /* (its place is kept) */
    if (there >= 0) drop_rule(there);
    if (g_nrules >= FW_RULES) return -28;
    int k = at && (int)at <= g_nrules ? (int)at - 1 : g_nrules;
    memmove(&g_rules[k + 1], &g_rules[k], (size_t)(g_nrules - k) * sizeof(rule_t));
    g_rules[k] = r;
    g_nrules++;
    return 0;
}

#define TEXT_CAP (sizeof(HEADER) + 128 + FW_RULES * 160)

/* the file's text, or 0 */
static int save(void) {
    char* t = (char*)kmalloc(TEXT_CAP);
    if (!t) return 0;
    {
        NET_GUARD;
        kstrlcpy(t, HEADER, TEXT_CAP);
        size_t o = strlen(t);
        o += (size_t)ksnprintf(t + o, TEXT_CAP - o, "%s\nping %s\ndefault in %s\ndefault out %s\n", g_on ? "on" : "off", g_ping ? "on" : "off",
                               g_in_allow ? "allow" : "deny", g_out_allow ? "allow" : "deny");
        for (int i = 0; i < g_nrules; i++) {
            rule_text(&g_rules[i], t + o, (int)(TEXT_CAP - o) - 1);
            o = strlen(t);
            t[o++] = '\n';
            t[o] = 0;
        }
    }
    int ok = fs_write_path_sys(CONF, t, (uint32_t)strlen(t)) >= 0;
    kfree(t);
    return ok;
}

/* the saved orders; 1: there was a file */
static int load(void) {
    int f = fs_find_file(CONF);
    if (f < 0) return 0;
    fs_pin(f);
    fs_file_t* file = fs_get_file(f);
    if (!file || !file->used || !file->loaded || !file->content) { fs_unpin(f); return 0; }
    size_t len = strlen(file->content);
    char* t = (char*)kmalloc(len + 1);
    if (t) memcpy(t, file->content, len + 1);
    fs_unpin(f);
    if (!t) return 0;
    {
        NET_GUARD;
        forget_all();
        memset(g_flows, 0, sizeof(g_flows));
        int no = 1;
        for (char* l = t; l && *l; no++) {
            char* e = strchr(l, '\n');
            if (e) *e = 0;
            const char* s = l;
            while (*s == ' ' || *s == '\t' || *s == '\r') s++;
            if (*s && *s != '#' && apply(s)) klog("firewall: line %d of " CONF " is left out: %s\n", no, s);
            l = e ? e + 1 : NULL;
        }
    }
    kfree(t);
    return 1;
}

/* as it was saved until build-612: "firewall", "fw.ping", and ports in "fw.tcp", "fw.udp" */
static void load_old(void) {
    char v[200], o[32];
    NET_GUARD;
    g_on = settings_get("firewall", v, sizeof(v)) > 0 && !strcmp(v, "on");
    g_ping = settings_get("fw.ping", v, sizeof(v)) > 0 && !strcmp(v, "on");
    for (int k = 0; k < 2; k++) {
        if (settings_get(k ? "fw.udp" : "fw.tcp", v, sizeof(v)) <= 0) continue;
        uint32_t p;
        for (const char* s = v; *s;) {
            int d = k_parse_u32(s, &p);
            if (!d) break;
            ksnprintf(o, sizeof(o), "allow in %s %u", k ? "udp" : "tcp", p);
            apply(o);
            s += d;
            if (*s == ',') s++;
        }
    }
}

void fw_boot(void) {
    if (!load()) load_old();
    if (g_on) klog("firewall: on, %d rule%s\n", g_nrules, g_nrules == 1 ? "" : "s");
}

int fw_enabled(void) { return g_on; }
void fw_enable(int on) { fw_order(on ? "on" : "off"); }
uint32_t fw_blocked_count(void) { return g_blocked; }

int fw_order(const char* order) {
    char w[16];
    const char* s = order;
    if (word(&s, w, sizeof(w)) > 0 && !strcmp(w, "reload")) return word(&s, w, sizeof(w)) ? -22 : load() ? 0 : -2;
    int was, rc;
    {
        NET_GUARD;
        was = g_on;
        rc = apply(order);
        if (!rc) memset(g_flows, 0, sizeof(g_flows));      /* (what was let through is asked again) */
    }
    if (rc) return rc;
    if (was != g_on) klog("firewall: %s\n", g_on ? "on" : "off");
    return save() ? 0 : -5;
}

/* a server's port: may anybody at all connect to it? */
int fw_tcp_open(uint16_t port) {
    if (!g_on) return 1;
    NET_GUARD;
    for (int i = 0; i < g_nrules; i++) {
        const rule_t* r = &g_rules[i];
        if (r->out || (r->proto && r->proto != FW_TCP) || (r->lo && (port < r->lo || port > r->hi))) continue;
        if (r->act != DENY) return 1;
        if (!r->addr) return 0;
    }
    return g_in_allow;
}

/* ── shown ── */

void fw_status(void (*line)(void* ctx, const char* text), void* ctx) {
    char l[220], t[176];
    NET_GUARD;
    line(ctx, g_on ? "Firewall: on" : "Firewall: off (firewall on turns it on)");
    ksnprintf(l, sizeof(l), "  new connections: in %s, out %s, but for the rules", g_in_allow ? "allowed" : "refused", g_out_allow ? "allowed" : "refused");
    line(ctx, l);
    ksnprintf(l, sizeof(l), "  ping from outside: %s", g_ping || g_in_allow ? "answered" : "not answered");
    line(ctx, l);
    for (int i = 0; i < g_nrules; i++) {
        rule_text(&g_rules[i], t, sizeof(t));
        if (g_rules[i].hits) ksnprintf(l, sizeof(l), "  rule %d: %s  (%u time%s)", i + 1, t, g_rules[i].hits, g_rules[i].hits == 1 ? "" : "s");
        else ksnprintf(l, sizeof(l), "  rule %d: %s", i + 1, t);
        line(ctx, l);
    }
    ksnprintf(l, sizeof(l), "  refused so far: %u, and %u stray packets", g_blocked, g_strays);
    line(ctx, l);
    uint32_t now = timer_ms();
    /* the newest first */
    uint32_t done = 0;
    for (int n = 0; n < g_log_n; n++) {
        int k = -1;
        for (int i = 0; i < g_log_n; i++)
            if (!(done & (1u << i)) && (k < 0 || now - g_log[i].ms < now - g_log[k].ms)) k = i;
        done |= 1u << k;
        char a[48], by[24] = "", port[16] = "";
        addr_text(&g_log[k].ip, a, sizeof(a));
        if (g_log[k].rule) ksnprintf(by, sizeof(by), ", rule %d", g_log[k].rule);
        if (g_log[k].proto != FW_PING) ksnprintf(port, sizeof(port), " port %u", g_log[k].port);
        ksnprintf(l, sizeof(l), "blocked: %s %s%s %s%s%s%s, %u time%s, %u s ago%s", g_log[k].out ? "out" : "in",
                  g_log[k].proto == FW_TCP ? "tcp" : g_log[k].proto == FW_UDP ? "udp" : "ping", port, g_log[k].out ? "to " : "from ", a,
                  g_log[k].app[0] ? " by " : "", g_log[k].app, g_log[k].times, g_log[k].times == 1 ? "" : "s", (now - g_log[k].ms) / 1000, by);
        line(ctx, l);
    }
}

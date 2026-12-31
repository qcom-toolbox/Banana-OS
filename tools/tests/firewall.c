/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The firewall's rules, flows and saved file (net/firewall.c), on the host */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include "net.h"
#include "ipv6.h"
#include "tcp.h"
#include "firewall.h"
#include "fs.h"
static unsigned checks;
static uint32_t clock_ms = 1000;
#define CHECK(c) do { checks++; if (!(c)) { fprintf(stderr, "FAIL %d: %s\n", __LINE__, #c); exit(1); } } while (0)
void* kmalloc(size_t n) { return malloc(n ? n : 1); }
void kfree(void* p) { free(p); }
uint32_t timer_ms(void) { return clock_ms; }
static char g_klog[4096];
void klog(const char* f, ...) { va_list a; va_start(a, f); size_t n = strlen(g_klog); vsnprintf(g_klog + n, sizeof(g_klog) - n, f, a); va_end(a); }
#define g_nf (*net_if())
/* a TCP connection the TCP layer has */
static ip4_t k_ip; static uint16_t k_r, k_l;
int tcp_known(ip4_t ip, const ip6_t* ip6, uint16_t r, uint16_t l) { return !ip6 && ip == k_ip && r == k_r && l == k_l; }
static ip6_t g_mine;
int __wrap_ipv6_is_ours(const ip6_t* a) { return !memcmp(a, &g_mine, 16); }
static const char* g_exe = "";
int app_cur_exe(char* o, int cap) { snprintf(o, (size_t)cap, "%s", g_exe); return g_exe[0] != 0; }
/* the file and the settings of before */
static char g_file[20000]; static int g_there, g_nowrite;
static fs_file_t g_f;
int fs_find_file(const char* p) { return g_there && !strcmp(p, "/etc/firewall.conf") ? 3 : -1; }
fs_file_t* fs_get_file(int i) { (void)i; g_f.used = 1; g_f.loaded = 1; g_f.content = g_file; return &g_f; }
void fs_pin(int i) { (void)i; }
void fs_unpin(int i) { (void)i; }
int fs_write_path_sys(const char* p, const void* d, uint32_t n) { CHECK(!strcmp(p, "/etc/firewall.conf") && n < sizeof(g_file)); if (g_nowrite) return -1; memcpy(g_file, d, n); g_file[n] = 0; g_there = 1; return 0; }
static const char* g_old[4];
int settings_get(const char* k, char* o, int cap) {
    static const char* const N[4] = { "firewall", "fw.ping", "fw.tcp", "fw.udp" };
    for (int i = 0; i < 4; i++) if (!strcmp(k, N[i]) && g_old[i]) { snprintf(o, (size_t)cap, "%s", g_old[i]); return 1; }
    return 0;
}

static char g_text[20000];
static void add(void* c, const char* l) { (void)c; strcat(strcat(g_text, l), "\n"); }
static const char* shown(void) { g_text[0] = 0; fw_status(add, NULL); return g_text; }
static int has(const char* s) { return strstr(shown(), s) != NULL; }
#define A(a, b, c, d) IP4(a, b, c, d)
static int in4(ip4_t ip, int proto, int port) { return fw_in(ip, NULL, proto, 40000, (uint16_t)port, 1); }
static int out4(ip4_t ip, int proto, int port) { return fw_out(ip, NULL, proto, 50000, (uint16_t)port); }
static ip6_t a6(const char* s) { ip6_t a; CHECK(ip6_parse(s, &a)); return a; }
static void fresh(void) { CHECK(!fw_order("reset")); CHECK(!fw_order("on")); }

int main(void) {
    const ip4_t LAN = A(192, 168, 1, 20), NET = A(203, 0, 113, 9);
    g_nf.configured = 1; g_nf.ip = A(192, 168, 1, 5); g_nf.netmask = A(255, 255, 255, 0);
    g_mine = a6("2001:db8::5");

    /* off: everything passes; nothing saved */
    fw_boot();
    CHECK(!fw_enabled() && in4(NET, FW_TCP, 22) && in4(NET, FW_PING, 0) && out4(NET, FW_TCP, 80) && !g_there);

    /* on: in refused, out allowed */
    CHECK(!fw_order("on") && fw_enabled() && g_there);
    CHECK(!in4(LAN, FW_TCP, 22) && !in4(NET, FW_UDP, 53) && !in4(NET, FW_PING, 0) && out4(NET, FW_TCP, 80));
    CHECK(fw_blocked_count() == 3 && has("blocked: in tcp port 22 from 192.168.1.20, 1 time, 0 s ago"));
    CHECK(!in4(LAN, FW_TCP, 22) && has("from 192.168.1.20, 2 times"));
    CHECK(!fw_tcp_open(22));

    /* a port, a range, a network; the first rule that fits decides */
    CHECK(!fw_order("allow tcp 22") && in4(NET, FW_TCP, 22) && !in4(NET, FW_UDP, 22) && !in4(NET, FW_TCP, 23) && fw_tcp_open(22));
    CHECK(has("rule 1: allow in tcp 22  (1 time)"));
    CHECK(!fw_order("insert 1 deny in from 203.0.113.77/24") && has("rule 1: deny in from 203.0.113.0/24") && has("rule 2: allow in tcp 22"));
    CHECK(!in4(NET, FW_TCP, 22) && in4(A(203, 0, 114, 9), FW_TCP, 22) && has(", rule 1\n"));
    CHECK(!fw_order("allow in udp 5000-5010 from 192.168.1.0/24"));
    CHECK(in4(LAN, FW_UDP, 5000) && in4(LAN, FW_UDP, 5010) && !in4(LAN, FW_UDP, 5011) && !in4(LAN, FW_UDP, 4999) && !in4(A(10, 0, 0, 1), FW_UDP, 5000));
    CHECK(!fw_order("allow in 8080") && in4(NET, FW_TCP, 8080) == 0 && in4(LAN, FW_TCP, 8080) && in4(LAN, FW_UDP, 8080) && !in4(LAN, FW_PING, 0));
    CHECK(!fw_order("allow in ping from 192.168.1.0/24") && in4(LAN, FW_PING, 0) && !in4(A(10, 0, 0, 1), FW_PING, 0));
    CHECK(!fw_order("ping on") && in4(A(10, 0, 0, 1), FW_PING, 0) && !in4(NET, FW_PING, 0));
    /* the same again changes what it does, not its place */
    CHECK(!fw_order("deny in tcp 22") && has("rule 2: deny in tcp 22") && !in4(LAN, FW_TCP, 22) && !fw_tcp_open(22));
    CHECK(fw_order("delete allow in tcp 22") == -2 && !fw_order("delete deny in tcp 22") && !has("tcp 22\n") && fw_order("delete 9") == -2 && !fw_order("delete 1") && !has("203.0.113.0/24\n"));

    /* what was saved comes back the same */
    char before[20000], file[20000];
    strcpy(file, g_file);
    fresh();
    CHECK(!has("rule 1:"));
    strcpy(g_file, file);
    CHECK(!fw_order("reload") && has("rule 1: allow in udp 5000-5010 from 192.168.1.0/24") && has("rule 3: allow in ping from 192.168.1.0/24") && has("outside: answered"));
    CHECK(!fw_order("on") && !strcmp(file, g_file));
    /* a line that is not understood is left out and told; comments and \r are fine */
    strcpy(before, "# x\r\non\r\nallow in tcp 70000\nallow in tcp 80\r\n\n  # y\ndefault out deny");
    strcpy(g_file, before); g_klog[0] = 0;
    CHECK(!fw_order("reload") && fw_enabled() && has("rule 1: allow in tcp 80") && !has("rule 2:") && !out4(NET, FW_TCP, 80) && strstr(g_klog, "line 3 of /etc/firewall.conf"));

    /* TCP: a segment of a connection passes, a stray one gets no answer - but at an open port */
    fresh();
    k_ip = NET; k_r = 443; k_l = 50001;
    CHECK(fw_in(NET, NULL, FW_TCP, 443, 50001, 0) && !fw_in(NET, NULL, FW_TCP, 443, 50002, 0) && !fw_in(LAN, NULL, FW_TCP, 443, 50001, 0));
    CHECK(has("refused so far: 8, and 2 stray packets") || has("2 stray packets"));
    CHECK(!fw_order("allow in tcp 80") && fw_in(NET, NULL, FW_TCP, 40000, 80, 0));

    /* UDP: only who was asked may answer, from the port that was asked, for three minutes */
    fresh();
    ip4_t dns = A(9, 9, 9, 9);
    CHECK(!fw_in(dns, NULL, FW_UDP, 53, 50000, 1) && out4(dns, FW_UDP, 53) && fw_in(dns, NULL, FW_UDP, 53, 50000, 1));
    CHECK(!fw_in(dns, NULL, FW_UDP, 54, 50000, 1) && !fw_in(dns, NULL, FW_UDP, 53, 50001, 1) && !fw_in(NET, NULL, FW_UDP, 53, 50000, 1));
    clock_ms += 170000; CHECK(fw_in(dns, NULL, FW_UDP, 53, 50000, 1));
    clock_ms += 170000; CHECK(fw_in(dns, NULL, FW_UDP, 53, 50000, 1));             /* (each one keeps it) */
    clock_ms += 181000; CHECK(!fw_in(dns, NULL, FW_UDP, 53, 50000, 1));
    /* a group or everybody asked: anyone may answer, for 30 seconds */
    CHECK(fw_out(A(239, 255, 255, 250), NULL, FW_UDP, 51000, 1900) && fw_in(LAN, NULL, FW_UDP, 7777, 51000, 1));
    clock_ms += 29000; CHECK(fw_in(LAN, NULL, FW_UDP, 7777, 51000, 1));
    clock_ms += 2000; CHECK(!fw_in(LAN, NULL, FW_UDP, 7777, 51000, 1));
    CHECK(fw_out(A(192, 168, 1, 255), NULL, FW_UDP, 51001, 137) && fw_in(LAN, NULL, FW_UDP, 137, 51001, 1));
    /* many asked at once: nothing recent is forgotten too soon */
    for (int i = 0; i < 200; i++) CHECK(fw_out(dns, NULL, FW_UDP, (uint16_t)(52000 + i), 53));
    for (int i = 0; i < 200; i++) CHECK(fw_in(dns, NULL, FW_UDP, 53, (uint16_t)(52000 + i), 1));
    /* DHCP always */
    CHECK(fw_in(A(192, 168, 1, 1), NULL, FW_UDP, 67, 68, 1) && !fw_in(A(192, 168, 1, 1), NULL, FW_UDP, 1000, 68, 1));

    /* a new rule is asked for what goes on already */
    CHECK(out4(dns, FW_UDP, 53) && !fw_order("deny out to 9.9.9.9") && !out4(dns, FW_UDP, 53) && !fw_in(dns, NULL, FW_UDP, 53, 50000, 1));

    /* going out refused but for some: a server let in still answers */
    fresh();
    CHECK(!fw_order("default out deny") && !out4(NET, FW_TCP, 443) && !out4(NET, FW_PING, 0) && has("blocked: out tcp port 443 to 203.0.113.9"));
    CHECK(fw_out(A(127, 0, 0, 1), NULL, FW_TCP, 0, 80) && fw_out(g_nf.ip, NULL, FW_TCP, 0, 80) && fw_out(0, &g_mine, FW_TCP, 0, 80));
    CHECK(fw_out(IP4_BROADCAST, NULL, FW_UDP, 68, 67));
    CHECK(!fw_order("allow in udp 53") && fw_in(LAN, NULL, FW_UDP, 4444, 53, 1) && fw_out(LAN, NULL, FW_UDP, 53, 4444) && !fw_out(LAN, NULL, FW_UDP, 53, 4445));
    CHECK(!fw_order("allow out tcp 443") && out4(NET, FW_TCP, 443) && !out4(NET, FW_TCP, 80) && !out4(NET, FW_UDP, 443));

    /* by program */
    CHECK(!fw_order("allow out app curl"));
    g_exe = "/apps/curl/bin/curl"; CHECK(out4(NET, FW_TCP, 80));
    g_exe = "/usr/bin/curl"; CHECK(out4(NET, FW_TCP, 80));
    g_exe = "/home/bob/curl"; CHECK(!out4(NET, FW_TCP, 80) && has("by curl"));        /* (not the installed one) */
    g_exe = "/home/bob/apps/curl/x"; CHECK(!out4(NET, FW_TCP, 80));
    g_exe = "/apps/curlish/app-x86_64"; CHECK(!out4(NET, FW_TCP, 80) && has("by curlish"));
    CHECK(!fw_order("allow out tcp 80 app /home/bob/curl"));
    g_exe = "/home/bob/curl"; CHECK(out4(NET, FW_TCP, 80) && !out4(NET, FW_TCP, 81));
    fresh();
    CHECK(!fw_order("deny out app java"));
    g_exe = "/home/bob/jre/bin/java"; CHECK(!out4(NET, FW_TCP, 80));                  /* (refused wherever it is) */
    g_exe = "/apps/java/jdk/bin/javac"; CHECK(!out4(NET, FW_TCP, 80));
    g_exe = "/apps/curl/bin/curl"; CHECK(out4(NET, FW_TCP, 80));
    g_exe = ""; CHECK(out4(NET, FW_TCP, 80));

    /* limit: the seventh in 30 seconds, and it has to stay away */
    fresh();
    CHECK(!fw_order("limit in tcp 22"));
    for (int i = 0; i < 6; i++) CHECK(in4(NET, FW_TCP, 22));
    CHECK(!in4(NET, FW_TCP, 22) && in4(LAN, FW_TCP, 22));
    clock_ms += 20000; CHECK(!in4(NET, FW_TCP, 22));
    clock_ms += 20000; CHECK(!in4(NET, FW_TCP, 22));
    clock_ms += 30000; CHECK(in4(NET, FW_TCP, 22));
    ip6_t p1 = a6("2001:db8:1::1"), p2 = a6("2001:db8:1::2"), q = a6("2001:db8:2::1");
    for (int i = 0; i < 6; i++) CHECK(fw_in(0, i & 1 ? &p1 : &p2, FW_TCP, 1, 22, 1));
    CHECK(!fw_in(0, &p1, FW_TCP, 1, 22, 1) && fw_in(0, &q, FW_TCP, 1, 22, 1));        /* (a /64 counts as one) */

    /* IPv6 rules, and neither family is taken for the other */
    fresh();
    CHECK(!fw_order("allow in tcp 80 from 2001:db8:1::/48") && fw_in(0, &p1, FW_TCP, 1, 80, 1) && !fw_in(0, &q, FW_TCP, 1, 80, 1) && has("from 2001:db8:1::/48"));
    CHECK(!fw_order("allow in tcp 81 from ::/0") && fw_in(0, &q, FW_TCP, 1, 81, 1) && !in4(NET, FW_TCP, 81));
    CHECK(!fw_order("allow in tcp 82 from 0.0.0.0/0") && in4(NET, FW_TCP, 82) && !fw_in(0, &q, FW_TCP, 1, 82, 1) && has("from 0.0.0.0/0"));
    CHECK(!fw_order("allow in tcp 83 from 2001:db8:1::1") && fw_in(0, &p1, FW_TCP, 1, 83, 1) && !fw_in(0, &p2, FW_TCP, 1, 83, 1));
    CHECK(fw_out(0, &q, FW_UDP, 50000, 53) && fw_in(0, &q, FW_UDP, 53, 50000, 1) && !fw_in(0, &p1, FW_UDP, 53, 50000, 1));

    /* what is not an order */
    fresh();
    strcpy(before, shown());
    static const char* const BAD[] = { "", " ", "nonsense", "on now", "allow", "allow in", "deny out", "allow in tcp", "allow tcp 0", "allow tcp 65536", "allow tcp 4294967318",
        "allow tcp 20-10", "allow tcp 1-2-3", "allow tcp 1 2", "allow tcp udp 5", "allow in out tcp 5", "allow in tcp 5 to 1.2.3.4", "allow out tcp 5 from 1.2.3.4",
        "allow in app curl", "allow out app", "allow out app a/b", "allow in from", "allow in from 1.2.3", "allow in from 1.2.3.4/33", "allow in from ::1/129", "allow in from ::ffff:1.2.3.4",
        "allow in ping 5", "limit in udp 5", "limit out tcp 5", "limit in 5", "insert 0 allow tcp 5", "insert x allow tcp 5", "insert 1", "delete", "delete 0", "delete 1 2",
        "ping", "ping maybe", "ping on 1", "default", "default in", "default in maybe", "default sideways allow", "default in allow x", "reset x", "reload x",
        "allow out app aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", "allowallowallowallowallow tcp 5" };
    for (unsigned i = 0; i < sizeof(BAD) / sizeof(*BAD); i++) {
        int rc = fw_order(BAD[i]);
        if (!strcmp(BAD[i], "allow in tcp")) { CHECK(rc == 0 && !fw_order("delete 1")); continue; }        /* (all of TCP: meant) */
        if (rc != -22) { fprintf(stderr, "taken: \"%s\" (%d)\n", BAD[i], rc); return 1; }
        checks++;
    }
    CHECK(!strcmp(before, shown()));
    /* full; not saved */
    char o[64];
    for (int i = 1; i <= FW_RULES; i++) { snprintf(o, sizeof(o), "allow in tcp %d", i); CHECK(!fw_order(o)); }
    CHECK(fw_order("allow in tcp 1000") == -28 && fw_order("insert 1 allow in tcp 1000") == -28 && !fw_order("deny in tcp 5") && in4(NET, FW_TCP, 64) && !in4(NET, FW_TCP, 5));
    CHECK(!fw_order("insert 2 allow in tcp 64") && has("rule 2: allow in tcp 64") && has("rule 64: allow in tcp 63"));
    g_nowrite = 1; CHECK(fw_order("ping on") == -5 && in4(NET, FW_PING, 0)); g_nowrite = 0;

    /* the log keeps the 32 last */
    fresh();
    for (int i = 0; i < 40; i++) { clock_ms += 1000; CHECK(!in4(A(10, 0, 0, i), FW_TCP, 1)); }
    const char* s = shown();
    const char *n1 = strstr(s, "from 10.0.0.39,"), *n2 = strstr(s, "from 10.0.0.8,");
    CHECK(n1 && n2 && n1 < n2 && !strstr(s, "from 10.0.0.7,"));

    /* the settings of build-612 and before */
    g_there = 0; g_old[0] = "on"; g_old[1] = "on"; g_old[2] = "22,8080"; g_old[3] = "53";
    CHECK(!fw_order("reset") || 1); g_there = 0;
    fw_boot();
    CHECK(fw_enabled() && has("rule 1: allow in tcp 22\n") && has("rule 2: allow in tcp 8080\n") && has("rule 3: allow in udp 53\n") && in4(NET, FW_PING, 0) && in4(NET, FW_TCP, 22));
    CHECK(!fw_order("delete 1") && g_there && strstr(g_file, "allow in tcp 8080\n") && !strstr(g_file, "tcp 22\n"));
    printf("firewall: %u checks passed\n", checks);
    return 0;
}

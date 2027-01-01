/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The network stack (net/: Ethernet, ARP, IPv4, IPv6, ICMP, UDP, TCP, DHCP, DNS, the firewall)
 * against a network that lies: tools/test_net_fuzz.py compiles it with this file, which is the
 * network card. net_fuzz SEED PACKETS: frames as a real peer would send them - it follows the
 * connections, leases and questions the stack opens -, most of them then spoiled, with good
 * checksums again so they are looked at. Each lies in a block of exactly its size (AddressSanitizer
 * sees a byte read past it). Also looked at: what the stack sends is well formed, once all is closed
 * it holds no memory; and, before the lies, that it answers no ping to everybody and that only the
 * right reset ends a connection. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <unistd.h>
#include "net.h"
#include "tcp.h"
#include "ipv6.h"
#include "firewall.h"

static uint32_t clock_ms = 1000, rng = 1, pipe_gen;
static unsigned long live, live_bytes, most_bytes, queue, told, sent_frames, sent_ip4, taken;
static int busy;

static void fail(const char* what) { fprintf(stderr, "FAIL after %lu frames: %s\n", told, what); exit(1); }

/* ── what the kernel gives the stack ── */
typedef struct { size_t n, pad; } block_t;
void* kmalloc(size_t n) {
    block_t* b = malloc(sizeof(block_t) + n);
    if (!b) fail("out of memory");
    if (n == ETH_FRAME_MAX && queue < 64) { queue++; b->n = 0; return b + 1; }   /* (net.c's send queue: made once, kept) */
    b->n = n; live++; live_bytes += n;
    if (live_bytes > most_bytes) most_bytes = live_bytes;
    return b + 1;
}
void kfree(void* p) { if (p) { block_t* b = (block_t*)p - 1; live--; live_bytes -= b->n; free(b); } }
void* kzalloc(size_t n) { void* p = kmalloc(n); memset(p, 0, n); return p; }
uint32_t random_u32(void) { rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return rng; }
static uint32_t R(uint32_t n) { return n ? random_u32() % n : 0; }
uint32_t timer_ms(void) { return clock_ms; }
void task_sleep_ms(uint32_t n) { clock_ms += n; }
int task_current_pid(void) { return 1; }
void task_wake(int pid) { (void)pid; }
void task_maybe_yield(void) {}
void task_yield(void) {}
void gui_poll(void) {}
int gui_focused_vt(void) { return -1; }
int terminal_vt_get_active(void) { return 0; }
void terminal_vt_set_active(int n) { (void)n; }
int keyboard_try_getchar(void) { return 0; }
void terminal_writeln(const char* s) { (void)s; }
void random_add_jitter(void) {}
void klog(const char* f, ...) { (void)f; }
int ksnprintf(char* b, size_t n, const char* f, ...) { va_list a; va_start(a, f); int v = vsnprintf(b, n, f, a); va_end(a); return v; }
void usock_reap(void) {}
uint32_t kpipe_generation(void) { return pipe_gen; }
void kfile_changed(void) { pipe_gen++; }
void kpipe_sleep(uint32_t gen, uint32_t ms) { (void)gen; clock_ms += ms ? ms : 1; }
int app_cur_daemon(void) { return 0; }
const char* hostname_get(void) { return "banana-os"; }
int settings_get(const char* k, char* v, int n) { (void)k; if (n > 0) v[0] = 0; return 0; }
int settings_set(const char* k, const char* v) { (void)k; (void)v; return 0; }

/* (one card, no saved preferences, no saved rules) */
int netconf_priority(void) { return 0; }
const char* netconf_pinned_iface(void) { return ""; }
int netconf_claims(const netdev_t* nd) { (void)nd; return 0; }
void netconf_apply_to(netdev_t* nd) { net_if()->dev = nd; }
void random_add_entropy(const void* p, uint32_t len) { (void)p; (void)len; }
int app_cur_exe(char* out, int cap) { snprintf(out, (size_t)cap, "/bin/some"); return 1; }
int fs_find_file(const char* path) { (void)path; return -1; }
void* fs_get_file(int i) { (void)i; return NULL; }
void fs_pin(int i) { (void)i; }
void fs_unpin(int i) { (void)i; }
int fs_write_path_sys(const char* path, const void* p, uint32_t len) { (void)path; (void)p; (void)len; return 0; }
size_t kstrlcpy(char* d, const char* s, size_t n) { snprintf(d, n, "%s", s); return strlen(s); }
int k_parse_u32(const char* s, uint32_t* out) { int i = 0; uint32_t v = 0; for (; s[i] >= '0' && s[i] <= '9'; i++) v = v * 10u + (uint32_t)(s[i] - '0'); if (out) *out = v; return i; }

/* ── the frames the stack sends: checked, and what they ask for noted ── */
typedef struct { int v6, used; uint16_t peer, ours; uint32_t next, una, want; } flow_t;
#define FLOWS 48
static flow_t flows[FLOWS];
static int nflow;
static netdev_t dev;
static ip6_t ours6, peer6;
static uint8_t dhcp_xid[4], dhcp_said, dns_ask[512];
static uint32_t dns_len;
static uint16_t dns_port;
static int dns_v6;
#define OURS IP4(10, 0, 2, 15)
#define PEER IP4(10, 0, 2, 2)
#define DNS  IP4(10, 0, 2, 3)
static const uint8_t peer_mac[6] = { 0x52, 0x55, 10, 0, 2, 2 };

static uint16_t sum_of(int v6, const uint8_t* ip, uint8_t proto, const uint8_t* p, uint32_t n) {
    uint8_t ph[4] = { 0, proto, (uint8_t)(n >> 8), (uint8_t)n };
    uint32_t s = v6 ? net_csum_add(0, ip + 8, 32) : net_csum_add(0, ip + 12, 8);
    return net_csum_fold(net_csum_add(net_csum_add(s, ph, 4), p, n));
}

static void saw_tcp(int v6, const uint8_t* t, uint32_t n) {
    uint32_t hl = (uint32_t)(t[12] >> 4) * 4;
    if (n < 20 || hl < 20 || hl > n) fail("a TCP segment sent with a wrong header length");
    if (t[13] & 4) return;
    flow_t* f = NULL;
    for (int i = 0; i < FLOWS; i++) if (flows[i].used && flows[i].v6 == v6 && flows[i].peer == rd16(t + 2) && flows[i].ours == rd16(t)) f = &flows[i];
    uint32_t end = rd32(t + 4) + (n - hl) + ((t[13] & 2) != 0) + ((t[13] & 1) != 0);
    if (!f || (t[13] & 2)) {
        if (!f) { f = &flows[nflow++ % FLOWS]; f->want = random_u32(); }
        f->used = 1; f->v6 = v6; f->peer = rd16(t + 2); f->ours = rd16(t); f->next = end; f->una = rd32(t + 4);
    }
    if ((int32_t)(end - f->next) > 0) f->next = end;
    if (t[13] & 16) f->want = rd32(t + 8);
}

static int card_send(netdev_t* nd, const void* frame, uint32_t len) {
    (void)nd;
    const uint8_t* f = frame;
    sent_frames++;
    if (len < 14 || len > ETH_FRAME_MAX) fail("a frame sent of a size no card takes");
    uint8_t* copy = malloc(len);                    /* (all of it is there to be read) */
    memcpy(copy, f, len);
    uint16_t type = rd16(copy + 12);
    const uint8_t* p = copy + 14;
    uint32_t n = len - 14;
    if (type == ETH_TYPE_IP) {
        if (n < 20 || p[0] != 0x45 || rd16(p + 2) != n || net_checksum(p, 20)) fail("an IPv4 packet sent with a bad header");
        const uint8_t* q = p + 20;
        n -= 20;
        sent_ip4 += p[9] != IP_PROTO_UDP;
        if (p[9] == IP_PROTO_TCP) { if (sum_of(0, p, 6, q, n)) fail("a TCP segment sent with a bad checksum"); saw_tcp(0, q, n); }
        else if (p[9] == IP_PROTO_UDP) {
            if (n < 8 || rd16(q + 4) != n || sum_of(0, p, 17, q, n)) fail("a UDP datagram sent with a bad header");
            if (rd16(q + 2) == 67 && n >= 8 + 244) { memcpy(dhcp_xid, q + 12, 4); dhcp_said = q[8 + 242]; }
            if (rd16(q + 2) == 53 && n - 8 <= sizeof(dns_ask)) { dns_len = n - 8; memcpy(dns_ask, q + 8, dns_len); dns_port = rd16(q); dns_v6 = 0; }
        } else if (p[9] == IP_PROTO_ICMP && net_checksum(q, n)) fail("an ICMP message sent with a bad checksum");
    } else if (type == 0x86DD) {
        if (n < 40 || (p[0] >> 4) != 6 || rd16(p + 4) != n - 40) fail("an IPv6 packet sent with a bad header");
        const uint8_t* q = p + 40;
        n -= 40;
        if (sum_of(1, p, p[6], q, n)) fail("an IPv6 payload sent with a bad checksum");
        if (p[6] == IP_PROTO_TCP) saw_tcp(1, q, n);
        if (p[6] == IP_PROTO_UDP && rd16(q + 2) == 53 && n - 8 <= sizeof(dns_ask)) { dns_len = n - 8; memcpy(dns_ask, q + 8, dns_len); dns_port = rd16(q); dns_v6 = 1; }
    } else if (type == ETH_TYPE_ARP) { if (n < 28) fail("a short ARP message sent"); }
    else fail("a frame of an unknown kind sent");
    free(copy);
    return 0;
}

/* ── the frames it gets ── */
static uint8_t b[4096];
static uint32_t n;              /* the frame being made, and its length */
static const uint32_t odd[] = { 0, 1, 2, 3, 4, 7, 8, 19, 20, 21, 39, 40, 41, 127, 128, 255, 256, 1279, 1280, 1460, 1500, 0x7FFF, 0x8000, 0xFFFE, 0xFFFF, 0x7FFFFFFF, 0x80000000u, 0xFFFFFFFFu };
static uint32_t odd_one(void) { return R(4) ? odd[R(sizeof(odd) / sizeof(odd[0]))] : random_u32(); }
static void put(const void* p, uint32_t k) { if (n + k <= sizeof(b)) { memcpy(b + n, p, k); n += k; } }
static void u8(uint32_t v) { uint8_t x = (uint8_t)v; put(&x, 1); }
static void u16(uint32_t v) { uint8_t x[2]; wr16(x, (uint16_t)v); put(x, 2); }
static void u32(uint32_t v) { uint8_t x[4]; wr32(x, v); put(x, 4); }
static void noise(uint32_t k) { while (k--) u8(random_u32()); }
static void eth(uint16_t type) { n = 0; put(dev.mac, 6); put(peer_mac, 6); u16(type); }

/* lengths and checksums as they should be, for the frame as it is now */
static void mend(int lengths) {
    if (n < 34) return;
    uint8_t* p = b + 14;
    uint32_t k = n - 14;
    int v6 = rd16(b + 12) == 0x86DD;
    uint8_t* q; uint32_t m; uint8_t proto;
    if (v6) {
        if (k < 40) return;
        if (lengths) wr16(p + 4, (uint16_t)(k - 40));
        m = rd16(p + 4);
        if (40 + m > k) return;
        q = p + 40; proto = p[6];
        for (int i = 0; i < 8 && (proto == 0 || proto == 60 || proto == 43 || proto == 44) && m >= 8; i++) {
            uint32_t h = proto == 44 ? 8 : ((uint32_t)q[1] + 1) * 8;
            if (h > m) return;
            proto = q[0]; q += h; m -= h;
        }
    } else if (rd16(b + 12) == ETH_TYPE_IP) {
        uint32_t ihl = (uint32_t)(p[0] & 15) * 4;
        if (ihl < 20 || ihl > k) return;
        if (lengths) wr16(p + 2, (uint16_t)k);
        wr16(p + 10, 0); wr16(p + 10, net_checksum(p, ihl));
        m = rd16(p + 2);
        if (m < ihl || m > k) return;
        q = p + ihl; m -= ihl; proto = p[9];
    } else return;
    uint32_t at = proto == IP_PROTO_TCP ? 16 : proto == IP_PROTO_UDP ? 6 : (proto == IP_PROTO_ICMP || proto == 58) ? 2 : 0;
    if (!at || m < at + 2) return;
    if (proto == IP_PROTO_UDP && lengths) wr16(q + 4, (uint16_t)m);
    uint32_t over = proto == IP_PROTO_UDP && rd16(q + 4) >= 8 && rd16(q + 4) < m ? rd16(q + 4) : m;
    wr16(q + at, 0);
    wr16(q + at, proto == IP_PROTO_ICMP ? net_checksum(q, m) : sum_of(v6, p, proto, q, over));
}

static void ip(int v6, uint8_t proto, uint32_t from) {
    if (v6) {
        eth(0x86DD);
        u32(0x60000000); u16(0); u8(proto); u8(proto == 58 ? 255 : 64);
        put(&peer6, 16); put(&ours6, 16);
        if (!R(6)) {                                /* headers in between */
            b[14 + 6] = R(2) ? 0 : 60;
            int more = (int)R(3);
            for (int i = 0; i <= more; i++) { u8(i < more ? 60 : proto); u8(0); u8(1); u8(4); u32(0); }
        }
    } else {
        eth(ETH_TYPE_IP);
        int opts = R(8) ? 0 : (int)R(11);
        u8(0x45 + (uint32_t)opts); u8(0); u16(0); u16(random_u32()); u16(0x4000); u8(64); u8(proto); u16(0);
        u32(from); u32(R(12) ? OURS : IP4_BROADCAST);
        while (opts--) u32(R(2) ? 0x01010101 : random_u32());
    }
}

static uint32_t near(uint32_t v) {
    switch (R(8)) {
    case 0: return v + R(3000);
    case 1: return v - R(3000);
    case 2: return v + R(600000);
    case 3: return v + 1460 * R(40);
    case 4: return R(6) ? v : random_u32();
    default: return v;
    }
}

static void tcp_options(const flow_t* f, int syn) {
    uint32_t at = n;
    for (int i = (int)R(4); i-- && n - at < 32;) switch (R(7)) {
        case 0: u8(1); break;
        case 1: u8(2); u8(4); u16(R(3) ? 1460 : odd_one()); break;
        case 2: u8(3); u8(3); u8(R(3) ? R(15) : random_u32()); break;
        case 3: u8(4); u8(2); break;
        case 4: u8(8); u8(10); u32(random_u32()); u32(0); break;
        case 5: { int k = 1 + (int)R(3); u8(5); u8(2 + 8 * (uint32_t)k); while (k--) { uint32_t a = near(f->next - R(20000)); u32(a); u32(near(a + R(3000))); } break; }
        case 6: u8(random_u32()); u8(odd_one()); break;
    }
    if (syn && !R(3)) { u8(4); u8(2); }
    while (n - at > 40) n--;
    while ((n - at) & 3) u8(0);
}

static void a_segment(void) {
    flow_t* f = &flows[R(FLOWS)], knock = { 0 };
    for (int i = 0; i < 8 && !f->used; i++) f = &flows[R(FLOWS)];
    int fresh = !f->used || !R(12), flags = 16;
    if (fresh) {                                    /* somebody new knocks */
        static const uint16_t doors[] = { 80, 80, 80, 22, 9999 };
        f = &knock;
        f->v6 = !R(3); f->peer = (uint16_t)(1024 + R(400)); f->ours = doors[R(5)]; f->want = random_u32(); f->next = 0;
        flags = R(10) ? 2 : (int)R(64);
    } else if (!R(3)) flags = R(3) ? 18 : (int)R(64);
    else if (!R(10)) flags = 17;
    else if (!R(40)) flags = R(2) ? 4 : 20;
    ip(f->v6, IP_PROTO_TCP, PEER);
    uint32_t at = n;
    u16(f->peer); u16(f->ours); u32(near(f->want)); u32(R(6) ? f->next : near(f->next));
    u8(0x50); u8((uint32_t)flags); u16(R(4) ? 64240 : odd_one()); u16(0); u16(0);
    if ((flags & 2) || !R(3)) tcp_options(f, flags & 2);
    b[at + 12] = (uint8_t)(((n - at) / 4) << 4);
    if (!(flags & 2) || !R(8)) if (R(3)) noise(R(3) ? R(200) : R(f->v6 ? 1200 : 1420));
}

static void a_lease(void) {
    ip(0, IP_PROTO_UDP, PEER);
    u16(67); u16(68); u16(0); u16(0);
    u8(2); u8(1); u8(6); u8(0); put(dhcp_xid, 4); u32(0); u32(0); u32(R(9) ? OURS : random_u32()); u32(PEER); u32(0);
    put(dev.mac, 6); for (int i = 0; i < 202; i++) u8(0);
    u32(0x63825363);
    u8(53); u8(1); u8(dhcp_said == 1 ? 2 : R(9) ? 5 : 6);
    for (int i = (int)R(9); i--;) switch (R(8)) {
        case 0: u8(1); u8(4); u32(0xFFFFFF00); break;
        case 1: u8(3); u8(4); u32(PEER); break;
        case 2: u8(6); u8(4); u32(DNS); break;
        case 3: u8(51); u8(4); u32(R(3) ? 3600 : odd_one()); break;
        case 4: u8(54); u8(4); u32(PEER); break;
        case 5: u8(58 + R(2)); u8(4); u32(odd_one()); break;
        case 6: u8(0); break;
        case 7: u8(random_u32()); u8(R(40)); noise(R(40)); break;
    }
    if (R(4)) u8(255);
}

static void an_answer(void) {
    ip(dns_v6, IP_PROTO_UDP, DNS);
    u16(53); u16(dns_port); u16(0); u16(0);
    uint32_t at = n;
    put(dns_ask, dns_len);
    if (dns_len < 12) return;
    b[at + 2] = (uint8_t)(0x81 | (R(30) ? 0 : 2)); b[at + 3] = (uint8_t)(0x80 | (R(9) ? 0 : R(16)));
    int answers = (int)R(5);
    wr16(b + at + 6, (uint16_t)(R(8) ? (uint32_t)answers : odd_one()));
    while (answers--) {
        if (R(4)) u16(0xC00C); else if (R(2)) { u8(3); noise(3); u8(R(3) ? 0 : 0xC0); } else u8(R(80));
        int a = R(3) ? 1 : 28;
        u16(R(4) ? a : 5); u16(1); u32(R(2) ? 60 : odd_one());
        uint32_t k = a == 1 ? 4 : 16;
        u16(R(6) ? k : odd_one()); noise(k);
    }
}

static void a_neighbour(void) {
    static const uint8_t kinds[] = { 134, 134, 135, 136, 128, 129, 1, 2, 3, 133 };
    uint8_t k = kinds[R(sizeof(kinds))];
    ip(1, 58, 0);
    u8(k); u8(0); u16(0);
    if (k == 134) { u8(64); u8(0); u16(R(3) ? 1800 : 0); u32(0); u32(0); }
    else if (k == 128 || k == 129) { u16(7); u16(R(9)); noise(R(300)); return; }
    else { u32(0x60000000); put(R(3) ? &ours6 : &peer6, 16); }
    for (int i = (int)R(4); i--;) switch (R(5)) {
        case 0: u8(1); u8(1); put(peer_mac, 6); break;
        case 1: u8(2); u8(1); put(peer_mac, 6); break;
        case 2: u8(3); u8(4); u8(R(4) ? 64 : random_u32()); u8(0xC0); u32(86400); u32(14400); u32(0); put("\x20\x01\x0d\xb8\0\0\0\1\0\0\0\0\0\0\0\0", 16); break;
        case 3: u8(25); u8(3); u16(0); u32(600); put(&peer6, 16); break;
        case 4: u8(random_u32()); u8(odd_one()); noise(R(20)); break;
    }
}

static void an_arp(void) {
    eth(ETH_TYPE_ARP);
    u16(1); u16(ETH_TYPE_IP); u8(6); u8(4); u16(1 + R(2));
    put(peer_mac, 6); u32(R(4) ? PEER : DNS); put(dev.mac, 6); u32(R(5) ? OURS : random_u32());
    if (R(2)) noise(18);
}

static void another(void) {
    int v6 = !R(3);
    if (R(2)) { ip(v6, IP_PROTO_UDP, R(9) ? PEER : random_u32()); u16(R(9) ? 4000 : 0); u16(R(6) ? 5000 : odd_one()); u16(0); u16(0); noise(R(1200)); return; }
    ip(0, IP_PROTO_ICMP, PEER);
    static const uint8_t kinds[] = { 0, 8, 3, 11, 5 };
    u8(kinds[R(5)]); u8(R(4)); u16(0); u16(7); u16(R(9));
    if (R(2)) { u8(0x45 + (R(4) ? 0 : R(11))); u8(0); u16(84); u32(0); u8(64); u8(1); u16(0); u32(OURS); u32(PEER); u8(8); u8(0); u16(0); u16(7); u16(1); }
    noise(R(600));
}

static void spoil(void) {
    for (int i = 1 + (int)R(4); i--;) {
        if (n < 15) { noise(20); continue; }
        uint32_t at = 12 + R(R(3) ? (n < 110 ? n : 110) - 12 : n - 12);
        switch (R(9)) {
        case 0: case 1: b[at] = (uint8_t)random_u32(); break;
        case 2: b[at] ^= (uint8_t)(1u << R(8)); break;
        case 3: case 4: if (at + 2 <= n) wr16(b + at, (uint16_t)odd_one()); break;
        case 5: if (at + 4 <= n) wr32(b + at, odd_one()); break;
        case 6: n = at; break;                                                    /* cut */
        case 7: { uint32_t k = R(12); if (at + k < n) { memmove(b + at, b + at + k, n - at - k); n -= k; } break; }
        case 8: { uint32_t k = R(12); if (n + k <= 1514) { memmove(b + at + k, b + at, n - at); n += k; } break; }
        }
    }
}

static void tell(void) {
    n = 0;
    uint32_t k = R(20);
    if (dns_len && k < 6) an_answer();
    else if (dhcp_said && k < 9) a_lease();
    else if (k < 15) a_segment();
    else if (k < 17) a_neighbour();
    else if (k < 18) an_arp();
    else another();
    if (R(8)) mend(1);
    if (R(5) < 2) { spoil(); if (R(8)) mend(!R(3)); }
    if (n > ETH_FRAME_MAX) n = ETH_FRAME_MAX;
    uint8_t* exact = malloc(n ? n : 1);
    memcpy(exact, b, n);
    told++;
    net_rx(&dev, exact, n);
    free(exact);
}

static int card_poll(netdev_t* nd) {
    (void)nd;
    int k = busy ? (int)R(6) : 0;
    for (int i = 0; i < k; i++) tell();
    return k;
}
static int card_up(netdev_t* nd) { (void)nd; return 1; }

/* ── what programs do meanwhile ── */
#define CONNS 24
static tcp_conn_t* conns[CONNS];
static tcp_listener_t *l80, *l22, *l80_6;
static uint8_t data[20000];

static void on_udp(ip4_t src, uint16_t sport, const uint8_t* p, uint32_t k, void* ctx) { (void)src; (void)sport; (void)ctx; for (uint32_t i = 0; i < k; i++) taken += p[i]; }
static void on_udp6(const ip6_t* src, uint16_t sport, const uint8_t* p, uint32_t k, void* ctx) { (void)src; on_udp(0, sport, p, k, ctx); }
static void on_echo(ip4_t src, const uint8_t* p, uint32_t k, uint8_t ttl, void* ctx) { (void)ttl; on_udp(src, 0, p, k, ctx); }

static void keep(tcp_conn_t* c) {
    if (!c) return;
    for (int i = 0; i < CONNS; i++) if (!conns[i]) { conns[i] = c; return; }
    tcp_close(c);
}

static void a_program(void) {
    int err = 0, i = (int)R(CONNS);
    tcp_conn_t* c = conns[i];
    switch (R(24)) {
    case 0: case 1: case 2: keep(tcp_accept(R(2) ? l80 : R(2) ? l22 : l80_6, 0)); break;
    case 3: keep(tcp_connect_start(PEER, R(3) ? NULL : &peer6, (uint16_t)(R(2) ? 443 : 25), 0, 10, &err)); break;
    case 4: case 5: case 6: case 7: case 8: if (c) { int k = tcp_recv_now(c, data, 1 + R(sizeof(data))); for (int j = 0; j < k; j++) taken += data[j]; } break;
    case 9: case 10: case 11: case 12: if (c) tcp_send_now(c, data, 1 + R(R(3) ? 3000 : sizeof(data))); break;
    case 13: if (c && R(2)) tcp_shutdown(c); break;
    case 14: if (c) { tcp_close(c); conns[i] = NULL; } break;
    case 15: if (c && !R(3)) { tcp_abort(c); conns[i] = NULL; } break;
    case 16: if (c) { tcp_info_t t; tcp_info(c, &t); tcp_peek(c, data, 1 + R(3000)); tcp_send_room(c, R(200000)); } break;
    case 17: { ip4_t a; ip6_t a6; char name[40]; snprintf(name, sizeof(name), "host%u.example", R(1000)); dns_len = 0;
               if (R(2)) dns_resolve(name, &a, 3000); else dns_resolve6(name, &a6, 3000); dns_len = 0; break; }
    case 18: if (!R(20)) dhcp_start(); break;
    case 19: { icmp_event_t e; ip6_echo_t e6; icmp_echo_send(PEER, 8, 1, R(1400)); icmp_poll_event(8, &e); ipv6_echo_send(&peer6, 7, 1, R(1200)); ipv6_echo_poll(7, &e6); break; }
    case 20: udp_send(R(3) ? PEER : random_u32(), 5000, 5001, data, R(1400)); udp6_send(&peer6, 5000, 5001, data, R(1200)); break;
    case 21: if (!R(30)) { arp_flush(); ipv6_network_changed(); } break;
    case 22: if (!R(30)) { ipv6_set_runtime(0); ipv6_set_runtime(1); } break;
    case 23: if (!R(20)) fw_order(fw_enabled() ? "off" : "on"); else if (!R(20)) fw_order(R(2) ? "allow in tcp 80" : "limit in tcp 22"); break;
    }
}

/* ── before the lies: what it must not do for a stranger ── */
static unsigned long answers(void) { unsigned long had = sent_ip4; mend(1); net_rx(&dev, b, n); net_poll(); return sent_ip4 - had; }
static void ping(ip4_t from, ip4_t to) { ip(0, IP_PROTO_ICMP, from); n = 34; b[14] = 0x45; wr32(b + 30, to); u8(8); u8(0); u16(0); u16(7); u16(1); noise(20); }
static void segment(const flow_t* f, int flags, uint32_t seq) {
    ip(0, IP_PROTO_TCP, PEER); n = 34; b[14] = 0x45; wr32(b + 30, OURS);
    u16(f->peer); u16(f->ours); u32(seq); u32(f->next); u8(0x50); u8((uint32_t)flags); u16(64240); u16(0); u16(0);
}
static void manners(void) {
    an_arp(); b[21] = 1; wr32(b + 28, PEER); wr32(b + 38, OURS); net_rx(&dev, b, n);          /* (who is at PEER: known) */
    ping(PEER, OURS); if (answers() != 1) fail("a ping is not answered");
    ping(PEER, OURS | 255); if (answers()) fail("a ping to everybody is answered");
    ping(OURS | 255, OURS); if (answers()) fail("a ping from everybody is answered");
    ping(IP4(224, 0, 0, 1), OURS); if (answers()) fail("a ping from a group is answered");
    flow_t k = { 0, 1, 2000, 80, 0, 0, 77 };
    segment(&k, 2, 76);
    if (answers() != 1) fail("a connection is not taken");
    flow_t* f = NULL;
    for (int i = 0; i < FLOWS; i++) if (flows[i].used && flows[i].peer == 2000) f = &flows[i];
    if (!f || f->want != 77) fail("a connection is not taken");
    segment(f, 4, 78 + 1000); answers();
    segment(f, 16, 77); answers();
    tcp_conn_t* c = tcp_accept(l80, 0);
    if (!c) fail("a stranger's reset ends a connection not yet made");
    clock_ms += 300;
    segment(f, 4, 77 + 1000); if (answers() != 1 || tcp_state(c) != TCP_ESTABLISHED) fail("a stranger's reset ends a connection");
    segment(f, 4, 77 + 2000); if (answers() || tcp_state(c) != TCP_ESTABLISHED) fail("each doubtful reset is answered");
    segment(f, 4, 77); if (answers() || tcp_state(c) != TCP_CLOSED) fail("a reset does not end a connection");
    tcp_close(c);
}

int main(int argc, char** argv) {
    uint32_t seed = argc > 1 ? (uint32_t)strtoul(argv[1], 0, 0) : 1;
    unsigned long want = argc > 2 ? strtoul(argv[2], 0, 0) : 100000;
    rng = seed * 2654435761u + 1;
    if (!rng) rng = 1;
    dev.name = dev.model = "a liar"; dev.send = card_send; dev.poll = card_poll; dev.link_up = card_up; dev.present = 1;
    memcpy(dev.mac, "\x52\x54\0\x12\x34\x56", 6);
    memcpy(&peer6, "\xfe\x80\0\0\0\0\0\0\0\0\0\0\0\0\0\2", 16);
    for (size_t i = 0; i < sizeof(data); i++) data[i] = (uint8_t)(i * 7);
    net_register_device(&dev);
    netif_t* nif = net_if();
    if (nif->dev != &dev) fail("the card was not taken");
    int err = 0;
    ipv6_set_runtime(1);
    ipv6_link_local(&ours6);
    nif->ip = OURS; nif->netmask = 0xFFFFFF00; nif->gateway = PEER; nif->dns = DNS; nif->configured = 1;
    l80 = tcp_listen(80, &err); l22 = tcp_listen(22, &err); l80_6 = tcp_listen6(80, &err);
    if (!l80 || !l22 || !l80_6) fail("nothing to listen with");
    if (udp_bind(5000, on_udp, NULL) || udp6_bind(5000, on_udp6, NULL) || icmp_sock_bind(7, on_echo, NULL)) fail("no UDP port");
    manners();
    busy = 1;
    while (told < want) {
        alarm(20);                                 /* (a loop without end: SIGALRM) */
        net_poll();
        for (int i = (int)R(4); i--;) a_program();
        clock_ms += R(50) ? R(30) : R(40000);
        if (!nif->configured && !R(40)) { nif->ip = OURS; nif->netmask = 0xFFFFFF00; nif->gateway = PEER; nif->dns = DNS; nif->configured = 1; }
        if (live_bytes > 400ul << 20) fail("too much memory held");
    }
    busy = 0;                                      /* all closed, and a while later: nothing held */
    dhcp_stop();
    for (int i = 0; i < CONNS; i++) if (conns[i]) tcp_close(conns[i]);
    tcp_unlisten(l80); tcp_unlisten(l22); tcp_unlisten(l80_6);
    for (int i = 0; i < 4000; i++) { net_poll(); clock_ms += 500; }
    arp_flush(); ipv6_set_runtime(0);
    if (live) { char t[80]; snprintf(t, sizeof(t), "%lu blocks (%lu bytes) never given back", live, live_bytes); fail(t); }
    printf("net_fuzz: seed %u, %lu frames, %lu sent back, %lu KB held at most, nothing wrong\n", seed, told, sent_frames, most_bytes >> 10);
    return (int)(taken & 0);
}

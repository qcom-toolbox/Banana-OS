/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "firewall.h"
#include "net.h"
#include "kstring.h"
#include "random.h"
#include "netlock.h"

/* UDP (RFC 768): a small table of bound ports with receive callbacks. */

#define UDP_BINDINGS 32

typedef struct {
    uint16_t      port;
    udp_handler_t handler;
    void*         ctx;
    ip4_t         ip;                     /* only what is sent to this address of ours (0: any) */
} udp_binding_t;

static udp_binding_t g_bind[UDP_BINDINGS];

int udp_bind(uint16_t port, udp_handler_t h, void* ctx) {
    NET_GUARD;
    int slot = -1;
    for (int i = 0; i < UDP_BINDINGS; i++) {
        if (g_bind[i].handler && g_bind[i].port == port) return -1;
        if (!g_bind[i].handler && slot < 0) slot = i;
    }
    if (slot < 0) return -1;
    g_bind[slot].port = port;
    g_bind[slot].handler = h;
    g_bind[slot].ctx = ctx;
    g_bind[slot].ip = 0;
    return 0;
}

void udp_bind_only(uint16_t port, ip4_t ip) {
    NET_GUARD;
    for (int i = 0; i < UDP_BINDINGS; i++)
        if (g_bind[i].handler && g_bind[i].port == port) g_bind[i].ip = ip;
}

void udp_unbind(uint16_t port) {
    NET_GUARD;
    for (int i = 0; i < UDP_BINDINGS; i++)
        if (g_bind[i].handler && g_bind[i].port == port) g_bind[i].handler = NULL;
}

/* /proc/net/udp: the port of entry i, 0: a free one, -1: the end */
int udp_row(int i) {
    NET_GUARD;
    if (i < 0 || i >= UDP_BINDINGS) return -1;
    return g_bind[i].handler ? g_bind[i].port : 0;
}

uint16_t udp_ephemeral_port(void) {
    NET_GUARD;
    for (;;) {
        uint16_t p = (uint16_t)(49152u + random_u32() % 16384u);
        int used = 0;
        for (int i = 0; i < UDP_BINDINGS; i++)
            if (g_bind[i].handler && g_bind[i].port == p) used = 1;
        if (!used) return p;
    }
}

int udp_send(ip4_t dst, uint16_t sport, uint16_t dport, const void* data, uint32_t len) {
    NET_GUARD;
    netif_t* nif = net_if();
    if (len > IP_MAX_PAYLOAD - 8) return NET_ERR_PROTO;
    if (!fw_out(dst, NULL, FW_UDP, sport, dport)) return NET_ERR_FIREWALL;   /* (else answers to it may come in) */
    uint8_t d[IP_MAX_PAYLOAD];
    wr16(d, sport);
    wr16(d + 2, dport);
    wr16(d + 4, (uint16_t)(8 + len));
    wr16(d + 6, 0);
    memcpy(d + 8, data, len);

    /* checksum over the pseudo header + datagram */
    uint8_t ph[12];
    wr32(ph, (dst >> 24) == 127 ? dst : nif->configured ? nif->ip : 0);   /* loopback: from 127.x */
    wr32(ph + 4, dst);
    ph[8] = 0;
    ph[9] = IP_PROTO_UDP;
    wr16(ph + 10, (uint16_t)(8 + len));
    uint16_t cs = net_csum_fold(net_csum_add(net_csum_add(0, ph, 12), d, 8 + len));
    wr16(d + 6, cs ? cs : 0xFFFF);
    return ip_send(dst, IP_PROTO_UDP, d, 8 + len);
}

void udp_rx(ip4_t src, ip4_t dst, const uint8_t* d, uint32_t len) {
    if (len < 8) return;
    uint16_t ulen = rd16(d + 4);
    if (ulen < 8 || ulen > len) return;
    if (rd16(d + 6) != 0) {
        uint8_t ph[12];
        wr32(ph, src);
        wr32(ph + 4, dst);
        ph[8] = 0;
        ph[9] = IP_PROTO_UDP;
        wr16(ph + 10, ulen);
        if (net_csum_fold(net_csum_add(net_csum_add(0, ph, 12), d, ulen)) != 0) return;
    }
    uint16_t sport = rd16(d), dport = rd16(d + 2);
    for (int i = 0; i < UDP_BINDINGS; i++) {
        if (g_bind[i].handler && g_bind[i].port == dport && (!g_bind[i].ip || g_bind[i].ip == dst)) {
            g_bind[i].handler(src, sport, d + 8, ulen - 8u, g_bind[i].ctx);
            return;
        }
    }
}

/* IPv6 has a separate port namespace; its UDP checksum is mandatory. */
#include "ipv6.h"
static struct { uint16_t port; udp6_handler_t handler; void* ctx; int one; ip6_t ip; } g_bind6[UDP_BINDINGS];   /* one: only what is sent to ip */

int udp6_bind(uint16_t port, udp6_handler_t handler, void* ctx) {
    NET_GUARD;
    if (!port || !handler) return NET_ERR_PROTO;
    int slot = -1;
    for (int i = 0; i < UDP_BINDINGS; i++) {
        if (g_bind6[i].handler && g_bind6[i].port == port) return NET_ERR_PROTO;
        if (!g_bind6[i].handler && slot < 0) slot = i;
    }
    if (slot < 0) return NET_ERR_NOMEM;
    g_bind6[slot].port = port; g_bind6[slot].handler = handler; g_bind6[slot].ctx = ctx; g_bind6[slot].one = 0;
    return NET_OK;
}

void udp6_bind_only(uint16_t port, const ip6_t* ip) {
    NET_GUARD;
    for (int i = 0; i < UDP_BINDINGS; i++)
        if (g_bind6[i].handler && g_bind6[i].port == port) { g_bind6[i].one = 1; g_bind6[i].ip = *ip; }
}

void udp6_unbind(uint16_t port) {
    NET_GUARD;
    for (int i = 0; i < UDP_BINDINGS; i++)
        if (g_bind6[i].handler && g_bind6[i].port == port) g_bind6[i].handler = NULL;
}

uint16_t udp6_ephemeral_port(void) {
    NET_GUARD;
    for (int attempt = 0; attempt < 16384; attempt++) {
        uint16_t port = (uint16_t)(49152 + random_u32() % 16384);
        int used = 0;
        for (int i = 0; i < UDP_BINDINGS; i++)
            if (g_bind6[i].handler && g_bind6[i].port == port) used = 1;
        if (!used) return port;
    }
    return 0;
}

int udp6_send(const ip6_t* dst, uint16_t sport, uint16_t dport, const void* data, uint32_t len) {
    NET_GUARD;
    if (!sport || !dport || len > IP6_MAX_PAYLOAD - 8 || (len && !data)) return NET_ERR_PROTO;
    ip6_t src;
    int rc = ipv6_source(dst, &src);
    if (rc != NET_OK) return rc;
    if (!fw_out(0, dst, FW_UDP, sport, dport)) return NET_ERR_FIREWALL;
    uint8_t d[IP6_MAX_PAYLOAD];
    wr16(d, sport); wr16(d + 2, dport); wr16(d + 4, (uint16_t)(8 + len)); wr16(d + 6, 0);
    memcpy(d + 8, data, len);
    uint16_t sum = ip6_checksum(&src, dst, IP_PROTO_UDP, d, 8 + len);
    wr16(d + 6, sum ? sum : 0xFFFF);
    return ipv6_send(&src, dst, IP_PROTO_UDP, d, 8 + len);
}

void udp6_rx(const ip6_t* src, const ip6_t* dst, const uint8_t* d, uint32_t len) {
    if (!ipv6_enabled() || len < 8) return;
    uint16_t n = rd16(d + 4);
    if (n < 8 || n > len || !rd16(d + 2) || !rd16(d + 6) ||
        ip6_checksum(src, dst, IP_PROTO_UDP, d, n) != 0) return;
    for (int i = 0; i < UDP_BINDINGS; i++)
        if (g_bind6[i].handler && g_bind6[i].port == rd16(d + 2) && (!g_bind6[i].one || !memcmp(&g_bind6[i].ip, dst, 16))) {
            g_bind6[i].handler(src, rd16(d), d + 8, n - 8u, g_bind6[i].ctx);
            return;
        }
}

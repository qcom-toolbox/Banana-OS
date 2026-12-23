/* SPDX-License-Identifier: GPL-3.0-or-later */
/* DNS questions (net/dns.c's dns_query): the stack's UDP calls it makes,
 * over a socket. One question a thread. The socket is connected, so only
 * the server's own answers arrive; its port is the system's random one. */
/* (net.h has its own htons & co.) */
#define htons names_htons
#define ntohs names_ntohs
#define htonl names_htonl
#define ntohl names_ntohl
#include "net.h"
#include "ipv6.h"
#undef htons
#undef ntohs
#undef htonl
#undef ntohl
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <poll.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

int knet_stopped(void);                              /* knet.c */

static _Thread_local struct { int open, fd; udp_handler_t h; udp6_handler_t h6; void* ctx; ip4_t to; ip6_t to6; } u;

static int begin(int family, udp_handler_t h, udp6_handler_t h6, void* ctx) {
    u.fd = socket(family, SOCK_DGRAM, 0);
    if (u.fd < 0) return -1;
    u.open = 1;
    u.h = h;
    u.h6 = h6;
    u.ctx = ctx;
    return 0;
}
static void end(void) { if (u.open) close(u.fd); u.open = 0; }

uint16_t udp_ephemeral_port(void) { return 1; }      /* (any but 0: the system chooses) */
uint16_t udp6_ephemeral_port(void) { return 1; }
int  udp_bind(uint16_t port, udp_handler_t h, void* ctx) { (void)port; return begin(AF_INET, h, NULL, ctx); }
int  udp6_bind(uint16_t port, udp6_handler_t h, void* ctx) { (void)port; return begin(AF_INET6, NULL, h, ctx); }
void udp_unbind(uint16_t port) { (void)port; end(); }
void udp6_unbind(uint16_t port) { (void)port; end(); }

static int sent(const void* to, socklen_t tl, const void* data, uint32_t len) {
    if (connect(u.fd, to, tl) == 0 && send(u.fd, data, len, 0) == (ssize_t)len) return NET_OK;
    /* (refused: said about the question before; this one may be answered) */
    return errno == ECONNREFUSED || errno == EAGAIN ? NET_OK : errno == ENETDOWN ? NET_ERR_NOTREADY : NET_ERR_NOROUTE;
}
int udp_send(ip4_t dst, uint16_t sport, uint16_t dport, const void* data, uint32_t len) {
    struct sockaddr_in a;
    (void)sport;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons(dport);
    a.sin_addr.s_addr = htonl(dst);
    u.to = dst;
    return sent(&a, sizeof(a), data, len);
}
int udp6_send(const ip6_t* dst, uint16_t sport, uint16_t dport, const void* data, uint32_t len) {
    struct sockaddr_in6 a;
    (void)sport;
    memset(&a, 0, sizeof(a));
    a.sin6_family = AF_INET6;
    a.sin6_port = htons(dport);
    memcpy(&a.sin6_addr, dst, 16);
    u.to6 = *dst;
    return sent(&a, sizeof(a), data, len);
}

int net_interrupted(void) { return knet_stopped(); }

/* until an answer comes, or ms */
void net_wait(uint32_t ms) {
    uint8_t b[2048];
    struct pollfd p = { u.fd, POLLIN, 0 };
    if (poll(&p, 1, (int)ms) <= 0) return;
    ssize_t n = recv(u.fd, b, sizeof(b), MSG_DONTWAIT);
    if (n < 0) { usleep(ms * 1000u); return; }       /* (refused: until the next try) */
    if (u.h) u.h(u.to, 53, b, (uint32_t)n, u.ctx);
    else u.h6(&u.to6, 53, b, (uint32_t)n, u.ctx);
}

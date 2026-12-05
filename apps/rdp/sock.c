/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * TCP (tcp_*: a socket) and DNS for kernel/rdpclient.c and net/tls12.c in
 * the rdp app. The libc's socket headers and the kernel's net/net.h do not
 * go together, so the kernel's few names are given here (as net/net.h and
 * net/tcp.h have them).
 */
#include <banana.h>
#include <errno.h>
#include <poll.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>

typedef uint32_t ip4_t;
typedef struct tcp_conn tcp_conn_t;
#define NET_ERR_TIMEOUT   (-1)
#define NET_ERR_RESET     (-2)
#define NET_ERR_REFUSED   (-3)
#define NET_ERR_NOROUTE   (-4)
#define NET_ERR_NOMEM     (-5)
#define NET_ERR_CLOSED    (-6)
#define NET_ERR_DNS       (-7)
#define NET_ERR_PROTO     (-10)

/* ── TCP: a socket ─────────────────────────────────────────────────── */

struct tcp_conn { int fd; };

static int wait_fd(int fd, short what, uint32_t timeout_ms) {
    struct pollfd pf = { fd, what, 0 };
    int r = poll(&pf, 1, (int)timeout_ms);
    return r > 0 ? 1 : r == 0 ? 0 : -1;
}

tcp_conn_t* tcp_connect(ip4_t ip, uint16_t port, uint32_t timeout_ms, int* err) {
    (void)timeout_ms;
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) { if (err) *err = NET_ERR_NOMEM; return NULL; }
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons(port);
    sa.sin_addr.s_addr = htonl(ip);
    if (connect(fd, (struct sockaddr*)&sa, sizeof(sa)) != 0) {
        if (err) *err = errno == ECONNREFUSED ? NET_ERR_REFUSED : errno == ETIMEDOUT ? NET_ERR_TIMEOUT : NET_ERR_NOROUTE;
        close(fd);
        return NULL;
    }
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, 1 /* TCP_NODELAY */, &one, sizeof(one));
    tcp_conn_t* c = (tcp_conn_t*)malloc(sizeof(*c));
    if (!c) { close(fd); if (err) *err = NET_ERR_NOMEM; return NULL; }
    c->fd = fd;
    return c;
}

int tcp_send(tcp_conn_t* c, const void* data, uint32_t len, uint32_t timeout_ms) {
    const uint8_t* p = (const uint8_t*)data;
    uint32_t done = 0;
    while (done < len) {
        int w = wait_fd(c->fd, POLLOUT, timeout_ms);
        if (w <= 0) return done ? (int)done : w == 0 ? NET_ERR_TIMEOUT : NET_ERR_RESET;
        ssize_t n = send(c->fd, p + done, len - done, 0);
        if (n < 0) { if (errno == EAGAIN || errno == EINTR) continue; return done ? (int)done : NET_ERR_RESET; }
        done += (uint32_t)n;
    }
    return (int)done;
}

int tcp_recv(tcp_conn_t* c, void* buf, uint32_t max, uint32_t timeout_ms) {
    int w = wait_fd(c->fd, POLLIN, timeout_ms);
    if (w == 0) return NET_ERR_TIMEOUT;
    if (w < 0) return NET_ERR_RESET;
    ssize_t n = recv(c->fd, buf, max, 0);
    if (n < 0) return errno == EAGAIN ? NET_ERR_TIMEOUT : NET_ERR_RESET;
    return (int)n;                          /* 0: closed */
}

/* (net/tls12.c) bytes waiting: here 1 if any, 0 if none, -1 once closed */
int tcp_readable(const tcp_conn_t* c) {
    struct pollfd pf = { c->fd, POLLIN, 0 };
    if (poll(&pf, 1, 0) <= 0) return 0;
    if (pf.revents & POLLIN) return 1;
    return (pf.revents & (POLLHUP | POLLERR)) ? -1 : 0;
}
/* (net/tls12.c, before its close alert) TCP_ESTABLISHED while it is open */
int tcp_state(const tcp_conn_t* c) { return c && c->fd >= 0 ? 2 : 0; }

void tcp_close(tcp_conn_t* c) {
    if (!c) return;
    close(c->fd);
    free(c);
}

/* ── names, errors ─────────────────────────────────────────────────── */

int str_to_ip4(const char* s, ip4_t* out) {
    struct in_addr a;
    if (inet_pton(AF_INET, s, &a) != 1) return 0;
    *out = ntohl(a.s_addr);
    return 1;
}

int dns_resolve(const char* name, ip4_t* out, uint32_t timeout_ms) {
    (void)timeout_ms;
    unsigned char ip[4];
    if (__banana->resolve(name, ip) != 0) return NET_ERR_DNS;
    *out = (ip4_t)ip[0] << 24 | (ip4_t)ip[1] << 16 | (ip4_t)ip[2] << 8 | ip[3];
    return 0;
}

const char* net_strerror(int err) {
    switch (err) {
    case NET_ERR_TIMEOUT: return "timed out";
    case NET_ERR_RESET: return "connection reset";
    case NET_ERR_REFUSED: return "connection refused";
    case NET_ERR_NOROUTE: return "no route to host";
    case NET_ERR_NOMEM: return "out of memory";
    case NET_ERR_CLOSED: return "connection closed";
    case NET_ERR_DNS: return "name not found";
    case NET_ERR_PROTO: return "protocol error";
    default: return "network error";
    }
}


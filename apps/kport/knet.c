/* SPDX-License-Identifier: GPL-3.0-or-later */
/* kport/knet.c: the kernel's TCP and DNS calls (net/tcp.h, net/net.h) over
 * the C library's sockets, for the network code that a program compiles as
 * it is: net/http.c, net/tls.c, net/tls12.c. A connection's calls wait as
 * the kernel's do, each up to its timeout. */
/* (net.h has its own htons & co.) */
#define htons knet_htons
#define ntohs knet_ntohs
#define htonl knet_htonl
#define ntohl knet_ntohl
#include "tcp.h"
#undef htons
#undef ntohs
#undef htonl
#undef ntohl
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/ioctl.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <unistd.h>
#include "timer.h"

struct tcp_conn { int fd, eof, dead; };

/* a thread's: *g_stop not 0 ends its waits (NET_ERR_INTR) */
static _Thread_local volatile int* g_stop;
void knet_stop_at(volatile int* flag) { g_stop = flag; }
int  knet_stopped(void) { return g_stop && *g_stop; }

__attribute__((weak)) void klog(const char* fmt, ...) { (void)fmt; }        /* (apps/webhost has its own) */
__attribute__((weak)) void task_maybe_yield(void) { }

void random_bytes(void* out, uint32_t len) {
    uint8_t* p = out;
    while (len) {
        ssize_t n = getrandom(p, len > 256 ? 256 : len, 0);
        if (n <= 0) { if (n < 0 && errno == EINTR) continue; abort(); }       /* (keys: never without it) */
        p += n;
        len -= (uint32_t)n;
    }
}
uint32_t random_u32(void) { uint32_t v; random_bytes(&v, sizeof(v)); return v; }

const char* net_strerror(int err) {
    switch (err) {
    case NET_OK:           return "success";
    case NET_ERR_TIMEOUT:  return "connection timed out";
    case NET_ERR_RESET:    return "connection reset by peer";
    case NET_ERR_REFUSED:  return "connection refused";
    case NET_ERR_NOROUTE:  return "no route to host";
    case NET_ERR_NOMEM:    return "out of memory";
    case NET_ERR_CLOSED:   return "connection closed";
    case NET_ERR_DNS:      return "could not resolve host";
    case NET_ERR_NOTREADY: return "network is not configured (no DHCP lease yet?)";
    case NET_ERR_NODEV:    return "no network card found";
    case NET_ERR_PROTO:    return "protocol error";
    case NET_ERR_INTR:     return "interrupted";
    case NET_ERR_FIREWALL: return "refused by this computer's firewall";
    default:               return "unknown error";
    }
}

static int err_of(int e) {
    switch (e) {
    case ETIMEDOUT:    return NET_ERR_TIMEOUT;
    case ECONNREFUSED: return NET_ERR_REFUSED;
    case EHOSTUNREACH: return NET_ERR_NOROUTE;
    case ENETUNREACH:
    case ENETDOWN:     return NET_ERR_NOTREADY;
    case ENODEV:       return NET_ERR_NODEV;
    case ENOMEM:
    case ENOBUFS:      return NET_ERR_NOMEM;
    case ENOTCONN:
    case EPIPE:        return NET_ERR_CLOSED;
    case EINTR:        return NET_ERR_INTR;
    default:           return NET_ERR_RESET;
    }
}

/* ── addresses ── */

void ip4_to_str(ip4_t ip, char out[16]) { snprintf(out, 16, "%u.%u.%u.%u", ip >> 24, (ip >> 16) & 255, (ip >> 8) & 255, ip & 255); }

int str_to_ip4(const char* s, ip4_t* out) {
    struct in_addr a;
    if (inet_pton(AF_INET, s, &a) != 1) return 0;
    *out = ntohl(a.s_addr);
    return 1;
}

int ip6_parse(const char* s, ip6_t* out) {
    struct in6_addr a;
    if (inet_pton(AF_INET6, s, &a) != 1) return 0;
    memcpy(out->b, &a, 16);
    return 1;
}

void ip6_format(const ip6_t* a, char* out, int cap) {
    if (!inet_ntop(AF_INET6, a->b, out, (socklen_t)cap) && cap > 0) out[0] = 0;
}

/* (off unless turned on: no socket of it then) */
int ipv6_enabled(void) {
    int fd = socket(AF_INET6, SOCK_STREAM, 0);
    if (fd < 0) return 0;
    close(fd);
    return 1;
}

static int resolve(const char* name, int family, void* out, size_t at, size_t len) {
    struct addrinfo hint, *a = NULL;
    memset(&hint, 0, sizeof(hint));
    hint.ai_family = family;
    hint.ai_socktype = SOCK_STREAM;
    int rc = getaddrinfo(name, NULL, &hint, &a);
    if (rc == 0 && a) memcpy(out, (const char*)a->ai_addr + at, len);
    if (a) freeaddrinfo(a);
    return rc == 0 && a ? NET_OK : NET_ERR_DNS;
}

int dns_resolve(const char* name, ip4_t* out, uint32_t timeout_ms) {
    (void)timeout_ms;
    if (str_to_ip4(name, out)) return NET_OK;
    uint32_t v;
    int rc = resolve(name, AF_INET, &v, offsetof(struct sockaddr_in, sin_addr), 4);
    if (rc == NET_OK) *out = ntohl(v);
    return rc;
}

int dns_resolve6(const char* name, ip6_t* out, uint32_t timeout_ms) {
    (void)timeout_ms;
    if (!ipv6_enabled()) return NET_ERR_NOTREADY;
    if (ip6_parse(name, out)) return NET_OK;
    return resolve(name, AF_INET6, out->b, offsetof(struct sockaddr_in6, sin6_addr), 16);
}

/* ── connections ── */

/* until fd is ready for ev: 1, 0 (the time is over), or -1 (errno) */
static int ready(int fd, short ev, uint32_t start, uint32_t timeout_ms) {
    for (;;) {
        uint32_t gone = timer_ms() - start;
        if (gone >= timeout_ms) return 0;
        if (knet_stopped()) { errno = EINTR; return -1; }
        struct pollfd p = { fd, ev, 0 };
        uint32_t left = timeout_ms - gone;
        int r = poll(&p, 1, (int)(g_stop && left > 200 ? 200 : left));
        if (r > 0) return 1;
        if (r < 0 && errno != EINTR) return -1;
    }
}

static tcp_conn_t* open_to(const struct sockaddr* a, socklen_t al, uint32_t timeout_ms, int* err) {
    uint32_t start = timer_ms();
    int one = 1, e = 0;
    socklen_t el = sizeof(e);
    int fd = socket(a->sa_family, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) { *err = err_of(errno); return NULL; }
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
    if (connect(fd, a, al) != 0) {
        if (errno != EINPROGRESS) e = errno;
        else {
            int r = ready(fd, POLLOUT, start, timeout_ms);
            if (r == 0) e = ETIMEDOUT;
            else if (r < 0 || getsockopt(fd, SOL_SOCKET, SO_ERROR, &e, &el) != 0) e = errno;
        }
    }
    tcp_conn_t* c = e ? NULL : calloc(1, sizeof(*c));
    if (!c) { *err = e ? err_of(e) : NET_ERR_NOMEM; close(fd); return NULL; }
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    c->fd = fd;
    *err = NET_OK;
    return c;
}

tcp_conn_t* tcp_connect(ip4_t ip, uint16_t port, uint32_t timeout_ms, int* err) {
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    a.sin_addr.s_addr = htonl(ip);
    return open_to((struct sockaddr*)&a, sizeof(a), timeout_ms, err);
}

tcp_conn_t* tcp_connect6(const ip6_t* ip, uint16_t port, uint32_t timeout_ms, int* err) {
    struct sockaddr_in6 a;
    memset(&a, 0, sizeof(a));
    a.sin6_family = AF_INET6;
    a.sin6_port = htons(port);
    memcpy(&a.sin6_addr, ip->b, 16);
    return open_to((struct sockaddr*)&a, sizeof(a), timeout_ms, err);
}

int tcp_send(tcp_conn_t* c, const void* data, uint32_t len, uint32_t timeout_ms) {
    uint32_t done = 0, start = timer_ms();
    while (done < len) {
        ssize_t n = send(c->fd, (const char*)data + done, len - done, MSG_NOSIGNAL);
        if (n > 0) { done += (uint32_t)n; start = timer_ms(); continue; }
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK) { c->dead = 1; return err_of(errno); }
        int r = ready(c->fd, POLLOUT, start, timeout_ms);
        if (r <= 0) return r ? err_of(errno) : NET_ERR_TIMEOUT;
    }
    return (int)len;
}

int tcp_recv(tcp_conn_t* c, void* buf, uint32_t max, uint32_t timeout_ms) {
    uint32_t start = timer_ms();
    for (;;) {
        ssize_t n = recv(c->fd, buf, max, 0);
        if (n > 0) return (int)n;
        if (n == 0) { c->eof = 1; return 0; }
        if (errno == EINTR) continue;
        if (errno != EAGAIN && errno != EWOULDBLOCK) { c->dead = 1; return err_of(errno); }
        int r = ready(c->fd, POLLIN, start, timeout_ms);
        if (r <= 0) return r ? err_of(errno) : NET_ERR_TIMEOUT;
    }
}

int tcp_readable(const tcp_conn_t* c) {
    char b[1];
    int n = 0;
    ssize_t r = recv(c->fd, b, 1, MSG_PEEK | MSG_DONTWAIT);
    if (r == 0) return -1;
    if (r < 0) return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR ? 0 : -1;
    return ioctl(c->fd, FIONREAD, &n) == 0 && n > 0 ? n : 1;
}

tcp_state_t tcp_state(const tcp_conn_t* c) { return c->dead ? TCP_CLOSED : c->eof ? TCP_CLOSE_WAIT : TCP_ESTABLISHED; }

void tcp_close(tcp_conn_t* c) {
    if (!c) return;
    close(c->fd);
    free(c);
}

void tcp_abort(tcp_conn_t* c) {
    struct linger l = { 1, 0 };
    if (c) setsockopt(c->fd, SOL_SOCKET, SO_LINGER, &l, sizeof(l));
    tcp_close(c);
}

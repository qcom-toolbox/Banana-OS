/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "usock.h"
#include "uaccess.h"
#include "kheap.h"
#include "kstring.h"
#include "timer.h"
#include "random.h"
#include "../net/net.h"
#include "../net/tcp.h"
#include "../net/ipv6.h"
#include "../net/netlock.h"
#include "app.h"
#include "kfile.h"
#include "smp.h"
#include "spinlock.h"

/* Linux's values (the SDK's <sys/socket.h> has the same) */
#define AF_INET      2
#define AF_INET6     10
#define SOCK_STREAM  1
#define SOCK_DGRAM   2
#define SOL_SOCKET   1
#define IPPROTO_TCP  6
#define IPPROTO_UDP  17
#define IPPROTO_ICMP 1
#define IPPROTO_IPV6 41
#define IPPROTO_ICMPV6 58
#define IPV6_UNICAST_HOPS 16
#define IPV6_V6ONLY  26
#define SO_PROTOCOL  38
#define SO_DOMAIN    39
#define SO_REUSEADDR 2
#define SO_TYPE      3
#define SO_ERROR     4
#define SO_BROADCAST 6
#define SO_SNDBUF    7
#define SO_RCVBUF    8
#define SO_KEEPALIVE 9
#define SO_LINGER    13
#define SO_RCVTIMEO  20
#define SO_SNDTIMEO  21
#define SO_ACCEPTCONN 30
#define TCP_NODELAY  1
#define MSG_PEEK     0x2
#define MSG_TRUNC    0x20
#define MSG_DONTWAIT 0x40
#define MSG_WAITALL  0x100
#define SHUT_RD      0
#define SHUT_WR      1
#define SHUT_RDWR    2
#define POLLIN       0x1
#define POLLOUT      0x4
#define POLLERR      0x8
#define POLLHUP      0x10
#define POLLRDHUP    0x2000

#define EPIPE        32
#define EAGAIN       11
#define EACCES       13
#define EINVAL       22
#define ENOMEM       12
#define EINTR        4
#define EDESTADDRREQ 89
#define EMSGSIZE     90
#define ENOPROTOOPT  92
#define EPROTONOSUPPORT 93
#define EOPNOTSUPP   95
#define EAFNOSUPPORT 97
#define EADDRINUSE   98
#define EADDRNOTAVAIL 99
#define ENETDOWN     100
#define ENETUNREACH  101
#define ECONNRESET   104
#define EISCONN      106
#define ENOTCONN     107
#define ETIMEDOUT    110
#define ECONNREFUSED 111
#define EHOSTUNREACH 113
#define EALREADY     114
#define EINPROGRESS  115
#define EPROTO       71

enum { S_NEW, S_BOUND, S_LISTEN, S_CONN, S_CONNECTING };   /* (the last: a non-blocking connect goes on) */

/* one end of a socket */
typedef struct {
    int      v6;                          /* an IPv6 address (ip6), else IPv4 (ip) */
    ip4_t    ip;
    ip6_t    ip6;
    uint16_t port;
} addr_t;

typedef struct dgram {
    struct dgram* next;
    addr_t        from;
    uint8_t       ttl;                    /* (an echo socket's: the reply's) */
    uint32_t      len;
    uint8_t       data[];
} dgram_t;

#define DGRAM_QUEUE 64

struct usock {
    int             type, nonblock, state;
    int             v6;                   /* AF_INET6: its addresses are struct sockaddr_in6 */
    int             v6only;               /* IPV6_V6ONLY: no IPv4 (as ::ffff:a.b.c.d) through it */
    int             icmp;                 /* an echo socket (SOCK_DGRAM, IPPROTO_ICMP or ICMPV6): lport is its identifier */
    tcp_conn_t*     c;
    tcp_listener_t* l;                    /* IPv4's */
    tcp_listener_t* l6;                   /* IPv6's (an AF_INET6 socket may have both) */
    uint16_t        lport;
    int             auto_port;     /* lport picked by bind (port 0): listen may pick another */
    addr_t          la;                   /* bound to this address of ours (port unused; none: any) */
    addr_t          ra;                   /* the peer */
    int             has_peer;
    int             err;                  /* SO_ERROR */
    int             err_told;             /* ... that of the connection (tcp_err) was asked for */
    int             failed;               /* its connect() came to nothing */
    int             fresh;                /* connected meanwhile: connect() says so once (0), then EISCONN */
    int             rst_close;            /* SO_LINGER, no time: close() resets the connection */
    uint32_t        rcvtimeo, sndtimeo;   /* ms (0: none) */
    int             shut_rd, shut_wr;
    int             reuse, nodelay, keepalive, broadcast;
    int             udp_bound;            /* 1: IPv4's port, 2: IPv6's, 3: both */
    dgram_t*        qh;
    dgram_t*        qt;
    int             qn;
    struct usock*   later;                /* usock_close_later's list */
};

static void (*g_wait)(void);
void usock_set_wait(void (*fn)(void)) { g_wait = fn; }
static void step(void) { int d = net_lock_drop(); if (g_wait) g_wait(); net_lock_take(d); }

/* a signal waits for the calling app: its blocking call ends with EINTR */
static int (*g_intr)(void);
void usock_set_intr(int (*fn)(void)) { g_intr = fn; net_set_sig_intr(fn); }
static int intr(void) { return g_intr && g_intr(); }

/* one step of a blocking wait (ms): 50, or for a service 500 (it is woken
 * by what it waits for - net_nap); never past the socket's own timeout */
static uint32_t block_ms(const usock_t* s, uint32_t start) {
    uint32_t w = app_cur_daemon() ? 500 : 50;
    if (s->rcvtimeo) {
        uint32_t gone = timer_ms() - start;
        uint32_t left = gone >= s->rcvtimeo ? 1 : s->rcvtimeo - gone;
        if (left < w) w = left;
    }
    return w;
}

static int net_errno(int e) {
    switch (e) {
    case NET_ERR_TIMEOUT:  return -ETIMEDOUT;
    case NET_ERR_RESET:    return -ECONNRESET;
    case NET_ERR_REFUSED:  return -ECONNREFUSED;
    case NET_ERR_NOROUTE:  return -EHOSTUNREACH;
    case NET_ERR_NOMEM:    return -ENOMEM;
    case NET_ERR_CLOSED:   return -EPIPE;
    case NET_ERR_NOTREADY: case NET_ERR_NODEV: return -ENETDOWN;
    case NET_ERR_INTR:     return -EINTR;
    case NET_ERR_FIREWALL: return -EACCES;                    /* (not EPERM: -1 is "it failed" to the C library) */
    default:               return -EPROTO;
    }
}

static int is_any6(const ip6_t* a) { for (int i = 0; i < 16; i++) if (a->b[i]) return 0; return 1; }
static int is_any(const addr_t* a) { return a->v6 ? is_any6(&a->ip6) : !a->ip; }

/* a non-blocking connect(): 1 while it goes on; else it is S_CONN, or it
 * failed (s->err says why) and the socket is as new */
static int still_connecting(usock_t* s) {
    if (s->state != S_CONNECTING) return 0;
    tcp_state_t t = tcp_state(s->c);
    if (t == TCP_SYN_SENT) return 1;
    if (t == TCP_CLOSED) {
        int e = tcp_err(s->c);
        s->err = -net_errno(e ? e : NET_ERR_REFUSED);
        tcp_close(s->c);
        s->c = NULL;
        s->state = S_NEW;
        s->has_peer = 0;
        s->failed = 1;
        return 0;
    }
    s->state = S_CONN;
    s->fresh = 1;
    return 0;
}

/* a send or receive on a socket that is still connecting: 0 connected, or -errno */
static int connected(usock_t* s, int nb) {
    while (s->state == S_CONNECTING) {
        uint32_t gen = kpipe_generation();
        if (!still_connecting(s)) break;
        if (nb) return -EAGAIN;
        net_wait_gen(gen, net_nap(500));
        step();
        if (intr()) return -EINTR;
    }
    if (s->state == S_CONN) return 0;
    if (s->failed && s->err) { int e = s->err; s->err = 0; return -e; }
    return s->failed ? -EPIPE : -ENOTCONN;
}

/* struct sockaddr_in: family (host order), port and address (network order);
 * sockaddr_in6: family, port, flow label, address, scope. An IPv4 address in
 * an AF_INET6 socket is ::ffff:a.b.c.d (a->v6 is 0 for it) */
static int sa_get(const usock_t* s, const void* sa, int len, addr_t* a) {
    const uint8_t* b = (const uint8_t*)sa;
    if (!b || len < 2) return -EINVAL;
    int family = b[0] | b[1] << 8;
    memset(a, 0, sizeof(*a));
    if (family == AF_INET && (!s->v6 || (s->type == SOCK_DGRAM && !s->icmp))) {
        if (len < 8) return -EINVAL;
        if (s->v6 && s->v6only) return -ENETUNREACH;
        a->port = (uint16_t)(b[2] << 8 | b[3]);
        a->ip = (ip4_t)b[4] << 24 | (ip4_t)b[5] << 16 | (ip4_t)b[6] << 8 | b[7];
        return 0;
    }
    if (!s->v6 || family != AF_INET6) return -EAFNOSUPPORT;
    if (len < 24) return -EINVAL;
    static const uint8_t MAPPED[12] = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF };
    a->port = (uint16_t)(b[2] << 8 | b[3]);
    if (!memcmp(b + 8, MAPPED, 12)) {
        if (s->v6only || s->icmp) return -ENETUNREACH;
        a->ip = (ip4_t)b[20] << 24 | (ip4_t)b[21] << 16 | (ip4_t)b[22] << 8 | b[23];
        return 0;
    }
    a->v6 = 1;
    memcpy(&a->ip6, b + 8, 16);
    return 0;
}

static void sa_put(const usock_t* s, void* sa, int* len, const addr_t* a) {
    if (!sa || !len) return;
    uint8_t b[28] = { 0 };
    int size = s->v6 ? 28 : 16;
    b[0] = (uint8_t)(s->v6 ? AF_INET6 : AF_INET);
    b[2] = (uint8_t)(a->port >> 8);
    b[3] = (uint8_t)a->port;
    if (a->v6) {
        memcpy(b + 8, &a->ip6, 16);
        if (a->ip6.b[0] == 0xFE && (a->ip6.b[1] & 0xC0) == 0x80) b[24] = 2;      /* link-local: the network card's index (eth0) */
    } else {
        uint8_t* q = b + (s->v6 ? 20 : 4);
        if (s->v6 && a->ip) b[18] = b[19] = 0xFF;
        q[0] = (uint8_t)(a->ip >> 24); q[1] = (uint8_t)(a->ip >> 16); q[2] = (uint8_t)(a->ip >> 8); q[3] = (uint8_t)a->ip;
    }
    int n = *len < size ? (*len < 0 ? 0 : *len) : size;
    memcpy(sa, b, (size_t)n);
    *len = size;
}

/* connecting to "any" is connecting to this machine, as on Linux */
static void any_is_self(addr_t* a) {
    if (!is_any(a)) return;
    if (a->v6) a->ip6.b[15] = 1;
    else a->ip = 0x7F000001u;
}

static uint16_t ephemeral(void) { return (uint16_t)(49152u + random_u32() % 16384u); }

/* the address this end has towards the peer */
static void local_addr(const usock_t* s, addr_t* a) {
    memset(a, 0, sizeof(*a));
    if (!s->has_peer) { *a = s->la; if (s->v6 && !a->ip) a->v6 = 1; }        /* (:: rather than ::ffff:0.0.0.0) */
    else if (s->ra.v6) {
        a->v6 = 1;
        if (!s->c || !tcp_local6(s->c, &a->ip6)) (void)ipv6_source(&s->ra.ip6, &a->ip6);
    } else if ((s->ra.ip >> 24) == 127) a->ip = s->ra.ip;
    else {
        netif_t* nf = net_if();
        a->ip = nf && nf->configured ? nf->ip : 0;
    }
    a->port = s->lport;
}

/* proto: 0 or the type's own (TCP, UDP), or IPPROTO_ICMP with SOCK_DGRAM -
 * an echo socket, as Linux's "ping sockets": anyone may send echo requests
 * (ICMP type 8) through it, the kernel puts the socket's identifier in them
 * and gives it the replies that carry it (whole ICMP messages, no IP header) */
usock_t* usock_new(int family, int type, int proto, int* err) {
    NET_GUARD;
    if (family != AF_INET && (family != AF_INET6 || !ipv6_enabled())) { *err = -EAFNOSUPPORT; return NULL; }   /* (IPv6 off: programs use IPv4) */
    if (type != SOCK_STREAM && type != SOCK_DGRAM) { *err = -EPROTONOSUPPORT; return NULL; }
    int icmp = type == SOCK_DGRAM && proto == (family == AF_INET6 ? IPPROTO_ICMPV6 : IPPROTO_ICMP);
    if (proto && !icmp && proto != (type == SOCK_STREAM ? IPPROTO_TCP : IPPROTO_UDP)) { *err = -EPROTONOSUPPORT; return NULL; }
    usock_t* s = (usock_t*)kzalloc(sizeof(usock_t));
    if (!s) { *err = -ENOMEM; return NULL; }
    s->type = type;
    s->v6 = family == AF_INET6;
    s->icmp = icmp;
    return s;
}

/* a datagram (UDP) or an echo reply for the socket: at the end of its queue */
static void queue_in(usock_t* s, const addr_t* from, const uint8_t* data, uint32_t len, uint8_t ttl) {
    if (s->qn >= DGRAM_QUEUE) return;               /* full: dropped, as UDP may */
    dgram_t* d = (dgram_t*)kmalloc(sizeof(dgram_t) + len);
    if (!d) return;
    d->next = NULL;
    d->from = *from;
    d->ttl = ttl;
    d->len = len;
    memcpy(d->data, data, len);
    if (s->qt) s->qt->next = d; else s->qh = d;
    s->qt = d;
    s->qn++;
}

/* a connected UDP socket hears its peer only: that address, that port */
static int from_peer(const usock_t* s, const addr_t* a) {
    if (!s->has_peer) return 1;
    if (a->port != s->ra.port || !a->v6 != !s->ra.v6) return 0;
    return a->v6 ? !memcmp(&a->ip6, &s->ra.ip6, 16) : a->ip == s->ra.ip;
}

/* (net/icmp.c, net/ipv6.c and net/udp.c call these as packets come in) */
static void icmp_in(ip4_t src, const uint8_t* msg, uint32_t len, uint8_t ttl, void* ctx) {
    addr_t a = { .ip = src };
    queue_in((usock_t*)ctx, &a, msg, len, ttl);
}
static void icmp6_in(const ip6_t* src, const uint8_t* msg, uint32_t len, uint8_t hops, void* ctx) {
    addr_t a = { .v6 = 1, .ip6 = *src };
    queue_in((usock_t*)ctx, &a, msg, len, hops);
}
static void udp_in(ip4_t src, uint16_t sport, const uint8_t* data, uint32_t len, void* ctx) {
    addr_t a = { .ip = src, .port = sport };
    if (from_peer((usock_t*)ctx, &a)) queue_in((usock_t*)ctx, &a, data, len, 0);
}
static void udp6_in(const ip6_t* src, uint16_t sport, const uint8_t* data, uint32_t len, void* ctx) {
    addr_t a = { .v6 = 1, .ip6 = *src, .port = sport };
    if (from_peer((usock_t*)ctx, &a)) queue_in((usock_t*)ctx, &a, data, len, 0);
}

static void udp_let_go(usock_t* s) {
    if (s->udp_bound & 1) { if (s->icmp) icmp_sock_unbind(s->lport); else udp_unbind(s->lport); }
    if (s->udp_bound & 2) { if (s->icmp) icmp6_sock_unbind(s->lport); else udp6_unbind(s->lport); }
    s->udp_bound = 0;
}

/* which of IPv4 (1) and IPv6 (2) the socket receives from, bound as it is */
static int sides(const usock_t* s) {
    if (!s->v6) return 1;
    if (s->la.v6 && !is_any6(&s->la.ip6)) return 2;          /* one IPv6 address */
    if (s->la.ip) return 1;                                  /* one IPv4 address (::ffff:a.b.c.d) */
    return s->v6only || s->icmp ? 2 : 3;
}

static int udp_bind_port(usock_t* s, uint16_t port) {
    if (s->udp_bound) return -EINVAL;
    int want = sides(s);
    for (int tries = 0; tries < 64; tries++) {
        uint16_t p = port ? port : ephemeral();
        s->lport = p;
        if ((want & 1) && (s->icmp ? icmp_sock_bind(p, icmp_in, s) : udp_bind(p, udp_in, s)) == 0) s->udp_bound |= 1;
        if ((want & 2) && (s->icmp ? icmp6_sock_bind(p, icmp6_in, s) : udp6_bind(p, udp6_in, s)) == 0) s->udp_bound |= 2;
        if (s->udp_bound == want) {
            if (!s->icmp && !is_any(&s->la)) {
                if (s->la.v6) udp6_bind_only(p, &s->la.ip6);
                else udp_bind_only(p, s->la.ip);
            }
            s->state = S_BOUND;
            return 0;
        }
        udp_let_go(s);
        s->lport = 0;
        if (port) return -EADDRINUSE;
    }
    return -EADDRINUSE;
}

void usock_close(usock_t* s) {
    NET_GUARD;
    if (!s) return;
    if (s->c && s->rst_close && s->state == S_CONN) tcp_abort(s->c);
    else if (s->c) tcp_close(s->c);                  /* (graceful: the stack finishes it) */
    if (s->l) tcp_unlisten(s->l);
    if (s->l6) tcp_unlisten(s->l6);
    udp_let_go(s);
    while (s->qh) { dgram_t* d = s->qh; s->qh = d->next; kfree(d); }
    kfree(s);
}

/* an address a socket may be bound to: one of this machine's (or, for
 * datagrams, a group's or the network's broadcast address) */
static int ours(const addr_t* a, int dgram) {
    if (a->v6) return ipv6_is_ours(&a->ip6) || (dgram && a->ip6.b[0] == 0xFF);
    netif_t* nf = net_if();
    if ((a->ip >> 24) == 127) return 1;
    if (nf && nf->configured && a->ip == nf->ip) return 1;
    return dgram && ((a->ip >> 28) == 14 || a->ip == 0xFFFFFFFFu ||
                     (nf && nf->configured && a->ip == (nf->ip | ~nf->netmask)));
}

int usock_bind(usock_t* s, const void* sa, int len) {
    NET_GUARD;
    addr_t a;
    int rc = sa_get(s, sa, len, &a);
    if (rc) return rc;
    if (s->state != S_NEW) return -EINVAL;
    if (!is_any(&a) && !ours(&a, s->type == SOCK_DGRAM)) return -EADDRNOTAVAIL;
    s->la = a;
    if (s->type == SOCK_DGRAM) {
        rc = udp_bind_port(s, a.port);
        if (rc) memset(&s->la, 0, sizeof(s->la));
        return rc;
    }
    s->lport = a.port ? a.port : ephemeral();        /* (taken by listen; getsockname shows it now) */
    s->auto_port = !a.port;
    s->state = S_BOUND;
    return 0;
}

int usock_listen(usock_t* s, int backlog) {
    NET_GUARD;
    if (s->type != SOCK_STREAM) return -EOPNOTSUPP;
    if (s->state == S_LISTEN) {
        tcp_listen_backlog(s->l, backlog);
        tcp_listen_backlog(s->l6, backlog);
        return 0;
    }
    if (s->state == S_CONN || s->state == S_CONNECTING) return -EINVAL;
    int err = 0, want = sides(s);
    for (int tries = 0; tries < 64; tries++) {
        uint16_t p = s->lport && (!s->auto_port || !tries) ? s->lport : ephemeral();
        if (want & 1) s->l = tcp_listen(p, &err);
        if (want & 2) s->l6 = tcp_listen6(p, &err);
        if ((!(want & 1) || s->l) && (!(want & 2) || s->l6)) {
            if (!is_any(&s->la)) tcp_listen_only(s->la.v6 ? s->l6 : s->l, s->la.ip, &s->la.ip6);
            tcp_listen_backlog(s->l, backlog);
            tcp_listen_backlog(s->l6, backlog);
            s->lport = p;
            s->state = S_LISTEN;
            return 0;
        }
        if (s->l) tcp_unlisten(s->l);
        if (s->l6) tcp_unlisten(s->l6);
        s->l = s->l6 = NULL;
        if (s->lport && !s->auto_port) break;
    }
    return -EADDRINUSE;
}

usock_t* usock_accept(usock_t* s, void* sa, int* len, int* err) {
    NET_GUARD;
    if (s->state != S_LISTEN) { *err = -EINVAL; return NULL; }
    uint32_t start = timer_ms();
    for (;;) {
        if (!s->nonblock) net_sockwait(1);
        tcp_conn_t* c = tcp_accept2(s->l, s->l6, s->nonblock ? 0 : block_ms(s, start));
        net_sockwait(0);
        if (c) {
            usock_t* n = (usock_t*)kzalloc(sizeof(usock_t));
            if (!n) { tcp_abort(c); *err = -ENOMEM; return NULL; }
            n->type = SOCK_STREAM;
            n->v6 = s->v6;
            n->c = c;
            n->state = S_CONN;
            n->lport = s->lport;
            n->ra.v6 = tcp_peer6(c, &n->ra.ip6, &n->ra.port);
            if (!n->ra.v6) tcp_peer(c, &n->ra.ip, &n->ra.port);
            n->has_peer = 1;
            sa_put(n, sa, len, &n->ra);
            return n;
        }
        if (s->nonblock || (s->rcvtimeo && timer_ms() - start >= s->rcvtimeo)) { *err = -EAGAIN; return NULL; }
        step();
        if (s->state != S_LISTEN) { *err = -EINVAL; return NULL; }       /* (shut down by another thread) */
        if (intr()) { *err = -EINTR; return NULL; }
    }
}

int usock_connect(usock_t* s, const void* sa, int len) {
    NET_GUARD;
    if (sa && len >= 2 && !((const uint8_t*)sa)[0] && !((const uint8_t*)sa)[1]) {      /* AF_UNSPEC: a datagram socket's peer forgotten */
        if (s->type != SOCK_DGRAM) return -EAFNOSUPPORT;
        s->has_peer = 0;
        return 0;
    }
    addr_t a;
    int rc = sa_get(s, sa, len, &a);
    if (rc) return rc;
    any_is_self(&a);
    if (s->type == SOCK_DGRAM) {                    /* the default peer */
        ip6_t from;
        if (a.v6 && ipv6_source(&a.ip6, &from) != NET_OK) return -ENETUNREACH;         /* (what tells a program it has no way there) */
        if (!s->udp_bound && (rc = udp_bind_port(s, 0)) != 0) return rc;
        s->ra = a;
        s->has_peer = 1;
        return 0;
    }
    int went_on = s->state == S_CONNECTING;
    if (went_on && !still_connecting(s) && s->state != S_CONN) { rc = -s->err; s->err = 0; return rc; }
    if (s->state == S_CONN) { rc = s->fresh ? 0 : -EISCONN; s->fresh = 0; return rc; }
    if (s->state == S_LISTEN) return -EINVAL;
    if (went_on && s->nonblock) return -EALREADY;
    int err = 0;
    uint32_t wait = s->sndtimeo ? s->sndtimeo : 30000, start = timer_ms();
    ip6_t from;
    if (a.v6 && ipv6_source(&a.ip6, &from) != NET_OK) return -ENETUNREACH;             /* (a program then tries IPv4) */
    if (!went_on) {
        tcp_conn_t* c = tcp_connect_start(a.ip, a.v6 ? &a.ip6 : NULL, a.port, s->lport, s->nonblock ? 0 : wait, &err);
        if (!c) return s->nonblock && err == NET_ERR_NOTREADY ? -ENETUNREACH : net_errno(err);
        s->c = c;
        s->state = S_CONNECTING;
        s->failed = s->fresh = s->err = s->err_told = 0;
        s->ra = a;
        s->has_peer = 1;
        s->lport = tcp_local_port(c);
        net_poll();                                 /* (this machine's own answer is there at once) */
    }
    for (;;) {
        uint32_t gen = kpipe_generation();
        if (!still_connecting(s)) break;
        if (s->nonblock) return -EINPROGRESS;
        uint32_t gone = timer_ms() - start;
        if (gone >= wait) {
            tcp_abort(s->c);
            s->c = NULL;
            s->state = S_NEW;
            s->has_peer = 0;
            return -ETIMEDOUT;
        }
        net_wait_gen(gen, net_nap(wait - gone));
        step();
        if (intr()) return -EINTR;                  /* (it goes on: poll() and SO_ERROR tell, as on Linux) */
    }
    s->fresh = 0;
    if (s->state == S_CONN) return 0;
    rc = -s->err;
    s->err = 0;
    return rc;
}

static long send_dgram(usock_t* s, const void* buf, uint32_t len, const void* sa, int salen);

long usock_send(usock_t* s, const void* buf, uint32_t len, int flags, const void* sa, int salen) {
    NET_GUARD;
    if (s->shut_wr) return -EPIPE;
    if (s->type == SOCK_DGRAM) {
        /* (a copy: what is looked at, summed and sent is the same) */
        if (len > 65535) return -EMSGSIZE;
        uint8_t* k = (uint8_t*)kmalloc(len + 1);
        if (!k) return -ENOMEM;
        user_copy(k, buf, len);
        long rc = send_dgram(s, k, len, sa, salen);
        kfree(k);
        return rc;
    }
    { int rc = connected(s, s->nonblock || (flags & MSG_DONTWAIT)); if (rc) return rc; }
    if (!len) return 0;
    if ((s->nonblock || (flags & MSG_DONTWAIT))) {
        uint32_t room = tcp_send_room(s->c, len);
        if (!room) return tcp_state(s->c) == TCP_CLOSED ? -EPIPE : -EAGAIN;
        if (len > room) len = room;
    }
    int rc = tcp_send(s->c, buf, len, s->sndtimeo ? s->sndtimeo : 60000);
    if (rc < 0) return rc == NET_ERR_TIMEOUT ? -EAGAIN : net_errno(rc) == -EPIPE ? -EPIPE : net_errno(rc);
    return rc;
}

static long send_dgram(usock_t* s, const void* buf, uint32_t len, const void* sa, int salen) {
    addr_t a = s->ra;
    if (sa) { int rc = sa_get(s, sa, salen, &a); if (rc) return rc; any_is_self(&a); }
    else if (!s->has_peer) return s->v6 ? -EDESTADDRREQ : -ENOTCONN;
    if (len > (a.v6 ? IP6_MAX_PAYLOAD - 8 : 1472) + (s->icmp ? 8u : 0u)) return -EMSGSIZE;
    if (!s->udp_bound) { int rc = udp_bind_port(s, 0); if (rc) return rc; }
    if (s->icmp) {                                /* (an echo request, and only that - as Linux) */
        if (len < 8 || ((const uint8_t*)buf)[0] != (a.v6 ? 128 : 8) || ((const uint8_t*)buf)[1] != 0) return -EINVAL;
        int rc = a.v6 ? icmp6_sock_send(&a.ip6, s->lport, (const uint8_t*)buf, len) : icmp_sock_send(a.ip, s->lport, (const uint8_t*)buf, len);
        return rc < 0 ? (a.v6 && rc == NET_ERR_NOTREADY ? -ENETUNREACH : net_errno(rc)) : (long)len;
    }
    int rc = a.v6 ? udp6_send(&a.ip6, s->lport, a.port, buf, len) : udp_send(a.ip, s->lport, a.port, buf, len);
    return rc < 0 ? (a.v6 && rc == NET_ERR_NOTREADY ? -ENETUNREACH : net_errno(rc)) : (long)len;
}

long usock_recv(usock_t* s, void* buf, uint32_t len, int flags, void* sa, int* salen) {
    NET_GUARD;
    int nb = s->nonblock || (flags & MSG_DONTWAIT);
    uint32_t start = timer_ms();
    if (s->type == SOCK_DGRAM) {
        if (!s->udp_bound) return nb ? -EAGAIN : -ENOTCONN;
        for (;;) {
            uint32_t gen = kpipe_generation();
            if (s->qh) break;
            if (nb || (s->rcvtimeo && timer_ms() - start >= s->rcvtimeo)) return -EAGAIN;
            if (s->shut_rd) return 0;
            net_wait_gen(gen, net_nap(block_ms(s, start)));
            step();
            if (intr()) return -EINTR;
        }
        dgram_t* d = s->qh;
        uint32_t n = d->len < len ? d->len : len, whole = d->len;
        user_copy(buf, d->data, n);
        int room = salen ? *salen : 0;
        sa_put(s, sa, salen, &d->from);
        /* an echo reply's TTL or hop limit: in sin_zero[0] or the flow label's first byte, for
         * the C library's recvmsg (IP_RECVTTL, IPV6_RECVHOPLIMIT) - Banana OS's own */
        if (s->icmp && sa && room >= 9) ((uint8_t*)sa)[s->v6 ? 4 : 8] = d->ttl;
        if (!(flags & MSG_PEEK)) {
            s->qh = d->next;
            if (!s->qh) s->qt = NULL;
            s->qn--;
            kfree(d);
        }
        return (long)(flags & MSG_TRUNC ? whole : n);
    }
    { int rc = connected(s, nb); if (rc) return rc; }
    if (!len) return 0;
    uint32_t got = 0;
    for (;;) {
        if (s->shut_rd && tcp_readable(s->c) <= 0) return (long)got;       /* (what had come is still there to read) */
        if (flags & MSG_PEEK) {
            int r = tcp_readable(s->c);
            if (r > 0) return tcp_peek(s->c, buf, len);
            if (r < 0) return 0;
        } else {
            if (!nb) net_sockwait(1);
            int r = tcp_recv(s->c, (uint8_t*)buf + got, len - got, nb ? 0 : block_ms(s, start));
            net_sockwait(0);
            if (r > 0) {
                got += (uint32_t)r;
                if (!(flags & MSG_WAITALL) || got == len) return (long)got;
                continue;
            }
            if (r == 0) return (long)got;                 /* the peer closed */
            if (r != NET_ERR_TIMEOUT) return got ? (long)got : net_errno(r) == -EPIPE ? 0 : net_errno(r);
        }
        if (nb || (s->rcvtimeo && timer_ms() - start >= s->rcvtimeo)) return got ? (long)got : -EAGAIN;
        if (flags & MSG_PEEK) net_wait(10);
        step();
        if (intr()) return got ? (long)got : -EINTR;
    }
}

int usock_shutdown(usock_t* s, int how) {
    NET_GUARD;
    if (how < SHUT_RD || how > SHUT_RDWR) return -EINVAL;
    if (s->state == S_LISTEN) {                      /* no more connections; accept() in another thread ends */
        if (how == SHUT_WR) return 0;
        tcp_unlisten(s->l);
        tcp_unlisten(s->l6);
        s->l = s->l6 = NULL;
        s->state = S_BOUND;
        net_wake_waiters();
        return 0;
    }
    if (s->type == SOCK_STREAM) {
        if (still_connecting(s)) {
            tcp_abort(s->c);
            s->c = NULL;
            s->state = S_NEW;
            s->has_peer = 0;
            s->failed = 1;
            net_wake_waiters();
            return 0;
        }
        if (s->state != S_CONN) return -ENOTCONN;
    }
    if (how != SHUT_WR) s->shut_rd = 1;
    if (how != SHUT_RD) {
        s->shut_wr = 1;
        if (s->c) tcp_shutdown(s->c);
    }
    net_wake_waiters();                              /* (a thread that waits in recv, or in poll) */
    return s->type == SOCK_DGRAM && !s->has_peer ? -ENOTCONN : 0;
}

static int opt_int(void* val, int* len, int v) {
    if (!val || !len || *len < 4) return -EINVAL;
    *(int*)val = v;
    *len = 4;
    return 0;
}

int usock_opt(usock_t* s, int set, int level, int name, void* val, int* len) {
    NET_GUARD;
    if (!len) return -EINVAL;
    int iv = set && val && *len >= 4 ? *(int*)val : 0;
    if (level == SOL_SOCKET) {
        switch (name) {
        case SO_REUSEADDR: case 15 /* SO_REUSEPORT */:
            if (set) { s->reuse = iv != 0; return 0; }
            return opt_int(val, len, s->reuse);
        case SO_DOMAIN: return set ? -ENOPROTOOPT : opt_int(val, len, s->v6 ? AF_INET6 : AF_INET);
        case SO_TYPE:  return set ? -ENOPROTOOPT : opt_int(val, len, s->type);
        case SO_PROTOCOL: return set ? -ENOPROTOOPT : opt_int(val, len, s->icmp ? (s->v6 ? IPPROTO_ICMPV6 : IPPROTO_ICMP) : s->type == SOCK_STREAM ? IPPROTO_TCP : IPPROTO_UDP);
        case SO_ERROR: {
            if (set) return -ENOPROTOOPT;
            (void)still_connecting(s);
            int e = s->err;
            if (!e && s->c && !s->err_told && tcp_err(s->c)) { e = -net_errno(tcp_err(s->c)); s->err_told = 1; }
            s->err = 0;
            return opt_int(val, len, e);
        }
        case SO_BROADCAST:
            if (set) { s->broadcast = iv != 0; return 0; }
            return opt_int(val, len, s->broadcast);
        case SO_KEEPALIVE:
            if (set) { s->keepalive = iv != 0; return 0; }
            return opt_int(val, len, s->keepalive);
        case SO_LINGER:                              /* struct linger: on, seconds */
            if (set) {
                if (*len < 8 || !val) return -EINVAL;
                s->rst_close = ((int*)val)[0] && !((int*)val)[1];
                return 0;
            }
            if (*len < 8 || !val) return -EINVAL;
            ((int*)val)[0] = s->rst_close;
            ((int*)val)[1] = 0;
            *len = 8;
            return 0;
        case SO_SNDBUF: case SO_RCVBUF:
            return set ? 0 : opt_int(val, len, 65536);
        case SO_ACCEPTCONN: return set ? -ENOPROTOOPT : opt_int(val, len, s->state == S_LISTEN);
        case SO_RCVTIMEO: case SO_SNDTIMEO: {
            /* struct timeval: two longs (the app's size: the kernel's) */
            uint32_t* t = name == SO_RCVTIMEO ? &s->rcvtimeo : &s->sndtimeo;
            if ((size_t)*len < 2 * sizeof(long) || !val) return -EINVAL;
            long* tv = (long*)val;
            if (set) { *t = (uint32_t)(tv[0] * 1000 + tv[1] / 1000); return 0; }
            tv[0] = (long)(*t / 1000);
            tv[1] = (long)(*t % 1000) * 1000;
            *len = (int)(2 * sizeof(long));
            return 0;
        }
        default:
            return set ? 0 : opt_int(val, len, 0);  /* (the rest: accepted, no effect) */
        }
    }
    if (level == IPPROTO_TCP) {
        if (name == TCP_NODELAY) {
            if (set) { s->nodelay = iv != 0; return 0; }
            return opt_int(val, len, s->nodelay);
        }
        return set ? 0 : opt_int(val, len, 0);
    }
    if (level == IPPROTO_IPV6 && s->v6) {
        if (name == IPV6_V6ONLY) {
            if (!set) return opt_int(val, len, s->v6only);
            if (s->state != S_NEW) return -EINVAL;
            s->v6only = iv != 0;
            return 0;
        }
        return set ? 0 : opt_int(val, len, name == IPV6_UNICAST_HOPS ? 64 : 0);        /* (the rest: accepted, no effect) */
    }
    if (level == IPPROTO_ICMPV6 && s->v6) return set ? 0 : opt_int(val, len, 0);
    if (level == 0 && name == 4 && !set) { *len = 0; return 0; }   /* IP_OPTIONS: none */
    if (level == 0) return set ? 0 : opt_int(val, len, 0);      /* IPPROTO_IP: TOS, TTL... */
    return -ENOPROTOOPT;
}

int usock_name(usock_t* s, int peer, void* sa, int* len) {
    NET_GUARD;
    if (peer) {
        if (!s->has_peer) return -ENOTCONN;
        sa_put(s, sa, len, &s->ra);
        return 0;
    }
    addr_t a;
    local_addr(s, &a);
    sa_put(s, sa, len, &a);
    return 0;
}

void usock_set_nonblock(usock_t* s, int on) { s->nonblock = on != 0; }
int usock_timed(const usock_t* s) { return s->rcvtimeo || s->sndtimeo; }
int  usock_nonblock(usock_t* s) { return s->nonblock; }

int usock_nread(usock_t* s) {
    NET_GUARD;
    if (s->type == SOCK_DGRAM) return s->qh ? (int)s->qh->len : 0;
    if (s->state != S_CONN) return 0;
    int r = tcp_readable(s->c);
    return r > 0 ? r : 0;
}

int usock_poll(usock_t* s, int events) {
    NET_GUARD;
    int r = 0, connecting = s->type == SOCK_STREAM && still_connecting(s);
    if (s->type == SOCK_DGRAM) {
        if (s->qh) r |= POLLIN;
        r |= POLLOUT;
    } else if (s->state == S_LISTEN) {
        if (tcp_pending(s->l) || tcp_pending(s->l6)) r |= POLLIN;
    } else if (s->state == S_CONN) {
        /* (as Linux: the end of what the other side sends is POLLIN - read
         * gives 0 - and POLLRDHUP; POLLHUP, that both ways are over) */
        int over = tcp_state(s->c) == TCP_CLOSED, done = s->shut_rd || tcp_peer_done(s->c);
        if (done || tcp_readable(s->c)) r |= POLLIN;
        if (done) r |= POLLRDHUP;
        if (over || (done && s->shut_wr)) r |= POLLHUP;
        if (over || s->shut_wr || tcp_send_space(s->c)) r |= POLLOUT;
        if (tcp_err(s->c) && !s->err_told) r |= POLLERR;
    } else if (!connecting) {
        r |= POLLOUT | POLLHUP;                         /* (not connected) */
        if (s->failed) r |= POLLIN | POLLRDHUP | (s->err ? POLLERR : 0);
    }
    return r & (events | POLLERR | POLLHUP);
}

/* ── another core (kernel/app.c): calls that finish at once ───────── */

/* A connected stream socket's send that fits whole now (nb: what fits), or
 * a receive of what has arrived - under the network lock, then what that
 * sent to this machine delivered. -11: not here (the lock taken, nothing
 * there, no room, closed, an error...: the boot core does it, and waits) */
long usock_send_now(usock_t* s, const void* buf, uint32_t len, int nb) {
    if (!net_trylock()) return -11;
    long rc = -11;
    if (s->type == SOCK_STREAM && s->state == S_CONN && s->c && !s->shut_wr && len) {
        uint32_t room = tcp_send_room(s->c, len);
        if (room < len && nb && room) len = room;
        if (room >= len) rc = tcp_send_now(s->c, buf, len) == (int)len ? (long)len : -11;
        if (rc > 0) net_local_deliver();
    }
    net_unlock();
    return rc;
}

long usock_recv_now(usock_t* s, void* buf, uint32_t len) {
    if (!net_trylock()) return -11;
    long rc = -11;
    if (s->type == SOCK_STREAM && s->state == S_CONN && s->c && !s->shut_rd && len && tcp_readable(s->c) > 0) {
        int n = tcp_recv_now(s->c, buf, len);
        if (n > 0) { rc = n; net_local_deliver(); }
    }
    net_unlock();
    return rc;
}

/* a socket's last reference let go on another core: closed there if the
 * lock is free, else by netd (usock_reap) */
static spinlock_t g_later_lock;
static usock_t* g_later;
void usock_close_any(usock_t* s) {
    if (!s) return;
    if (cpu_id() == 0) { usock_close(s); return; }
    if (net_trylock()) { usock_close(s); net_unlock(); return; }
    uintptr_t f = spin_lock_irq(&g_later_lock);
    s->later = g_later;
    g_later = s;
    spin_unlock_irq(&g_later_lock, f);
    net_kick();
}

void usock_reap(void) {
    if (!g_later) return;
    uintptr_t f = spin_lock_irq(&g_later_lock);
    usock_t* l = g_later;
    g_later = NULL;
    spin_unlock_irq(&g_later_lock, f);
    while (l) { usock_t* n = l->later; usock_close(l); l = n; }
}

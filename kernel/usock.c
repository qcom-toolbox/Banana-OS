/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "usock.h"
#include "kheap.h"
#include "kstring.h"
#include "timer.h"
#include "random.h"
#include "../net/net.h"
#include "../net/tcp.h"
#include "../net/netlock.h"
#include "app.h"
#include "kfile.h"
#include "smp.h"
#include "spinlock.h"

/* Linux's values (the SDK's <sys/socket.h> has the same) */
#define AF_INET      2
#define SOCK_STREAM  1
#define SOCK_DGRAM   2
#define SOL_SOCKET   1
#define IPPROTO_TCP  6
#define IPPROTO_UDP  17
#define IPPROTO_ICMP 1
#define SO_PROTOCOL  38
#define SO_REUSEADDR 2
#define SO_TYPE      3
#define SO_ERROR     4
#define SO_BROADCAST 6
#define SO_SNDBUF    7
#define SO_RCVBUF    8
#define SO_KEEPALIVE 9
#define SO_RCVTIMEO  20
#define SO_SNDTIMEO  21
#define SO_ACCEPTCONN 30
#define TCP_NODELAY  1
#define MSG_PEEK     0x2
#define MSG_DONTWAIT 0x40
#define MSG_WAITALL  0x100
#define SHUT_RD      0
#define SHUT_WR      1
#define SHUT_RDWR    2
#define POLLIN       0x1
#define POLLOUT      0x4
#define POLLERR      0x8
#define POLLHUP      0x10

#define EPIPE        32
#define EAGAIN       11
#define EINVAL       22
#define ENOMEM       12
#define EINTR        4
#define EMSGSIZE     90
#define ENOPROTOOPT  92
#define EPROTONOSUPPORT 93
#define EOPNOTSUPP   95
#define EAFNOSUPPORT 97
#define EADDRINUSE   98
#define ENETDOWN     100
#define ENETUNREACH  101
#define ECONNRESET   104
#define EISCONN      106
#define ENOTCONN     107
#define ETIMEDOUT    110
#define ECONNREFUSED 111
#define EHOSTUNREACH 113
#define EPROTO       71

enum { S_NEW, S_BOUND, S_LISTEN, S_CONN };

typedef struct dgram {
    struct dgram* next;
    ip4_t         ip;
    uint16_t      port;
    uint8_t       ttl;                    /* (an echo socket's: the reply's) */
    uint32_t      len;
    uint8_t       data[];
} dgram_t;

#define DGRAM_QUEUE 64

struct usock {
    int             type, nonblock, state;
    int             icmp;                 /* an echo socket (SOCK_DGRAM, IPPROTO_ICMP): lport is its identifier */
    tcp_conn_t*     c;
    tcp_listener_t* l;
    uint16_t        lport;
    int             auto_port;     /* lport picked by bind (port 0): listen may pick another */
    ip4_t           rip;
    uint16_t        rport;
    int             has_peer;
    int             err;                  /* SO_ERROR */
    uint32_t        rcvtimeo, sndtimeo;   /* ms (0: none) */
    int             shut_rd, shut_wr;
    int             reuse, nodelay, keepalive, broadcast;
    int             udp_bound;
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
    default:               return -EPROTO;
    }
}

/* struct sockaddr_in: family (host order), port and address (network order) */
static int sa_get(const void* sa, int len, ip4_t* ip, uint16_t* port) {
    const uint8_t* b = (const uint8_t*)sa;
    if (!b || len < 8) return -EINVAL;
    if ((b[0] | b[1] << 8) != AF_INET) return -EAFNOSUPPORT;
    *port = (uint16_t)(b[2] << 8 | b[3]);
    *ip = (ip4_t)b[4] << 24 | (ip4_t)b[5] << 16 | (ip4_t)b[6] << 8 | b[7];
    return 0;
}

static void sa_put(void* sa, int* len, ip4_t ip, uint16_t port) {
    if (!sa || !len) return;
    uint8_t b[16] = { AF_INET, 0, (uint8_t)(port >> 8), (uint8_t)port,
                      (uint8_t)(ip >> 24), (uint8_t)(ip >> 16), (uint8_t)(ip >> 8), (uint8_t)ip };
    int n = *len < 16 ? (*len < 0 ? 0 : *len) : 16;
    memcpy(sa, b, (size_t)n);
    *len = 16;
}

static uint16_t ephemeral(void) { return (uint16_t)(49152u + random_u32() % 16384u); }

/* the address this end has towards rip */
static ip4_t local_ip(ip4_t rip) {
    if ((rip >> 24) == 127) return rip;
    netif_t* nf = net_if();
    return nf && nf->configured ? nf->ip : 0;
}

/* proto: 0 or the type's own (TCP, UDP), or IPPROTO_ICMP with SOCK_DGRAM -
 * an echo socket, as Linux's "ping sockets": anyone may send echo requests
 * (ICMP type 8) through it, the kernel puts the socket's identifier in them
 * and gives it the replies that carry it (whole ICMP messages, no IP header) */
usock_t* usock_new(int family, int type, int proto, int* err) {
    NET_GUARD;
    if (family != AF_INET) { *err = -EAFNOSUPPORT; return NULL; }
    if (type != SOCK_STREAM && type != SOCK_DGRAM) { *err = -EPROTONOSUPPORT; return NULL; }
    int icmp = type == SOCK_DGRAM && proto == IPPROTO_ICMP;
    if (proto && !icmp && proto != (type == SOCK_STREAM ? IPPROTO_TCP : IPPROTO_UDP)) { *err = -EPROTONOSUPPORT; return NULL; }
    usock_t* s = (usock_t*)kzalloc(sizeof(usock_t));
    if (!s) { *err = -ENOMEM; return NULL; }
    s->type = type;
    s->icmp = icmp;
    return s;
}

/* an echo reply for an echo socket (net/icmp.c) */
static void icmp_in(ip4_t src, const uint8_t* msg, uint32_t len, uint8_t ttl, void* ctx) {
    usock_t* s = (usock_t*)ctx;
    if (s->qn >= DGRAM_QUEUE) return;
    dgram_t* d = (dgram_t*)kmalloc(sizeof(dgram_t) + len);
    if (!d) return;
    d->next = NULL;
    d->ip = src;
    d->port = 0;
    d->ttl = ttl;
    d->len = len;
    memcpy(d->data, msg, len);
    if (s->qt) s->qt->next = d; else s->qh = d;
    s->qt = d;
    s->qn++;
}

/* a datagram for a UDP socket (net/udp.c, as packets come in) */
static void udp_in(ip4_t src, uint16_t sport, const uint8_t* data, uint32_t len, void* ctx) {
    usock_t* s = (usock_t*)ctx;
    if (s->qn >= DGRAM_QUEUE) return;               /* full: dropped, as UDP may */
    dgram_t* d = (dgram_t*)kmalloc(sizeof(dgram_t) + len);
    if (!d) return;
    d->next = NULL;
    d->ip = src;
    d->port = sport;
    d->len = len;
    memcpy(d->data, data, len);
    if (s->qt) s->qt->next = d; else s->qh = d;
    s->qt = d;
    s->qn++;
}

static int udp_bind_port(usock_t* s, uint16_t port) {
    if (s->udp_bound) return -EINVAL;
    for (int tries = 0; tries < 64; tries++) {
        uint16_t p = port ? port : ephemeral();
        if (s->icmp ? icmp_sock_bind(p, icmp_in, s) == 0 : udp_bind(p, udp_in, s) == 0) {
            s->lport = p;
            s->udp_bound = 1;
            s->state = S_BOUND;
            return 0;
        }
        if (port) return -EADDRINUSE;
    }
    return -EADDRINUSE;
}

void usock_close(usock_t* s) {
    NET_GUARD;
    if (!s) return;
    if (s->c) tcp_close(s->c);                       /* (graceful: the stack finishes it) */
    if (s->l) tcp_unlisten(s->l);
    if (s->udp_bound) { if (s->icmp) icmp_sock_unbind(s->lport); else udp_unbind(s->lport); }
    while (s->qh) { dgram_t* d = s->qh; s->qh = d->next; kfree(d); }
    kfree(s);
}

int usock_bind(usock_t* s, const void* sa, int len) {
    NET_GUARD;
    ip4_t ip;
    uint16_t port;
    int rc = sa_get(sa, len, &ip, &port);
    if (rc) return rc;
    if (s->state != S_NEW) return -EINVAL;
    if (s->type == SOCK_DGRAM) return udp_bind_port(s, port);
    s->lport = port ? port : ephemeral();            /* (taken by listen; getsockname shows it now) */
    s->auto_port = !port;
    s->state = S_BOUND;
    return 0;
}

int usock_listen(usock_t* s, int backlog) {
    NET_GUARD;
    (void)backlog;
    if (s->type != SOCK_STREAM) return -EOPNOTSUPP;
    if (s->state == S_LISTEN) return 0;
    if (s->state == S_CONN) return -EINVAL;
    int err = 0;
    for (int tries = 0; tries < 64; tries++) {
        uint16_t p = s->lport && (!s->auto_port || !tries) ? s->lport : ephemeral();
        s->l = tcp_listen(p, &err);
        if (s->l) { s->lport = p; s->state = S_LISTEN; return 0; }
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
        tcp_conn_t* c = tcp_accept(s->l, s->nonblock ? 0 : block_ms(s, start));
        net_sockwait(0);
        if (c) {
            usock_t* n = (usock_t*)kzalloc(sizeof(usock_t));
            if (!n) { tcp_abort(c); *err = -ENOMEM; return NULL; }
            n->type = SOCK_STREAM;
            n->c = c;
            n->state = S_CONN;
            n->lport = s->lport;
            tcp_peer(c, &n->rip, &n->rport);
            n->has_peer = 1;
            sa_put(sa, len, n->rip, n->rport);
            return n;
        }
        if (s->nonblock || (s->rcvtimeo && timer_ms() - start >= s->rcvtimeo)) { *err = -EAGAIN; return NULL; }
        step();
        if (intr()) { *err = -EINTR; return NULL; }
    }
}

int usock_connect(usock_t* s, const void* sa, int len) {
    NET_GUARD;
    ip4_t ip;
    uint16_t port;
    int rc = sa_get(sa, len, &ip, &port);
    if (rc) return rc;
    if (s->type == SOCK_DGRAM) {                    /* the default peer */
        if (!s->udp_bound && (rc = udp_bind_port(s, 0)) != 0) return rc;
        s->rip = ip;
        s->rport = port;
        s->has_peer = 1;
        return 0;
    }
    if (s->state == S_CONN) return -EISCONN;
    if (s->state == S_LISTEN) return -EINVAL;
    int err = 0;
    tcp_conn_t* c = tcp_connect(ip, port, s->sndtimeo ? s->sndtimeo : 30000, &err);
    if (!c) { s->err = -net_errno(err); return net_errno(err); }
    s->c = c;
    s->state = S_CONN;
    s->rip = ip;
    s->rport = port;
    s->has_peer = 1;
    s->lport = tcp_local_port(c);
    return 0;
}

long usock_send(usock_t* s, const void* buf, uint32_t len, int flags, const void* sa, int salen) {
    NET_GUARD;
    if (s->shut_wr) return -EPIPE;
    if (s->type == SOCK_DGRAM) {
        ip4_t ip = s->rip;
        uint16_t port = s->rport;
        if (sa) { int rc = sa_get(sa, salen, &ip, &port); if (rc) return rc; }
        else if (!s->has_peer) return -ENOTCONN;
        if (len > 1472 + (s->icmp ? 8u : 0u)) return -EMSGSIZE;
        if (!s->udp_bound) { int rc = udp_bind_port(s, 0); if (rc) return rc; }
        if (s->icmp) {                                /* (an echo request, and only that - as Linux) */
            if (len < 8 || ((const uint8_t*)buf)[0] != 8 || ((const uint8_t*)buf)[1] != 0) return -EINVAL;
            int rc = icmp_sock_send(ip, s->lport, (const uint8_t*)buf, len);
            return rc < 0 ? net_errno(rc) : (long)len;
        }
        int rc = udp_send(ip, s->lport, port, buf, len);
        return rc < 0 ? net_errno(rc) : (long)len;
    }
    if (s->state != S_CONN) return -ENOTCONN;
    if (!len) return 0;
    if ((s->nonblock || (flags & MSG_DONTWAIT))) {
        uint32_t room = tcp_send_space(s->c);
        if (!room) return tcp_state(s->c) == TCP_CLOSED ? -EPIPE : -EAGAIN;
        if (len > room) len = room;
    }
    int rc = tcp_send(s->c, buf, len, s->sndtimeo ? s->sndtimeo : 60000);
    if (rc < 0) return rc == NET_ERR_TIMEOUT ? -EAGAIN : net_errno(rc) == -EPIPE ? -EPIPE : net_errno(rc);
    return rc;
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
            net_wait_gen(gen, net_nap(block_ms(s, start)));
            step();
            if (intr()) return -EINTR;
        }
        dgram_t* d = s->qh;
        uint32_t n = d->len < len ? d->len : len;
        memcpy(buf, d->data, n);
        int room = salen ? *salen : 0;
        sa_put(sa, salen, d->ip, d->port);
        /* an echo reply's TTL: in sin_zero[0], for the SDK's recvmsg (IP_RECVTTL) - Banana OS's own */
        if (s->icmp && sa && room >= 9) ((uint8_t*)sa)[8] = d->ttl;
        if (!(flags & MSG_PEEK)) {
            s->qh = d->next;
            if (!s->qh) s->qt = NULL;
            s->qn--;
            kfree(d);
        }
        return (long)n;
    }
    if (s->state != S_CONN) return -ENOTCONN;
    if (s->shut_rd || !len) return 0;
    uint32_t got = 0;
    for (;;) {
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
    if (s->state != S_CONN && s->type == SOCK_STREAM) return -ENOTCONN;
    if (how == SHUT_RD || how == SHUT_RDWR) s->shut_rd = 1;
    if (how == SHUT_WR || how == SHUT_RDWR) s->shut_wr = 1;
    if (how == SHUT_RDWR && s->c) { tcp_close(s->c); s->c = NULL; s->state = S_BOUND; }
    return 0;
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
        case SO_TYPE:  return set ? -ENOPROTOOPT : opt_int(val, len, s->type);
        case SO_PROTOCOL: return set ? -ENOPROTOOPT : opt_int(val, len, s->icmp ? IPPROTO_ICMP : s->type == SOCK_STREAM ? IPPROTO_TCP : IPPROTO_UDP);
        case SO_ERROR: {
            int e = s->err;
            s->err = 0;
            return set ? -ENOPROTOOPT : opt_int(val, len, e);
        }
        case SO_BROADCAST:
            if (set) { s->broadcast = iv != 0; return 0; }
            return opt_int(val, len, s->broadcast);
        case SO_KEEPALIVE:
            if (set) { s->keepalive = iv != 0; return 0; }
            return opt_int(val, len, s->keepalive);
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
            return set ? 0 : opt_int(val, len, 0);  /* (linger and the rest: accepted, no effect) */
        }
    }
    if (level == IPPROTO_TCP) {
        if (name == TCP_NODELAY) {
            if (set) { s->nodelay = iv != 0; return 0; }
            return opt_int(val, len, s->nodelay);
        }
        return set ? 0 : opt_int(val, len, 0);
    }
    if (level == 0 && name == 4 && !set) { *len = 0; return 0; }   /* IP_OPTIONS: none */
    if (level == 0) return set ? 0 : opt_int(val, len, 0);      /* IPPROTO_IP: TOS, TTL... */
    return -ENOPROTOOPT;
}

int usock_name(usock_t* s, int peer, void* sa, int* len) {
    NET_GUARD;
    if (peer) {
        if (!s->has_peer) return -ENOTCONN;
        sa_put(sa, len, s->rip, s->rport);
        return 0;
    }
    sa_put(sa, len, s->has_peer ? local_ip(s->rip) : 0, s->lport);
    return 0;
}

void usock_set_nonblock(usock_t* s, int on) { s->nonblock = on != 0; }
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
    int r = 0;
    if (s->type == SOCK_DGRAM) {
        if (s->qh) r |= POLLIN;
        r |= POLLOUT;
    } else if (s->state == S_LISTEN) {
        if (tcp_pending(s->l)) r |= POLLIN;
    } else if (s->state == S_CONN) {
        int n = tcp_readable(s->c);
        if (n) r |= POLLIN;                             /* data, or the end (read gives 0) */
        if (n < 0) r |= POLLHUP;
        if (tcp_send_space(s->c)) r |= POLLOUT;
        if (tcp_state(s->c) == TCP_CLOSED && n <= 0) r |= POLLERR;
    } else {
        r |= POLLOUT;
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
        uint32_t room = tcp_send_space(s->c);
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

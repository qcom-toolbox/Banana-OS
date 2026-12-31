/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef TCP_H
#define TCP_H

#include "net.h"
#include "ipv6.h"

/*
 * TCP (RFC 793 / 1122 / 6298): active and passive open, reliable
 * in-order byte stream with retransmission (RTT-estimated RTO with
 * backoff, fast retransmit on 3 duplicate ACKs), flow control, out-of-
 * order segment reassembly, delayed ACKs and orderly close. Window
 * scaling (RFC 7323): a 512 KiB receive window instead of 64 KiB, so a
 * download is no longer held to 64 KiB per round trip. SACK (RFC 2018):
 * the receiver says which segments it holds beyond a loss, and the
 * sender resends only the holes (NewReno, RFC 6582, without it).
 *
 * The API is blocking and meant for shell-command tasks: every wait
 * polls the stack itself (net_wait()), so it works whether or not netd
 * gets scheduled in between.
 */

typedef struct tcp_conn tcp_conn_t;

typedef enum {
    TCP_CLOSED = 0, TCP_SYN_SENT, TCP_ESTABLISHED, TCP_FIN_WAIT1, TCP_FIN_WAIT2,
    TCP_CLOSE_WAIT, TCP_CLOSING, TCP_LAST_ACK, TCP_TIME_WAIT, TCP_SYN_RCVD
} tcp_state_t;

/* Opens a connection. Returns NULL and sets *err (NET_ERR_*) on failure. */
tcp_conn_t* tcp_connect(ip4_t ip, uint16_t port, uint32_t timeout_ms, int* err);
tcp_conn_t* tcp_connect6(const ip6_t* ip, uint16_t port, uint32_t timeout_ms, int* err);
void tcp_rx6(const ip6_t* src, const ip6_t* dst, const uint8_t* seg, uint32_t len);
void tcp6_disable(void); /* invalidate IPv6 sessions, preserving IPv4 */

/* A connection begun, not waited for (a non-blocking connect): TCP_SYN_SENT
 * until tcp_state says otherwise - TCP_CLOSED: it failed, tcp_err says why.
 * ip6 NULL: to ip; lport 0: any port here; timeout_ms: for the network itself */
tcp_conn_t* tcp_connect_start(ip4_t ip, const ip6_t* ip6, uint16_t port, uint16_t lport, uint32_t timeout_ms, int* err);
int tcp_err(const tcp_conn_t* c);       /* NET_ERR_*: why it ended (0: it did not, or as it should) */

/* Queues all `len` bytes (blocking while the send buffer is full).
 * Returns len, or a NET_ERR_* code. */
int tcp_send(tcp_conn_t* c, const void* data, uint32_t len, uint32_t timeout_ms);

/* Receives up to `max` bytes. Returns >0 bytes, 0 at end of stream
 * (peer closed), or a NET_ERR_* code (timeout, reset, interrupted). */
int tcp_recv(tcp_conn_t* c, void* buf, uint32_t max, uint32_t timeout_ms);
/* never wait (another core, kernel/usock.c): all of len now or -1; what has arrived (0: none) */
int tcp_send_now(tcp_conn_t* c, const void* data, uint32_t len);
int tcp_recv_now(tcp_conn_t* c, void* buf, uint32_t max);

/* No more to send: FIN after queued data; the other side may still send. */
void tcp_shutdown(tcp_conn_t* c);

/* Graceful close (FIN after queued data). The connection object belongs
 * to the stack afterwards and is freed once the close completes. */
void tcp_close(tcp_conn_t* c);

/* Immediate close with RST. */
void tcp_abort(tcp_conn_t* c);
void tcp_network_changed(void); /* fail external connections; retain listeners/loopback */

/* ── server side (passive open) ─────────────────────────────────
 * tcp_listen() starts answering SYNs on a local port; connections that
 * complete the handshake queue up (tcp_listen_backlog) until
 * tcp_accept() hands them out. Accepted connections are used exactly
 * like tcp_connect() ones. */
typedef struct tcp_listener tcp_listener_t;
tcp_listener_t* tcp_listen(uint16_t port, int* err);
tcp_listener_t* tcp_listen6(uint16_t port, int* err);
/* waits up to timeout_ms (0: just checks) for a connection; NULL if none */
tcp_conn_t* tcp_accept(tcp_listener_t* l, uint32_t timeout_ms);
tcp_conn_t* tcp_accept2(tcp_listener_t* l, tcp_listener_t* l2, uint32_t timeout_ms);   /* of either (a socket's IPv4 and IPv6 ones; NULL: none) */
/* only connections to this address of ours (127.0.0.1: from this machine), before the first comes */
void tcp_listen_only(tcp_listener_t* l, ip4_t ip, const ip6_t* ip6);
void tcp_listen_backlog(tcp_listener_t* l, int n);     /* so many may wait (at most 128) */
void tcp_unlisten(tcp_listener_t* l);   /* also resets unaccepted connections */
void tcp_peer(const tcp_conn_t* c, ip4_t* ip, uint16_t* port);
int tcp_peer6(const tcp_conn_t* c, ip6_t* ip, uint16_t* port); /* 0 for IPv4 */
/* bytes waiting to be read; -1 once nothing more can arrive (FIN/RST) */
int  tcp_readable(const tcp_conn_t* c);
int  tcp_peer_done(const tcp_conn_t* c);        /* the other side sends no more (bytes may still wait) */
/* bytes that can be queued with tcp_send() without blocking */
uint32_t tcp_send_space(const tcp_conn_t* c);
/* ... for len bytes, the buffer made as big as that takes: what fits now */
uint32_t tcp_send_room(tcp_conn_t* c, uint32_t len);

tcp_state_t tcp_state(const tcp_conn_t* c);
const char* tcp_state_str(tcp_state_t s);

void tcp_dump(void);     /* netstat (32-bit) */
typedef struct {
    int         listening, ipv6;
    tcp_state_t state;
    ip4_t       lip, rip;
    ip6_t       lip6, rip6;
    uint16_t    lport, rport;
    uint32_t    rxq, txq;
} tcp_row_t;
int  tcp_row(int i, tcp_row_t* r);      /* /proc/net/tcp: 1 there, 0 free, -1 the end */
/* the firewall: a segment from that address (ip6 NULL: IPv4) and port to our port lport belongs to a connection */
int  tcp_known(ip4_t ip, const ip6_t* ip6, uint16_t rport, uint16_t lport);

/* for sockets (kernel/usock.c): received bytes copied without taking them;
 * connections waiting for tcp_accept(); the local port */
int      tcp_peek(const tcp_conn_t* c, void* buf, uint32_t max);
int      tcp_pending(const tcp_listener_t* l);
uint16_t tcp_local_port(const tcp_conn_t* c);
int      tcp_local6(const tcp_conn_t* c, ip6_t* ip);    /* our address in it; 0: an IPv4 one */

/* what a connection agreed on (selftest net, netstat) */
typedef struct {
    int      wscale, sack;              /* both sides use window scaling / SACK */
    uint8_t  snd_ws, rcv_ws;            /* the shifts: the peer's, ours */
    uint32_t rcv_window;                /* the window we offer now (bytes) */
    uint32_t snd_window;                /* the peer's (bytes) */
} tcp_info_t;
void tcp_info(const tcp_conn_t* c, tcp_info_t* i);

typedef struct {
    uint32_t fast_rexmit;               /* losses found by 3 duplicate ACKs */
    uint32_t sack_rexmit;               /* holes resent by what SACK said */
    uint32_t rto_rexmit;                /* retransmission timeouts */
    uint32_t sack_acks;                 /* ACKs we sent with SACK blocks */
    uint32_t test_dropped;              /* segments tcp_test_loss dropped */
} tcp_stats_t;
void tcp_stats(tcp_stats_t* s);         /* since boot */
/* selftest net: every nth data segment to a loopback (127.x) peer is
 * dropped instead of sent (0: none) */
void tcp_test_loss(uint32_t every);

#endif

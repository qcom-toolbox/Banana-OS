/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef USOCK_H
#define USOCK_H

#include "types.h"

/*
 * BSD sockets for apps (kernel/app.c keeps them in an app's file
 * descriptors): TCP, UDP and echo sockets over IPv4 and IPv6, the loopback
 * included, on the stack of net/. Addresses are Linux's struct sockaddr_in
 * and sockaddr_in6 (an AF_INET6 socket carries IPv4 too, as ::ffff:a.b.c.d,
 * unless IPV6_V6ONLY is set), constants Linux's values, errors negative
 * errno numbers (-ECONNREFUSED...). With IPv6 off, AF_INET6 is refused
 * (-EAFNOSUPPORT) and programs use IPv4.
 *
 * The calls that wait (connect, accept, recv, send) wait in short steps,
 * calling the wait callback between them: it lets the app be stopped
 * (Ctrl+C, End task) and the desktop paint. A non-blocking socket never
 * waits (-EAGAIN; connect: -EINPROGRESS, then poll() and SO_ERROR tell).
 */

typedef struct usock usock_t;

/* what blocking calls run between their steps (kernel/app.c: breathe) */
void     usock_set_wait(void (*fn)(void));
void     usock_set_intr(int (*fn)(void));

usock_t* usock_new(int family, int type, int proto, int* err);
void     usock_close(usock_t* s);
int      usock_bind(usock_t* s, const void* sa, int len);
int      usock_listen(usock_t* s, int backlog);
/* a connection, its peer in sa (len in/out); NULL with *err */
usock_t* usock_accept(usock_t* s, void* sa, int* len, int* err);
int      usock_connect(usock_t* s, const void* sa, int len);
/* sa NULL: the connected peer */
long     usock_send(usock_t* s, const void* buf, uint32_t len, int flags, const void* sa, int salen);
long     usock_recv(usock_t* s, void* buf, uint32_t len, int flags, void* sa, int* salen);
int      usock_shutdown(usock_t* s, int how);
/* get/setsockopt: val holds len bytes (len in/out for get) */
int      usock_opt(usock_t* s, int set, int level, int name, void* val, int* len);
int      usock_name(usock_t* s, int peer, void* sa, int* len);
void     usock_set_nonblock(usock_t* s, int on);
int      usock_nonblock(usock_t* s);
int      usock_timed(const usock_t* s);     /* it has a time limit of its own (SO_RCVTIMEO, SO_SNDTIMEO) */
int      usock_nread(usock_t* s);                  /* FIONREAD: bytes there to read */
/* POLLIN / POLLOUT / POLLRDHUP / POLLERR / POLLHUP of events that are true now */
int      usock_poll(usock_t* s, int events);

/* another core (kernel/app.c): a stream socket's send or receive that
 * finishes now, under the network lock - bytes, or -11 (the boot core does
 * it); a last close from any core; netd closes the ones left to it */
long usock_send_now(usock_t* s, const void* buf, uint32_t len, int nb);
long usock_recv_now(usock_t* s, void* buf, uint32_t len);
void usock_close_any(usock_t* s);
void usock_reap(void);

#endif

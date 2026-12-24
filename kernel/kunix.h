/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef KUNIX_H
#define KUNIX_H

#include "kfile.h"

/* AF_UNIX sockets with a name: a path (the socket file bind makes) or an
 * abstract one (sun_path begins with a NUL). A stream socket is a KF_UNIX
 * description until it is connected; then it is an end of a socket pair
 * (KF_PIPE, is_sock: kernel/kfile.c), as the one accept gives - reads,
 * writes, poll, shutdown and descriptors passed along are that pair's. A
 * socket of messages (KUNIX_DGRAM, KUNIX_SEQ) stays a KF_UNIX description,
 * with the messages sent to it and not read yet.
 *
 * Numbers returned are 0 or more, or -errno. Everything here is called on
 * the boot core, or takes the lock (poll). */

#define KUNIX_PATH 108             /* sizeof(sockaddr_un.sun_path) */
#define KUNIX_BACKLOG 128

/* a new socket (KF_UNIX) of this type (SOCK_STREAM, SOCK_DGRAM, SOCK_SEQPACKET);
 * NULL: out of memory */
#define KUNIX_STREAM 1
#define KUNIX_DGRAM  2
#define KUNIX_SEQ    5
kfile_t* kunix_new(int flags, int type);
/* socketpair of messages: 0, -12 */
int  kunix_pair(kfile_t** a, kfile_t** b, int type, int flags, const kucred_t* me);
/* one message to sa, or to who it is connected to (sa NULL): len, or -errno
 * (-11: no room there now). files: its descriptors, taken when it was sent */
long kunix_send(kfile_t* f, const void* buf, unsigned long len, kfile_t** files, int nf, const void* sa, int salen);
/* the next one: as much as fits; flags: MSG_PEEK (2), MSG_TRUNC (0x20: its whole
 * length is returned). 0: the other side is gone (KUNIX_SEQ). *cut: 1, not all fitted */
long kunix_recv(kfile_t* f, void* buf, unsigned long cap, int flags, kfile_t** files, int room, int* nf, int* lost,
                void* sa, int* salen, int* cut);
int  kunix_shutdown(kfile_t* f, int how);
int  kunix_nread(kfile_t* f);      /* bytes of the next message */
int  kunix_type(const kfile_t* f); /* a KF_UNIX description's */
/* kfile_put's: the last reference to a KF_UNIX description went */
void kunix_closed(struct kunix* u);
/* ... and to the names a connected one has */
void kunix_name_put(struct kuname* n);

int  kunix_bind(kfile_t* f, const void* sa, int len);
int  kunix_listen(kfile_t* f, int backlog, const kucred_t* me);
/* one waiting connection: its description, or NULL (*err -11: none now) */
kfile_t* kunix_accept(kfile_t* f, int* err);
/* -11: the listener has as many waiting as it said it takes */
int  kunix_connect(kfile_t* f, const void* sa, int len, const kucred_t* me);
/* getsockname (peer 0), getpeername; f: KF_UNIX, or a pair's end */
int  kunix_name(kfile_t* f, int peer, void* sa, int* len);
/* getsockopt, setsockopt; the same */
int  kunix_opt(kfile_t* f, int set, int level, int name, void* val, int* len);
int  kunix_poll(kfile_t* f, int events);
/* /proc/net/unix's lines: the i-th named socket (only to tell it from others); NULL: no more */
const void* kunix_named(int i, int* listens, int* type, char path[KUNIX_PATH + 1]);
void kunix_tests(void (*report)(const char*, int, const char*));

#endif

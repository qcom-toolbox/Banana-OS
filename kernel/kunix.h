/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef KUNIX_H
#define KUNIX_H

#include "kfile.h"

/* AF_UNIX stream sockets with a name: a path (the socket file bind makes) or
 * an abstract one (sun_path begins with a NUL). A socket is a KF_UNIX
 * description until it is connected; then it is an end of a socket pair
 * (KF_PIPE, is_sock: kernel/kfile.c), as the one accept gives - reads,
 * writes, poll, shutdown and descriptors passed along are that pair's.
 *
 * Numbers returned are 0 or more, or -errno. Everything here is called on
 * the boot core, or takes the lock (poll). */

#define KUNIX_PATH 108             /* sizeof(sockaddr_un.sun_path) */
#define KUNIX_BACKLOG 128

/* a new socket (KF_UNIX); NULL: out of memory */
kfile_t* kunix_new(int flags);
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
const void* kunix_named(int i, int* listens, char path[KUNIX_PATH + 1]);
void kunix_tests(void (*report)(const char*, int, const char*));

#endif

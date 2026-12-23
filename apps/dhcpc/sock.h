/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DHCPC_SOCK_H
#define DHCPC_SOCK_H
#include <stdint.h>
/* The client's UDP socket, port 68. Apart from main.c: net/net.h and the
 * C library's socket headers both have htons. Addresses are numbers,
 * 10.0.2.2 = 0x0A000202. */
int sock_open(void);                                               /* its descriptor, -1 (errno) */
int sock_send(int fd, uint32_t to, uint16_t port, const void* p, uint32_t len);     /* 0, -1 */
int sock_recv(int fd, uint32_t* from, uint16_t* port, void* p, uint32_t cap);       /* never waits: its length, -1 */
#endif

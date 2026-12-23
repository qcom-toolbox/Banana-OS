/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DHCPDEV_H
#define DHCPDEV_H

#include "types.h"

/*
 * The 64-bit kernel's side of DHCP: /dev/dhcp, which the DHCP client reads
 * and writes (apps/dhcpc, a service of init's). The kernel says which card
 * wants an address; the program asks the server for it, over an ordinary
 * UDP socket, and gives back the lease, which the kernel puts on the card.
 *
 * One program at a time has it open (root's). A read gives the state, once
 * after each change (poll says when), as lines:
 *   run N          this number goes with every order below
 *   on 0|1         an address is wanted
 *   if eth0        the card, its MAC address, whether it has a link
 *   mac 52:54:00:12:34:56
 *   link 0|1
 *   lease IP MASK GATEWAY DNS SERVER SECONDS AGE     (only if it has one)
 * An order a write; -ESTALE if N is not the run any more (another card, a
 * static address meanwhile...):
 *   bound N IP MASK GATEWAY DNS SERVER SECONDS
 *   lost N                      the lease ended, or was refused
 *   state N WORD                what ifconfig shows: discovering, bound...
 *
 * (The 32-bit kernel has the client in it: net/dhcp.c, the same source.)
 */
int  dhcpdev_open(void);                     /* 0, or -EBUSY */
void dhcpdev_close(void);
int  dhcpdev_news(void);                     /* 1: a read has something */
int  dhcpdev_read(char* out, int cap);       /* the state (how long), 0: nothing new */
int  dhcpdev_write(const char* order);       /* 0, or -errno */

#endif

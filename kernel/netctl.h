/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef NETCTL_H
#define NETCTL_H

#include "textbuf.h"

/* The network's settings as text and as orders: /proc/net/interfaces,
 * ipv6, firewall and wifi (kernel/procfs.c), which ifconfig, dhcp, ipv6,
 * firewall and wifi read and write (apps/netconf); the 32-bit system's shell calls
 * these itself.
 *
 * Orders, one a write:
 *   interfaces  dhcp | reset | up IF | priority auto|ethernet|wifi |
 *               static IF|- ADDRESS MASK GATEWAY DNS
 *   ipv6        on | off
 *   firewall    on | off | allow|deny tcp|udp PORT | ping on|off
 *   wifi        scan IF | disconnect IF |
 *               connect IF NAME-IN-HEX open|PASSWORD-IN-HEX   (then its state, in wifi) */
void netctl_interfaces(textbuf_t* tb);
void netctl_ipv6(textbuf_t* tb);
void netctl_firewall(textbuf_t* tb);
void netctl_wifi(textbuf_t* tb);

/* 0, or -errno: -22 not an order, -19 no such card, -28 table full.
 * Who may is the caller's to check. */
int  netctl_write(const char* name, const char* order);

#endif

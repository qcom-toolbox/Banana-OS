/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef FIREWALL_H
#define FIREWALL_H

#include "types.h"
#include "net.h"
#include "ipv6.h"

/*
 * The firewall (off unless turned on: `firewall on`, Settings > Network).
 *
 * Rules, in order: the first that fits a new connection decides; if none
 * does, the direction's default (in: refused, out: allowed). What belongs to
 * a connection that was let through passes without being looked at again.
 * Saved in /etc/firewall.conf, one order a line, as typed (docs/NETWORKING.md).
 */

#define FW_ANY  0
#define FW_PING 1
#define FW_TCP  6
#define FW_UDP  17
#define FW_RULES 64

void fw_boot(void);                         /* the saved rules (at boot) */
int  fw_enabled(void);
void fw_enable(int on);

/* One order: on | off | ping on|off | default in|out allow|deny | reset | reload |
 * [insert N] allow|deny|limit [in|out] [tcp|udp|ping] [PORT[-PORT]] [from|to ADDRESS[/BITS]] [app NAME] |
 * delete N | delete RULE. 0, or -22 (not understood), -28 (too many rules), -2 (no such rule),
 * -5 (done, but could not be saved) */
int  fw_order(const char* order);

/* What `firewall` shows, a line at a time; the return value of `line` is not looked at */
void fw_status(void (*line)(void* ctx, const char* text), void* ctx);
uint32_t fw_blocked_count(void);
int  fw_tcp_open(uint16_t port);            /* 1: somebody may connect to it (a server's note) */

/* The filters. An address is IPv4 (ip4, ip6 NULL) or IPv6. 1: let it pass.
 * Incoming (net/ip.c, net/ipv6.c), only what came from a network card: `opens` is
 * a TCP segment that asks for a new connection */
int  fw_in(ip4_t ip4, const ip6_t* ip6, int proto, uint16_t sport, uint16_t dport, int opens);
/* Outgoing, of the calling program: a TCP connection before it is opened, each
 * UDP datagram (what answers it may then come in), an echo request */
int  fw_out(ip4_t ip4, const ip6_t* ip6, int proto, uint16_t sport, uint16_t dport);

#endif

/* SPDX-License-Identifier: BSD-2-Clause */
/* ping's IPv6 half for Banana OS, in place of ping/ping6_common.c and
 * ping/node_info.c: the system's apps have no IPv6 sockets yet, so `ping -6`,
 * an IPv6 address and -N (IPv6 node information queries) say so. (The
 * socket for IPv6 is never made: socket(AF_INET6, ...) fails, and ping goes
 * on with IPv4 alone when it can.) */
#include "ping.h"

int ping6_run(struct ping_rts *rts, int argc, char **argv, struct addrinfo *ai, socket_st *sock)
{
	(void)rts; (void)argc; (void)argv; (void)ai; (void)sock;
	error(2, EAFNOSUPPORT, "IPv6 (Banana OS's apps have no IPv6 sockets yet; the system's ping6 has)");
	return 2;
}

void ping6_usage(unsigned from_ping)
{
	(void)from_ping;
}

int niquery_option_handler(struct ping_ni *ni, const char *opt_arg)
{
	(void)ni; (void)opt_arg;
	error(0, EAFNOSUPPORT, "-N (IPv6 node information queries)");
	return -1;
}

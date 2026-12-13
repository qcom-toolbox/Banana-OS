/* SPDX-License-Identifier: BSD-2-Clause */
/* The SDK's, and what else iputils' ping asks of it (Linux's names and
 * values). IP_RECVTTL: an echo socket's replies bring their TTL whether it
 * is set or not (the SDK's recvmsg: an IP_TTL control message). */
#include_next <netinet/in.h>
#ifndef BANANA_COMPAT_NETINET_IN_H
#define BANANA_COMPAT_NETINET_IN_H
#ifndef IP_RECVOPTS
#define IP_RECVOPTS 6
#endif
#ifndef IP_RETOPTS
#define IP_RETOPTS  7
#endif
#ifndef IP_RECVTTL
#define IP_RECVTTL  12
#endif
#ifndef IPV6_PMTUDISC_DONT
#define IPV6_PMTUDISC_DONT  0
#define IPV6_PMTUDISC_WANT  1
#define IPV6_PMTUDISC_DO    2
#define IPV6_PMTUDISC_PROBE 3
#endif
#ifndef IN_MULTICAST
#define IN_MULTICAST(a) ((((uint32_t)(a)) & 0xf0000000u) == 0xe0000000u)
#endif
#ifndef IN6_IS_ADDR_MC_LINKLOCAL
#define IN6_IS_ADDR_MC_LINKLOCAL(a) (((const uint8_t*)(a))[0] == 0xff && (((const uint8_t*)(a))[1] & 0xf) == 0x2)
#endif
#endif

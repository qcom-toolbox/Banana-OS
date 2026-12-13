/* SPDX-License-Identifier: BSD-2-Clause */
/* The SDK's, and Linux's IPv4 header and option names (glibc's <netinet/ip.h>
 * has both; iputils' ping reads replies' options with them) */
#include_next <netinet/ip.h>
#ifndef BANANA_COMPAT_NETINET_IP_H
#define BANANA_COMPAT_NETINET_IP_H
#include <stdint.h>
struct iphdr {
    unsigned int ihl:4, version:4;
    uint8_t  tos;
    uint16_t tot_len, id, frag_off;
    uint8_t  ttl, protocol;
    uint16_t check;
    uint32_t saddr, daddr;
};
#define IPOPT_EOL        0
#define IPOPT_END        IPOPT_EOL
#define IPOPT_NOP        1
#define IPOPT_NOOP       IPOPT_NOP
#define IPOPT_RR         7
#define IPOPT_TS         68
#define IPOPT_TIMESTAMP  IPOPT_TS
#define IPOPT_SECURITY   130
#define IPOPT_LSRR       131
#define IPOPT_SATID      136
#define IPOPT_SSRR       137
#define IPOPT_RA         148
#define IPOPT_OPTVAL     0
#define IPOPT_OLEN       1
#define IPOPT_OFFSET     2
#define IPOPT_MINOFF     4
#define MAX_IPOPTLEN     40
#define IPOPT_TS_TSONLY    0
#define IPOPT_TS_TSANDADDR 1
#define IPOPT_TS_PRESPEC   3
#endif

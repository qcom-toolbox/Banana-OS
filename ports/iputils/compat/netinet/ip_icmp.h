/* SPDX-License-Identifier: BSD-2-Clause */
/* The SDK's, and Linux's ICMP header and type and code names (glibc's
 * <netinet/ip_icmp.h> has both) */
#include_next <netinet/ip_icmp.h>
#ifndef BANANA_COMPAT_NETINET_IP_ICMP_H
#define BANANA_COMPAT_NETINET_IP_ICMP_H
#include <stdint.h>
struct icmphdr {
    uint8_t  type, code;
    uint16_t checksum;
    union {
        struct { uint16_t id, sequence; } echo;
        uint32_t gateway;
        struct { uint16_t __unused, mtu; } frag;
    } un;
};
#define ICMP_DEST_UNREACH    3
#define ICMP_SOURCE_QUENCH   4
#define ICMP_REDIRECT        5
#define ICMP_TIME_EXCEEDED   11
#define ICMP_PARAMETERPROB   12
#define ICMP_TIMESTAMP       13
#define ICMP_TIMESTAMPREPLY  14
#define ICMP_INFO_REQUEST    15
#define ICMP_INFO_REPLY      16
#define ICMP_ADDRESS         17
#define ICMP_ADDRESSREPLY    18
#define ICMP_NET_UNREACH     0
#define ICMP_HOST_UNREACH    1
#define ICMP_PROT_UNREACH    2
#define ICMP_PORT_UNREACH    3
#define ICMP_FRAG_NEEDED     4
#define ICMP_SR_FAILED       5
#define ICMP_NET_UNKNOWN     6
#define ICMP_HOST_UNKNOWN    7
#define ICMP_HOST_ISOLATED   8
#define ICMP_NET_ANO         9
#define ICMP_HOST_ANO        10
#define ICMP_NET_UNR_TOS     11
#define ICMP_HOST_UNR_TOS    12
#define ICMP_PKT_FILTERED    13
#define ICMP_PREC_VIOLATION  14
#define ICMP_PREC_CUTOFF     15
#define ICMP_REDIR_NET       0
#define ICMP_REDIR_HOST      1
#define ICMP_REDIR_NETTOS    2
#define ICMP_REDIR_HOSTTOS   3
#define ICMP_EXC_TTL         0
#define ICMP_EXC_FRAGTIME    1
/* (Linux's raw ICMP sockets' filter: never used here - ping takes an echo socket) */
#ifndef ICMP_FILTER
#define ICMP_FILTER 1
struct icmp_filter { uint32_t data; };
#endif
#endif

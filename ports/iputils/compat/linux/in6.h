/* SPDX-License-Identifier: BSD-2-Clause */
/* IPv6 flow labels, as Linux names them (ping -F; Banana OS's apps have no
 * IPv6 sockets yet) */
#ifndef BANANA_COMPAT_LINUX_IN6_H
#define BANANA_COMPAT_LINUX_IN6_H
#include <stdint.h>
#include <netinet/in.h>
struct in6_flowlabel_req {
    struct in6_addr flr_dst;
    uint32_t flr_label;
    uint8_t  flr_action, flr_share;
    uint16_t flr_flags, flr_expires, flr_linger;
    uint32_t __flr_pad;
};
#define IPV6_FL_A_GET     0
#define IPV6_FL_F_CREATE  1
#define IPV6_FL_S_EXCL    1
#ifndef IPV6_FLOWINFO_FLOWLABEL
#define IPV6_FLOWINFO_FLOWLABEL 0x000fffff
#endif
#ifndef IPV6_FLOWLABEL_MGR
#define IPV6_FLOWLABEL_MGR 32
#endif
#endif

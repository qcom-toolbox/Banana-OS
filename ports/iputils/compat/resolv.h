/* SPDX-License-Identifier: BSD-2-Clause */
/* (iputils' IPv6 node information queries compress a name with dn_comp:
 * not in the SDK - the query is not sent, as IPv6 is not there for apps) */
#ifndef BANANA_COMPAT_RESOLV_H
#define BANANA_COMPAT_RESOLV_H
static inline int dn_comp(const char* name, unsigned char* buf, int len, unsigned char** dnptrs, unsigned char** last) {
    (void)name; (void)buf; (void)len; (void)dnptrs; (void)last;
    return -1;
}
#endif

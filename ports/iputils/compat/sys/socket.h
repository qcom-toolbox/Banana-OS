/* SPDX-License-Identifier: BSD-2-Clause */
/* The SDK's, and the socket options iputils' ping sets that it does not name
 * (Linux's values). The kernel takes them and does nothing with them. */
#include_next <sys/socket.h>
#ifndef BANANA_COMPAT_SYS_SOCKET_H
#define BANANA_COMPAT_SYS_SOCKET_H
#ifndef SO_BINDTODEVICE
#define SO_BINDTODEVICE  25
#endif
#ifndef SO_ATTACH_FILTER
#define SO_ATTACH_FILTER 26
#endif
#ifndef SO_TIMESTAMP
#define SO_TIMESTAMP     29
#endif
#ifndef SO_MARK
#define SO_MARK          36
#endif
#endif

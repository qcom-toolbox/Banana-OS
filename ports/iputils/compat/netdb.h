/* SPDX-License-Identifier: BSD-2-Clause */
#include_next <netdb.h>
#ifndef BANANA_COMPAT_NETDB_H
#define BANANA_COMPAT_NETDB_H
#ifndef EAI_ADDRFAMILY
#define EAI_ADDRFAMILY -9
#endif
#endif

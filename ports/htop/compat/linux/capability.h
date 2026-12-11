/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ports/htop: what htop needs of Linux <linux/capability.h> - Banana OS has
 * no capabilities, so its capget (an unknown system call) fails and htop
 * shows none */
#ifndef BANANA_HTOP_CAPABILITY_H
#define BANANA_HTOP_CAPABILITY_H
#include <stdint.h>
#define _LINUX_CAPABILITY_VERSION_3 0x20080522
#define _LINUX_CAPABILITY_U32S_3    2
typedef struct __user_cap_header_struct { uint32_t version; int pid; } *cap_user_header_t;
typedef struct __user_cap_data_struct { uint32_t effective, permitted, inheritable; } *cap_user_data_t;
#ifndef SYS_capget
#define SYS_capget 125
#endif
#endif

/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef _SYS_PERSONALITY_H
#define _SYS_PERSONALITY_H
/* personality(2): Banana OS runs every program as PER_LINUX; asking
 * (0xffffffff) or setting PER_LINUX answers 0, anything else EINVAL. */
#ifdef __cplusplus
extern "C" {
#endif

enum {
    UNAME26            = 0x0020000,
    ADDR_NO_RANDOMIZE  = 0x0040000,
    FDPIC_FUNCPTRS     = 0x0080000,
    MMAP_PAGE_ZERO     = 0x0100000,
    ADDR_COMPAT_LAYOUT = 0x0200000,
    READ_IMPLIES_EXEC  = 0x0400000,
    ADDR_LIMIT_32BIT   = 0x0800000,
    SHORT_INODE        = 0x1000000,
    WHOLE_SECONDS      = 0x2000000,
    STICKY_TIMEOUTS    = 0x4000000,
    ADDR_LIMIT_3GB     = 0x8000000
};

#define PER_MASK 0x00ff
enum {
    PER_LINUX = 0x0000,
    PER_LINUX_32BIT = 0x0000 | ADDR_LIMIT_32BIT,
    PER_LINUX32 = 0x0008,
    PER_LINUX32_3GB = 0x0008 | ADDR_LIMIT_3GB,
    PER_BSD = 0x0006
};

int personality(unsigned long persona);

#ifdef __cplusplus
}
#endif
#endif

/* SPDX-License-Identifier: BSD-2-Clause */
/* (Linux's fixed-size type names, for iputils) */
#ifndef BANANA_COMPAT_LINUX_TYPES_H
#define BANANA_COMPAT_LINUX_TYPES_H
#include <stdint.h>
typedef uint8_t __u8;   typedef int8_t __s8;
typedef uint16_t __u16; typedef int16_t __s16;
typedef uint32_t __u32; typedef int32_t __s32;
typedef uint64_t __u64; typedef int64_t __s64;
typedef uint16_t __be16; typedef uint32_t __be32; typedef uint64_t __be64;
typedef uint16_t __le16; typedef uint32_t __le32; typedef uint64_t __le64;
typedef uint16_t __sum16;
#endif

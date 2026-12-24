/* SPDX-License-Identifier: BSD-2-Clause */
/* pthread_attr_t for a library that runs with either C library
 * (ports/mlibc/either/README.md): mlibc's is a pointer, the SDK's a struct
 * of 48 bytes, which its pthread_attr_init fills. Room for both. */
#ifndef _MLIBC_INTERNAL_PTHREAD_ATTR_T_H
#define _MLIBC_INTERNAL_PTHREAD_ATTR_T_H
typedef struct {
    void* __heap_ptr;
    void* __sdk[5];
} pthread_attr_t;
#endif

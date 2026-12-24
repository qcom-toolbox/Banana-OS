/* SPDX-License-Identifier: BSD-2-Clause */
/* mlibc's pthread types, with room for the SDK's (ports/mlibc/either/README.md):
 * only pthread_mutexattr_t is smaller in mlibc (8 bytes, the SDK's 16) */
#ifndef BANANA_EITHER_PTHREAD_TYPES_H
#define BANANA_EITHER_PTHREAD_TYPES_H
#define pthread_mutexattr_t __mlibc_only_mutexattr_t
#include_next <bits/pthread_types.h>
#undef pthread_mutexattr_t
typedef struct {
    void* __heap_ptr;
    void* __sdk;
} pthread_mutexattr_t;
#endif

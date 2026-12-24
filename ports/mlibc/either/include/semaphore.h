/* SPDX-License-Identifier: BSD-2-Clause */
/* sem_t with the SDK's second field (its sem_init writes 8 bytes, mlibc's 4):
 * ports/mlibc/either/README.md */
#ifndef BANANA_EITHER_SEMAPHORE_H
#define BANANA_EITHER_SEMAPHORE_H
#define __mlibc_count __mlibc_count, __sdk_waiters
#include_next <semaphore.h>
#undef __mlibc_count
#endif

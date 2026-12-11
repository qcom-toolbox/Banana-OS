/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef _STRINGS_H
#define _STRINGS_H
#ifdef __cplusplus
extern "C" {
#endif
#include <string.h>
/* the lowest set bit, counted from 1; 0 if none */
int ffs(int i);
int ffsl(long i);
int ffsll(long long i);
/* the old BSD names (POSIX.1-2001, removed in 2008; still used) */
void bcopy(const void* src, void* dst, size_t n);
void bzero(void* p, size_t n);
int  bcmp(const void* a, const void* b, size_t n);
#ifdef __cplusplus
}
#endif
#endif

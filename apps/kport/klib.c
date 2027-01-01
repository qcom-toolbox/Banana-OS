/* SPDX-License-Identifier: GPL-3.0-or-later */
/* kport/klib.c: the kernel's strings, memory and clock (kstring.h, kheap.h,
 * timer.h) over the C library, for kernel code compiled into a program.
 * kport.c has it in it; a program without a window compiles it alone. */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <banana.h>
#include "types.h"
#include "kstring.h"
#include "kheap.h"

size_t kstrlcpy(char* d, const char* s, size_t n) {
    size_t l = strlen(s);
    if (n) { size_t c = l < n - 1 ? l : n - 1; memcpy(d, s, c); d[c] = 0; }
    return l;
}

size_t kstrlcpy_utf8(char* dst, const char* src, size_t n) {
    size_t len = kstrlcpy(dst, src, n);
    if (len < n || !n) return len;
    size_t c = n - 1;
    if (((unsigned char)src[c] & 0xC0) == 0x80) {        /* (the first byte left out goes on with a letter) */
        while (c && ((unsigned char)dst[c - 1] & 0xC0) == 0x80) c--;
        if (c) c--;
        dst[c] = '\0';
    }
    return len;
}

size_t kstrlcat(char* d, const char* s, size_t n) {
    size_t a = strlen(d);
    if (a >= n) return a + strlen(s);
    return a + kstrlcpy(d + a, s, n - a);
}
void memset32(uint32_t* d, uint32_t v, size_t n) { while (n--) *d++ = v; }
int k_isdigit(int c) { return c >= '0' && c <= '9'; }
int k_isspace(int c) { return c == ' ' || (c >= 9 && c <= 13); }
int k_tolower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
int k_parse_u32(const char* s, uint32_t* out) {
    int i = 0;
    uint32_t v = 0;
    while (k_isdigit((unsigned char)s[i])) v = v * 10u + (uint32_t)(s[i++] - '0');
    if (out) *out = v;
    return i;
}
int kvsnprintf(char* b, size_t n, const char* f, __builtin_va_list ap) { return vsnprintf(b, n, f, ap); }
int ksnprintf(char* b, size_t n, const char* f, ...) {
    va_list ap;
    va_start(ap, f);
    int r = vsnprintf(b, n, f, ap);
    va_end(ap);
    return r;
}
#ifndef BANANA_WEBHOST                 /* (apps/webhost: big blocks are memory files) */
void* kmalloc(size_t n) { return malloc(n ? n : 1); }
void* kzalloc(size_t n) { return calloc(1, n ? n : 1); }
void* krealloc(void* p, size_t n) { return realloc(p, n); }
void  kfree(void* p) { free(p); }
#endif
uint32_t timer_ms(void) { return __banana->ticks_ms(); }
__attribute__((weak)) uint32_t rtc_now_utc(void) { return (uint32_t)time(NULL); }

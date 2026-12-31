/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "crc32c.h"

/* table-driven, 8 bits at a time; the table is made on first use */
static uint32_t g_tab[256];
static int      g_made;

static void make_table(void) {
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = i;
        for (int k = 0; k < 8; k++) c = (c & 1u) ? (c >> 1) ^ 0x82F63B78u : c >> 1;
        g_tab[i] = c;
    }
    g_made = 1;
}

/* The processor's own instruction (SSE4.2: Intel since 2008, AMD since 2011),
 * which only uses the ordinary registers: 8 bytes in one step. */
#if defined(__x86_64__) || defined(__i386__)
static int g_has;                        /* 1 it has it, -1 it has not */

static int has_it(void) {
    uint32_t a = 1, b, c = 0, d;
    __asm__ volatile("cpuid" : "+a"(a), "=b"(b), "+c"(c), "=d"(d));
    return g_has = (c >> 20) & 1 ? 1 : -1;
}

static uint32_t by_cpu(uint32_t crc, const uint8_t* p, uint32_t len) {
    uintptr_t c = crc;
    for (; len && ((uintptr_t)p & (sizeof(c) - 1)); len--, p++) __asm__("crc32b %1, %k0" : "+r"(c) : "m"(*p));
#ifdef __x86_64__
    for (; len >= 8; len -= 8, p += 8) __asm__("crc32q %1, %0" : "+r"(c) : "m"(*(const uint64_t*)p));
#else
    for (; len >= 4; len -= 4, p += 4) __asm__("crc32l %1, %0" : "+r"(c) : "m"(*(const uint32_t*)p));
#endif
    for (; len; len--, p++) __asm__("crc32b %1, %k0" : "+r"(c) : "m"(*p));
    return (uint32_t)c;
}
#endif

uint32_t crc32c(uint32_t crc, const void* data, uint32_t len) {
    const uint8_t* p = (const uint8_t*)data;
#if defined(__x86_64__) || defined(__i386__)
    if ((g_has ? g_has : has_it()) > 0) return ~by_cpu(~crc, p, len);
#endif
    if (!g_made) make_table();
    crc = ~crc;
    while (len--) crc = g_tab[(crc ^ *p++) & 0xFFu] ^ (crc >> 8);
    return ~crc;
}

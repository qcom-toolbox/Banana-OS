/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef UBUF_H
#define UBUF_H

/*
 * A program's memory, touched by the kernel. Its page may not be there: not
 * used yet, compressed, on the disk - then the access waits, which nothing
 * can do that holds a spinlock (interrupts off): the program was stopped
 * there instead, the lock stayed taken, and every core waited for it. So
 * what is copied under a lock goes through memory of the kernel's, and
 * between that and the program's with the lock free.
 */

#include "types.h"
#include "uvm.h"
#include "kheap.h"

/* 1: p is in the region a program maps itself (kernel/uvm.h) - anything
 * else, the kernel's own or a program's older heap, is always there */
static inline int ubuf_is(const void* p) {
#ifdef __x86_64__
    return (uint64_t)(uintptr_t)p - UVM_BASE < UVM_SIZE;
#else
    (void)p;
    return 0;
#endif
}

/* memory for a copy of *n bytes; less of it (at least `least`) when that
 * much cannot be had - *n says how much it is; NULL: not even that */
static inline uint8_t* ubuf_alloc(uint32_t* n, uint32_t least) {
    for (;;) {
        uint8_t* k = (uint8_t*)kmalloc(*n);
        if (k || *n / 2 < least || *n < 128) return k;
        *n /= 2;
    }
}

#endif

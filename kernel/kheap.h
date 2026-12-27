/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef KHEAP_H
#define KHEAP_H

#include "types.h"

/* Kernel heap: a first-fit, address-ordered free list with splitting and
 * coalescing, laid over the RAM between the end of the kernel image and
 * the end of the usable memory region it sits in (from the Multiboot2
 * memory map). No paging here, so heap pointers are physical addresses,
 * which is also what makes them directly usable as DMA buffers. */

void  kheap_init(uint32_t mb2_info_addr);
void* kmalloc(size_t size);                 /* 16-byte aligned, NULL on OOM */
void* kzalloc(size_t size);                 /* zeroed */
/* starting at a multiple of align (a power of two: page tables, the 2 MiB
 * blocks of apps' memory); freed with kfree */
void* kmalloc_aligned(size_t size, size_t align);
void* krealloc(void* ptr, size_t size);     /* grows in place when it can */
void  kfree(void* ptr);

uint32_t kheap_total_bytes(void);
uint32_t kheap_used_bytes(void);
uint32_t kheap_largest_free(void);

/* called when an allocation finds no room, to free some (need: bytes in
 * one block) before it tries again - fs.c drops cached file data */
void kheap_set_reclaim(uint32_t (*reclaim)(uint32_t need));
/* the same for a block bigger than any that is free, by moving what may move
 * (uvm_make_room): 1 if there may be one now */
void kheap_set_mover(int (*mover)(uint32_t need));
/* the heap's bytes in front of each block: blocks of n x 4096 - this, at
 * multiples of 4096, lie side by side with nothing between them */
#define KHEAP_HEADER (sizeof(void*) == 8 ? 32u : 16u)
/* from block at on, need bytes of free blocks and of ones that can be
 * emptied: cost(p) says what that takes, -1: p stays (called with the heap's
 * lock held). What it takes in all, and where (lo, hi), or -1. With own: the
 * free ones are taken (up to max, nown of them): the caller frees them */
int kheap_reach(void* at, uint32_t need, int (*cost)(void* p), void** own, int max, int* nown, uintptr_t* lo, uintptr_t* hi);
/* the heap checked through (selftest heap): 0, or how many problems, the
 * first one in err; and how many free blocks it has */
int      kheap_check(char* err, int cap);
uint32_t kheap_free_blocks(void);
/* this core's cache of small freed blocks back to the heap (kheap.c) */
void     kheap_drain_cpu(void);

/* [lo, hi) becomes heap too (memory the kernel image no longer needs) */
void kheap_add_region(uintptr_t lo, uintptr_t hi);

/* the heap's address ranges, up to max: how many (kernel/numa.c) */
int kheap_regions(uintptr_t* lo, uintptr_t* hi, int max);

#endif

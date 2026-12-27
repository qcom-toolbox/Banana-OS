/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef UPAGE_H
#define UPAGE_H

#include "types.h"

/*
 * 4 KiB pages for apps' mmap regions (kernel/uspace.c), shared by every
 * app: taken from 2 MiB chunks (RAM above 4 GiB first, else the kernel
 * heap) and a chunk goes back as soon as none of its pages is in use - so
 * the memory an app unmaps, or that is compressed away (kernel/zswap.c),
 * is the system's again, not kept by that app until it exits.
 */

void*    upage_alloc(void);          /* a page (not zeroed), or NULL */
/* the same, from the last few pages too - those apps' pages never get:
 * kept for compressing them (kernel/zswap.c: its entries), so memory can
 * always be made */
void*    upage_alloc_reserve(void);
/* a page that stays where it is (memory processes share, kernel/kshm.c; the
 * reserve's are too): the others may be moved (below) */
void*    upage_alloc_fixed(void);
void     upage_free(void* p);         /* one reference goes; the last frees it */
/* pages a fork shares between processes (copy-on-write, kernel/uspace.c): one
 * more reference (0, -1 if p is no page of ours); how many it has (0: none) */
int      upage_ref(void* p);
uint32_t upage_refs(void* p);
uint64_t upage_used_bytes(void);     /* pages handed out */
uint64_t upage_held_bytes(void);     /* chunks taken for them */

/* The pages of some chunks moved into others, so that those chunks go back
 * (kernel/uspace.c, one at a time). upage_drain picks nearly empty ones: how
 * many (0: none worth it). upage_drain_for: those in the way of need bytes of
 * the heap in one piece: how many pages must move, or -1; the free blocks
 * between them are own[0..*nown), the caller's to free after:
 * upage_drain_end: what is left in the chunks stays where it is.
 * upage_draining: p is in one of them and has one user, who moves it: to an
 * upage_alloc_beside (a page of another chunk, or NULL).
 * upage_move: p has several, and none writes to it (copy-on-write): the page
 * with the same in it that all of them take instead, with a reference for the
 * caller, who gives its own on p back; NULL: it stays. alone: also when the
 * caller is the only one (who does not write to it either) */
uint32_t upage_drain(void);
int      upage_drain_for(uint32_t need, void** own, int max, int* nown);
void     upage_drain_end(void);
int      upage_draining(void* p);
void*    upage_alloc_beside(void);
void*    upage_move(void* p, int alone);

#endif

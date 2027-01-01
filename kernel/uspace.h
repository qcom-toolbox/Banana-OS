/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef USPACE_H
#define USPACE_H

#include "types.h"

/*
 * Address spaces of apps (64-bit kernel). An app runs in ring 3 on page
 * tables of its own: a copy of the kernel's identity map (physical address
 * == virtual address, so a pointer means the same thing to the app and to
 * the kernel) in which only the app's memory is open to user mode - its
 * 2 MiB blocks (kernel/umem.c), anywhere in the first 512 GiB, mapped with
 * 4 KiB pages so pages can be left out (guard pages under stacks). It has
 * page directories of its own only for the gigabytes it has memory in; the
 * rest are the kernel's, shared. Everything else - the kernel, other
 * apps, devices - is there for the kernel only: the app faults if it
 * touches it.
 *
 * The 32-bit kernel (one core): the same in a page directory of its own
 * (4 MiB pages; 4 KiB tables where the app has blocks), up to 4 GiB.
 * uspace_create gives NULL on a processor without 4 MiB pages (no paging):
 * apps stay in ring 0 there.
 */

typedef struct uspace uspace_t;

uspace_t* uspace_create(void);                  /* NULL if out of memory */
/* frees its tables; nothing may run on it any more (CR3 elsewhere) */
void      uspace_destroy(uspace_t* us);
/* what CR3 is loaded with to run on it, and what the TLBs keep of it (kernel/tlb.c) */
uintptr_t uspace_cr3(uspace_t* us);
struct tlb_tag* uspace_tag(uspace_t* us);
/* opens [addr, addr + size) to the app: 2 MiB-aligned, whole 2 MiB blocks; 0 or -1 */
int       uspace_map(uspace_t* us, uintptr_t addr, uint32_t size);
#ifdef __x86_64__
/* who its program is (kernel/spec.h): a user, or somebody nobody else is */
void      uspace_owner(uspace_t* us, uint64_t who);
void      uspace_owner_alone(uspace_t* us);
/* selftest: what programs' own views have that is not theirs, in pages (with PTI) */
int       uspace_view_leaks(int* spaces);
#else
static inline void uspace_owner(uspace_t* us, uint64_t who) { (void)us; (void)who; }
static inline void uspace_owner_alone(uspace_t* us) { (void)us; }
#endif
/* makes 4 KiB pages of its memory fault (guard = 1) or usable again (0) */
void      uspace_guard(uspace_t* us, uintptr_t addr, uint32_t size, int guard);
/* no-execute (paging_nx()): the app's ordinary memory [addr, addr + size)
 * - pages of blocks uspace_map gave it, which start not runnable - made
 * runnable (exec = 1: mprotect with PROT_EXEC, a driver's image) or not.
 * 0, or -1 if a page is not its ordinary memory. Nothing to do without NX. */
int       uspace_exec(uspace_t* us, uintptr_t addr, uint64_t size, int exec);

/* kernel/paging.c, after it changed the kernel's tables: every address
 * space takes the change */
void      uspace_kernel_changed(void);

/* a page fault from user mode at addr that the tables in use allow (a
 * stale translation another processor kept from before the block was the
 * app's): 1 if the access can simply be tried again */
int       uspace_fault_is_stale(uintptr_t addr, uint32_t err);
/* how many there were since boot (selftest tlb: the kernel's global pages
 * are such translations too, kept across CR3 loads - kernel/tlb.c) */
uint32_t  uspace_stale_faults(void);

#endif

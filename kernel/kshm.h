/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef KSHM_H
#define KSHM_H

#include "types.h"
#include "uspace.h"

/*
 * Memory files (memfd_create, 64-bit): a file that is only pages of
 * memory, which every process holding it - its descriptor passed along a
 * socket pair (SCM_RIGHTS), or inherited - can map MAP_SHARED: the same
 * pages in each, so what one writes the others see at once. Ladybird's
 * processes share their pictures that way (LibCore's AnonymousBuffer).
 *
 * The pages are the kernel's (kernel/upage.c), not a process's own: they
 * stay while a descriptor or a mapping holds them. A mapping is recorded
 * here with its address space; munmap of it (kshm_unmap), the program's
 * exec or end (kshm_release) let it go.
 */

#define KSHM_MAX_BYTES  (512ull << 20)     /* one memory file, at most */
#define KSHM_MAX_TOTAL  (1536ull << 20)    /* all of them together */

typedef struct kshm kshm_t;

kshm_t*  kshm_new(const char* name);       /* empty, one reference; NULL: no memory */
/* one made of memory the kernel has already (one block, page aligned, a whole
 * number of pages): given back with `gone` at the end. Its size stays */
kshm_t*  kshm_wrap(void* mem, size_t bytes, void (*gone)(void*));
/* seals (fcntl F_ADD_SEALS / F_GET_SEALS, Linux's bits): what may no longer
 * happen to it - KSHM_SEAL_WRITE (no writes, no writable mappings), _GROW,
 * _SHRINK, _SEAL (no more seals). A memory file made without
 * MFD_ALLOW_SEALING starts with KSHM_SEAL_SEAL. Add: 0, -1 (EPERM: sealed
 * against seals), -16 (EBUSY: a writable mapping, for _WRITE), -22 (bits) */
#define KSHM_SEAL_SEAL   1
#define KSHM_SEAL_SHRINK 2
#define KSHM_SEAL_GROW   4
#define KSHM_SEAL_WRITE  8
int      kshm_add_seals(kshm_t* s, int seals);
int      kshm_seals(kshm_t* s);
void     kshm_ref(kshm_t* s);
void     kshm_put(kshm_t* s);              /* the last reference frees its pages */
uint64_t kshm_size(kshm_t* s);
/* ftruncate: 0, -27 (EFBIG: past KSHM_MAX_BYTES), -12 (no memory), -16
 * (EBUSY: smaller while mapped), -1 (EPERM: sealed against it) */
int      kshm_resize(kshm_t* s, uint64_t size);
/* read / write at pos (a write may make it longer): bytes, or -errno
 * (a write: -1, EPERM, if sealed against it) */
long     kshm_read(kshm_t* s, uint64_t pos, void* buf, unsigned long n);
long     kshm_write(kshm_t* s, uint64_t pos, const void* buf, unsigned long n);
/* maps len bytes from off (a page multiple) into us: the address, 0 if not
 * (past its end, no room in the table, writable but sealed against writes) */
uintptr_t kshm_map(kshm_t* s, uspace_t* us, uint64_t off, uint64_t len, int prot);
/* the same at `at` (0: anywhere), which must be free (a fork's, MAP_FIXED) */
uintptr_t kshm_map_at(kshm_t* s, uspace_t* us, uintptr_t at, uint64_t off, uint64_t len, int prot);
/* the same, but it may go past the end, as mmap has it: a program that touches
 * what is there gets SIGBUS (kshm_past: addr is such a place), until the file
 * is longer. ro: may never be written (its descriptor was read-only) */
uintptr_t kshm_map_past(kshm_t* s, uspace_t* us, uintptr_t at, uint64_t off, uint64_t len, int prot, int ro);
/* 1: such a place; -1: one that it may not read (write: write) either, once
 * something is there: SIGSEGV now too; 0: no */
int      kshm_past(uspace_t* us, uintptr_t addr, int write);
/* a file's (kshm_track), when it got longer: how many pages the mappings past
 * its end would show (0: there are none), and those it has now, into them */
uint32_t kshm_beyond(kshm_t* s);
void     kshm_reach(kshm_t* s);
/* the mapping at addr may never be written (its descriptor was read-only) */
void     kshm_readonly(uspace_t* us, uintptr_t addr);
/* mprotect of [addr, addr + len) in us, what is a memory file's there: 1, 0
 * (none is), -13 (EACCES: not to be written), -12 */
int      kshm_protect(uspace_t* us, uintptr_t addr, uint64_t len, int prot);
/* fork: every mapping of from's in to as well, at the same address: 0, -1 */
int      kshm_fork(uspace_t* from, uspace_t* to);
/* munmap of [addr, addr + len) in us: the memory files' pages there taken
 * out and let go; 1 if any was, 0; -1: no room to note what stays */
int      kshm_unmap(uspace_t* us, uintptr_t addr, uint64_t len);
/* the memory file mapped at [addr, addr + len) in us, one reference for the
 * caller, and where in it that is; NULL: not (all) one mapping's */
kshm_t*  kshm_at(uspace_t* us, uintptr_t addr, uint64_t len, uint64_t* off);
/* which pages the programs write (a file's: kernel/fshare.c): asked for after
 * each growth (0, -1: no memory); then a byte per page, 1 once written, 0
 * again when the caller says so - brought up to date for [first, first + n) */
int      kshm_track(kshm_t* s);
uint8_t* kshm_written(kshm_t* s, uint32_t first, uint32_t n);
int      kshm_maps(kshm_t* s);             /* how many mappings of it there are */
int      kshm_tracked_at(uspace_t* us, uintptr_t addr, uint64_t len);   /* one of those is there */
/* us's page tables are about to go (before kshm_release) */
void     kshm_leaving(uspace_t* us);
/* us is gone (or going): every mapping of its let go */
void     kshm_release(uspace_t* us);
uint64_t kshm_total(void);                 /* bytes all memory files hold (tests, /proc) */

void     kshm_tests(void (*report)(const char*, int, const char*));

#endif

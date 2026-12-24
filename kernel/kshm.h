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
/* munmap of [addr, addr + len) in us: the memory files' mappings wholly
 * inside it taken out and let go; 1 if any was, 0 */
int      kshm_unmap(uspace_t* us, uintptr_t addr, uint64_t len);
/* the memory file mapped at [addr, addr + len) in us, one reference for the
 * caller, and where in it that is; NULL: not (all) one mapping's */
kshm_t*  kshm_at(uspace_t* us, uintptr_t addr, uint64_t len, uint64_t* off);
/* us is gone (or going): every mapping of its let go */
void     kshm_release(uspace_t* us);
uint64_t kshm_total(void);                 /* bytes all memory files hold (tests, /proc) */

void     kshm_tests(void (*report)(const char*, int, const char*));

#endif

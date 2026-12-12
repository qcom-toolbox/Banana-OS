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
void     kshm_ref(kshm_t* s);
void     kshm_put(kshm_t* s);              /* the last reference frees its pages */
uint64_t kshm_size(kshm_t* s);
/* ftruncate: 0, -27 (EFBIG: past KSHM_MAX_BYTES), -12 (no memory), -16
 * (EBUSY: smaller while mapped) */
int      kshm_resize(kshm_t* s, uint64_t size);
/* read / write at pos (a write may make it longer): bytes, or -errno */
long     kshm_read(kshm_t* s, uint64_t pos, void* buf, unsigned long n);
long     kshm_write(kshm_t* s, uint64_t pos, const void* buf, unsigned long n);
/* maps len bytes from off (a page multiple) into us: the address, 0 if not
 * (past its end, no room in the table) */
uintptr_t kshm_map(kshm_t* s, uspace_t* us, uint64_t off, uint64_t len, int prot);
/* munmap of [addr, addr + len) in us: the memory files' mappings wholly
 * inside it taken out and let go; 1 if any was, 0 */
int      kshm_unmap(uspace_t* us, uintptr_t addr, uint64_t len);
/* us is gone (or going): every mapping of its let go */
void     kshm_release(uspace_t* us);
uint64_t kshm_total(void);                 /* bytes all memory files hold (tests, /proc) */

void     kshm_tests(void (*report)(const char*, int, const char*));

#endif

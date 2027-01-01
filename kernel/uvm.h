/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef UVM_H
#define UVM_H

#include "types.h"
#include "uspace.h"
#include "umem.h"

/*
 * Memory an app maps itself (mmap, 64-bit kernel): a region of virtual
 * addresses of its own, UVM_BASE .. UVM_BASE + UVM_SIZE, outside the
 * identity map of kernel/uspace.c. A mapping only reserves addresses; a
 * page gets memory (zeroed, from the app's own blocks: kernel/umem.c) the
 * first time it is touched, by the app or by a system call working for it.
 * So a program can reserve a big range (a Java heap) and use a little of
 * it. Each range has its protection - none, read, read + write, and
 * execute: on a processor with NX (paging_nx()) only a range with UVM_EXEC
 * runs code (a program's code segments, PROT_EXEC mappings; the SDK's
 * malloc maps without it, and an app's ordinary memory - kernel/uspace.c's
 * blocks - runs only where mprotect or a driver's image made it); elsewhere
 * execute goes with read - and touching a page against it faults like any
 * bad access. A range with no access (none)
 * costs no memory and, for a restricted app, no quota: garbage collectors
 * reserve terabytes that way (Ladybird LibJS: a 4 TiB cage, a 32 GiB heap
 * aligned to its size) and make pieces accessible as they need them.
 *
 * The 32-bit kernel has no such region: kernel/app.c hands out ordinary
 * (zeroed) app memory there, without reservations or protection.
 */

#define UVM_BASE  0x0000640000000000ull     /* PML4 slots 200..215: 100 TiB */
#define UVM_SLOTS 16
#define UVM_SIZE  ((uint64_t)UVM_SLOTS << 39)  /* 8 TiB */

#define UVM_READ   1
#define UVM_WRITE  2
#define UVM_EXEC   4
#define UVM_FIXED  1                         /* at addr exactly, replacing what is there */
#define UVM_DEV    8                         /* (kernel only) a range of device pages: uvm_map_frames */

/* maps len bytes (rounded up to pages) at addr (a hint, or exactly with
 * UVM_FIXED): the address, or 0 */
int uvm_limit(uspace_t* us, umem_t* budget, uint64_t bytes, int ranges);
uintptr_t uvm_map(uspace_t* us, umem_t* m, uintptr_t addr, uint64_t len, int prot, int flags);
/* where the search for free addresses starts from now on (nothing free there: from UVM_BASE) */
void      uvm_first(uspace_t* us, uint64_t at);
/* unmaps [addr, addr + len): its pages go back to the app's memory; 0, -1 */
int       uvm_unmap(uspace_t* us, umem_t* m, uintptr_t addr, uint64_t len);
/* new protection for [addr, addr + len), which must be mapped: 0, -1 */
int       uvm_protect(uspace_t* us, uintptr_t addr, uint64_t len, int prot);
/* 1 if [p, p + n) is mapped and readable (a system call may use it) */
int       uvm_owns(uspace_t* us, const void* p, uint64_t n);
int       uvm_owns_str(uspace_t* us, const char* s);
/* the ranges mapped, in order, from the i-th on: how many were put in out */
typedef struct { uint64_t start, end; int prot; } uvm_range_t;
int       uvm_ranges(uspace_t* us, int i, uvm_range_t* out, int max);
/* n bytes of its memory at va, read from another task (prof): 0, or -1 if a page is not there */
int       uvm_peek(uspace_t* us, uintptr_t va, void* out, uint32_t n);
/* a page fault at addr (err: the CPU's error code): 1 if a page was put
 * there (or it was a stale translation) and the access can go on; 2 if the
 * page is in the swap area on the disk (*on_disk: its kernel/zswap.c entry,
 * to read in where the fault may wait - then this again); 3 if there was no
 * memory for the page (on_disk given: make some, then this again);
 * 4: hard restricted memory quota, 0 otherwise. err with UVM_NOWAIT: a fault
 * of the kernel's with interrupts off, which waits for no other core */
#define UVM_NOWAIT 0x80000000u
int       uvm_fault(uspace_t* us, umem_t* m, uintptr_t addr, uint32_t err, uint32_t* on_disk);
/* maps n given pages - not the app's memory: a GPU buffer's (gpu/gpu_gem.c)
 * - at a free place of the region: the address, or 0. They are never
 * compressed or swapped, and an unmap (or the app's end) only takes them
 * out of its tables; wc: write-combining. uvm_protect refuses them. */
uintptr_t uvm_map_frames(uspace_t* us, const uint64_t* frames, uint32_t n, int prot, int wc);
/* the same at `at` (0: anywhere), which must be free: a fork's, MAP_FIXED */
uintptr_t uvm_map_frames_at(uspace_t* us, uintptr_t at, const uint64_t* frames, uint32_t n, int prot, int wc);
/* the same with `past` more pages after them that are addresses only (n may be
 * 0): a mapping that goes past the end of what it maps. No access to those,
 * until uvm_fill_frames gives n of them frames: 0, -1 (nothing done) */
uintptr_t uvm_map_frames_past(uspace_t* us, uintptr_t at, const uint64_t* frames, uint32_t n, uint32_t past, int prot, int wc);
int       uvm_fill_frames(uspace_t* us, uintptr_t addr, const uint64_t* frames, uint32_t n, int prot);
/* new protection (UVM_READ, UVM_WRITE or none) for those of n such pages that
 * still show their own of the frames: 0, -1 (none does, or no room) */
int       uvm_protect_frames(uspace_t* us, uintptr_t addr, const uint64_t* frames, uint32_t n, int prot);
int       uvm_prot_at(uspace_t* us, uintptr_t addr);      /* the protection there (UVM_*), -1: not mapped */
/* out[k] = 1 for each of the n that us has written to since it was mapped
 * (the others' stay as they are) */
void      uvm_written_frames(uspace_t* us, uintptr_t addr, uint32_t n, uint8_t* out);
/* puts n pages (kernel/upage.c's; NULL: left empty, a zero page when
 * touched) at va..va+n*4096, which must be mapped (uvm_map) and still
 * empty: one more reference each, copy-on-write as a fork's - a program's
 * code, the same in every process running it (kernel/app.c). Not into a
 * space with a memory budget. 0, -1 (nothing put), -2 (no memory for a
 * page table: some put, the space is to be dropped) */
int       uvm_share_pages(uspace_t* us, uintptr_t va, void* const* pages, uint32_t n);
#define UVM_UNCACHED 2                       /* uvm_map_frames' wc: device registers (a ring-3 driver's) */
/* the physical address of va in us (0: not mapped), for a device: us's pages
 * stay where they are from then on (none compressed or moved) */
uint64_t  uvm_phys(uspace_t* us, uintptr_t va);
/* unmaps them, before the n frames are given to anyone else: each page that
 * still shows its own. What the app unmapped itself, or put something else
 * over, stays as it is. 0, or -1: some are still there (no room for one more
 * range) - the frames must not be freed */
int       uvm_forget_frames(uspace_t* us, uintptr_t addr, const uint64_t* frames, uint32_t n);
/* RLIMIT_AS: what it maps (reservations without access left out) stays under bytes; 0: no limit */
void      uvm_as_limit(uspace_t* us, uint64_t bytes);
/* bytes of memory its mapped pages use now */
uint64_t  uvm_resident(uspace_t* us);
/* bytes of its pages compressed away now (kernel/zswap.c) */
uint64_t  uvm_compressed(uspace_t* us);
/* compression (kernel/zswap.c): up to max pages of every app's mmap region
 * compressed and given back - those not used since the last pass, or all
 * of them (force); how many */
uint32_t  uvm_page_out_all(int force, uint32_t max);
/* apps' pages in nearly empty chunks (kernel/upage.c) moved together, the
 * chunks given back: how many KiB. On the boot core, as the above */
uint32_t  uvm_compact(void);
/* room for need bytes of the kernel's heap in one piece, where apps' pages
 * are in the way (kheap_set_mover): 1 if there may be now. It lets no other
 * task run - whoever allocates may be in the middle of anything */
int       uvm_make_room(uint32_t need);
/* 1 if the app may write every byte of [a, a + n) right now - its pages
 * present and writable in its tables (mapped ones are faulted in first):
 * what the kernel checks before it writes there from a fault handler,
 * where a fault of its own must not happen (a signal frame) */
int       uvm_user_writable(uspace_t* us, umem_t* m, uintptr_t a, uint64_t n);
/* for a system call on another core (interrupts off, no fault allowed):
 * n bytes at va in or out through the tables, only if every page is there
 * now (and writable: need_write / out) - 0, or -1; and the kernel's address
 * of an int there (a wait's word), or NULL (kernel/uspace.c); shared (may be
 * NULL): 1 if other processes may have that page too, at another address */
int       uvm_copy_in_now(uspace_t* us, uintptr_t va, void* dst, uint32_t n, int need_write);
int       uvm_copy_out_now(uspace_t* us, uintptr_t va, const void* src, uint32_t n);
volatile int* uvm_int_now(uspace_t* us, uintptr_t va, int* shared);

/* fork: to (a new space, nothing mapped) gets from's ranges, every page of
 * them shared copy-on-write (read-only in both until written: uvm_fault
 * copies it then); the compressed ones shared as they are (zswap_share).
 * 0; -1 out of memory (to emptied again) */
int       uvm_fork(uspace_t* from, uspace_t* to);
/* copies n bytes to va in space us, which need not be the running one (a
 * program loaded into a new space): its pages are given now. 0, or -1 (not
 * mapped, no memory) */
int       uvm_write(uspace_t* us, uintptr_t va, const void* src, uint64_t n);

#endif

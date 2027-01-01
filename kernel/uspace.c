/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "kwork.h"
#include "uspace.h"
#include "app.h"
#include "uvm.h"
#include "paging.h"
#include "uaccess.h"
#include "kheap.h"
#include "kstring.h"
#include "spinlock.h"
#include "serial.h"
#include "upage.h"
#include "zswap.h"
#include "smp.h"
#include "task.h"
#include "timer.h"
#include "tlb.h"
#include "kpti.h"
#include "io.h"

#ifdef __x86_64__

#define P_PRESENT 0x001ull
#define P_WRITE   0x002ull
#define P_USER    0x004ull
#define P_LARGE   0x080ull
#define P_ACCESSED 0x020ull
#define P_DIRTY   0x040ull              /* written to (the processor sets it) */
#define P_KEPT    0x200ull              /* (a free bit) a mapped page made inaccessible: PROT_NONE */
#define P_ZSW     0x400ull              /* (a free bit) not present: compressed, the entry number in the address bits (kernel/zswap.c) */
#define P_DEV     0x800ull              /* (a free bit) a device page (uvm_map_frames): not the app's memory */
#define P_COW     (1ull << 52)          /* (a free bit) shared with a fork's other process: copied on the first write */
#define ADDR_MASK 0x000FFFFFFFFFF000ull
#define P_NX      (1ull << 63)          /* no-execute (paging_nx(): when the processor has it) */
#define GIBS      512                   /* 1 GiB slots of PML4[0]: the first 512 GiB */
#define UVM_PML4  ((int)(UVM_BASE >> 39))

/* a range of the mmap region: [start, end), its UVM_* protection */
typedef struct { uint64_t start, end; int prot; } uvma_t;

/* a gigabyte the app has memory in: a page directory of its own (the
 * kernel's entries copied) and which of its 2 MiB blocks are the app's */
typedef struct {
    uint64_t* pd;
    uint64_t* upd;                      /* with PTI: the same, without the kernel's (kernel/kpti.h) */
    uint8_t   own[64];
} uslot_t;

struct uspace {
    uint64_t*      pml4;
    uint64_t*      pdpt;
    uint64_t*      upml4;               /* with PTI: the program's own view (kernel/kpti.h) */
    uint64_t*      updpt;
    uslot_t*       slot[GIBS];          /* NULL: the kernel's directory, shared */
    struct uspace* next;
    /* the mmap region (uvm_*): its page directory pointer tables, the
     * ranges mapped (sorted), the pages in use */
    uint64_t*      vm_pdpt[UVM_SLOTS];
    uvma_t*        vma;
    int            nvma, vcap;
    umem_t*        vm_budget;
    uint32_t       vm_charged;
    uint64_t       vm_limit;
    uint64_t       as_limit;            /* RLIMIT_AS (0: none) */
    int            vma_limit;
    uint64_t       vm_pages;
    uint64_t       vm_zpages;           /* of its pages, compressed away (kernel/zswap.c) */
    volatile int   zbusy;               /* the compressor is working on it: not freed yet */
    volatile int   fixed;               /* a driver's: a device was given its pages' addresses (uvm_phys) - they stay */
    volatile int   forking;             /* its pages became a fork's too, and other cores may still
                                         * write to them: none is copied before they forgot (uvm_fork) */
    uint64_t       vm_first;            /* its search for free addresses starts there (uvm_first; 0: UVM_BASE) */
    rwspin_t       vm_lock;             /* its threads fault pages in on any core; copies
                                         * and ownership checks only read (any number at once) */
    tlb_tag_t      tag;                 /* what the cores' TLBs keep of it (kernel/tlb.c) */
};

static uspace_t* g_all;                 /* every address space: kernel changes go to each */
/* the apps' tables: changed on the boot core (kernel changes, new apps) and
 * on the others (an app's memory growing in a system call made there) */
static spinlock_t g_lock = SPINLOCK_INIT;

static uint64_t* new_table(void) {
    uint64_t* t = (uint64_t*)kmalloc_aligned(4096, 4096);
    if (t) memset(t, 0, 4096);
    return t;
}

static int owned(const uslot_t* sl, uint32_t i) { return sl->own[i >> 3] & (1u << (i & 7)); }

static int is_current(const uspace_t* us) {
    uintptr_t cr3;
    __asm__ volatile("mov %%cr3, %0" : "=r"(cr3));
    return (cr3 & ADDR_MASK) == (uintptr_t)us->pml4;
}

/* (each also for the program's view, where it has one) */
static void reload_cr3(void) {
    uintptr_t cr3;
    __asm__ volatile("mov %%cr3, %0; mov %0, %%cr3" : "=r"(cr3) :: "memory");
    kpti_user_stale();
}
static void invlpg(uint64_t a) {
    __asm__ volatile("invlpg (%0)" :: "r"((uintptr_t)a) : "memory");
    kpti_user_stale();
}

static const uint64_t* kernel_pdpt(void) {
    const uint64_t* kpml4 = (const uint64_t*)(paging_kernel_cr3() & ADDR_MASK);
    return (const uint64_t*)(uintptr_t)(kpml4[0] & ADDR_MASK);
}

/* the kernel's entries of gigabyte k, into the app's directory for it */
static void copy_slot(uslot_t* sl, uint64_t kpdpte) {
    const uint64_t* kpd = (kpdpte & P_PRESENT) && !(kpdpte & P_LARGE) ? (const uint64_t*)(uintptr_t)(kpdpte & ADDR_MASK) : NULL;
    for (uint32_t i = 0; i < 512; i++)
        if (!owned(sl, i)) sl->pd[i] = kpd ? kpd[i] : 0;
}

/* the kernel's entries, into us: everything but the app's own blocks. The
 * levels above its blocks are open to user mode - each block's own entry
 * decides (the kernel's have no user bit) */
static void copy_kernel(uspace_t* us) {
    const uint64_t* kpml4 = (const uint64_t*)(paging_kernel_cr3() & ADDR_MASK);
    const uint64_t* kpdpt = kernel_pdpt();
    for (int i = 1; i < 512; i++) {
        if (i >= UVM_PML4 && i < UVM_PML4 + UVM_SLOTS) {        /* the app's mmap region */
            uint64_t* t = us->vm_pdpt[i - UVM_PML4];
            us->pml4[i] = t ? ((uint64_t)(uintptr_t)t | P_PRESENT | P_WRITE | P_USER) : 0;
            continue;
        }
        us->pml4[i] = kpml4[i];
    }
    us->pml4[0] = (uint64_t)(uintptr_t)us->pdpt | P_PRESENT | P_WRITE | P_USER;
    for (int k = 0; k < GIBS; k++) {
        uslot_t* sl = us->slot[k];
        if (!sl) { us->pdpt[k] = kpdpt[k]; continue; }
        copy_slot(sl, kpdpt[k]);
        us->pdpt[k] = (uint64_t)(uintptr_t)sl->pd | P_PRESENT | P_WRITE | P_USER;
    }
}

/* the app's own directory for gigabyte k (made the first time) */
static uslot_t* slot_for(uspace_t* us, uint32_t k) {
    if (us->slot[k]) return us->slot[k];
    uslot_t* sl = (uslot_t*)kzalloc(sizeof(uslot_t));
    if (!sl) return NULL;
    sl->pd = new_table();
    if (!sl->pd) { kfree(sl); return NULL; }
    if (us->upml4) {
        sl->upd = new_table();
        if (!sl->upd) { kfree(sl->pd); kfree(sl); return NULL; }
        for (uint32_t i = 0; i < 512; i++) sl->upd[i] = kpti_entry((uint64_t)k << 9 | i);
        us->updpt[k] = (uint64_t)(uintptr_t)sl->upd | P_PRESENT | P_WRITE | P_USER;
    }
    copy_slot(sl, kernel_pdpt()[k]);
    us->slot[k] = sl;
    us->pdpt[k] = (uint64_t)(uintptr_t)sl->pd | P_PRESENT | P_WRITE | P_USER;
    return sl;
}

uspace_t* uspace_create(void) {
    uspace_t* us = (uspace_t*)kzalloc(sizeof(uspace_t));
    if (!us) return NULL;
    us->pml4 = new_table();
    us->pdpt = new_table();
    if (kpti_on()) {
        us->upml4 = new_table();
        us->updpt = new_table();
    }
    if (!us->pml4 || !us->pdpt || (kpti_on() && (!us->upml4 || !us->updpt))) {
        kfree(us->pml4); kfree(us->pdpt); kfree(us->upml4); kfree(us->updpt); kfree(us);
        return NULL;
    }
    tlb_tag_init(&us->tag);
    if (us->upml4) {
        us->upml4[0] = (uint64_t)(uintptr_t)us->updpt | P_PRESENT | P_WRITE | P_USER;
        us->updpt[0] = kpti_entry_pd();         /* (the entry code's gigabyte: until it has memory there too) */
        us->tag.ucr3 = (uintptr_t)us->upml4;
    }
    uintptr_t f = spin_lock_irq(&g_lock);
    copy_kernel(us);
    us->next = g_all;
    g_all = us;
    spin_unlock_irq(&g_lock, f);
    return us;
}

/* a page that was compressed away: its number in the address bits, every one
 * of them turned round. The processor may run ahead with the address of an
 * entry that is not present (L1TF), and as they are they would name low
 * memory: like this, no memory any computer has */
static uint64_t zsw_pte(uint32_t idx) { return (~((uint64_t)idx << 12) & ADDR_MASK) | P_ZSW; }
static uint32_t zsw_idx(uint64_t pte) { return (uint32_t)((~pte & ADDR_MASK) >> 12); }

void uspace_destroy(uspace_t* us) {
    if (!us) return;
    uintptr_t f = spin_lock_irq(&g_lock);
    for (uspace_t** pp = &g_all; *pp; pp = &(*pp)->next)
        if (*pp == us) { *pp = us->next; break; }
    spin_unlock_irq(&g_lock, f);
    while (us->zbusy) task_yield();                /* (the compressor finishes with it first) */
    /* a core waiting for work may still have them loaded (kernel/task.c):
     * it loads the kernel's first */
    while (smp_space_gone((uintptr_t)us->pml4, 200) != 0) task_yield();
    for (int k = 0; k < GIBS; k++) {
        uslot_t* sl = us->slot[k];
        if (!sl) continue;
        for (uint32_t i = 0; i < 512; i++)
            if (owned(sl, i)) kfree((void*)(uintptr_t)(sl->pd[i] & ADDR_MASK));
        kfree(sl->pd);
        kfree(sl->upd);
        kfree(sl);
    }
    /* the mmap region: its pages (back to the pool: kernel/upage.c), what was
     * compressed of it, its tables. (Nothing runs on it any more: no core
     * has its translations.) */
    for (int s = 0; s < UVM_SLOTS; s++) {
        uint64_t* pdpt = us->vm_pdpt[s];
        if (!pdpt) continue;
        for (int i = 0; i < 512; i++) {
            if (!(pdpt[i] & P_PRESENT)) continue;
            uint64_t* pd = (uint64_t*)(uintptr_t)(pdpt[i] & ADDR_MASK);
            for (int j = 0; j < 512; j++) {
                if (!(pd[j] & P_PRESENT)) continue;
                uint64_t* pt = (uint64_t*)(uintptr_t)(pd[j] & ADDR_MASK);
                for (int k = 0; k < 512; k++) {
                    if (pt[k] & P_DEV) continue;                 /* (a GPU buffer's: gpu/gpu_gem.c frees it) */
                    if (pt[k] & (P_PRESENT | P_KEPT)) upage_free((void*)(uintptr_t)(pt[k] & ADDR_MASK));
                    else if (pt[k] & P_ZSW) {
                        uint32_t idx = zsw_idx(pt[k]);
                        zent_t* z = zswap_ent(idx);
                        if (z && z->state != ZS_PENDING && z->state != ZS_FREE) zswap_release(idx);
                    }
                }
                kfree(pt);
            }
            kfree(pd);
        }
        kfree(pdpt);
    }
    umem_vm_uncharge(us->vm_budget,us->vm_charged);
    kfree(us->vma);
    kfree(us->pml4);
    kfree(us->pdpt);
    kfree(us->upml4);
    kfree(us->updpt);
    kfree(us);
}

uintptr_t uspace_cr3(uspace_t* us) { return us ? (uintptr_t)us->pml4 : 0; }
struct tlb_tag* uspace_tag(uspace_t* us) { return us ? &us->tag : NULL; }

void uspace_owner(uspace_t* us, uint64_t who) { if (us) us->tag.owner = who; }
void uspace_owner_alone(uspace_t* us) { if (us) us->tag.owner = 1ull << 63 | us->tag.id; }

/* the pages in the tables under t (of `level`: 4 is a PML4) that user mode may not touch */
static int not_theirs(const uint64_t* t, int level) {
    int n = 0;
    for (int i = 0; i < 512; i++) {
        if (!(t[i] & P_PRESENT)) continue;
        if (level == 1) { if (!(t[i] & P_USER)) n++; continue; }
        if (t[i] & P_LARGE) { n += 512; continue; }
        n += not_theirs((const uint64_t*)(uintptr_t)(t[i] & ADDR_MASK), level - 1);
    }
    return n;
}

int uspace_view_leaks(int* spaces) {
    int worst = 0;
    *spaces = 0;
    uintptr_t f = spin_lock_irq(&g_lock);
    for (const uspace_t* us = g_all; us; us = us->next) {
        if (!us->upml4) continue;
        int n = not_theirs(us->upml4, 4) - kpti_pages();
        if (n < 0) n = -n;
        if (n > worst) worst = n;
        (*spaces)++;
    }
    spin_unlock_irq(&g_lock, f);
    return worst;
}

int uspace_map(uspace_t* us, uintptr_t addr, uint32_t size) {
    if (!us || (addr & 0x1FFFFF) || (size & 0x1FFFFF) || (uint64_t)addr + size > ((uint64_t)GIBS << 30)) return -1;
    int rc = 0;
    uintptr_t f = spin_lock_irq(&g_lock);
    for (uintptr_t a = addr; a < addr + size; a += 0x200000) {
        uslot_t* sl = slot_for(us, (uint32_t)(a >> 30));
        if (!sl) { rc = -1; break; }
        uint32_t i = (uint32_t)((a >> 21) & 511);
        if (owned(sl, i)) continue;
        uint64_t* pt = new_table();
        if (!pt) { rc = -1; break; }
        /* (not runnable until made so: uspace_exec) */
        for (int j = 0; j < 512; j++) pt[j] = ((uint64_t)a + ((uint64_t)j << 12)) | P_PRESENT | P_WRITE | P_USER | paging_nx();
        sl->own[i >> 3] |= (uint8_t)(1u << (i & 7));
        sl->pd[i] = (uint64_t)(uintptr_t)pt | P_PRESENT | P_WRITE | P_USER;
        if (sl->upd) sl->upd[i] = sl->pd[i];
    }
    if (is_current(us)) reload_cr3();
    spin_unlock_irq(&g_lock, f);
    return rc;
}

void uspace_guard(uspace_t* us, uintptr_t addr, uint32_t size, int guard) {
    if (!us) return;
    int cur = is_current(us);
    uintptr_t f = spin_lock_irq(&g_lock);
    for (uintptr_t a = addr & ~(uintptr_t)4095; a < addr + size; a += 4096) {
        uint64_t k = a >> 30;
        uslot_t* sl = k < GIBS ? us->slot[k] : NULL;
        uint32_t i = (uint32_t)((a >> 21) & 511);
        if (!sl || !owned(sl, i)) continue;
        uint64_t* pt = (uint64_t*)(uintptr_t)(sl->pd[i] & ADDR_MASK);
        uint64_t* e = &pt[(a >> 12) & 511];
        if (guard) *e &= ~P_PRESENT;
        else *e |= P_PRESENT;
        if (cur) invlpg(a);
    }
    spin_unlock_irq(&g_lock, f);
    if (guard) tlb_space_changed(&us->tag);             /* (a core that ran it before forgets the page) */
}

int uspace_exec(uspace_t* us, uintptr_t addr, uint64_t size, int exec) {
    if (!us || !size) return -1;
    if (!paging_nx()) return 0;
    int cur = is_current(us), rc = 0;
    uintptr_t f = spin_lock_irq(&g_lock);
    for (uintptr_t a = addr & ~(uintptr_t)4095; a < addr + size; a += 4096) {
        uint64_t k = a >> 30;
        uslot_t* sl = k < GIBS ? us->slot[k] : NULL;
        uint32_t i = (uint32_t)((a >> 21) & 511);
        if (!sl || !owned(sl, i)) { rc = -1; continue; }
        uint64_t* pt = (uint64_t*)(uintptr_t)(sl->pd[i] & ADDR_MASK);
        uint64_t* e = &pt[(a >> 12) & 511];
        if (exec) *e &= ~P_NX;
        else *e |= P_NX;
        if (cur) invlpg(a);
    }
    spin_unlock_irq(&g_lock, f);
    tlb_space_changed(&us->tag);                        /* (the other cores running it forget the old rights) */
    return rc;
}

void uspace_kernel_changed(void) {
    uintptr_t f = spin_lock_irq(&g_lock);
    for (uspace_t* us = g_all; us; us = us->next) copy_kernel(us);
    spin_unlock_irq(&g_lock, f);
}

static volatile uint32_t g_stale;

int uspace_fault_is_stale(uintptr_t addr, uint32_t err) {
    if (!(err & 4)) return 0;                           /* not from user mode */
    uint64_t need = P_PRESENT | P_USER | ((err & 2) ? P_WRITE : 0);
    uintptr_t cr3;
    __asm__ volatile("mov %%cr3, %0" : "=r"(cr3));
    const uint64_t* t = (const uint64_t*)(cr3 & ADDR_MASK);
    for (int shift = 39; shift >= 12; shift -= 9) {
        uint64_t e = t[(addr >> shift) & 511];
        if ((e & need) != need) return 0;
        if ((err & 0x10) && (e & P_NX)) return 0;       /* (an instruction fetch from a no-execute page) */
        if (shift == 12 || (shift < 39 && (e & P_LARGE))) break;
        t = (const uint64_t*)(uintptr_t)(e & ADDR_MASK);
    }
    invlpg(addr);
    g_stale++;
    return 1;
}

uint32_t uspace_stale_faults(void) { return g_stale; }

/* ── the mmap region (uvm.h) ──────────────────────────────────────────
 * Its tables are the app's alone (PML4 slots UVM_PML4..): a page is a
 * present entry once touched, or a P_KEPT one while PROT_NONE hides it.
 * Another core running a thread of the same app may keep an old
 * translation of a page unmapped here until its time slice ends (its
 * tables are loaded again then): the page stays the app's memory, so at
 * worst the app scribbles on its own memory, as it asked for. */

static int in_region(uint64_t a, uint64_t n) {
    return a >= UVM_BASE && n <= UVM_SIZE && a - UVM_BASE <= UVM_SIZE - n;
}

static uint64_t prot_bits(int prot) {
    if (!(prot & (UVM_READ | UVM_WRITE | UVM_EXEC))) return P_KEPT;
    return P_PRESENT | P_USER | ((prot & UVM_WRITE) ? P_WRITE : 0) | ((prot & UVM_EXEC) ? 0 : paging_nx());
}

/* the same for a page a fork shares (cow): never writable - the first
 * write copies it (uvm_fault) */
static uint64_t pte_bits(int prot, uint64_t cow) {
    uint64_t b = prot_bits(prot);
    return cow ? (b & ~P_WRITE) | P_COW : b;
}

/* the next level's table under entry *e (made if make): NULL if none */
static uint64_t* vm_next(uint64_t* e, int make) {
    if (!(*e & P_PRESENT)) {
        uint64_t* t;
        if (!make || !(t = new_table())) return NULL;
        *e = (uint64_t)(uintptr_t)t | P_PRESENT | P_WRITE | P_USER;
    }
    return (uint64_t*)(uintptr_t)(*e & ADDR_MASK);
}

/* the page table entry of va (its tables made if make), or NULL; *skip:
 * where the next entry that may exist is, when there is none */
static uint64_t* vm_pte(uspace_t* us, uint64_t va, int make, uint64_t* skip) {
    int s = (int)((va >> 39) & 511) - UVM_PML4;
    if (s < 0 || s >= UVM_SLOTS) return NULL;
    if (!us->vm_pdpt[s]) {
        uint64_t* t;
        if (!make || !(t = new_table())) { if (skip) *skip = (va | ((1ull << 39) - 1)) + 1; return NULL; }
        uintptr_t f = spin_lock_irq(&g_lock);           /* (copy_kernel writes the PML4 too) */
        us->vm_pdpt[s] = t;
        us->pml4[UVM_PML4 + s] = (uint64_t)(uintptr_t)t | P_PRESENT | P_WRITE | P_USER;
        if (us->upml4) us->upml4[UVM_PML4 + s] = us->pml4[UVM_PML4 + s];
        spin_unlock_irq(&g_lock, f);
    }
    uint64_t* pd = vm_next(&us->vm_pdpt[s][(va >> 30) & 511], make);
    if (!pd) { if (skip) *skip = (va | ((1ull << 30) - 1)) + 1; return NULL; }
    uint64_t* pt = vm_next(&pd[(va >> 21) & 511], make);
    if (!pt) { if (skip) *skip = (va | ((1ull << 21) - 1)) + 1; return NULL; }
    return &pt[(va >> 12) & 511];
}

/* the range containing a, or -1 */
static int vma_at(uspace_t* us, uint64_t a) {
    int lo = 0, hi = us->nvma - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (a < us->vma[mid].start) hi = mid - 1;
        else if (a >= us->vma[mid].end) lo = mid + 1;
        else return mid;
    }
    return -1;
}

static int vma_grow(uspace_t* us, int extra) {
    if (us->nvma + extra <= us->vcap) return 0;
    int cap = us->vcap ? us->vcap * 2 : 64;
    while (cap < us->nvma + extra) cap *= 2;
    uvma_t* n = (uvma_t*)kmalloc((size_t)cap * sizeof(uvma_t));
    if (!n) return -1;
    if (us->nvma) memcpy(n, us->vma, (size_t)us->nvma * sizeof(uvma_t));
    kfree(us->vma);
    us->vma = n;
    us->vcap = cap;
    return 0;
}
/* (the same within the app's quota) */
static int vma_room(uspace_t* us, int extra) {
    if (us->vma_limit && us->nvma + extra > us->vma_limit) return -1;
    return vma_grow(us, extra);
}

static void vma_del(uspace_t* us, int i) {
    memmove(&us->vma[i], &us->vma[i + 1], (size_t)(us->nvma - i - 1) * sizeof(uvma_t));
    us->nvma--;
}

/* [s, e) out of the ranges (one may split in two) */
static int vma_cut(uspace_t* us, uint64_t s, uint64_t e) {
    for (int i = 0; i < us->nvma; ) {
        uvma_t* v = &us->vma[i];
        if (v->end <= s || v->start >= e) { i++; continue; }
        if (v->start < s && v->end > e) {                   /* (the only one, then: nothing was cut before) */
            if (vma_room(us, 1)) return -1;
            v = &us->vma[i];
            memmove(&us->vma[i + 2], &us->vma[i + 1], (size_t)(us->nvma - i - 1) * sizeof(uvma_t));
            us->vma[i + 1] = (uvma_t){ e, v->end, v->prot };
            v->end = s;
            us->nvma++;
            return 0;
        }
        if (v->start < s) { v->end = s; i++; continue; }
        if (v->end > e) { v->start = e; i++; continue; }
        vma_del(us, i);
    }
    return 0;
}

/* bytes of [s, e) that ranges with some access cover: what a restricted
 * app's address quota counts (a range with none is only a reservation) */
static uint64_t vma_open(uspace_t* us, uint64_t s, uint64_t e) {
    uint64_t n = 0;
    for (int k = 0; k < us->nvma; k++) {
        const uvma_t* v = &us->vma[k];
        if (!(v->prot & (UVM_READ | UVM_WRITE | UVM_EXEC)) || v->end <= s || v->start >= e) continue;
        n += (v->end < e ? v->end : e) - (v->start > s ? v->start : s);
    }
    return n;
}

/* 1 if giving [s, e) the protection prot would pass a restricted app's
 * address quota - checked before anything there is cut */
static int vm_over(uspace_t* us, uint64_t s, uint64_t e, int prot) {
    if (!us->vm_limit && !us->as_limit) return 0;
    uint64_t was = vma_open(us, s, e), total = vma_open(us, 0, ~0ull) - was;
    if (prot & (UVM_READ | UVM_WRITE | UVM_EXEC)) total += e - s;
    if (us->vm_limit && total > us->vm_limit) return 1;
    /* (a limit set under what it has: it may have less, not more) */
    return us->as_limit && total > us->as_limit && (prot & (UVM_READ | UVM_WRITE | UVM_EXEC)) && was < e - s;
}

void uvm_as_limit(uspace_t* us, uint64_t bytes) { if (us) us->as_limit = bytes; }

/* a range where nothing is: joined to its neighbours of the same protection */
static int vma_put(uspace_t* us, uint64_t s, uint64_t e, int prot) {
    if (vma_grow(us, 1)) return -1;
    int i = 0;
    while (i < us->nvma && us->vma[i].start < s) i++;
    if (i > 0 && us->vma[i - 1].end == s && us->vma[i - 1].prot == prot) {
        us->vma[i - 1].end = e;
        if (i < us->nvma && us->vma[i].start == e && us->vma[i].prot == prot) {
            us->vma[i - 1].end = us->vma[i].end;
            vma_del(us, i);
        }
        return 0;
    }
    if (i < us->nvma && us->vma[i].start == e && us->vma[i].prot == prot) { us->vma[i].start = s; return 0; }
    memmove(&us->vma[i + 1], &us->vma[i], (size_t)(us->nvma - i) * sizeof(uvma_t));
    us->vma[i] = (uvma_t){ s, e, prot };
    us->nvma++;
    return 0;
}
/* (the same within the app's quotas) */
static int vma_add(uspace_t* us, uint64_t s, uint64_t e, int prot) {
    if (vm_over(us, s, e, prot)) return -1;
    if (us->vm_limit && us->nvma >= us->vma_limit) return -1;
    if (vma_room(us, 1)) return -1;
    return vma_put(us, s, e, prot);
}

/* 1 if every byte of [s, e) is mapped (with all of need's protection bits) */
static int vma_covers(uspace_t* us, uint64_t s, uint64_t e, int need) {
    uint64_t a = s;
    while (a < e) {
        int i = vma_at(us, a);
        if (i < 0 || (us->vma[i].prot & need) != need) return 0;
        a = us->vma[i].end;
    }
    return 1;
}

static int vma_overlaps(uspace_t* us, uint64_t s, uint64_t e) {
    for (int i = 0; i < us->nvma; i++)
        if (us->vma[i].start < e && us->vma[i].end > s) return 1;
    return 0;
}

/* free addresses for len bytes: the hint if it is free, else the first gap */
static uint64_t vm_find(uspace_t* us, uint64_t len, uint64_t hint) {
    if (hint && !(hint & 4095) && in_region(hint, len) && !vma_overlaps(us, hint, hint + len)) return hint;
    for (uint64_t a = us->vm_first > UVM_BASE ? us->vm_first : UVM_BASE;; a = UVM_BASE) {
        uint64_t from = a;
        for (int i = 0; i < us->nvma; i++) {
            if (us->vma[i].start >= a && us->vma[i].start - a >= len) break;
            if (us->vma[i].end > a) a = us->vma[i].end;
        }
        if (in_region(a, len)) return a;
        if (from == UVM_BASE) return 0;
    }
}

void uvm_first(uspace_t* us, uint64_t at) { if (us && !(at & 4095) && in_region(at, 4096)) us->vm_first = at; }

/* the other cores forget us's old translations: until they did, the pages
 * just taken out of its tables are not given to anyone (kernel/smp.c) */
static int g_still;                                     /* uvm_make_room: no other task runs before it is done */
static void shootdown(uspace_t* us) {
    tlb_space_changed(&us->tag);                        /* (the cores that ran it before: when they load it again) */
    if (is_current(us)) reload_cr3();                   /* (this core too: a fault reclaiming runs on the app's tables) */
    uintptr_t fl;
    __asm__ volatile("pushf; pop %0" : "=r"(fl));
    int may_yield = cpu_id() == 0 && (fl & 0x200) && !g_still;      /* (mmap / munmap also run on other cores) */
    while (smp_tlb_shootdown((uintptr_t)us->pml4, 200) != 0)
        if (may_yield) task_yield();
}

/* the pages of [s, e) back to the system, their entries cleared - a piece
 * at a time: the lock is not held while the other cores forget them. The
 * range is a closed one meanwhile (vma_close): nothing faults pages back in,
 * and no other thread's mmap gets these addresses. (They were free from the
 * start: a thread that got them had the old pages, then lost what it had
 * written to them. A program that maps and unmaps all the time from several
 * threads, as Ladybird does with mlibc's malloc, crashed at its start.) */
#define REL_BATCH 256
static void vm_release(uspace_t* us, uint64_t s, uint64_t e) {
    void* pg[REL_BATCH];
    for (uint64_t a = s; a < e; ) {
        int n = 0, dev = 0;
        uintptr_t f = rw_write_lock_irq(&us->vm_lock);
        int cur = is_current(us);
        while (a < e && n + dev < REL_BATCH) {
            uint64_t next = a + 4096;
            uint64_t* pte = vm_pte(us, a, 0, &next);
            if (pte && (*pte & P_DEV)) {
                *pte = 0;                                    /* (a device page: only out of the tables) */
                if (cur) invlpg(a);
                dev++;
            } else if (pte && (*pte & (P_PRESENT | P_KEPT))) {
                pg[n++] = (void*)(uintptr_t)(*pte & ADDR_MASK);
                us->vm_pages--;
                if(us->vm_budget){us->vm_charged-=4096;umem_vm_uncharge(us->vm_budget,4096);}
                *pte = 0;
                if (cur) invlpg(a);
            } else if (pte && (*pte & P_ZSW)) {
                uint32_t idx = zsw_idx(*pte);
                zent_t* z = zswap_ent(idx);
                if (z && z->state == ZS_PENDING) {
                    pg[n++] = (void*)z->frame;               /* (the compressor lets it go) */
                    z->state = ZS_CANCELLED;
                } else if (z && z->state != ZS_FREE && z->state != ZS_CANCELLED) {
                    zswap_release(idx);                       /* (in RAM, on the disk, or in between) */
                    us->vm_zpages--;
                }
                if(us->vm_budget){us->vm_charged-=4096;umem_vm_uncharge(us->vm_budget,4096);}
                *pte = 0;
            }
            a = next;
        }
        rw_write_unlock_irq(&us->vm_lock, f);
        if (!n && !dev) continue;
        shootdown(us);
        for (int k = 0; k < n; k++) upage_free(pg[k]);
    }
}

/* a closed range's pages, then its addresses, back */
static void vm_release_free(uspace_t* us, uint64_t s, uint64_t e) {
    vm_release(us, s, e);
    uintptr_t f = rw_write_lock_irq(&us->vm_lock);
    vma_cut(us, s, e);
    rw_write_unlock_irq(&us->vm_lock, f);
}

/* [s, e) a range without any access, whatever was there: its addresses stay
 * taken until vm_release is through and vma_cut gives them back. 0, or -1
 * with nothing changed */
static int vma_close(uspace_t* us, uint64_t s, uint64_t e) {
    if (vma_grow(us, 2) || vma_cut(us, s, e)) return -1;
    return vma_put(us, s, e, 0);                            /* (no quota: it is on its way out) */
}

int uvm_limit(uspace_t* us, umem_t* budget, uint64_t bytes, int ranges) {
    if (!us || !budget || !bytes || ranges<=0 || us->nvma>ranges) return -1;
    uintptr_t f=rw_write_lock_irq(&us->vm_lock);
    /* The loader populates code, argv and API pages before restrictions attach.
     * Charge them once too, including compressed pages. Otherwise both the
     * initial quota and a later munmap's accounting would be incorrect. */
    uint64_t committed=(us->vm_pages+us->vm_zpages)*4096u;
    uint64_t mapped=vma_open(us,0,~0ull);
    int bad=us->vm_budget || committed>0xffffffffu || mapped>bytes ||
            us->nvma>ranges || !umem_vm_charge(budget,(uint32_t)committed);
    if(!bad){
        us->vm_budget=budget;us->vm_charged=(uint32_t)committed;
        us->vm_limit=bytes;us->vma_limit=ranges;
    }
    rw_write_unlock_irq(&us->vm_lock,f);
    return bad?-1:0;
}

uintptr_t uvm_map(uspace_t* us, umem_t* m, uintptr_t addr, uint64_t len, int prot, int flags) {
    (void)m;
    if (!us || !len || len > UVM_SIZE) return 0;
    len = (len + 4095) & ~4095ull;
    prot &= UVM_READ | UVM_WRITE | UVM_EXEC;
    uint64_t a = 0;
    if (flags & UVM_FIXED) {
        if (!(addr & 4095) && in_region(addr, len)) {
            uintptr_t f = rw_write_lock_irq(&us->vm_lock);
            int ok = !vm_over(us, addr, addr + len, prot) && vma_close(us, addr, addr + len) == 0;
            rw_write_unlock_irq(&us->vm_lock, f);
            if (ok) {
                vm_release(us, addr, addr + len);          /* (what was there is gone: fresh pages) */
                a = addr;
            }
        }
        if (a) {
            uintptr_t f = rw_write_lock_irq(&us->vm_lock);
            if (vma_cut(us, a, a + len) || vma_add(us, a, a + len, prot)) a = 0;
            rw_write_unlock_irq(&us->vm_lock, f);
        }
        return (uintptr_t)a;
    }
    uintptr_t f = rw_write_lock_irq(&us->vm_lock);
    a = vm_find(us, len, addr);
    if (a && vma_add(us, a, a + len, prot)) a = 0;
    rw_write_unlock_irq(&us->vm_lock, f);
    return (uintptr_t)a;
}

int uvm_unmap(uspace_t* us, umem_t* m, uintptr_t addr, uint64_t len) {
    (void)m;
    if (!us || (addr & 4095) || !len) return -1;
    len = (len + 4095) & ~4095ull;
    if (!in_region(addr, len)) return -1;
    uintptr_t f = rw_write_lock_irq(&us->vm_lock);
    int rc = vma_close(us, addr, addr + len);
    rw_write_unlock_irq(&us->vm_lock, f);
    if (rc == 0) vm_release_free(us, addr, addr + len);
    return rc;
}

int uvm_protect(uspace_t* us, uintptr_t addr, uint64_t len, int prot) {
    if (!us || (addr & 4095) || !len) return -1;
    len = (len + 4095) & ~4095ull;
    prot &= UVM_READ | UVM_WRITE | UVM_EXEC;
    if (!in_region(addr, len)) return -1;
    uintptr_t f = rw_write_lock_irq(&us->vm_lock);
    int rc = -1;
    int dev = 0;
    for (uint64_t a = addr; a < addr + len && !dev; ) {
        int i = vma_at(us, a);
        if (i < 0) break;
        dev = (us->vma[i].prot & UVM_DEV) != 0;
        a = us->vma[i].end;
    }
    if (!dev && vma_covers(us, addr, addr + len, 0) && !vm_over(us, addr, addr + len, prot) &&
        vma_cut(us, addr, addr + len) == 0 && vma_add(us, addr, addr + len, prot) == 0) {
        int cur = is_current(us);
        for (uint64_t a = addr; a < addr + len; ) {
            uint64_t next = a + 4096;
            uint64_t* pte = vm_pte(us, a, 0, &next);
            if (pte && (*pte & (P_PRESENT | P_KEPT))) {
                *pte = (*pte & ADDR_MASK) | pte_bits(prot, *pte & P_COW);
                if (cur) invlpg(a);
            }
            a = next;
        }
        rc = 0;
    }
    rw_write_unlock_irq(&us->vm_lock, f);
    if (rc == 0) shootdown(us);                         /* (less allowed: no core may keep the old rights) */
    return rc;
}

int uvm_owns(uspace_t* us, const void* p, uint64_t n) {
    uint64_t a = (uint64_t)(uintptr_t)p;
    if (!us || !n) n = 1;
    if (!us || !in_region(a, n)) return 0;
    uintptr_t f = rw_read_lock_irq(&us->vm_lock);
    int ok = vma_covers(us, a, a + n, UVM_READ) || vma_covers(us, a, a + n, UVM_WRITE);
    rw_read_unlock_irq(&us->vm_lock, f);
    return ok;
}

int uvm_ranges(uspace_t* us, int i, uvm_range_t* out, int max) {
    int n = 0;
    uintptr_t f = rw_read_lock_irq(&us->vm_lock);
    for (; i < us->nvma && n < max; i++, n++) out[n] = (uvm_range_t){ us->vma[i].start, us->vma[i].end, us->vma[i].prot };
    rw_read_unlock_irq(&us->vm_lock, f);
    return n;
}

int uvm_owns_str(uspace_t* us, const char* s) {
    uint64_t a = (uint64_t)(uintptr_t)s;
    if (!us || !in_region(a, 1)) return 0;
    for (;;) {
        /* the page must be readable; reading it may fault it in (uvm_fault),
         * so the lock is not held then */
        if (!uvm_owns(us, (const void*)(uintptr_t)a, 1)) return 0;
        uint64_t end = (a | 4095) + 1;
        for (; a < end; a++) if (!*(const volatile char*)(uintptr_t)a) return 1;
        if (a - (uint64_t)(uintptr_t)s > (1u << 20)) return 0;       /* (a string, not a megabyte) */
    }
}

int uvm_fault(uspace_t* us, umem_t* m, uintptr_t addr, uint32_t err, uint32_t* on_disk) {
    if (!us || !m || !in_region(addr, 1)) return 0;
    void *moved = NULL, *from = NULL;                  /* (its copy, still read-only; the page it had) */
    uintptr_t f = rw_write_lock_irq(&us->vm_lock);
    int ok = 0, i = vma_at(us, addr);
    int prot = i >= 0 ? us->vma[i].prot : 0;
    if ((err & 0x10) && !(prot & UVM_EXEC) && paging_nx()) prot = 0;   /* code run from data: refused */
    /* (UVM_DEV alone: a mapping without any access - refused, or it would fault here for ever) */
    if ((prot & (UVM_READ | UVM_WRITE | UVM_EXEC)) && (!(err & 2) || (prot & UVM_WRITE))) {
        uint64_t* pte = vm_pte(us, addr & ~4095ull, 1, NULL);
        if (!pte && on_disk) ok = 3;                       /* (no memory for its page table: make some) */
        if (pte && (*pte & P_PRESENT) && (err & 2) && (*pte & P_COW)) {
            /* a page a fork shares, written: its own copy now - or, the last
             * process holding it, simply its own */
            void* old = (void*)(uintptr_t)(*pte & ADDR_MASK);
            if (us->forking) {
                ok = 1;                                     /* (the access is tried again until then) */
            } else if (upage_refs(old) <= 1) {
                *pte = (uint64_t)(uintptr_t)old | prot_bits(prot);
                ok = 1;
            } else {
                void* pg = upage_alloc();
                if (pg) {
                    memcpy(pg, old, 4096);
                    *pte = (uint64_t)(uintptr_t)pg | pte_bits(prot, P_COW);
                    /* another frame: a core that still has the tables loaded
                     * (one that ran it and waits for work since, kernel/task.c)
                     * may still have the old one - it forgets it before it
                     * runs the app again (tlb_load: another generation). One
                     * that runs a thread of it now is asked to, below: the
                     * copy stays read-only till then (a second reference: to
                     * another thread's fault it is shared) */
                    tlb_space_changed(&us->tag);
                    if (smp_space_running((uintptr_t)us->pml4) && upage_ref(pg) == 0) {
                        moved = pg;
                        from = old;
                    } else {
                        *pte = (uint64_t)(uintptr_t)pg | prot_bits(prot);
                        upage_free(old);                    /* (one reference less) */
                    }
                    ok = 1;
                } else if (on_disk) ok = 3;
            }
            invlpg(addr);
        } else if (pte && (*pte & P_PRESENT)) {
            invlpg(addr);                                  /* another thread put it there first */
            ok = 1;
        } else if (pte && (*pte & P_ZSW)) {
            /* compressed (kernel/zswap.c): back in - or, still being compressed, simply put back */
            uint32_t idx = zsw_idx(*pte);
            zent_t* z = zswap_ent(idx);
            if (z && z->state == ZS_PENDING) {
                *pte = (uint64_t)z->frame | prot_bits(prot);
                z->state = ZS_CANCELLED;
                us->vm_pages++;
                ok = 1;
            } else if (z && z->state != ZS_FREE && z->state != ZS_CANCELLED) {
                void* pg = upage_alloc();
                int r = pg ? zswap_take(idx, (uint8_t*)pg) : -1;
                if (r == 0) {
                    *pte = (uint64_t)(uintptr_t)pg | prot_bits(prot);
                    us->vm_pages++;
                    us->vm_zpages--;
                    ok = 1;
                } else {
                    if (pg) upage_free(pg);
                    if (r == 2 && on_disk) { *on_disk = idx; ok = 2; }    /* (on the disk: read it in first) */
                    else if (!pg && on_disk) ok = 3;                       /* (no memory: make some first) */
                }
            }
        } else if (pte && !(*pte & P_KEPT) && !(prot & UVM_DEV)) {
            int charged=umem_vm_charge(us->vm_budget,4096);
            void* pg = charged ? upage_alloc() : NULL;
            if(!charged)ok=4; /* hard quota: reclaiming cannot increase permission */
            if (pg) {
                if(us->vm_budget)us->vm_charged+=4096;
                memset(pg, 0, 4096);
                *pte = (uint64_t)(uintptr_t)pg | prot_bits(prot);
                us->vm_pages++;
                ok = 1;
            } else if(charged) {
                umem_vm_uncharge(us->vm_budget,4096);
                if(on_disk)ok=3;
            }
        }
    }
    rw_write_unlock_irq(&us->vm_lock, f);
    if (moved) {
        /* nobody writes to the copy before every thread sees it: one on
         * another core went on reading the old page, and missed what the
         * others wrote since - a lock taken twice, a list cut in half */
        if (err & UVM_NOWAIT) smp_tlb_tell((uintptr_t)us->pml4);
        else while (smp_tlb_shootdown((uintptr_t)us->pml4, 200) != 0) { }
        f = rw_write_lock_irq(&us->vm_lock);
        i = vma_at(us, addr);
        uint64_t* pte = vm_pte(us, addr & ~4095ull, 0, NULL);
        int still = i >= 0 && (us->vma[i].prot & UVM_WRITE) && pte && (*pte & P_PRESENT) && (*pte & P_COW) &&
                    (*pte & ADDR_MASK) == (uint64_t)(uintptr_t)moved;
        if (still && upage_refs(moved) == 2) *pte = (uint64_t)(uintptr_t)moved | prot_bits(us->vma[i].prot);
        rw_write_unlock_irq(&us->vm_lock, f);
        invlpg(addr);
        upage_free(moved);
        upage_free(from);
    }
    return ok;
}

uint64_t uvm_resident(uspace_t* us) { return us ? us->vm_pages * 4096 : 0; }

/* (no access at all: there, but the kernel's only - as a page fault says) */
static uint64_t frame_bits(int prot) {
    return P_PRESENT | P_DEV | ((prot & (UVM_READ | UVM_WRITE)) ? P_USER : 0) | ((prot & UVM_WRITE) ? P_WRITE : 0) | paging_nx();
}

uintptr_t uvm_map_frames(uspace_t* us, const uint64_t* frames, uint32_t n, int prot, int wc) {
    return uvm_map_frames_at(us, 0, frames, n, prot, wc);
}

uintptr_t uvm_map_frames_at(uspace_t* us, uintptr_t at, const uint64_t* frames, uint32_t n, int prot, int wc) {
    return n ? uvm_map_frames_past(us, at, frames, n, 0, prot, wc) : 0;
}

uintptr_t uvm_map_frames_past(uspace_t* us, uintptr_t at, const uint64_t* frames, uint32_t n, uint32_t past, int prot, int wc) {
    if (!us || !(n | past) || n > (1u << 20) || (at & 4095)) return 0;
    uint64_t len = (uint64_t)n * 4096u, all = len + (uint64_t)past * 4096u;
    if (all > UVM_SIZE || (at && !in_region(at, all))) return 0;
    prot = (prot & (UVM_READ | UVM_WRITE)) | UVM_DEV;
    uint64_t bits = frame_bits(prot) | (wc == UVM_UNCACHED ? 0x18ull : wc ? paging_user_wc_bits() : 0);     /* (0x18: PCD | PWT) */
    uintptr_t f = rw_write_lock_irq(&us->vm_lock);
    uint64_t a = at ? (vma_overlaps(us, at, at + all) ? 0 : at) : vm_find(us, all, 0);
    if (a && n && vma_add(us, a, a + len, prot)) a = 0;
    if (a && past && vma_add(us, a + len, a + all, UVM_DEV)) { vma_cut(us, a, a + all); a = 0; }
    uint32_t i = 0;
    for (; a && i < n; i++) {
        uint64_t* pte = vm_pte(us, a + (uint64_t)i * 4096u, 1, NULL);
        if (!pte) break;
        *pte = (frames[i] & ADDR_MASK) | bits;
    }
    if (a && i < n) {                                     /* (no memory for a page table: undone) */
        for (uint32_t k = 0; k < i; k++) { uint64_t* pte = vm_pte(us, a + (uint64_t)k * 4096u, 0, NULL); if (pte) *pte = 0; }
        vma_cut(us, a, a + all);
        a = 0;
    } else i = 0;
    rw_write_unlock_irq(&us->vm_lock, f);
    if (i) shootdown(us);                                 /* (another thread may have looked there meanwhile) */
    return (uintptr_t)a;
}

int uvm_fill_frames(uspace_t* us, uintptr_t addr, const uint64_t* frames, uint32_t n, int prot) {
    uint64_t len = (uint64_t)n * 4096u;
    if (!us || !n || (addr & 4095) || !in_region(addr, len)) return -1;
    prot = (prot & (UVM_READ | UVM_WRITE)) | UVM_DEV;
    uintptr_t f = rw_write_lock_irq(&us->vm_lock);
    int ok = vma_covers(us, addr, addr + len, UVM_DEV) && vma_grow(us, 3) == 0;
    for (uint32_t i = 0; ok && i < n; i++) {               /* (every table first: nothing to undo after) */
        const uint64_t* pte = vm_pte(us, addr + (uint64_t)i * 4096u, 1, NULL);
        ok = pte && !*pte;
    }
    if (ok) {
        ok = vma_cut(us, addr, addr + len) == 0;
        if (ok && vma_add(us, addr, addr + len, prot)) { vma_put(us, addr, addr + len, UVM_DEV); ok = 0; }
    }
    for (uint32_t i = 0; ok && i < n; i++) *vm_pte(us, addr + (uint64_t)i * 4096u, 0, NULL) = (frames[i] & ADDR_MASK) | frame_bits(prot);
    rw_write_unlock_irq(&us->vm_lock, f);
    return ok ? 0 : -1;
}

int uvm_share_pages(uspace_t* us, uintptr_t va, void* const* pages, uint32_t n) {
    if (!us || !n || (va & 4095) || !in_region(va, (uint64_t)n * 4096u) || us->vm_budget) return -1;
    uintptr_t f = rw_write_lock_irq(&us->vm_lock);
    int i = vma_at(us, va), rc = 0;
    if (i < 0 || us->vma[i].end < va + (uint64_t)n * 4096u || (us->vma[i].prot & UVM_DEV)) rc = -1;
    for (uint32_t k = 0; !rc && k < n; k++) {
        if (!pages[k]) continue;
        uint64_t* pte = vm_pte(us, va + (uint64_t)k * 4096u, 1, NULL);
        if (!pte) { rc = k ? -2 : -1; break; }
        if (*pte) continue;                               /* (taken: left as it is) */
        if (upage_ref(pages[k]) != 0) { rc = k ? -2 : -1; break; }
        *pte = (uint64_t)(uintptr_t)pages[k] | pte_bits(us->vma[i].prot, P_COW);
        us->vm_pages++;
    }
    rw_write_unlock_irq(&us->vm_lock, f);
    return rc;
}

/* the next pages from *a on that still show their own of frames[] (addr's: the
 * first): where they start, and *a where they end; 0: none before end. The
 * app may have unmapped some, or put something else there. vm_lock held */
static uint64_t own_run(uspace_t* us, uint64_t addr, const uint64_t* frames, uint64_t* a, uint64_t end) {
    uint64_t from = 0, next;
    for (; *a < end; *a = next) {
        next = *a + 4096;
        uint64_t* pte = vm_pte(us, *a, 0, &next);
        int is = pte && (*pte & P_DEV) && (*pte & ADDR_MASK) == (frames[(*a - addr) >> 12] & ADDR_MASK);
        if (is && !from) from = *a;
        if (!is && from) break;
    }
    if (*a > end) *a = end;
    return from;
}

int uvm_forget_frames(uspace_t* us, uintptr_t addr, const uint64_t* frames, uint32_t n) {
    if (!us || !n || (addr & 4095) || !in_region(addr, (uint64_t)n * 4096u)) return -1;
    uint64_t end = addr + (uint64_t)n * 4096u;
    for (uint64_t a = addr; a < end; ) {
        uintptr_t f = rw_write_lock_irq(&us->vm_lock);
        uint64_t from = own_run(us, addr, frames, &a, end);
        int rc = from ? vma_close(us, from, a) : 0;
        rw_write_unlock_irq(&us->vm_lock, f);
        if (rc) return -1;
        if (from) vm_release_free(us, from, a);
    }
    return 0;
}

int uvm_protect_frames(uspace_t* us, uintptr_t addr, const uint64_t* frames, uint32_t n, int prot) {
    uint64_t end = addr + (uint64_t)n * 4096u;
    if (!us || !n || (addr & 4095) || !in_region(addr, end - addr)) return -1;
    prot = (prot & (UVM_READ | UVM_WRITE)) | UVM_DEV;
    uintptr_t f = rw_write_lock_irq(&us->vm_lock);
    int rc = vm_over(us, addr, end, prot) ? -1 : 0, some = 0;
    for (uint64_t a = addr, from; !rc && a < end && (from = own_run(us, addr, frames, &a, end)) != 0; ) {
        if (vma_room(us, 2) || vma_cut(us, from, a)) { rc = -1; break; }     /* (room first: nothing fails half way) */
        vma_put(us, from, a, prot);
        for (uint64_t v = from; v < a; v += 4096) {
            uint64_t* pte = vm_pte(us, v, 0, NULL);
            *pte = (*pte & (ADDR_MASK | P_DIRTY | 0x18ull)) | frame_bits(prot);
        }
        some = 1;
    }
    rw_write_unlock_irq(&us->vm_lock, f);
    if (some) shootdown(us);
    return some ? rc : -1;
}

int uvm_prot_at(uspace_t* us, uintptr_t addr) {
    uintptr_t f = rw_read_lock_irq(&us->vm_lock);
    int i = vma_at(us, addr), prot = i >= 0 ? us->vma[i].prot : -1;
    rw_read_unlock_irq(&us->vm_lock, f);
    return prot;
}

void uvm_written_frames(uspace_t* us, uintptr_t addr, uint32_t n, uint8_t* out) {
    if (!us || (addr & 4095) || !in_region(addr, (uint64_t)n * 4096u)) return;
    uintptr_t f = rw_read_lock_irq(&us->vm_lock);
    for (uint32_t k = 0; k < n; k++) {
        const uint64_t* pte = vm_pte(us, addr + (uint64_t)k * 4096u, 0, NULL);
        if (pte && (*pte & (P_PRESENT | P_DEV | P_DIRTY)) == (P_PRESENT | P_DEV | P_DIRTY)) out[k] = 1;
    }
    rw_read_unlock_irq(&us->vm_lock, f);
}

/* the page table entry for va in us's own tables (any part of it), or 0 */
static uint64_t walk(uspace_t* us, uint64_t va) {
    const uint64_t* t = us->pml4;
    for (int shift = 39; shift >= 12; shift -= 9) {
        uint64_t e = t[(va >> shift) & 511];
        if (!(e & P_PRESENT)) return 0;
        if (shift == 12 || (shift < 39 && (e & P_LARGE))) return e;
        t = (const uint64_t*)(uintptr_t)(e & ADDR_MASK);
    }
    return 0;
}

/* n bytes of us's memory at va into out, through its page tables, from
 * another task (prof): only pages that are there - nothing is faulted in;
 * 0, or -1 */
uint64_t uvm_phys(uspace_t* us, uintptr_t va) {
    if (!us) return 0;
    uintptr_t f = rw_write_lock_irq(&us->vm_lock);
    us->fixed = 1;                       /* (before the address is known: page_out, page_move) */
    rw_write_unlock_irq(&us->vm_lock, f);
    f = rw_read_lock_irq(&us->vm_lock);
    uint64_t e = walk(us, va);
    rw_read_unlock_irq(&us->vm_lock, f);
    if (!(e & P_PRESENT) || !(e & P_USER)) return 0;
    uint64_t page = (e & P_LARGE) ? 0x200000ull : 4096ull;
    return ((e & ADDR_MASK) & ~(page - 1)) + ((uint64_t)va & (page - 1));
}

int uvm_peek(uspace_t* us, uintptr_t va, void* out, uint32_t n) {
    if (!us) return -1;
    uint8_t* o = (uint8_t*)out;
    while (n) {
        uint64_t e = walk(us, va);
        if (!(e & P_PRESENT) || !(e & P_USER)) return -1;            /* (the app's own memory only) */
        uint64_t page = (e & P_LARGE) ? 0x200000ull : 4096ull;      /* (a 2 MiB page: the identity map's) */
        uint64_t base = (e & ADDR_MASK) & ~(page - 1);
        uint64_t in = (uint64_t)va & (page - 1);
        uint32_t k = (uint32_t)(page - in < n ? page - in : n);
        memcpy(o, (const void*)(uintptr_t)(base + in), k);
        o += k; va += k; n -= k;
    }
    return 0;
}

/* A system call on another core, interrupts off, may not fault: these
 * reach an app's mapped region only through its tables, under vm_lock (what
 * unmapping and compressing change them under), pages present now or not
 * at all - and a page taken out is not reused before every core forgot it
 * (shootdown: this one answers only after the call). 0, or -1: not all
 * there (or not writable): the boot core does the call */
static int vm_span(uspace_t* us, uintptr_t va, uint32_t n, int write, uint8_t* io, int out) {
    uint64_t need = P_PRESENT | P_USER | (write ? P_WRITE : 0);
    while (n) {
        uint64_t e = walk(us, va);
        if ((e & need) != need || (e & P_LARGE)) return -1;
        uint64_t base = e & ADDR_MASK;
        uint32_t in = (uint32_t)(va & 4095u), k = 4096u - in < n ? 4096u - in : n;
        uint8_t* ph = (uint8_t*)(uintptr_t)(base + in);
        if (io) { if (out) copy_few(ph, io, k); else copy_few(io, ph, k); io += k; }
        if (io && out && (e & P_DEV)) {                    /* (a file's page: written, as by the program itself) */
            uint64_t* pte = vm_pte(us, va, 0, NULL);
            if (pte) __sync_fetch_and_or(pte, P_DIRTY);
        }
        va += k; n -= k;
    }
    return 0;
}
int uvm_copy_in_now(uspace_t* us, uintptr_t va, void* dst, uint32_t n, int need_write) {
    if (!us) return -1;
    uintptr_t f = rw_read_lock_irq(&us->vm_lock);
    int rc = vm_span(us, va, n, need_write, (uint8_t*)dst, 0);
    rw_read_unlock_irq(&us->vm_lock, f);
    return rc;
}
int uvm_copy_out_now(uspace_t* us, uintptr_t va, const void* src, uint32_t n) {
    if (!us) return -1;
    uintptr_t f = rw_read_lock_irq(&us->vm_lock);
    int rc = vm_span(us, va, n, 1, (uint8_t*)(uintptr_t)src, 1);
    rw_read_unlock_irq(&us->vm_lock, f);
    return rc;
}
volatile int* uvm_int_now(uspace_t* us, uintptr_t va, int* shared) {
    if (shared) *shared = 0;
    if (!us || (va & 3)) return NULL;
    uintptr_t f = rw_read_lock_irq(&us->vm_lock);
    uint64_t e = walk(us, va);
    volatile int* k = (e & (P_PRESENT | P_USER)) == (P_PRESENT | P_USER) && !(e & P_LARGE)
                    ? (volatile int*)(uintptr_t)((e & ADDR_MASK) + (va & 4095u)) : NULL;
    rw_read_unlock_irq(&us->vm_lock, f);
    if (k && shared) *shared = (e & P_DEV) != 0;
    return k;
}

int uvm_user_writable(uspace_t* us, umem_t* m, uintptr_t a, uint64_t n) {
    if (!us || !n) return 0;
    const uint64_t need = P_PRESENT | P_USER | P_WRITE;
    for (uint64_t pg = a & ~4095ull; pg < (uint64_t)a + n; pg += 4096) {
        uint64_t e = walk(us, pg);
        if ((e & need) != need && in_region(pg, 1)) {
            uvm_fault(us, m, (uintptr_t)pg, 2, NULL);   /* (a mapped page not touched yet) */
            e = walk(us, pg);
        }
        if ((e & need) != need) return 0;
    }
    return 1;
}


/* ── fork: the region shared copy-on-write; writing into another space ── */

int uvm_fork(uspace_t* from, uspace_t* to) {
    if (!from || !to || to->nvma) return -1;
    int rc = 0;
    uintptr_t f = rw_write_lock_irq(&to->vm_lock);        /* (page_move: leaves it alone till the end) */
    to->forking = 1;
    rw_write_unlock_irq(&to->vm_lock, f);
    f = rw_write_lock_irq(&from->vm_lock);
    __atomic_add_fetch(&from->forking, 1, __ATOMIC_SEQ_CST);
    if (vma_room(to, from->nvma)) rc = -1;
    to->vm_first = from->vm_first;
    for (int i = 0; !rc && i < from->nvma; i++) {
        uvma_t v = from->vma[i];
        if (v.prot & UVM_DEV) continue;                  /* (a device's pages - a GPU buffer - stay the parent's) */
        to->vma[to->nvma++] = v;
        for (uint64_t a = v.start; a < v.end; ) {
            uint64_t next = a + 4096;
            uint64_t* pte = vm_pte(from, a, 0, &next);
            if (next > v.end) next = v.end;
            if (!pte || !*pte) { a = next; continue; }
            if (*pte & P_ZSW) {
                /* compressed: both have the entry (each its own copy once it
                 * touches it) - or, only just being compressed, put back. (It
                 * was brought back in for this, a page each time, and the
                 * fork begun again: minutes for a big program, short of
                 * memory as the system was) */
                uint32_t idx = zsw_idx(*pte);
                zent_t* z = zswap_ent(idx);
                if (z && z->state == ZS_PENDING) {
                    *pte = (uint64_t)z->frame | prot_bits(v.prot);
                    z->state = ZS_CANCELLED;
                    from->vm_pages++;
                } else {
                    uint64_t* tpte = vm_pte(to, a, 1, NULL);
                    if (!tpte || zswap_share(idx) != 0) { rc = -1; break; }
                    *tpte = *pte;
                    to->vm_zpages++;
                    a = next;
                    continue;
                }
            }
            if (!(*pte & (P_PRESENT | P_KEPT)) || (*pte & P_DEV)) { a = next; continue; }
            void* frame = (void*)(uintptr_t)(*pte & ADDR_MASK);
            uint64_t* tpte = vm_pte(to, a, 1, NULL);
            if (!tpte || upage_ref(frame) != 0) { rc = -1; break; }
            uint64_t e = (*pte & P_PRESENT) ? ((*pte & ~P_WRITE) | P_COW) : (*pte | P_COW);
            *pte = e;
            *tpte = e & ~P_ACCESSED;
            to->vm_pages++;
            a = next;
        }
    }
    rw_write_unlock_irq(&from->vm_lock, f);
    /* its pages read-only now, on every core. Until then other threads write
     * to the pages both have: a copy made meanwhile (uvm_fault) would be
     * without that. (No task_yield: a thread of its on this core would try
     * its write again and again) */
    tlb_space_changed(&from->tag);
    if (is_current(from)) reload_cr3();
    while (smp_tlb_shootdown((uintptr_t)from->pml4, 200) != 0) { }
    __atomic_sub_fetch(&from->forking, 1, __ATOMIC_SEQ_CST);
    if (rc) {
        vm_release(to, UVM_BASE, UVM_BASE + UVM_SIZE);   /* (the references it took go back) */
        to->nvma = 0;
    }
    to->forking = 0;
    return rc;
}

int uvm_write(uspace_t* us, uintptr_t va, const void* src, uint64_t n) {
    if (!us || !n || !in_region(va, n)) return -1;
    const uint8_t* s = (const uint8_t*)src;
    while (n) {
        uint64_t page = va & ~4095ull, off = va - page;
        uint64_t take = 4096 - off < n ? 4096 - off : n;
        uintptr_t f = rw_write_lock_irq(&us->vm_lock);
        int i = vma_at(us, page);
        uint64_t* pte = i >= 0 && !(us->vma[i].prot & UVM_DEV) ? vm_pte(us, page, 1, NULL) : NULL;
        uint8_t* frame = NULL;
        if (pte && (*pte & P_ZSW)) {
            /* taken away meanwhile (page_out, page_move: a program is loaded a
             * piece at a time, and others run in between): back, as uvm_fault */
            uint32_t idx = zsw_idx(*pte);
            zent_t* z = zswap_ent(idx);
            if (z && z->state == ZS_PENDING) {
                *pte = (uint64_t)z->frame | prot_bits(us->vma[i].prot);
                z->state = ZS_CANCELLED;
                us->vm_pages++;
            } else {
                void* pg = upage_alloc();
                int r = pg ? zswap_take(idx, (uint8_t*)pg) : -1;
                if (r == 0) {
                    *pte = (uint64_t)(uintptr_t)pg | prot_bits(us->vma[i].prot);
                    us->vm_pages++;
                    us->vm_zpages--;
                } else {
                    rw_write_unlock_irq(&us->vm_lock, f);
                    if (pg) upage_free(pg);
                    if (r == 2 && zswap_disk_in(idx) == 0) continue;        /* (it was on the disk) */
                    return -1;
                }
            }
        }
        if (pte && (*pte & (P_PRESENT | P_KEPT)) && !(*pte & P_COW)) frame = (uint8_t*)(uintptr_t)(*pte & ADDR_MASK);
        else if (pte && !*pte) {
            int charged=umem_vm_charge(us->vm_budget,4096);
            frame = charged ? (uint8_t*)upage_alloc() : NULL;
            if (frame) {
                if(us->vm_budget)us->vm_charged+=4096;
                memset(frame, 0, 4096);
                int prot = us->vma[i].prot;
                *pte = (uint64_t)(uintptr_t)frame | (prot & (UVM_READ | UVM_WRITE | UVM_EXEC) ? prot_bits(prot) : P_KEPT);
                us->vm_pages++;
            } else if(charged)umem_vm_uncharge(us->vm_budget,4096);
        }
        if (frame) memcpy(frame + off, s, take);
        rw_write_unlock_irq(&us->vm_lock, f);
        if (!frame) return -1;                           /* (a page in use otherwise: only for fresh spaces) */
        va += take;
        s += take;
        n -= take;
    }
    return 0;
}
/* ── compressing pages away (kernel/zswap.c) ───────────────────────────
 * A batch of pages is taken out of the app's tables (PENDING entries that
 * still hold them), the other cores forget them, each is compressed and
 * its page given back - unless it was touched meanwhile (the fault put it
 * back: the entry was CANCELLED) or does not compress (put back). */

#define OUT_BATCH 64
#define OUT_MAX   3584u                          /* bytes: a page that does not get below this stays */

typedef struct { uint64_t va; uint32_t idx; uintptr_t frame; } outpg_t;

/* a batch's pages compressed at once on the idle cores (kernel/kwork.c):
 * each page its own output buffer, each core its own hash table */
typedef struct {
    const outpg_t* b;
    uint8_t*  out;                               /* OUT_BATCH x OUT_MAX */
    uint16_t* ht;                                /* a core's: 4096 each */
    uint32_t  len[OUT_BATCH];
    uint8_t   zero[OUT_BATCH];
} packjob_t;
static uint8_t*  g_pk_out;
static uint16_t* g_pk_ht;
static int       g_pk_cpus;

static void pack_one(void* arg, int k) {
    packjob_t* j = (packjob_t*)arg;
    int c = cpu_id();
    if (c < 0 || c >= g_pk_cpus) c = 0;          /* (never: one per core) */
    int zero = 0;
    j->len[k] = zswap_pack((const uint8_t*)j->b[k].frame, j->out + (uint32_t)k * OUT_MAX, OUT_MAX, &zero, j->ht + (uint32_t)c * 4096u);
    j->zero[k] = (uint8_t)zero;
}

/* (boot, kernel/zswap.c: before memory runs short) */
void uvm_pack_init(void) {
    int n = cpu_count();
    if (n < 2 || g_pk_out) return;
    g_pk_out = (uint8_t*)kmalloc((size_t)OUT_BATCH * OUT_MAX);
    g_pk_ht = (uint16_t*)kmalloc((size_t)n * 4096u * sizeof(uint16_t));
    if (!g_pk_out || !g_pk_ht) { kfree(g_pk_out); kfree(g_pk_ht); g_pk_out = NULL; g_pk_ht = NULL; return; }
    g_pk_cpus = n;
}

/* one task at a time compresses or moves pages. Between two batches others
 * run - and one of them may need room at once (uvm_make_room) */
static volatile int g_po_busy, g_po_rest;
static void rest(void) {
    if (g_still) return;
    g_po_rest = 1;
    task_yield();
    g_po_rest = 0;
}

static uint32_t page_out(uspace_t* us, int force, uint32_t max, uint8_t* buf, uint16_t* ht) {
    uint32_t done = 0;
    int cleared = 0;
    outpg_t b[OUT_BATCH];
    for (int s = 0; s < UVM_SLOTS && done < max; s++) {
        if (!us->vm_pdpt[s]) continue;
        uint64_t a = UVM_BASE + ((uint64_t)s << 39), end = a + (1ull << 39);
        while (a < end && done < max) {
            int n = 0, full = 0, seen = 0;
            uintptr_t f = rw_write_lock_irq(&us->vm_lock);
            if (us->fixed) { rw_write_unlock_irq(&us->vm_lock, f); return done; }
            while (a < end && n < OUT_BATCH && done + (uint32_t)n < max && seen++ < 1024) {   /* (the lock: not long) */
                uint64_t next = a + 4096;
                uint64_t* pte = vm_pte(us, a, 0, &next);
                if (pte && (*pte & (P_PRESENT | P_USER | P_DEV)) == (P_PRESENT | P_USER) &&
                    (!(*pte & P_COW) || (!us->forking && upage_refs((void*)(uintptr_t)(*pte & ADDR_MASK)) == 1))) {   /* (shared pages stay) */
                    if (!force && (*pte & P_ACCESSED)) {
                        *pte &= ~P_ACCESSED;              /* used lately: its turn comes if it stays unused */
                        cleared = 1;
                    } else {
                        uintptr_t frame = (uintptr_t)(*pte & ADDR_MASK);
                        uint32_t idx = zswap_new(frame);
                        if (!idx) { full = 1; break; }
                        b[n++] = (outpg_t){ a, idx, frame };
                        *pte = zsw_pte(idx);
                        us->vm_pages--;
                    }
                }
                a = next;
            }
            rw_write_unlock_irq(&us->vm_lock, f);
            if (n) shootdown(us);
            /* every page of the batch compressed first - on the idle cores
             * too, where there are some (the pages are out of the tables
             * and no core remembers them: nobody writes them meanwhile) */
            static packjob_t pj;
            int par = g_pk_out && n > 1;
            if (par) {
                pj.b = b;
                pj.out = g_pk_out;
                pj.ht = g_pk_ht;
                kwork_for(pack_one, &pj, n);
            }
            for (int k = 0; k < n; k++) {
                int zero = 0;
                uint32_t len;
                uint8_t* packed = buf;
                if (par) { len = pj.len[k]; zero = pj.zero[k]; packed = g_pk_out + (uint32_t)k * OUT_MAX; }
                else len = zswap_pack((const uint8_t*)b[k].frame, buf, OUT_MAX, &zero, ht);
                uint8_t* data = NULL;
                if (len) {
                    data = (uint8_t*)kmalloc(len);
                    if (data) memcpy(data, packed, len);
                    else len = 0;
                } else if (!zero) {
                    /* does not compress: a copy as it is (4096 bytes) - no smaller, but its
                     * page leaves the chunk, which can go back once all its pages did */
                    data = (uint8_t*)kmalloc(4096);
                    if (data) { memcpy(data, (const void*)b[k].frame, 4096); len = 4096; }
                }
                int keep = zero || data;
                int give = 0;
                /* no heap left for the copy: straight to the swap area, where there is one
                 * (the boot core, interrupts on: the disk may be waited for) */
                uint32_t slot = 0, slen = len ? len : 4096u;
                uintptr_t fl;
                __asm__ volatile("pushf; pop %0" : "=r"(fl));
                if (!keep && cpu_id() == 0 && (fl & 0x200) && !g_still)
                    slot = zswap_disk_put(len ? packed : (const uint8_t*)b[k].frame, slen);
                f = rw_write_lock_irq(&us->vm_lock);
                uint64_t nx;
                uint64_t* pte = vm_pte(us, b[k].va, 0, &nx);
                zent_t* z = zswap_ent(b[k].idx);
                if (z && z->state == ZS_PENDING && pte && *pte == zsw_pte(b[k].idx)) {
                    if (keep) {
                        zswap_store(b[k].idx, data, len);
                        data = NULL;
                        us->vm_zpages++;
                        give = 1;
                        done++;
                    } else if (slot) {
                        zswap_store_disk(b[k].idx, slot, slen);
                        slot = 0;
                        us->vm_zpages++;
                        give = 1;
                        done++;
                    } else {
                        /* no room for it anywhere: it stays */
                        int i = vma_at(us, b[k].va);
                        *pte = (uint64_t)b[k].frame | prot_bits(i >= 0 ? us->vma[i].prot : UVM_READ | UVM_WRITE);
                        us->vm_pages++;
                        zswap_free(b[k].idx);
                    }
                } else {
                    zswap_free(b[k].idx);                 /* (touched, or unmapped: not ours any more) */
                }
                rw_write_unlock_irq(&us->vm_lock, f);
                kfree(data);
                if (slot) zswap_slot_free(slot, slen);          /* (written, but the page was touched meanwhile) */
                if (give) upage_free((void*)b[k].frame);
            }
            if (full) return done;
            uintptr_t fl;
            __asm__ volatile("pushf; pop %0" : "=r"(fl));
            if (cpu_id() == 0 && (fl & 0x200)) rest();            /* (the others run between batches) */
        }
    }
    if (cleared) shootdown(us);                           /* (the next touch sets the accessed bit again) */
    return done;
}

/* us's pages in chunks that are to be emptied (kernel/upage.c), into others.
 * One of its own: taken out of its tables as if to be compressed, but copied -
 * a touch meanwhile puts the page back where it was, as there. One it shares:
 * the same copy for all who do, nobody writes to either (upage_move).
 * How many there were (one touched meanwhile, or with no room elsewhere, stays) */
static uint32_t page_move(uspace_t* us) {
    uint32_t found = 0;
    outpg_t b[OUT_BATCH];
    void* old[OUT_BATCH];
    for (int s = 0; s < UVM_SLOTS; s++) {
        if (!us->vm_pdpt[s]) continue;
        uint64_t a = UVM_BASE + ((uint64_t)s << 39), end = a + (1ull << 39);
        while (a < end) {
            int n = 0, nold = 0, full = 0, seen = 0;
            uintptr_t f = rw_write_lock_irq(&us->vm_lock);
            /* (a fork begun: other cores may still write to what is shared since) */
            if (us->forking || us->fixed) { rw_write_unlock_irq(&us->vm_lock, f); return found; }
            while (a < end && n < OUT_BATCH && nold < OUT_BATCH && seen++ < 1024) {
                uint64_t next = a + 4096;
                uint64_t* pte = vm_pte(us, a, 0, &next);
                if (pte && (*pte & (P_PRESENT | P_USER | P_DEV)) == (P_PRESENT | P_USER)) {
                    uintptr_t frame = (uintptr_t)(*pte & ADDR_MASK);
                    void* to = (*pte & (P_COW | P_WRITE)) == P_COW ? upage_move((void*)frame, 0) : NULL;
                    if (to) {
                        *pte = (*pte & ~ADDR_MASK) | (uint64_t)(uintptr_t)to;
                        old[nold++] = (void*)frame;
                    } else if (upage_draining((void*)frame)) {
                        uint32_t idx = zswap_new(frame);
                        if (!idx) { full = 1; break; }
                        b[n++] = (outpg_t){ a, idx, frame };
                        *pte = zsw_pte(idx);
                        us->vm_pages--;
                    }
                } else if (pte && (*pte & (P_PRESENT | P_KEPT | P_DEV)) == P_KEPT) {
                    /* (no access to it now, PROT_NONE: nobody has it in use) */
                    void* frame = (void*)(uintptr_t)(*pte & ADDR_MASK);
                    void* to = (*pte & P_COW) ? upage_move(frame, 0) : NULL;
                    if (!to && upage_draining(frame) && (to = upage_alloc_beside()) != NULL) memcpy(to, frame, 4096);
                    if (to) {
                        *pte = (*pte & ~ADDR_MASK) | (uint64_t)(uintptr_t)to;
                        old[nold++] = frame;
                    }
                }
                a = next;
            }
            rw_write_unlock_irq(&us->vm_lock, f);
            found += (uint32_t)(n + nold);
            if (n || nold) shootdown(us);
            for (int k = 0; k < nold; k++) upage_free(old[k]);
            for (int k = 0; k < n; k++) {
                void* to = upage_alloc_beside();
                if (to) memcpy(to, (const void*)b[k].frame, 4096);
                void* gone = to;                              /* (not used, unless the page moves) */
                f = rw_write_lock_irq(&us->vm_lock);
                uint64_t nx;
                uint64_t* pte = vm_pte(us, b[k].va, 0, &nx);
                zent_t* z = zswap_ent(b[k].idx);
                if (z && z->state == ZS_PENDING && pte && *pte == zsw_pte(b[k].idx)) {
                    int i = vma_at(us, b[k].va);
                    *pte = (to ? (uint64_t)(uintptr_t)to : (uint64_t)b[k].frame) | prot_bits(i >= 0 ? us->vma[i].prot : UVM_READ | UVM_WRITE);
                    us->vm_pages++;
                    if (to) gone = (void*)b[k].frame;
                }
                zswap_free(b[k].idx);
                rw_write_unlock_irq(&us->vm_lock, f);
                if (gone) upage_free(gone);
            }
            if (full) return found;
            if (cpu_id() == 0) rest();
        }
    }
    return found;
}

/* its work space: not from the heap - it runs when the heap is short */
static uint8_t      g_po_buf[4096 + 64];
static uint16_t     g_po_ht[4096];

static int spaces(void) {
    int n = 0;
    uintptr_t f = spin_lock_irq(&g_lock);
    for (uspace_t* u = g_all; u; u = u->next) n++;
    spin_unlock_irq(&g_lock, f);
    return n;
}
/* the i-th address space, kept until its zbusy is counted down again; NULL: none */
static uspace_t* space_busy(int i) {
    uintptr_t f = spin_lock_irq(&g_lock);
    uspace_t* u = g_all;
    while (u && i-- > 0) u = u->next;
    if (u) u->zbusy++;
    spin_unlock_irq(&g_lock, f);
    return u;
}

static uint32_t move_all(void) {
    uint32_t found = 0;
    int n = spaces();
    for (int k = 0; k < n; k++) {
        uspace_t* us = space_busy(k);
        if (!us) break;
        found += page_move(us);
        __atomic_sub_fetch(&us->zbusy, 1, __ATOMIC_RELEASE);
        rest();
    }
    app_code_move();
    return found;
}

int uvm_make_room(uint32_t need) {
    static uint32_t none_at, none_for;                    /* (none to be had for that much, just now: not looked for again at once) */
    int busy = g_po_busy, resting = g_po_rest, nown = 0;
    void* own[64];
    if (cpu_id() != 0 || (busy && !resting) || g_still) return 0;
    if (none_for && need >= none_for && timer_ms() - none_at < 200) return 0;
    g_po_busy = 1;
    g_po_rest = 0;
    g_still = 1;
    upage_drain_end();                                   /* (a uvm_compact that rests: no more of it) */
    int cost = upage_drain_for(need, own, 64, &nown);
    if (cost > 0) for (int k = 0; k < 6 && move_all(); k++) { }      /* (again: those touched meanwhile) */
    upage_drain_end();
    while (nown) kfree(own[--nown]);
    none_for = cost < 0 ? need : 0;
    none_at = timer_ms();
    g_still = 0;
    g_po_rest = resting;
    g_po_busy = busy;
    return cost >= 0;
}

uint32_t uvm_compact(void) {
    if (__sync_lock_test_and_set(&g_po_busy, 1)) return 0;
    uint64_t held = upage_held_bytes();
    if (upage_drain()) {
        move_all();
        upage_drain_end();
    }
    __sync_lock_release(&g_po_busy);
    uint64_t now = upage_held_bytes();
    return now < held ? (uint32_t)((held - now) >> 10) : 0;
}

uint32_t uvm_page_out_all(int force, uint32_t max) {
    if (__sync_lock_test_and_set(&g_po_busy, 1)) return 0;      /* (another one is at it: wait for it) */
    uint8_t* buf = g_po_buf;
    uint16_t* ht = g_po_ht;
    static uint32_t rr;                                   /* (a different app first each time) */
    uint32_t done = 0;
    int n = spaces();
    for (int k = 0; k < n && done < max; k++) {
        uspace_t* us = space_busy((int)((rr + (uint32_t)k) % (uint32_t)n));
        if (!us) continue;
        done += page_out(us, force, max - done, buf, ht);
        __atomic_sub_fetch(&us->zbusy, 1, __ATOMIC_RELEASE);
    }
    rr++;
    __sync_lock_release(&g_po_busy);
    return done;
}

uint64_t uvm_compressed(uspace_t* us) { return us ? us->vm_zpages * 4096 : 0; }

#else

/* ── 32-bit: a page directory per app ───────────────────────────────
 * The kernel's directory (kernel/paging.c: 4 GiB in 4 MiB pages, kernel
 * only) copied; each 4 MiB the app has a 2 MiB block in gets a 4 KiB page
 * table of its own - the kernel's addresses there as 4 KiB pages, the
 * app's blocks open to user mode. One core: no other processor keeps
 * translations of it. */
#define P_PRESENT 0x001u
#define P_WRITE   0x002u
#define P_USER    0x004u
#define P_LARGE   0x080u
#define P_GLOBAL  0x100u
#define ADDR_MASK 0xFFFFF000u

struct uspace {
    uint32_t*      pd;
    uint32_t*      pt[1024];            /* NULL: the kernel's 4 MiB page */
    uint8_t        own[256];            /* its 2 MiB blocks */
    struct uspace* next;
    tlb_tag_t      tag;
};

static uspace_t* g_all;

static uint32_t* new_table(void) {
    uint32_t* t = (uint32_t*)kmalloc_aligned(4096, 4096);
    if (t) memset(t, 0, 4096);
    return t;
}

static int owned(const uspace_t* us, uint32_t b) { return us->own[b >> 3] & (1u << (b & 7)); }

static int is_current(const uspace_t* us) {
    uintptr_t cr3;
    __asm__ volatile("mov %%cr3, %0" : "=r"(cr3));
    return (cr3 & ADDR_MASK) == (uintptr_t)us->pd;
}

static void copy_kernel(uspace_t* us) {
    const uint32_t* kpd = (const uint32_t*)paging_kernel_cr3();
    for (int i = 0; i < 1024; i++)
        if (!us->pt[i]) us->pd[i] = kpd[i];
}

uspace_t* uspace_create(void) {
    if (!paging_kernel_cr3()) return NULL;              /* (a processor without 4 MiB pages: no paging) */
    uspace_t* us = (uspace_t*)kzalloc(sizeof(uspace_t));
    if (!us) return NULL;
    us->pd = new_table();
    if (!us->pd) { kfree(us); return NULL; }
    tlb_tag_init(&us->tag);
    uintptr_t f = irq_save();
    copy_kernel(us);
    us->next = g_all;
    g_all = us;
    irq_restore(f);
    return us;
}

void uspace_destroy(uspace_t* us) {
    if (!us) return;
    uintptr_t f = irq_save();
    for (uspace_t** pp = &g_all; *pp; pp = &(*pp)->next)
        if (*pp == us) { *pp = us->next; break; }
    irq_restore(f);
    for (int i = 0; i < 1024; i++) kfree(us->pt[i]);
    kfree(us->pd);
    kfree(us);
}

uintptr_t uspace_cr3(uspace_t* us) { return us ? (uintptr_t)us->pd : 0; }
struct tlb_tag* uspace_tag(uspace_t* us) { return us ? &us->tag : NULL; }

int uspace_map(uspace_t* us, uintptr_t addr, uint32_t size) {
    if (!us || (addr & 0x1FFFFF) || (size & 0x1FFFFF) || (uint64_t)addr + size > 0x100000000ull) return -1;
    int rc = 0;
    uintptr_t f = irq_save();
    for (uint64_t a = addr; a < (uint64_t)addr + size; a += 0x200000) {
        uint32_t b = (uint32_t)(a >> 21), r = b >> 1;
        if (owned(us, b)) continue;
        uint32_t* pt = us->pt[r];
        if (!pt) {
            pt = new_table();
            if (!pt) { rc = -1; break; }
            uint32_t k = us->pd[r], g = k & P_GLOBAL;     /* the kernel's 4 MiB, as 4 KiB pages */
            for (uint32_t j = 0; j < 1024; j++)
                pt[j] = (k & P_PRESENT) ? (((r << 22) + (j << 12)) | P_PRESENT | P_WRITE | g) : 0;
            us->pt[r] = pt;
            us->pd[r] = (uint32_t)(uintptr_t)pt | P_PRESENT | P_WRITE | P_USER;
        }
        uint32_t* e = &pt[(b & 1) * 512];
        for (uint32_t j = 0; j < 512; j++) e[j] = ((uint32_t)a + (j << 12)) | P_PRESENT | P_WRITE | P_USER;
        us->own[b >> 3] |= (uint8_t)(1u << (b & 7));
    }
    if (is_current(us)) tlb_flush_all();       /* (the kernel's global pages there too) */
    irq_restore(f);
    return rc;
}

void uspace_guard(uspace_t* us, uintptr_t addr, uint32_t size, int guard) {
    if (!us) return;
    int cur = is_current(us);
    uintptr_t f = irq_save();
    for (uint64_t a = addr & ~(uintptr_t)4095; a < (uint64_t)addr + size; a += 4096) {
        uint32_t b = (uint32_t)(a >> 21);
        if (b >= 2048 || !owned(us, b)) continue;
        uint32_t* e = &us->pt[b >> 1][(a >> 12) & 1023];
        if (guard) *e &= ~P_PRESENT;
        else *e |= P_PRESENT;
        if (cur) __asm__ volatile("invlpg (%0)" :: "r"((uintptr_t)a) : "memory");
    }
    irq_restore(f);
}

void uspace_kernel_changed(void) {
    uintptr_t f = irq_save();
    for (uspace_t* us = g_all; us; us = us->next) copy_kernel(us);
    irq_restore(f);
}

static volatile uint32_t g_stale;

/* a translation the TLB kept from before the block was the app's (the
 * kernel's global 4 MiB page): forgotten, tried again */
int uspace_fault_is_stale(uintptr_t addr, uint32_t err) {
    if (!(err & 4)) return 0;
    uint32_t need = P_PRESENT | P_USER | ((err & 2) ? P_WRITE : 0);
    uintptr_t cr3;
    __asm__ volatile("mov %%cr3, %0" : "=r"(cr3));
    uint32_t pde = ((const uint32_t*)(cr3 & ADDR_MASK))[addr >> 22];
    if ((pde & need) != need) return 0;
    if (!(pde & P_LARGE)) {
        uint32_t pte = ((const uint32_t*)(uintptr_t)(pde & ADDR_MASK))[(addr >> 12) & 1023];
        if ((pte & need) != need) return 0;
    }
    __asm__ volatile("invlpg (%0)" :: "r"(addr) : "memory");
    g_stale++;
    return 1;
}

uint32_t uspace_stale_faults(void) { return g_stale; }
/* (no mmap region: kernel/app.c maps app memory directly) */
int       uvm_owns(uspace_t* us, const void* p, uint64_t n) { (void)us; (void)p; (void)n; return 0; }
int       uvm_peek(uspace_t* us, uintptr_t va, void* out, uint32_t n) { (void)us; memcpy(out, (const void*)va, n); return 0; }
int       uvm_owns_str(uspace_t* us, const char* s) { (void)us; (void)s; return 0; }
int       uvm_fault(uspace_t* us, umem_t* m, uintptr_t addr, uint32_t err, uint32_t* on_disk) { (void)us; (void)m; (void)addr; (void)err; (void)on_disk; return 0; }
uint64_t  uvm_resident(uspace_t* us) { (void)us; return 0; }
void      uvm_as_limit(uspace_t* us, uint64_t bytes) { (void)us; (void)bytes; }
uintptr_t uvm_map_frames(uspace_t* us, const uint64_t* frames, uint32_t n, int prot, int wc) { (void)us; (void)frames; (void)n; (void)prot; (void)wc; return 0; }
uintptr_t uvm_map_frames_at(uspace_t* us, uintptr_t at, const uint64_t* frames, uint32_t n, int prot, int wc) { (void)us; (void)at; (void)frames; (void)n; (void)prot; (void)wc; return 0; }
uintptr_t uvm_map_frames_past(uspace_t* us, uintptr_t at, const uint64_t* frames, uint32_t n, uint32_t past, int prot, int wc) { (void)us; (void)at; (void)frames; (void)n; (void)past; (void)prot; (void)wc; return 0; }
int       uvm_fill_frames(uspace_t* us, uintptr_t addr, const uint64_t* frames, uint32_t n, int prot) { (void)us; (void)addr; (void)frames; (void)n; (void)prot; return -1; }
int       uvm_prot_at(uspace_t* us, uintptr_t addr) { (void)us; (void)addr; return -1; }
int       uvm_protect_frames(uspace_t* us, uintptr_t addr, const uint64_t* frames, uint32_t n, int prot) { (void)us; (void)addr; (void)frames; (void)n; (void)prot; return -1; }
void      uvm_written_frames(uspace_t* us, uintptr_t addr, uint32_t n, uint8_t* out) { (void)us; (void)addr; (void)n; (void)out; }
int uvm_share_pages(uspace_t* us, uintptr_t va, void* const* pages, uint32_t n) { (void)us; (void)va; (void)pages; (void)n; return -1; }
int       uvm_forget_frames(uspace_t* us, uintptr_t addr, const uint64_t* frames, uint32_t n) { (void)us; (void)addr; (void)frames; (void)n; return -1; }
uint32_t  uvm_page_out_all(int force, uint32_t max) { (void)force; (void)max; return 0; }
uint32_t  uvm_compact(void) { return 0; }
int       uvm_make_room(uint32_t need) { (void)need; return 0; }
void      uvm_pack_init(void) {}
uint64_t  uvm_compressed(uspace_t* us) { (void)us; return 0; }
int       uvm_user_writable(uspace_t* us, umem_t* m, uintptr_t a, uint64_t n) { (void)us; (void)m; (void)a; (void)n; return 1; }
int       uvm_copy_in_now(uspace_t* us, uintptr_t va, void* dst, uint32_t n, int need_write) { (void)us; (void)va; (void)dst; (void)n; (void)need_write; return -1; }
int       uvm_copy_out_now(uspace_t* us, uintptr_t va, const void* src, uint32_t n) { (void)us; (void)va; (void)src; (void)n; return -1; }
volatile int* uvm_int_now(uspace_t* us, uintptr_t va, int* shared) { (void)us; (void)va; (void)shared; return NULL; }
int       uvm_fork(uspace_t* from, uspace_t* to) { (void)from; (void)to; return -1; }
int       uvm_write(uspace_t* us, uintptr_t va, const void* src, uint64_t n) { (void)us; (void)va; (void)src; (void)n; return -1; }

#endif

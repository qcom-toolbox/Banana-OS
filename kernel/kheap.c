/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "kheap.h"
#include "kstring.h"
#include "smp.h"
#include "spinlock.h"

/* Every block (free or used) starts with this header; blocks tile the
 * whole heap in address order, so neighbours are found through prev/next
 * and merging on free is O(1). The header is 16 bytes, keeping payloads
 * 16-byte aligned.
 *
 * Finding a free block: every free block is also in one of the bins of a
 * two-level segregated fit (TLSF) - 25 power-of-two levels of 16 bins each,
 * with bitmaps of the bins that hold something - linked through its own
 * payload (a free block has at least 16 bytes of it: two pointers). A
 * malloc looks in the first bin whose every block is big enough: a couple
 * of bit scans, however many blocks the heap has. (It used to walk the
 * list of all blocks, used ones too, from the start.) */
typedef struct block {
    uint32_t      size;   /* payload bytes (excludes header) */
    uint32_t      used;   /* 0 = free, HEAP_MAGIC = allocated */
    struct block* prev;
    struct block* next;
} __attribute__((aligned(16))) block_t;   /* 16 or 32 bytes: payloads stay 16-aligned */

#define HEAP_MAGIC 0xB16B00B5u
#define HEAP_CACHED 0xCAC4EB10u  /* freed, kept in a core's cache (pc_t): used for the heap */
#define HDR        ((uint32_t)sizeof(block_t))
_Static_assert(sizeof(block_t) == KHEAP_HEADER, "kheap.h");
#define ALIGN      16u
#define MIN_SPLIT  64u   /* don't leave slivers smaller than this */

extern char _kernel_end[];  /* boot/linker.ld */

static block_t* g_head = NULL;

/* ── the bins ── */
#define SL_LOG   4                     /* 16 bins per level */
#define SL_N     (1u << SL_LOG)
#define FL_SHIFT 8                     /* sizes under 256 bytes: level 0, 16-byte steps */
#define FL_N     25                    /* up to 4 GiB */

typedef struct { block_t* next; block_t* prev; } flink_t;     /* in a free block's payload */
#define LINKS(b) ((flink_t*)((uint8_t*)(b) + HDR))

static block_t* g_bin[FL_N][SL_N];
static uint32_t g_flmap, g_slmap[FL_N];

static unsigned log2u(uint32_t v) { return 31u - (unsigned)__builtin_clz(v); }

/* the bin of a block of `size` payload bytes */
static void bin_of(uint32_t size, unsigned* fl, unsigned* sl) {
    if (size < (1u << FL_SHIFT)) { *fl = 0; *sl = size >> (FL_SHIFT - SL_LOG); return; }
    unsigned f = log2u(size);
    *fl = f - (FL_SHIFT - 1);
    *sl = (size >> (f - SL_LOG)) ^ SL_N;
}

static void bin_insert(block_t* b) {
    unsigned fl, sl;
    bin_of(b->size, &fl, &sl);
    flink_t* l = LINKS(b);
    l->prev = NULL;
    l->next = g_bin[fl][sl];
    if (l->next) LINKS(l->next)->prev = b;
    g_bin[fl][sl] = b;
    g_flmap |= 1u << fl;
    g_slmap[fl] |= 1u << sl;
}

static void bin_remove(block_t* b) {
    unsigned fl, sl;
    bin_of(b->size, &fl, &sl);
    flink_t* l = LINKS(b);
    if (l->prev) LINKS(l->prev)->next = l->next;
    else g_bin[fl][sl] = l->next;
    if (l->next) LINKS(l->next)->prev = l->prev;
    if (!g_bin[fl][sl]) {
        g_slmap[fl] &= ~(1u << sl);
        if (!g_slmap[fl]) g_flmap &= ~(1u << fl);
    }
}

/* a free block of at least `need` bytes (removed from its bin), or NULL:
 * the search starts at the bin above need's, whose every block is big enough */
static block_t* bin_take(uint32_t need) {
    uint32_t want = need;
    if (want >= (1u << FL_SHIFT)) {
        uint32_t round = (1u << (log2u(want) - SL_LOG)) - 1;
        if (want + round < want) return NULL;
        want += round;
    }
    unsigned fl, sl;
    bin_of(want, &fl, &sl);
    if (fl >= FL_N) return NULL;
    uint32_t slm = g_slmap[fl] & (~0u << sl);
    if (!slm) {
        uint32_t flm = fl + 1 < 32 ? g_flmap & (~0u << (fl + 1)) : 0;
        if (!flm) return NULL;
        fl = (unsigned)__builtin_ctz(flm);
        slm = g_slmap[fl];
    }
    sl = (unsigned)__builtin_ctz(slm);
    block_t* b = g_bin[fl][sl];
    bin_remove(b);
    return b;
}
/* the heap is used on other cores too (apps' system calls there,
 * kernel/app.c) and from interrupt handlers: held with interrupts off */
static spinlock_t g_lock = SPINLOCK_INIT;
static uint32_t g_total = 0;
/* the heap's address ranges (the first, then kheap_add_region's): /proc/numa */
static uintptr_t g_rlo[8], g_rhi[8];
static int g_nreg;
int kheap_regions(uintptr_t* lo, uintptr_t* hi, int max) {
    int n = g_nreg < max ? g_nreg : max;
    for (int i = 0; i < n; i++) { lo[i] = g_rlo[i]; hi[i] = g_rhi[i]; }
    return n;
}
static uint32_t g_used = 0;

typedef struct { uint32_t type, size; } __attribute__((packed)) mb2_tag_t;
typedef struct {
    uint32_t type, size, entry_size, entry_version;
} __attribute__((packed)) mb2_tag_mmap_t;
typedef struct {
    uint64_t base, length;
    uint32_t type, reserved;
} __attribute__((packed)) mb2_mmap_entry_t;

static uint32_t align_up(uint32_t v, uint32_t a) { return (v + a - 1u) & ~(a - 1u); }

#define HEAP_MIN_ADDR 0x100000ull       /* below 1 MiB: BIOS/firmware leftovers */
#define HEAP_MAX_ADDR 0xE0000000ull     /* 3.5 GiB: stay clear of the 32-bit MMIO hole
                                         * (and inside the 64-bit kernel's 1:1 map) */

/* Largest piece of [lo, hi) that avoids [xlo, xhi): updates *best_lo/hi */
static void consider(uint64_t lo, uint64_t hi, uint64_t* best_lo, uint64_t* best_hi,
                     const uint64_t* xlo, const uint64_t* xhi, int nx) {
    if (lo < HEAP_MIN_ADDR) lo = HEAP_MIN_ADDR;
    if (hi > HEAP_MAX_ADDR) hi = HEAP_MAX_ADDR;
    if (hi <= lo) return;
    /* cut out the first excluded range that overlaps, recurse on both sides */
    for (int i = 0; i < nx; i++) {
        if (xhi[i] <= lo || xlo[i] >= hi) continue;
        consider(lo, xlo[i], best_lo, best_hi, xlo, xhi, nx);
        consider(xhi[i], hi, best_lo, best_hi, xlo, xhi, nx);
        return;
    }
    if (hi - lo > *best_hi - *best_lo) { *best_lo = lo; *best_hi = hi; }
}

/* The largest available RAM range from the Multiboot2 memory map that
 * does not overlap the kernel image or the Multiboot2 information.
 * (Firmware - UEFI in particular - splits memory into many regions; the
 * one the kernel was loaded into can be just a few MiB.) */
static int pick_region(uint32_t mb2, uint64_t* out_lo, uint64_t* out_hi) {
    if (!mb2) return 0;
    uint32_t total = *(uint32_t*)(uintptr_t)mb2;
    uint64_t xlo[2] = { 0x100000ull, mb2 };
    uint64_t xhi[2] = { align_up((uint32_t)(uintptr_t)_kernel_end, 4096u), (uint64_t)mb2 + total };
    uint64_t best_lo = 0, best_hi = 0;
    uint32_t off = 8;
    while (off + 8 <= total) {
        mb2_tag_t* tag = (mb2_tag_t*)(uintptr_t)(mb2 + off);
        if (tag->type == 0) break;
        if (tag->type == 6) {
            mb2_tag_mmap_t* mm = (mb2_tag_mmap_t*)tag;
            for (uint32_t pos = sizeof(*mm); pos + mm->entry_size <= mm->size; pos += mm->entry_size) {
                mb2_mmap_entry_t* e = (mb2_mmap_entry_t*)((uintptr_t)mm + pos);
                if (e->type != 1) continue;
                consider(e->base, e->base + e->length, &best_lo, &best_hi, xlo, xhi, 2);
            }
        }
        uint32_t adv = align_up(tag->size, 8);
        off += adv < 8 ? 8 : adv;
    }
    if (best_hi <= best_lo) return 0;
    *out_lo = best_lo;
    *out_hi = best_hi;
    return 1;
}

void kheap_init(uint32_t mb2_info_addr) {
    /* Every Multiboot2 consumer (fb.c, sysinfo.c) has copied what it needs
     * by now, but the info block is kept out of the heap anyway. */
    uint64_t lo, hi;
    uint32_t start, end;
    if (pick_region(mb2_info_addr, &lo, &hi) && hi - lo >= (1u << 20)) {
        start = align_up((uint32_t)lo, 4096u);
        end = (uint32_t)hi;
    } else {
        /* No usable map: right after the kernel, on a conservative 16 MiB machine. */
        start = align_up((uint32_t)(uintptr_t)_kernel_end, 4096u);
        end = 16u << 20;
    }
    end &= ~(ALIGN - 1u);

    g_head = (block_t*)(uintptr_t)start;
    g_head->size = end - start - HDR;
    g_head->used = 0;
    g_head->prev = NULL;
    g_head->next = NULL;
    g_total = g_head->size;
    g_used = 0;
    g_rlo[0] = start; g_rhi[0] = end; g_nreg = 1;
    bin_insert(g_head);
}

/* b (being handed out: in no bin) keeps size bytes; the rest becomes a
 * free block of its own - merged with a free block after it - in its bin */
static void split(block_t* b, uint32_t size) {
    if (b->size < size + HDR + MIN_SPLIT) return;
    block_t* n = (block_t*)((uint8_t*)b + HDR + size);
    n->size = b->size - size - HDR;
    n->used = 0;
    n->prev = b;
    n->next = b->next;
    if (b->next) b->next->prev = n;
    b->next = n;
    b->size = size;
    block_t* after = n->next;
    if (after && !after->used) {                /* (krealloc's tail: two free blocks would meet) */
        bin_remove(after);
        n->size += HDR + after->size;
        n->next = after->next;
        if (after->next) after->next->prev = n;
    }
    bin_insert(n);
}

/* merges b with its following block if that one is free (taking that one
 * out of its bin; b's own bin is the caller's business) */
static void merge_next(block_t* b) {
    block_t* n = b->next;
    if (!n || n->used) return;
    bin_remove(n);
    b->size += HDR + n->size;
    b->next = n->next;
    if (n->next) n->next->prev = b;
}

static void* find_fit(uint32_t need) {
    block_t* b = bin_take(need);
    if (!b) {                                   /* (in need's own bin some are big enough, some not) */
        unsigned fl, sl;
        bin_of(need, &fl, &sl);
        for (b = g_bin[fl][sl]; b && b->size < need; b = LINKS(b)->next) { }
        if (!b) return NULL;
        bin_remove(b);
    }
    split(b, need);
    b->used = HEAP_MAGIC;
    g_used += b->size;
    return (uint8_t*)b + HDR;
}

/* what gives memory back when it runs out: files cached in RAM (fs.c) */
static uint32_t (*g_reclaim)(uint32_t need);
static int g_reclaiming;
void kheap_set_reclaim(uint32_t (*reclaim)(uint32_t need)) { g_reclaim = reclaim; }

static int (*g_mover)(uint32_t need);
void kheap_set_mover(int (*mover)(uint32_t need)) { g_mover = mover; }

/* only from ordinary kernel code on the boot core: not in an interrupt
 * handler (interrupts off), where the file tables may be half-changed */
static int may_reclaim(void) {
    uintptr_t fl;
    __asm__ volatile("pushf; pop %0" : "=r"(fl));
    return g_reclaim && !g_reclaiming && (fl & 0x200) && cpu_id() == 0;
}

static void* find_fit_aligned(uint32_t need, uint32_t align);
static void* look(uint32_t need, uint32_t align) {
    uintptr_t f = spin_lock_irq(&g_lock);
    void* p = align <= ALIGN ? find_fit(need) : find_fit_aligned(need, align);
    spin_unlock_irq(&g_lock, f);
    return p;
}

/* nothing found (unlocked: what makes room frees heap blocks). With enough
 * free, but in pieces, apps' pages are moved out of the way before cached
 * files are let go */
static void* make_and_look(uint32_t need, uint32_t align) {
    void* p = NULL;
    uint32_t room = need + (align <= ALIGN ? 0 : align + MIN_SPLIT) + HDR, rest = g_total - g_used;
    if (room < need) return NULL;
    g_reclaiming = 1;
    if (g_mover && rest > room && rest - room > g_total / 16u && g_mover(room)) p = look(need, align);
    /* (some of what is cached each time: a small part is often enough) */
    for (int i = 0; i < 6 && !p; i++) {
        uint32_t got = g_reclaim(room);
        p = look(need, align);
        if (!p && g_mover && g_mover(room)) p = look(need, align);
        if (!got) break;
    }
    g_reclaiming = 0;
    return p;
}

static void* pc_alloc(uint32_t need);
void kheap_drain_cpu(void);
void* kmalloc(size_t size) {
    if (!g_head || size == 0 || size > 0xF0000000u) return NULL;
    uint32_t need = align_up((uint32_t)size, ALIGN);
    void* p = need <= 256 ? pc_alloc(need) : NULL;
    if (p) return p;
    p = look(need, 0);
    if (!p) {
        kheap_drain_cpu();
        p = look(need, 0);
    }
    if (!p && may_reclaim()) p = make_and_look(need, 0);
    return p;
}

/* where in free block b (in no bin) need bytes at a multiple of align
 * fit, leaving the part before it a block worth keeping: 0 if they do not */
static uintptr_t aligned_spot(block_t* b, uint32_t need, uint32_t align) {
    uintptr_t s = (uintptr_t)b + HDR, end = s + b->size;
    uintptr_t a = (s + align - 1) & ~(uintptr_t)(align - 1);
    /* room for the front block's header and a payload worth keeping */
    while (a != s && a - s < HDR + MIN_SPLIT) a += align;
    return a + need <= end ? a : 0;
}

/* hands out need bytes at a in free block b: the part before stays free */
static void* take_aligned(block_t* b, uintptr_t a, uint32_t need) {
    uintptr_t s = (uintptr_t)b + HDR, end = s + b->size;
    if (a != s) {
        block_t* n = (block_t*)(a - HDR);
        n->size = (uint32_t)(end - a);
        n->used = 0;
        n->prev = b;
        n->next = b->next;
        if (b->next) b->next->prev = n;
        b->next = n;
        b->size = (uint32_t)((uintptr_t)n - s);
        bin_insert(b);                              /* (the front part) */
        b = n;
    }
    split(b, need);
    b->used = HEAP_MAGIC;
    g_used += b->size;
    return (uint8_t*)b + HDR;
}

/* a free block holding `need` bytes that start at a multiple of `align`:
 * from the bins, a block that has room whatever its alignment (need +
 * align + a front block); else those from need's size on (a smaller one
 * may happen to be aligned well). (That was a walk through every block of
 * the heap, used ones too: with a million of them and little memory left,
 * every page an app asked for took a tenth of a second, the lock held.) */
static void* find_fit_aligned(uint32_t need, uint32_t align) {
    uint64_t room = (uint64_t)need + align + HDR + MIN_SPLIT;
    if (room < 0xF0000000u) {
        block_t* b = bin_take((uint32_t)room);
        if (b) {
            uintptr_t a = aligned_spot(b, need, align);
            if (a) return take_aligned(b, a, need);
            bin_insert(b);                          /* (cannot happen: it has room) */
        }
    }
    unsigned fl, sl;
    bin_of(need, &fl, &sl);
    for (; fl < FL_N; fl++, sl = 0)
        for (uint32_t m = g_slmap[fl] & (~0u << sl); m; m &= m - 1)
            for (block_t* b = g_bin[fl][__builtin_ctz(m)]; b; b = LINKS(b)->next) {
                if (b->size < need) continue;
                uintptr_t a = aligned_spot(b, need, align);
                if (!a) continue;
                bin_remove(b);
                return take_aligned(b, a, need);
            }
    return NULL;
}

void* kmalloc_aligned(size_t size, size_t align) {
    if (align <= ALIGN) return kmalloc(size);
    if (!g_head || size == 0 || size > 0xF0000000u || (align & (align - 1))) return NULL;
    uint32_t need = align_up((uint32_t)size, ALIGN);
    void* p = look(need, (uint32_t)align);
    if (!p && may_reclaim()) p = make_and_look(need, (uint32_t)align);
    return p;
}

void* kzalloc(size_t size) {
    void* p = kmalloc(size);
    if (p) memset(p, 0, size);
    return p;
}

static block_t* hdr_of(void* p) {
    block_t* b = (block_t*)((uint8_t*)p - HDR);
    return (b->used == HEAP_MAGIC) ? b : NULL;
}

/* (heap lock held) b, a used block, back to the heap */
static void free_locked(block_t* b) {
        g_used -= b->size;
        b->used = 0;
        merge_next(b);                          /* (a free block after it) */
        block_t* p = b->prev;
        if (p && !p->used) {                    /* into the free block before it */
            bin_remove(p);
            p->size += HDR + b->size;
            p->next = b->next;
            if (b->next) b->next->prev = p;
            bin_insert(p);
        } else {
            bin_insert(b);
        }
}

/* ── each core's cache of small blocks ──
 * Most of what the kernel allocates is small (16-256 bytes). A block freed
 * goes into the freeing core's cache for its size class, and a kmalloc of
 * that class takes one from there: no lock (interrupts off, so the core's
 * cache is its own), no shared cache line. A cache that runs dry takes
 * PC_BATCH blocks from the heap under one lock; a full one gives back
 * PC_BATCH, the oldest. A block may be freed on another core than the one
 * that allocated it: it goes into that core's cache. Cached blocks are
 * marked HEAP_CACHED (a second kfree of one is ignored, as a double free of
 * any block); kheap_used_bytes does not count them. */
#define PC_CLASSES 8
#define PC_MAX     32
#define PC_BATCH   16
static const uint16_t g_class_size[PC_CLASSES] = { 16, 32, 48, 64, 96, 128, 192, 256 };
static const uint8_t  g_class_of[17] = { 0, 0, 1, 2, 3, 4, 4, 5, 5, 6, 6, 6, 6, 7, 7, 7, 7 };  /* by size / 16 */
typedef struct {
    uint32_t n[PC_CLASSES];
    uint32_t bytes;                       /* in the cache */
    void*    b[PC_CLASSES][PC_MAX];
} __attribute__((aligned(64))) pc_t;
static pc_t g_pc[SMP_MAX_CPUS];

#ifdef KHEAP_HOST_TEST               /* (tools/test_kheap.py: one thread, and cli is not allowed) */
static uintptr_t irq_off(void) { return 0; }
static void irq_back(uintptr_t f) { (void)f; }
#else
static uintptr_t irq_off(void) { uintptr_t f; __asm__ volatile("pushf; pop %0; cli" : "=r"(f) :: "memory"); return f; }
static void irq_back(uintptr_t f) { if (f & 0x200) __asm__ volatile("sti" ::: "memory"); }
#endif

static pc_t* my_pc(void) {
    int c = cpu_id();
    return c >= 0 && c < SMP_MAX_CPUS ? &g_pc[c] : NULL;
}

/* (interrupts off) k's first `cnt` blocks back to the heap */
static void pc_give_back(pc_t* pc, unsigned k, uint32_t cnt) {
    if (cnt > pc->n[k]) cnt = pc->n[k];
    if (!cnt) return;
    spin_lock(&g_lock);
    for (uint32_t i = 0; i < cnt; i++) {
        block_t* b = (block_t*)((uint8_t*)pc->b[k][i] - HDR);
        pc->bytes -= b->size;
        b->used = HEAP_MAGIC;
        free_locked(b);
    }
    spin_unlock(&g_lock);
    for (uint32_t i = cnt; i < pc->n[k]; i++) pc->b[k][i - cnt] = pc->b[k][i];
    pc->n[k] -= cnt;
}

/* (interrupts off) PC_BATCH blocks of class k from the heap */
static void pc_refill(pc_t* pc, unsigned k) {
    spin_lock(&g_lock);
    while (pc->n[k] < PC_BATCH) {
        void* p = find_fit(g_class_size[k]);
        if (!p) break;
        block_t* b = (block_t*)((uint8_t*)p - HDR);
        b->used = HEAP_CACHED;
        pc->bytes += b->size;
        pc->b[k][pc->n[k]++] = p;
    }
    spin_unlock(&g_lock);
}

static void* pc_alloc(uint32_t need) {
    unsigned k = g_class_of[need >> 4];
    uintptr_t f = irq_off();
    pc_t* pc = my_pc();
    void* p = NULL;
    if (pc) {
        if (!pc->n[k]) pc_refill(pc, k);
        if (pc->n[k]) {
            p = pc->b[k][--pc->n[k]];
            block_t* b = (block_t*)((uint8_t*)p - HDR);
            pc->bytes -= b->size;
            b->used = HEAP_MAGIC;
        }
    }
    irq_back(f);
    return p;
}

/* 1 if b went into this core's cache */
static int pc_free(block_t* b) {
    uint32_t s = b->size;
    if (s > 256 || (s & 15) || !s || b->used != HEAP_MAGIC) return 0;
    unsigned k = g_class_of[s >> 4];
    if (g_class_size[k] != s) return 0;   /* (a block the cache did not size: the heap's) */
    uintptr_t f = irq_off();
    pc_t* pc = my_pc();
    if (!pc) { irq_back(f); return 0; }
    if (pc->n[k] >= PC_MAX) pc_give_back(pc, k, PC_BATCH);
    b->used = HEAP_CACHED;
    pc->bytes += s;
    pc->b[k][pc->n[k]++] = (uint8_t*)b + HDR;
    irq_back(f);
    return 1;
}

/* this core's cache back to the heap (out of memory; tests) */
void kheap_drain_cpu(void) {
    uintptr_t f = irq_off();
    pc_t* pc = my_pc();
    if (pc) for (unsigned k = 0; k < PC_CLASSES; k++) pc_give_back(pc, k, pc->n[k]);
    irq_back(f);
}

void kfree(void* ptr) {
    if (!ptr) return;
    if (pc_free((block_t*)((uint8_t*)ptr - HDR))) return;
    uintptr_t f = spin_lock_irq(&g_lock);
    block_t* b = hdr_of(ptr);
    if (b) free_locked(b);      /* (else a double free or a garbage pointer: ignored) */
    spin_unlock_irq(&g_lock, f);
}

void* krealloc(void* ptr, size_t size) {
    if (!ptr) return kmalloc(size);
    if (size == 0) { kfree(ptr); return NULL; }
    uintptr_t f = spin_lock_irq(&g_lock);
    block_t* b = hdr_of(ptr);
    if (!b) { spin_unlock_irq(&g_lock, f); return NULL; }
    uint32_t need = align_up((uint32_t)size, ALIGN), old = b->size;
    if (need <= b->size) { spin_unlock_irq(&g_lock, f); return ptr; }

    /* grow in place by swallowing a free neighbour when possible: keeps
     * repeated appends (downloads, file writes) from copying every time */
    block_t* n = b->next;
    if (n && !n->used && b->size + HDR + n->size >= need) {
        g_used -= b->size;
        merge_next(b);
        split(b, need);
        g_used += b->size;
        spin_unlock_irq(&g_lock, f);
        return ptr;
    }
    spin_unlock_irq(&g_lock, f);

    void* np = kmalloc(size);
    if (!np) return NULL;
    memcpy(np, ptr, old);
    kfree(ptr);
    return np;
}

/* (it is in the highest bin that holds something: not a walk through every
 * block, of which there are a million once many files are cached) */
static uint32_t largest_locked(void) {
    uint32_t best = 0;
    if (g_flmap) {
        unsigned fl = log2u(g_flmap), sl = log2u(g_slmap[fl]);
        for (block_t* b = g_bin[fl][sl]; b; b = LINKS(b)->next)
            if (b->size > best) best = b->size;
    }
    return best;
}

/* the heap's own check: every block's header, the list both ways, no two
 * free blocks side by side, every free block in its bin exactly once, the
 * bitmaps as the bins are. 0, or the number of problems (err: the first) */
int kheap_check(char* err, int cap) {
    int bad = 0;
    uint32_t nfree = 0, inbins = 0, largest = 0;
    uintptr_t f = spin_lock_irq(&g_lock);
    block_t* prev = NULL;
    for (block_t* b = g_head; b; prev = b, b = b->next) {
        const char* why = NULL;
        if (b->used != 0 && b->used != HEAP_MAGIC && b->used != HEAP_CACHED) why = "a block header was overwritten";
        else if (b->prev != prev) why = "the list's back links are wrong";
        /* (in address order, but for a region added later - kheap_add_region,
         *  the given-back packages: it starts with a size-0 used block and may lie below) */
        else if (prev && (uintptr_t)b <= (uintptr_t)prev && !(b->size == 0 && b->used == HEAP_MAGIC))
            why = "the blocks are not in address order";
        else if (prev && !prev->used && !b->used) why = "two free blocks side by side";
        else if (!b->used) {
            nfree++;
            if (b->size > largest) largest = b->size;
            unsigned fl, sl;
            bin_of(b->size, &fl, &sl);
            block_t* x = g_bin[fl][sl];
            while (x && x != b) x = LINKS(x)->next;
            if (!x) why = "a free block is not in its bin";
        }
        if (why) { if (!bad && err) ksnprintf(err, (size_t)cap, "%s (at %p)", why, (void*)b); bad++; }
        if (bad > 100) break;
    }
    for (unsigned fl = 0; fl < FL_N; fl++)
        for (unsigned sl = 0; sl < SL_N; sl++) {
            int has = g_bin[fl][sl] != NULL;
            if (has != (int)((g_slmap[fl] >> sl) & 1) || (has && !((g_flmap >> fl) & 1))) {
                if (!bad && err) ksnprintf(err, (size_t)cap, "a bin's bitmap bit is wrong (%u, %u)", fl, sl);
                bad++;
            }
            for (block_t* x = g_bin[fl][sl]; x && inbins <= nfree + 1; x = LINKS(x)->next) inbins++;
        }
    if (inbins != nfree) {
        if (!bad && err) ksnprintf(err, (size_t)cap, "%u blocks in the bins, %u free blocks", inbins, nfree);
        bad++;
    }
    if (!bad && largest_locked() != largest) {
        if (err) ksnprintf(err, (size_t)cap, "the largest free block: %u by the bins, %u by the list", largest_locked(), largest);
        bad++;
    }
    spin_unlock_irq(&g_lock, f);
    return bad;
}

/* (upage_drain_for) */
int kheap_reach(void* at, uint32_t need, int (*cost)(void* p), void** own, int max, int* nown, uintptr_t* lo, uintptr_t* hi) {
    int sum = 0, nfree = 0, ok = 0;
    uintptr_t f = spin_lock_irq(&g_lock);
    if (cost(at) >= 0) {                        /* (still a block of theirs) */
        block_t* b = (block_t*)((uint8_t*)at - HDR);
        if (b->prev && !b->prev->used) b = b->prev;
        block_t* first = b;
        for (; b; b = b->next) {
            int c = !b->used ? 0 : b->used == HEAP_MAGIC && b->size ? cost((uint8_t*)b + HDR) : -1;
            if (c < 0) break;
            sum += c;
            nfree += !b->used;
            if ((uintptr_t)b + b->size - (uintptr_t)first >= need) { ok = !own || nfree <= max; break; }
        }
        if (ok) {
            *lo = (uintptr_t)first;
            *hi = (uintptr_t)b + HDR + b->size;
            for (block_t* e = b->next, *x = first; own && x != e; x = x->next) {
                if (x->used) continue;
                bin_remove(x);
                x->used = HEAP_MAGIC;
                g_used += x->size;
                own[(*nown)++] = (uint8_t*)x + HDR;
            }
        }
    }
    spin_unlock_irq(&g_lock, f);
    return ok ? sum : -1;
}

/* the free blocks (how fragmented the heap is) */
uint32_t kheap_free_blocks(void) {
    uint32_t n = 0;
    uintptr_t f = spin_lock_irq(&g_lock);
    for (block_t* b = g_head; b; b = b->next) if (!b->used) n++;
    spin_unlock_irq(&g_lock, f);
    return n;
}

uint32_t kheap_total_bytes(void) { return g_total; }
uint32_t kheap_used_bytes(void) {
    uint32_t cached = 0;
    int n = cpu_count();
    for (int c = 0; c < n && c < SMP_MAX_CPUS; c++) cached += g_pc[c].bytes;
    return g_used > cached ? g_used - cached : 0;
}

uint32_t kheap_largest_free(void) {
    uintptr_t f = spin_lock_irq(&g_lock);
    uint32_t best = largest_locked();
    spin_unlock_irq(&g_lock, f);
    return best;
}

/* Memory handed to the heap later (the kernel's built-in packages, once
 * they are kept on the disk): a free block between two used markers of no
 * size - it is never merged with blocks that are not its neighbours - at
 * the end of the list. */
void kheap_add_region(uintptr_t lo, uintptr_t hi) {
    lo = (lo + ALIGN - 1) & ~(uintptr_t)(ALIGN - 1);
    hi &= ~(uintptr_t)(ALIGN - 1);
    if (!g_head || hi <= lo || hi - lo < 3u * HDR + MIN_SPLIT || hi - lo > 0xF0000000u) return;
    block_t* lead = (block_t*)lo;
    block_t* b = (block_t*)(lo + HDR);
    block_t* tail = (block_t*)(hi - HDR);
    lead->size = 0;
    lead->used = HEAP_MAGIC;
    b->size = (uint32_t)((uintptr_t)tail - (uintptr_t)b - HDR);
    b->used = 0;
    tail->size = 0;
    tail->used = HEAP_MAGIC;
    uintptr_t f = spin_lock_irq(&g_lock);
    block_t* t = g_head;
    while (t->next) t = t->next;
    t->next = lead;
    lead->prev = t;
    lead->next = b;
    b->prev = lead;
    b->next = tail;
    tail->prev = b;
    tail->next = NULL;
    g_total += b->size;
    if (g_nreg < 8) { g_rlo[g_nreg] = lo; g_rhi[g_nreg] = hi; g_nreg++; }
    bin_insert(b);
    spin_unlock_irq(&g_lock, f);
}

/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The amdgpu interface for apps - GPU.md, section 9, step 5: what Mesa's
 * radeonsi (through libdrm_amdgpu) asks Linux's amdgpu driver for, with
 * Linux's request numbers and structures (third_party/amdgpu/amdgpu_drm.h),
 * on the Radeon RX 400 / 500 whose graphics engine gpu/polaris_gfx.c
 * runs. An app's SDK sends them through the drm_ioctl system call of a
 * /dev/dri/card0 it opened (gpu/gpu_gem.c hands them over on Polaris).
 *
 *  - buffers (GEM objects): video memory - the part the CPU reaches through
 *    the BAR, past the display, the GART's table and the page tables; then
 *    the rest, for buffers the CPU never maps (cleared by the GPU) - or the
 *    GTT: pages of RAM. GEM_MMAP maps one into the app and returns the
 *    address (Linux returns an offset to mmap the device file at; Banana
 *    OS's libdrm takes the address).
 *  - an address space for each app (gpu/polaris_vm.c: a VM context of its
 *    own, 64 GiB): GEM_VA puts its buffers where it wants them; its jobs
 *    reach nothing else. That is what replaces TeraScale's command checker:
 *    the commands are not read, the hardware keeps them in their space.
 *  - contexts, buffer lists, submissions (CS: up to four IBs on the 3D
 *    ring, run in the app's context; its own fence written if it asks),
 *    fences waited for (WAIT_CS, WAIT_FENCES), syncobjs;
 *  - INFO: what Linux answers about the chip - its configuration as the
 *    engine was set up (polaris_gfx.c: gpu_setup), the registers Linux lets
 *    apps read, the microcode's versions, memory.
 * Everything is the app's (owner): another app's handles do not exist for
 * it, and what it has is released when it ends. No compute rings, SDMA,
 * UVD / VCE, sharing between processes (PRIME), sparse residency (PRT
 * ranges are left unmapped) or timeline syncobjs. Experimental. */
#include "radeon.h"
#include "gpu.h"
#include "kheap.h"
#include "kstring.h"
#include "serial.h"
#include "task.h"
#include "timer.h"
#include "upage.h"
#include "paging.h"
#include "uvm.h"
#include "polaris_gmc.h"
#include "polaris_gfx.h"
#include "polaris_vm.h"
#include "amd_drm.h"
#include "hmem.h"
#include "pci.h"
#include "i915_uapi.h"                              /* (drm.h's own structures: VERSION, syncobjs) */
#include "../third_party/amdgpu/amdgpu_drm.h"

#if defined(__x86_64__) || defined(AMDGPU_MODEL)

int app_user_read(void* k, uint64_t from, uint64_t n);      /* 1, 0: not its memory (kernel/app.c) */
int app_user_write(uint64_t to, const void* k, uint64_t n);
uspace_t* app_user_space(void);

#define E_PERM     1
#define E_NOENT    2
#define E_IO       5
#define E_NOMEM   12
#define E_FAULT   14
#define E_BUSY    16
#define E_NODEV   19
#define E_INVAL   22
#define E_NOTTY   25
#define E_NOSPC   28
#define E_TIME    62
#define E_OPNOTSUPP 95

#define PAGE       4096u
#define OBJ_MAX    16384
#define VA_MAX     32768
#define CTX_MAX    256
#define LIST_MAX   1024
#define LIST_BOS   65536u
#define SYNC_MAX   4096
#define SPACES     15                               /* (one VM context each) */
#define BO_MAX_BYTES (2ull << 30)
#define VA_START   (2ull << 20)                     /* (the first 2 MiB and the last kept free, as Linux) */
#define VA_END     (POL_VM_SIZE - (2ull << 20))
#define UF_GART_FIRST 64u                           /* GART pages for apps' own fences (the kernel's: 0 - 17) */
#define UF_GART_PAGES 4096u
#define UF_MAX_PAGES  16u                           /* (a fence buffer bound whole: small ones only) */
#define WAIT_FOREVER_MS 0xFFFFFFFFu

/* ── state ─────────────────────────────────────────────────────────── */
/* the jobs something waits on: the last one on each ring (POL_RING_*: the
 * graphics ring, the compute queue, SDMA 0 and 1 - each its own sequence) */
typedef struct { uint32_t s[POL_RINGS]; } fset_t;

typedef struct {
    int       owner;                    /* 0: a free slot; -1: closed, freed once free_after is done */
    uint32_t  domain;                   /* AMDGPU_GEM_DOMAIN_VRAM or _GTT: where it is */
    uint32_t  pages;
    uint64_t  vram_off;
    uint64_t* phys;                     /* GTT: its pages; VRAM the CPU reaches: the BAR's frames; else NULL */
    struct drm_amdgpu_gem_create_in made;   /* (what was asked: GEM_OP's GET_GEM_CREATE_INFO) */
    fset_t    last;                     /* the last job naming it, on each ring */
    fset_t    free_after;
    uintptr_t map;                      /* mapped in its app (GEM_MMAP), 0: not */
    int32_t   uf_page;                  /* bound in the GART for the app's fence: its first page, -1: not */
    uint64_t  tiling;
    uint32_t  meta_n;
    uint32_t* meta;
} obj_t;

typedef struct { int owner; uint32_t handle; uint32_t flags; uint64_t va, off; uint32_t pages; } va_t;
typedef struct { int owner; pol_vm_t* vm; fset_t last; } space_t;
typedef struct { int owner; fset_t last; uint64_t id; int preamble; } ctx_t;   /* (preamble: it has sent one) */
typedef struct { int owner; uint32_t n; uint32_t* h; } list_t;
typedef struct { int owner; int ring; uint32_t seq; int signaled; } sync_t;

static obj_t*   g_obj;
static uint32_t g_nobj;
static va_t*    g_va;
static uint32_t g_nva;
static space_t  g_space[SPACES];
static ctx_t    g_ctx[CTX_MAX];
static list_t   g_list[LIST_MAX];
static sync_t   g_sync[SYNC_MAX];
static uint64_t g_ctx_ids;
static uint8_t* g_vmap;                         /* a bit per 4 KiB page of video memory: used */
static uint8_t  g_ufmap[UF_GART_PAGES / 8];
static radeon_t* g_card;
static uintptr_t g_vram_cpu;
static uint64_t g_vis_lo, g_vis_hi, g_inv_lo, g_inv_hi;
static uint64_t g_vram_used, g_vis_used, g_gtt_used, g_gtt_size;
static uint32_t g_submits, g_rejected, g_faults;
static int g_up;

/* (one app's request at a time; waiting for the GPU yields) */
static volatile int g_lock;
static void lock(void) { while (__sync_lock_test_and_set(&g_lock, 1)) task_yield(); }
static void unlock(void) { __sync_lock_release(&g_lock); }

/* n bytes the app has at `from`, copied (kfree): read once, so that what is
 * checked is what is used. NULL: *rc says why */
static void* u_array(uint64_t from, uint64_t n, int* rc) {
    void* k = kmalloc((size_t)n);
    if (!k) { *rc = -E_NOMEM; return NULL; }
    if (!app_user_read(k, from, n)) { kfree(k); *rc = -E_FAULT; return NULL; }
    return k;
}
static int bit(const uint8_t* m, uint32_t i) { return (m[i >> 3] >> (i & 7)) & 1; }
static void set_bits(uint8_t* m, uint32_t i, uint32_t n, int v) {
    for (uint32_t k = i; k < i + n; k++) { if (v) m[k >> 3] |= (uint8_t)(1u << (k & 7)); else m[k >> 3] &= (uint8_t)~(1u << (k & 7)); }
}
static int64_t find_run(const uint8_t* m, uint32_t lo, uint32_t hi, uint32_t n, uint32_t al) {
    if (!al) al = 1;
    for (uint32_t i = (lo + al - 1) / al * al; i + n <= hi && i + n > i; ) {
        uint32_t k = 0;
        while (k < n && !bit(m, i + k)) k++;
        if (k == n) return i;
        i = (i + k + 1 + al - 1) / al * al;
    }
    return -1;
}
static int done(int ring, uint32_t seq) { return !seq || pol_ring_done(ring, seq); }
static uint32_t later(uint32_t a, uint32_t b) { return (int32_t)(a - b) > 0 ? a : b; }
static int fset_done(const fset_t* f) {
    for (int r = 0; r < POL_RINGS; r++) if (!done(r, f->s[r])) return 0;
    return 1;
}
static void fset_merge(fset_t* a, const fset_t* b) { for (int r = 0; r < POL_RINGS; r++) a->s[r] = later(a->s[r], b->s[r]); }
static void fset_put(fset_t* f, int ring, uint32_t seq) { f->s[ring] = later(f->s[ring], seq); }
/* the ring an app names (ip type, instance, ring), or -1 (not one that runs) */
static int ring_of(uint32_t ip, uint32_t inst, uint32_t ring) {
    int r = -1;
    if (inst) return -1;
    if (ip == AMDGPU_HW_IP_GFX && ring == 0) r = POL_RING_GFX;
    else if (ip == AMDGPU_HW_IP_COMPUTE && ring == 0) r = POL_RING_COMPUTE;
    else if (ip == AMDGPU_HW_IP_DMA && ring < 2) r = POL_RING_SDMA0 + (int)ring;
    return r >= 0 && pol_ring_ready(r) ? r : -1;
}

/* an absolute CLOCK_MONOTONIC deadline (ns; the top bit: none) as milliseconds from now */
static uint32_t ms_until(uint64_t deadline) {
    if (deadline >> 63) return WAIT_FOREVER_MS;
    uint64_t now = timer_counter();
    if (deadline <= now) return 0;
    uint64_t ms = (deadline - now + 999999) / 1000000;
    return ms > 0xFFFFFFF0u ? WAIT_FOREVER_MS : (uint32_t)ms;
}
/* the fences done within ms: 0, or -1. (The lock is let go while waiting: other apps go on) */
static int wait_fset(const fset_t* f, uint32_t ms) {
    uint32_t t0 = timer_ms();
    fset_t w = *f;                                   /* (f may be the app's, changing meanwhile) */
    while (!fset_done(&w)) {
        if (ms != WAIT_FOREVER_MS && timer_ms() - t0 >= ms) return -1;
        unlock();
        task_sleep_ms(1);
        lock();
    }
    return 0;
}
static int wait_one(int ring, uint32_t seq, uint32_t ms) {
    fset_t f;
    memset(&f, 0, sizeof(f));
    f.s[ring] = seq;
    return wait_fset(&f, ms);
}

static int ready(void) {
    if (g_up) return 0;
    g_card = gpu_radeon_card();
    if (!g_card || !RAD_IS_POLARIS(g_card->family)) return -E_NODEV;
    if (!pol_vm_ready()) {
        char why[240];
        if (gpu_radeon_3d(why, sizeof(why)) != 0) { klog("amdgpu drm: the graphics engine does not start: %s\n", why); return -E_NODEV; }
    }
    if (!pol_gfx_config()) return -E_NODEV;
    uint64_t vram = pol_gmc_vram_size();
    g_obj = (obj_t*)kzalloc(sizeof(obj_t) * OBJ_MAX);
    g_va = (va_t*)kzalloc(sizeof(va_t) * VA_MAX);
    g_vmap = (uint8_t*)kzalloc((size_t)(vram / PAGE / 8) + 1);
    if (!g_obj || !g_va || !g_vmap) { kfree(g_obj); kfree(g_va); kfree(g_vmap); g_obj = NULL; g_va = NULL; g_vmap = NULL; return -E_NOMEM; }
    /* video memory for apps: past the display, the GART's table and the page tables (gpu/gpu_radeon.c: gpu_radeon_3d) */
    g_vram_cpu = pol_gmc_vram_cpu();
    g_vis_lo = (pol_vm_pool_end() + 0xFFFFF) & ~0xFFFFFull;          /* (past the display, the GART's table, the page tables) */
    g_vis_hi = pol_gmc_visible() < vram ? pol_gmc_visible() : vram;
    if (g_vis_hi < g_vis_lo) g_vis_hi = g_vis_lo;
    g_inv_lo = g_vis_hi;
    g_inv_hi = vram;
    if (g_vis_hi > g_vis_lo && !mmio_map(g_vram_cpu + g_vis_lo, g_vis_hi - g_vis_lo)) g_vis_hi = g_inv_lo = g_vis_lo;
    /* the GTT: RAM, as much as an app may ask (no binding needed: apps reach it through their own space) */
    g_gtt_size = (hmem_total_bytes() + kheap_total_bytes()) / 2;
    g_up = 1;
    klog("amdgpu drm: video memory for apps %llu MiB (CPU-visible) + %llu MiB, GTT %llu MiB\n",
         (unsigned long long)((g_vis_hi - g_vis_lo) >> 20), (unsigned long long)((g_inv_hi - g_inv_lo) >> 20),
         (unsigned long long)(g_gtt_size >> 20));
    return 0;
}

/* ── address spaces ───────────────────────────────────────────────── */
static space_t* space_of(int owner, int make) {
    for (int i = 0; i < SPACES; i++) if (g_space[i].owner == owner) return &g_space[i];
    if (!make) return NULL;
    for (int i = 0; i < SPACES; i++)
        if (!g_space[i].owner) {
            pol_vm_t* vm = pol_vm_create();
            if (!vm) return NULL;
            g_space[i] = (space_t){ owner, vm, { { 0 } } };
            return &g_space[i];
        }
    return NULL;
}

/* ── buffers ───────────────────────────────────────────────────────── */
static obj_t* lookup(int owner, uint32_t h) {
    if (!h || h > g_nobj) return NULL;
    obj_t* o = &g_obj[h - 1];
    return o->owner == owner ? o : NULL;
}
static uint64_t obj_bytes(const obj_t* o) { return (uint64_t)o->pages * PAGE; }

static void uf_unbind(obj_t* o) {
    if (o->uf_page < 0) return;
    pol_gart_unbind((uint32_t)o->uf_page, o->pages);
    set_bits(g_ufmap, (uint32_t)o->uf_page - UF_GART_FIRST, o->pages, 0);
    o->uf_page = -1;
}

static void obj_free(obj_t* o) {
    uf_unbind(o);
    if (o->domain == AMDGPU_GEM_DOMAIN_VRAM) {
        set_bits(g_vmap, (uint32_t)(o->vram_off / PAGE), o->pages, 0);
        g_vram_used -= obj_bytes(o);
        if (o->vram_off < g_vis_hi) g_vis_used -= obj_bytes(o);
    } else if (o->domain == AMDGPU_GEM_DOMAIN_GTT) {
        for (uint32_t i = 0; i < o->pages; i++) upage_free((void*)(uintptr_t)o->phys[i]);
        g_gtt_used -= obj_bytes(o);
    }
    kfree(o->phys);
    kfree(o->meta);
    memset(o, 0, sizeof(*o));
}

static void retire(void) {
    for (uint32_t i = 0; i < g_nobj; i++)
        if (g_obj[i].owner == -1 && fset_done(&g_obj[i].free_after)) obj_free(&g_obj[i]);
    while (g_nobj && !g_obj[g_nobj - 1].owner) g_nobj--;
}

static int place_vram(obj_t* o, uint32_t n, uint32_t al, int cpu) {
    /* (what the CPU never maps goes past its window first: the window is small - 256 MiB on most cards) */
    int64_t at = -1;
    if (!cpu) at = find_run(g_vmap, (uint32_t)(g_inv_lo / PAGE), (uint32_t)(g_inv_hi / PAGE), n, al);
    int vis = at < 0;
    if (vis) at = find_run(g_vmap, (uint32_t)(g_vis_lo / PAGE), (uint32_t)(g_vis_hi / PAGE), n, al);
    if (at < 0) return -1;
    o->vram_off = (uint64_t)at * PAGE;
    if (vis) {
        o->phys = (uint64_t*)kmalloc(sizeof(uint64_t) * n);
        if (!o->phys) return -1;
        for (uint32_t i = 0; i < n; i++) o->phys[i] = (uint64_t)(g_vram_cpu + o->vram_off) + (uint64_t)i * PAGE;
        /* (cleared: an app never sees another's leftovers) */
        memset((void*)(g_vram_cpu + (uintptr_t)o->vram_off), 0, (size_t)n * PAGE);
        g_vis_used += (uint64_t)n * PAGE;
    } else {
        /* what the CPU cannot reach, the GPU clears - before any job of the app's using it
         * (the graphics ring's in order; the other rings wait for it: the buffer's last job) */
        uint32_t seq = pol_gfx_fill(pol_gmc_vram_start() + o->vram_off, (uint64_t)n * PAGE, 0);
        if (!seq) return -1;
        memset(&o->last, 0, sizeof(o->last));
        o->last.s[POL_RING_GFX] = seq;
    }
    set_bits(g_vmap, (uint32_t)at, n, 1);
    o->domain = AMDGPU_GEM_DOMAIN_VRAM;
    g_vram_used += (uint64_t)n * PAGE;
    return 0;
}

static int place_gtt(obj_t* o, uint32_t n) {
    if (g_gtt_used + (uint64_t)n * PAGE > g_gtt_size) return -1;
    o->phys = (uint64_t*)kmalloc(sizeof(uint64_t) * n);
    if (!o->phys) return -1;
    for (uint32_t i = 0; i < n; i++) {
        void* pg = upage_alloc();
        if (!pg) { for (uint32_t k = 0; k < i; k++) upage_free((void*)(uintptr_t)o->phys[k]); kfree(o->phys); o->phys = NULL; return -1; }
        memset(pg, 0, PAGE);
        o->phys[i] = (uint64_t)(uintptr_t)pg;
    }
    o->domain = AMDGPU_GEM_DOMAIN_GTT;
    g_gtt_used += (uint64_t)n * PAGE;
    return 0;
}

static int obj_create(int owner, union drm_amdgpu_gem_create* c) {
    struct drm_amdgpu_gem_create_in in = c->in;
    if (!in.bo_size || in.bo_size > BO_MAX_BYTES) return -E_INVAL;
    uint64_t dom = in.domains & (AMDGPU_GEM_DOMAIN_CPU | AMDGPU_GEM_DOMAIN_GTT | AMDGPU_GEM_DOMAIN_VRAM);
    if (in.domains & ~(uint64_t)(AMDGPU_GEM_DOMAIN_CPU | AMDGPU_GEM_DOMAIN_GTT | AMDGPU_GEM_DOMAIN_VRAM)) return -E_INVAL;  /* (GDS, GWS, OA) */
    uint64_t al = in.alignment < PAGE ? PAGE : in.alignment;
    if (al & (al - 1) || al > (16u << 20)) return -E_INVAL;
    uint32_t n = (uint32_t)((in.bo_size + PAGE - 1) / PAGE);
    uint32_t slot = 0;
    while (slot < g_nobj && g_obj[slot].owner) slot++;
    if (slot == g_nobj) { retire(); slot = 0; while (slot < g_nobj && g_obj[slot].owner) slot++; }
    if (slot >= OBJ_MAX) return -E_NOSPC;
    obj_t* o = &g_obj[slot];
    memset(o, 0, sizeof(*o));
    o->uf_page = -1;
    int cpu = !(in.domain_flags & AMDGPU_GEM_CREATE_NO_CPU_ACCESS);
    int ok = -1;
    if (dom & AMDGPU_GEM_DOMAIN_VRAM) {
        ok = place_vram(o, n, (uint32_t)(al / PAGE), cpu);
        if (ok) { retire(); ok = place_vram(o, n, (uint32_t)(al / PAGE), cpu); }
    }
    if (ok) { memset(o, 0, sizeof(*o)); o->uf_page = -1; ok = place_gtt(o, n); }   /* (GTT asked for, or video memory full: as Linux) */
    if (ok) { memset(o, 0, sizeof(*o)); return -E_NOMEM; }
    o->owner = owner;
    o->pages = n;
    o->made = in;
    if (slot == g_nobj) g_nobj++;
    c->out.handle = slot + 1;
    c->out._pad = 0;
    return 0;
}

/* ── virtual addresses (GEM_VA) ───────────────────────────────────── */
static int va_put(space_t* s, const obj_t* o, uint64_t va, uint64_t off, uint32_t pages, uint32_t flags) {
    if (!o || (flags & AMDGPU_VM_PAGE_PRT)) return 0;           /* (sparse: left unmapped - reads see the dummy page) */
    int w = (flags & AMDGPU_VM_PAGE_WRITEABLE) != 0;
    if (o->domain == AMDGPU_GEM_DOMAIN_VRAM) return pol_vm_map_vram(s->vm, va, o->vram_off + off, pages, w);
    return pol_vm_map(s->vm, va, o->phys + off / PAGE, pages, w);
}
static va_t* va_new(void) {
    for (uint32_t i = 0; i < g_nva; i++) if (!g_va[i].owner) return &g_va[i];
    return g_nva < VA_MAX ? &g_va[g_nva++] : NULL;
}
/* the entries cleared (the caller waited for the jobs that may use them first:
 * nothing changes the tables while it waits) */
static void va_take(space_t* s, va_t* v, uint64_t lo, uint64_t hi) {
    (void)v;
    pol_vm_unmap(s->vm, lo, (uint32_t)((hi - lo) / PAGE));
}
/* everything of owner's in [lo, hi) taken out (the pieces outside kept): 0, or -E_NOSPC */
static int va_clear(int owner, space_t* s, uint64_t lo, uint64_t hi) {
    for (uint32_t i = 0; i < g_nva; i++) {
        va_t* v = &g_va[i];
        if (v->owner != owner) continue;
        uint64_t a = v->va, b = v->va + (uint64_t)v->pages * PAGE;
        if (b <= lo || a >= hi) continue;
        uint64_t cl = a > lo ? a : lo, ch = b < hi ? b : hi;
        if (a < lo && b > hi) {                                  /* (split in two) */
            va_t* t = va_new();
            if (!t) return -E_NOSPC;
            v = &g_va[i];
            *t = *v;
            t->va = hi;
            t->off = v->off + (hi - a);
            t->pages = (uint32_t)((b - hi) / PAGE);
        }
        va_take(s, v, cl, ch);
        if (a < lo) v->pages = (uint32_t)((lo - a) / PAGE);
        else if (b > hi) { v->off += hi - a; v->va = hi; v->pages = (uint32_t)((b - hi) / PAGE); }
        else memset(v, 0, sizeof(*v));
    }
    while (g_nva && !g_va[g_nva - 1].owner) g_nva--;
    return 0;
}

static int gem_va(int owner, struct drm_amdgpu_gem_va* a) {
    uint32_t op = a->operation;
    if (op < AMDGPU_VA_OP_MAP || op > AMDGPU_VA_OP_REPLACE) return -E_INVAL;
    if (a->flags & ~(uint32_t)(AMDGPU_VM_DELAY_UPDATE | AMDGPU_VM_PAGE_READABLE | AMDGPU_VM_PAGE_WRITEABLE |
                               AMDGPU_VM_PAGE_EXECUTABLE | AMDGPU_VM_PAGE_PRT | AMDGPU_VM_MTYPE_MASK)) return -E_INVAL;
    if (a->va_address < VA_START || (a->va_address & (PAGE - 1)) || (a->map_size & (PAGE - 1)) || (a->offset_in_bo & (PAGE - 1)))
        return -E_INVAL;
    if (op != AMDGPU_VA_OP_UNMAP && (!a->map_size || a->map_size > VA_END - a->va_address || a->va_address >= VA_END)) return -E_INVAL;
    int prt = (a->flags & AMDGPU_VM_PAGE_PRT) != 0;
    obj_t* o = NULL;
    if (op == AMDGPU_VA_OP_MAP || op == AMDGPU_VA_OP_REPLACE || op == AMDGPU_VA_OP_UNMAP) {
        if (!prt || op == AMDGPU_VA_OP_UNMAP) {
            o = lookup(owner, a->handle);
            if (!o && !(prt && !a->handle)) return -E_NOENT;
        }
    }
    space_t* s = space_of(owner, 1);
    if (!s) return -E_NOSPC;                                    /* (all 15 contexts taken) */
    if (op != AMDGPU_VA_OP_MAP) {                               /* (taking mappings away: the app's jobs done first) */
        uint32_t had = o ? a->handle : 0;
        if (wait_fset(&s->last, 10000) != 0) return -E_BUSY;
        if (had && !(o = lookup(owner, had))) return -E_NOENT;
        if (!(s = space_of(owner, 0))) return -E_NOENT;
    }
    /* (looked at after the wait: another, smaller buffer may have the handle now) */
    if (o && op != AMDGPU_VA_OP_UNMAP && (a->offset_in_bo > obj_bytes(o) || a->map_size > obj_bytes(o) - a->offset_in_bo))
        return -E_INVAL;
    uint64_t lo = a->va_address, hi = a->va_address + a->map_size;
    uint32_t pages = (uint32_t)(a->map_size / PAGE);
    switch (op) {
    case AMDGPU_VA_OP_MAP:
        for (uint32_t i = 0; i < g_nva; i++)                     /* (on top of another: refused, as Linux) */
            if (g_va[i].owner == owner && g_va[i].va < hi && lo < g_va[i].va + (uint64_t)g_va[i].pages * PAGE) return -E_INVAL;
        break;
    case AMDGPU_VA_OP_UNMAP:
        for (uint32_t i = 0; i < g_nva; i++)
            if (g_va[i].owner == owner && g_va[i].va == lo && g_va[i].handle == (o ? (uint32_t)(o - g_obj) + 1 : 0)) {
                va_take(s, &g_va[i], g_va[i].va, g_va[i].va + (uint64_t)g_va[i].pages * PAGE);
                memset(&g_va[i], 0, sizeof(va_t));
                while (g_nva && !g_va[g_nva - 1].owner) g_nva--;
                return 0;
            }
        return -E_NOENT;
    case AMDGPU_VA_OP_CLEAR:
        return va_clear(owner, s, lo, hi);
    case AMDGPU_VA_OP_REPLACE: {
        int r = va_clear(owner, s, lo, hi);
        if (r) return r;
        break; }
    }
    va_t* v = va_new();
    if (!v) return -E_NOSPC;
    if (va_put(s, o, lo, a->offset_in_bo, pages, a->flags) != 0) { memset(v, 0, sizeof(*v)); return -E_NOMEM; }
    *v = (va_t){ owner, o ? (uint32_t)(o - g_obj) + 1 : 0, a->flags, lo, a->offset_in_bo, pages };
    return 0;
}

/* a buffer let go: its mappings out of the app's space, its memory freed once
 * every job the app sent so far is done (whatever lists it gave) */
static int obj_close(int owner, obj_t* o, uspace_t* us) {
    /* (page by page: the app may have unmapped some, and not others. Some still there: it must not be freed) */
    if (o->map && us && uvm_forget_frames(us, o->map, o->phys, o->pages)) return -E_NOMEM;
    o->map = 0;
    space_t* s = space_of(owner, 0);
    uint32_t h = (uint32_t)(o - g_obj) + 1;
    for (uint32_t i = 0; s && i < g_nva; i++)
        if (g_va[i].owner == owner && g_va[i].handle == h) {
            va_take(s, &g_va[i], g_va[i].va, g_va[i].va + (uint64_t)g_va[i].pages * PAGE);
            memset(&g_va[i], 0, sizeof(va_t));
        }
    while (g_nva && !g_va[g_nva - 1].owner) g_nva--;
    o->free_after = o->last;
    if (s) fset_merge(&o->free_after, &s->last);
    if (fset_done(&o->free_after)) obj_free(o);
    else o->owner = -1;
    return 0;
}

/* ── contexts, lists, syncobjs ────────────────────────────────────── */
static ctx_t* ctx_get(int owner, uint32_t id) {
    if (!id || id > CTX_MAX || g_ctx[id - 1].owner != owner) return NULL;
    return &g_ctx[id - 1];
}
static sync_t* sync_get(int owner, uint32_t h) {
    if (!h || h > SYNC_MAX || g_sync[h - 1].owner != owner) return NULL;
    return &g_sync[h - 1];
}
static int sync_new(int owner, int ring, uint32_t seq, int signaled, uint32_t* h) {
    for (int i = 0; i < SYNC_MAX; i++)
        if (!g_sync[i].owner) { g_sync[i] = (sync_t){ owner, ring, seq, signaled }; *h = (uint32_t)i + 1; return 0; }
    return -E_NOMEM;
}
static int sync_done(const sync_t* y) { return y->signaled || (y->seq && done(y->ring, y->seq)); }

/* n handles read from an app's array of entries (size bytes each, the handle first) */
static int read_handles(int owner, uint64_t ptr, uint32_t n, uint32_t size, uint32_t* out) {
    if (n > LIST_BOS || size < 4 || size > 64) return -E_FAULT;
    uint8_t part[1024];                                 /* (as many entries at a time as fit) */
    uint32_t fit = (uint32_t)sizeof(part) / size;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t h;
        if (i % fit == 0 && !app_user_read(part, ptr + (uint64_t)i * size, (uint64_t)(n - i < fit ? n - i : fit) * size)) return -E_FAULT;
        memcpy(&h, part + (i % fit) * size, 4);
        if (!lookup(owner, h)) return -E_NOENT;
        out[i] = h;
    }
    return 0;
}

static int bo_list(int owner, union drm_amdgpu_bo_list* l) {
    struct drm_amdgpu_bo_list_in in = l->in;
    if (in.operation == AMDGPU_BO_LIST_OP_DESTROY) {
        if (!in.list_handle || in.list_handle > LIST_MAX || g_list[in.list_handle - 1].owner != owner) return -E_NOENT;
        kfree(g_list[in.list_handle - 1].h);
        memset(&g_list[in.list_handle - 1], 0, sizeof(list_t));
        return 0;
    }
    if (in.operation != AMDGPU_BO_LIST_OP_CREATE && in.operation != AMDGPU_BO_LIST_OP_UPDATE) return -E_INVAL;
    if (in.bo_number > LIST_BOS) return -E_INVAL;
    uint32_t* h = in.bo_number ? (uint32_t*)kmalloc(4u * in.bo_number) : NULL;
    if (in.bo_number && !h) return -E_NOMEM;
    int r = read_handles(owner, in.bo_info_ptr, in.bo_number, in.bo_info_size, h);
    if (r) { kfree(h); return r; }
    list_t* t = NULL;
    if (in.operation == AMDGPU_BO_LIST_OP_UPDATE) {
        if (!in.list_handle || in.list_handle > LIST_MAX || g_list[in.list_handle - 1].owner != owner) { kfree(h); return -E_NOENT; }
        t = &g_list[in.list_handle - 1];
        kfree(t->h);
    } else {
        for (int i = 0; i < LIST_MAX && !t; i++) if (!g_list[i].owner) t = &g_list[i];
        if (!t) { kfree(h); return -E_NOMEM; }
    }
    *t = (list_t){ owner, in.bo_number, h };
    l->out.list_handle = (uint32_t)(t - g_list) + 1;
    l->out._pad = 0;
    return 0;
}

/* ── submissions ───────────────────────────────────────────────────── */
#define CHUNKS_MAX 16
#define CHUNK_BYTES 65536u              /* (a list of dependencies or syncobjs: a few entries) */
/* a job: 0 (sent), < 0 (refused), or 1 - it must wait for *need first (jobs
 * on the other rings it depends on: its dependencies, its syncobjs, the last
 * jobs on the buffers it names - as amdgpu's implicit sync), nothing done */
static int cs_try(int owner, union drm_amdgpu_cs* cs, fset_t* need) {
    struct drm_amdgpu_cs_in in = cs->in;
    ctx_t* ctx = ctx_get(owner, in.ctx_id);
    if (!ctx) return -E_INVAL;
    uint64_t ptrs[CHUNKS_MAX];
    if (!in.num_chunks || in.num_chunks > CHUNKS_MAX || !app_user_read(ptrs, in.chunks, (uint64_t)in.num_chunks * 8)) return -E_INVAL;
    pol_ib_t ib[POL_MAX_IBS];
    uint32_t nib = 0, nbo = 0, nsin = 0, nsout = 0;
    uint32_t* bos = NULL;
    uint32_t sout[64];
    obj_t* uf = NULL;
    uint64_t uf_off = 0;
    int have_list = 0, r = 0, ring = -1;
    memset(need, 0, sizeof(*need));
    for (uint32_t i = 0; i < in.num_chunks && !r; i++) {
        struct drm_amdgpu_cs_chunk ch;
        if (!app_user_read(&ch, ptrs[i], sizeof(ch))) { r = -E_FAULT; break; }
        uint64_t bytes = (uint64_t)ch.length_dw * 4, d = ch.chunk_data;
        if (bytes > CHUNK_BYTES) { r = -E_INVAL; break; }
        switch (ch.chunk_id) {
        case AMDGPU_CHUNK_ID_IB: {
            struct drm_amdgpu_cs_chunk_ib c;
            if (bytes < sizeof(c) || nib == POL_MAX_IBS) { r = -E_INVAL; break; }
            if (!app_user_read(&c, d, sizeof(c))) { r = -E_FAULT; break; }
            int rg = ring_of(c.ip_type, c.ip_instance, c.ring);
            if (rg < 0 || (ring >= 0 && rg != ring) || (c.flags & AMDGPU_IB_FLAG_CE) ||
                !c.ib_bytes || (c.ib_bytes & 3) || c.ib_bytes / 4 > 0xFFFFF || (c.va_start & 3) ||
                (rg >= POL_RING_SDMA0 && (c.va_start & 31))) { r = -E_INVAL; break; }   /* (SDMA: 32-byte aligned) */
            ring = rg;
            ib[nib++] = (pol_ib_t){ c.va_start, c.ib_bytes / 4,
                                     rg != POL_RING_GFX || !(c.flags & AMDGPU_IB_FLAG_PREAMBLE) ? 0u : ctx->preamble ? 1u : 2u };
            break; }
        case AMDGPU_CHUNK_ID_FENCE: {
            struct drm_amdgpu_cs_chunk_fence f;
            if (bytes < sizeof(f)) { r = -E_INVAL; break; }
            if (!app_user_read(&f, d, sizeof(f))) { r = -E_FAULT; break; }
            uf = lookup(owner, f.handle);
            if (!uf) { r = -E_NOENT; break; }
            if ((f.offset & 7) || (uint64_t)f.offset + 8 > obj_bytes(uf)) { r = -E_INVAL; break; }
            uf_off = f.offset;
            break; }
        case AMDGPU_CHUNK_ID_BO_HANDLES: {
            struct drm_amdgpu_bo_list_in l;
            if (bytes < sizeof(l) || bos) { r = -E_INVAL; break; }
            if (!app_user_read(&l, d, sizeof(l))) { r = -E_FAULT; break; }
            if (l.bo_number > LIST_BOS) { r = -E_INVAL; break; }
            bos = (uint32_t*)kmalloc(4u * (l.bo_number ? l.bo_number : 1));
            if (!bos) { r = -E_NOMEM; break; }
            r = read_handles(owner, l.bo_info_ptr, l.bo_number, l.bo_info_size, bos);
            nbo = l.bo_number;
            have_list = 1;
            break; }
        case AMDGPU_CHUNK_ID_DEPENDENCIES: case AMDGPU_CHUNK_ID_SCHEDULED_DEPENDENCIES: {
            uint32_t n = (uint32_t)(bytes / sizeof(struct drm_amdgpu_cs_chunk_dep));
            for (uint32_t k = 0; k < n && !r; k++) {
                struct drm_amdgpu_cs_chunk_dep dp;
                if (!app_user_read(&dp, d + (uint64_t)k * sizeof(dp), sizeof(dp))) { r = -E_FAULT; break; }
                int rg = ring_of(dp.ip_type, dp.ip_instance, dp.ring);
                if (rg < 0 || !ctx_get(owner, dp.ctx_id)) { r = -E_INVAL; break; }
                fset_put(need, rg, (uint32_t)dp.handle);
            }
            break; }
        case AMDGPU_CHUNK_ID_SYNCOBJ_IN: case AMDGPU_CHUNK_ID_SYNCOBJ_OUT: {
            uint32_t n = (uint32_t)(bytes / sizeof(struct drm_amdgpu_cs_chunk_sem));
            int out = ch.chunk_id == AMDGPU_CHUNK_ID_SYNCOBJ_OUT;
            for (uint32_t k = 0; k < n && !r; k++) {
                struct drm_amdgpu_cs_chunk_sem sem;
                if (!app_user_read(&sem, d + (uint64_t)k * sizeof(sem), sizeof(sem))) { r = -E_FAULT; break; }
                uint32_t h = sem.handle;
                sync_t* y = sync_get(owner, h);
                if (!y || (out ? nsout : nsin) >= 64) { r = -E_INVAL; break; }
                if (!out && !y->signaled && !y->seq) { r = -E_INVAL; break; }   /* (nothing will ever signal it) */
                if (out) sout[nsout++] = h;
                else { nsin++; if (!y->signaled) fset_put(need, y->ring, y->seq); }
            }
            break; }
        default:
            r = -E_INVAL;                                   /* (timelines, gfx 11's shadow) */
        }
    }
    if (!r && !nib) r = -E_INVAL;
    if (!r && !have_list && in.bo_list_handle) {
        if (in.bo_list_handle > LIST_MAX || g_list[in.bo_list_handle - 1].owner != owner) r = -E_NOENT;
        else {
            list_t* l = &g_list[in.bo_list_handle - 1];
            for (uint32_t k = 0; k < l->n && !r; k++) if (!lookup(owner, l->h[k])) r = -E_NOENT;
            if (!r) {
                bos = (uint32_t*)kmalloc(4u * (l->n ? l->n : 1));
                if (!bos) r = -E_NOMEM;
                else { memcpy(bos, l->h, 4u * l->n); nbo = l->n; have_list = 1; }
            }
        }
    }
    space_t* s = r ? NULL : space_of(owner, 1);
    if (!r && !s) r = -E_NOSPC;
    /* what it waits for on the other rings (the same ring runs in order) */
    if (!r) {
        for (uint32_t k = 0; k < nbo; k++) fset_merge(need, &g_obj[bos[k] - 1].last);
        if (!have_list)
            for (uint32_t k = 0; k < g_nobj; k++) if (g_obj[k].owner == owner) fset_merge(need, &g_obj[k].last);
        if (uf) fset_merge(need, &uf->last);
        need->s[ring] = 0;
        if (!fset_done(need)) { kfree(bos); return 1; }
    }
    uint64_t uf_gpu = 0;
    if (!r && uf) {
        if (uf->domain == AMDGPU_GEM_DOMAIN_VRAM) uf_gpu = pol_gmc_vram_start() + uf->vram_off + uf_off;
        else {
            if (uf->uf_page < 0) {                           /* (the app's fence buffer: in the GART, for the ring) */
                int64_t at = uf->pages <= UF_MAX_PAGES ? find_run(g_ufmap, 0, UF_GART_PAGES, uf->pages, 1) : -1;
                if (at < 0) r = -E_NOSPC;
                else {
                    set_bits(g_ufmap, (uint32_t)at, uf->pages, 1);
                    uf->uf_page = (int32_t)(UF_GART_FIRST + (uint32_t)at);
                    if (!pol_gart_bind((uint32_t)uf->uf_page, uf->phys, uf->pages)) { set_bits(g_ufmap, (uint32_t)at, uf->pages, 0); uf->uf_page = -1; r = -E_NOSPC; }
                }
            }
            if (!r) uf_gpu = pol_gart_start() + (uint64_t)uf->uf_page * PAGE + uf_off;
        }
    }
    if (!r) {
        pol_gmc_hdp_flush();                                /* (the CPU's writes to video memory, for the GPU) */
        uint32_t next = pol_ring_last(ring) + 1;
        uint32_t seq = pol_ring_run(ring, pol_vm_id(s->vm), ctx->id, ib, nib, uf_gpu, next);
        if (!seq) { r = -E_IO; g_rejected++; }
        else {
            for (uint32_t k = 0; k < nib; k++) if (ib[k].preamble) ctx->preamble = 1;
            for (uint32_t k = 0; k < nbo; k++) fset_put(&g_obj[bos[k] - 1].last, ring, seq);
            if (!have_list)                                  /* (no list: everything it has) */
                for (uint32_t k = 0; k < g_nobj; k++) if (g_obj[k].owner == owner) fset_put(&g_obj[k].last, ring, seq);
            if (uf) fset_put(&uf->last, ring, seq);
            for (uint32_t k = 0; k < nsout; k++) { g_sync[sout[k] - 1].ring = ring; g_sync[sout[k] - 1].seq = seq; g_sync[sout[k] - 1].signaled = 0; }
            fset_put(&s->last, ring, seq);
            fset_put(&ctx->last, ring, seq);
            cs->out.handle = seq;
            g_submits++;
        }
    }
    kfree(bos);
    return r;
}
static int cs_submit(int owner, union drm_amdgpu_cs* cs) {
    for (int pass = 0; pass < 8; pass++) {           /* (the request read again after each wait: the app may have changed things) */
        fset_t need;
        int r = cs_try(owner, cs, &need);
        if (r != 1) return r;
        if (wait_fset(&need, 10000) != 0) return -E_BUSY;
    }
    return -E_BUSY;
}

/* ── INFO ──────────────────────────────────────────────────────────── */
static int put(const struct drm_amdgpu_info* q, const void* v, uint32_t n) {
    uint32_t c = q->return_size < n ? q->return_size : n;
    return app_user_write(q->return_pointer, v, c) ? 0 : -E_FAULT;
}

static void dev_info(struct drm_amdgpu_info_device* d) {
    const pol_gfx_cfg_t* cf = pol_gfx_config();
    memset(d, 0, sizeof(*d));
    uint32_t rev = (rad_rd(g_card, 0xfc3 * 4) >> 28) & 0xF;  /* (PCIE_EFUSE4: STRAP_BIF_ATI_REV_ID) */
    d->device_id = g_card->pci.device;
    d->chip_rev = rev;
    d->external_rev = rev + (g_card->family == CHIP_POLARIS10 ? 0x50 : g_card->family == CHIP_POLARIS11 ? 0x5A : 0x64);
    d->pci_rev = pci_read32(g_card->pci.bus, g_card->pci.dev, g_card->pci.fn, 0x08) & 0xFF;
    d->family = AMDGPU_FAMILY_VI;
    d->num_shader_engines = cf->num_se;
    d->num_shader_arrays_per_engine = cf->sh_per_se;
    d->gpu_counter_freq = (g_card->clk.ref_freq ? g_card->clk.ref_freq : 10000) * 10;    /* (kHz: vi_get_xclk) */
    d->max_engine_clock = (uint64_t)g_card->clk.default_sclk * 10;
    d->max_memory_clock = (uint64_t)g_card->clk.default_mclk * 10;
    d->cu_active_number = cf->cu_active;
    d->cu_ao_mask = cf->ao_mask;
    for (int i = 0; i < 4; i++) for (int j = 0; j < 4; j++) { d->cu_bitmap[i][j] = cf->cu_bitmap[i][j]; d->cu_ao_bitmap[i][j] = cf->ao_bitmap[i][j]; }
    d->enabled_rb_pipes_mask = cf->rb_mask;
    d->num_rb_pipes = cf->rb_per_se * cf->num_se;
    d->num_hw_gfx_contexts = 8;
    d->ids_flags = 0;
    d->virtual_address_offset = VA_START;
    d->virtual_address_max = VA_END;
    d->virtual_address_alignment = PAGE;
    d->pte_fragment_size = PAGE;                              /* (no fragments) */
    d->gart_page_size = PAGE;
    d->ce_ram_size = 0x8000;
    d->vram_type = AMDGPU_VRAM_TYPE_GDDR5;
    uint32_t ramcfg = cf->mc_arb_ramcfg, chmap = rad_rd(g_card, 0x801 * 4);   /* (gmc_v8_0_mc_init) */
    static const uint8_t chans[16] = { 1, 2, 4, 8, 3, 6, 10, 12, 16, 0, 0, 0, 0, 0, 0, 0 };
    d->vram_bit_width = chans[(chmap >> 12) & 0xF] * ((ramcfg & 0x100) ? 64u : 32u);
    d->gc_double_offchip_lds_buf = 1;
    d->wave_front_size = 64;
    d->num_shader_visible_vgprs = 256;
    d->num_cu_per_sh = cf->cu_per_sh;
    d->num_tcc_blocks = cf->tcc;
    d->gs_vgt_table_depth = 32;
    d->gs_prim_buffer_depth = 1792;
    d->max_gs_waves_per_vgt = 32;
}

static int info(struct drm_amdgpu_info* q) {
    switch (q->query) {
    case AMDGPU_INFO_ACCEL_WORKING: { uint32_t v = 1; return put(q, &v, 4); }
    case AMDGPU_INFO_HW_IP_INFO: {
        if (q->query_hw_ip.type >= AMDGPU_HW_IP_NUM || q->query_hw_ip.ip_instance) return -E_INVAL;
        struct drm_amdgpu_info_hw_ip ip;
        memset(&ip, 0, sizeof(ip));
        if (q->query_hw_ip.type == AMDGPU_HW_IP_GFX || q->query_hw_ip.type == AMDGPU_HW_IP_COMPUTE) {
            ip.hw_ip_version_major = 8;                      /* (gfx_v8_0's) */
            ip.hw_ip_version_minor = 0;
            ip.ib_start_alignment = 32;
            ip.ib_size_alignment = 32;
            ip.available_rings = pol_ring_ready(q->query_hw_ip.type == AMDGPU_HW_IP_GFX ? POL_RING_GFX : POL_RING_COMPUTE);
        } else if (q->query_hw_ip.type == AMDGPU_HW_IP_DMA) {
            ip.hw_ip_version_major = 3;                      /* (sdma_v3_0's) */
            ip.hw_ip_version_minor = 0;
            ip.ib_start_alignment = 256;
            ip.ib_size_alignment = 4;
            ip.available_rings = (uint32_t)pol_ring_ready(POL_RING_SDMA0) | (uint32_t)pol_ring_ready(POL_RING_SDMA1) << 1;
        }
        return put(q, &ip, sizeof(ip));
    }
    case AMDGPU_INFO_HW_IP_COUNT: {
        if (q->query_hw_ip.type >= AMDGPU_HW_IP_NUM) return -E_INVAL;
        uint32_t t = q->query_hw_ip.type;
        uint32_t v = t == AMDGPU_HW_IP_GFX ? (uint32_t)pol_ring_ready(POL_RING_GFX) :
                     t == AMDGPU_HW_IP_COMPUTE ? (uint32_t)pol_ring_ready(POL_RING_COMPUTE) :
                     t == AMDGPU_HW_IP_DMA ? (uint32_t)(pol_ring_ready(POL_RING_SDMA0) || pol_ring_ready(POL_RING_SDMA1)) : 0;
        return put(q, &v, 4);
    }
    case AMDGPU_INFO_TIMESTAMP: { uint64_t v = pol_gfx_clock(); return put(q, &v, 8); }
    case AMDGPU_INFO_FW_VERSION: {
        struct drm_amdgpu_info_firmware f = { 0, 0 };
        pol_fw_t w;
        int which = q->query_fw.fw_type == AMDGPU_INFO_FW_GFX_ME ? 0 : q->query_fw.fw_type == AMDGPU_INFO_FW_GFX_PFP ? 1 :
                    q->query_fw.fw_type == AMDGPU_INFO_FW_GFX_CE ? 2 : q->query_fw.fw_type == AMDGPU_INFO_FW_GFX_RLC ? 3 : -1;
        if (q->query_fw.fw_type > AMDGPU_INFO_FW_VPE) return -E_INVAL;
        if (which >= 0 && pol_gfx_fw(which, &w) == 0) { f.ver = w.version; f.feature = w.feature; }
        if ((q->query_fw.fw_type == AMDGPU_INFO_FW_GFX_MEC && q->query_fw.index <= 1 && pol_ring_fw(0, &w) == 0) ||
            (q->query_fw.fw_type == AMDGPU_INFO_FW_SDMA && q->query_fw.index <= 1 && pol_ring_fw(1 + (int)q->query_fw.index, &w) == 0)) {
            f.ver = w.version;                               /* (MEC 2 runs MEC 1's microcode) */
            f.feature = w.feature;
        }
        return put(q, &f, sizeof(f));                        /* (the rest: not loaded - 0) */
    }
    case AMDGPU_INFO_NUM_BYTES_MOVED: case AMDGPU_INFO_NUM_EVICTIONS: case AMDGPU_INFO_NUM_VRAM_CPU_PAGE_FAULTS: {
        uint64_t v = 0; return put(q, &v, 8);
    }
    case AMDGPU_INFO_VRAM_USAGE: return put(q, &g_vram_used, 8);
    case AMDGPU_INFO_VIS_VRAM_USAGE: return put(q, &g_vis_used, 8);
    case AMDGPU_INFO_GTT_USAGE: return put(q, &g_gtt_used, 8);
    case AMDGPU_INFO_GDS_CONFIG: {
        struct drm_amdgpu_info_gds g = { 4096, 4096, 65536, 16, 16, 4, 4, 0 };   /* (gfx_v8_0_set_gds_init) */
        return put(q, &g, sizeof(g));
    }
    case AMDGPU_INFO_VRAM_GTT: {
        struct drm_amdgpu_info_vram_gtt v = { (g_vis_hi - g_vis_lo) + (g_inv_hi - g_inv_lo), g_vis_hi - g_vis_lo, g_gtt_size };
        return put(q, &v, sizeof(v));
    }
    case AMDGPU_INFO_MEMORY: {
        struct drm_amdgpu_memory_info m;
        uint64_t vram = (g_vis_hi - g_vis_lo) + (g_inv_hi - g_inv_lo), vis = g_vis_hi - g_vis_lo;
        m.vram = (struct drm_amdgpu_heap_info){ vram, vram, g_vram_used, vram * 3 / 4 };
        m.cpu_accessible_vram = (struct drm_amdgpu_heap_info){ vis, vis, g_vis_used, vis * 3 / 4 };
        m.gtt = (struct drm_amdgpu_heap_info){ g_gtt_size, g_gtt_size, g_gtt_used, g_gtt_size * 3 / 4 };
        return put(q, &m, sizeof(m));
    }
    case AMDGPU_INFO_READ_MMR_REG: {
        uint32_t n = q->read_mmr_reg.count, se = q->read_mmr_reg.instance & 0xFF, sh = (q->read_mmr_reg.instance >> 8) & 0xFF;
        if (!n || n > 128) return -E_INVAL;
        uint32_t s = se == 0xFF ? 0xFFFFFFFFu : se, h = sh == 0xFF ? 0xFFFFFFFFu : sh;
        uint32_t v[128];
        for (uint32_t i = 0; i < n; i++)
            if (pol_gfx_read_reg(q->read_mmr_reg.dword_offset + i, s, h, &v[i]) != 0) return -E_FAULT;   /* (as Linux) */
        return put(q, v, n * 4);
    }
    case AMDGPU_INFO_DEV_INFO: {
        struct drm_amdgpu_info_device d;
        dev_info(&d);
        return put(q, &d, sizeof(d));
    }
    case AMDGPU_INFO_VRAM_LOST_COUNTER: { uint32_t v = 0; return put(q, &v, 4); }
    case AMDGPU_INFO_MAX_IBS: {
        uint32_t v[AMDGPU_HW_IP_NUM];
        memset(v, 0, sizeof(v));
        v[AMDGPU_HW_IP_GFX] = POL_MAX_IBS;
        return put(q, v, sizeof(v));
    }
    /* no displays here (CRTC_FROM_ID), no video engines, sensors, RAS, BIOS image */
    default: return -E_INVAL;
    }
}

/* ── waits ─────────────────────────────────────────────────────────── */
static int wait_fences(int owner, union drm_amdgpu_wait_fences* w) {
    struct drm_amdgpu_wait_fences_in in = w->in;
    if (!in.fence_count || in.fence_count > 1024) return -E_INVAL;
    int rc = 0;
    struct drm_amdgpu_fence* f = (struct drm_amdgpu_fence*)u_array(in.fences, (uint64_t)in.fence_count * sizeof(*f), &rc);
    if (!f) return rc;
    for (uint32_t i = 0; i < in.fence_count; i++) {
        int rg = ring_of(f[i].ip_type, f[i].ip_instance, f[i].ring);
        if (!ctx_get(owner, f[i].ctx_id) || rg < 0) { kfree(f); return -E_INVAL; }
        f[i].ring = (uint32_t)rg;                            /* (from here on: POL_RING_*) */
    }
    uint32_t ms = ms_until(in.timeout_ns), t0 = timer_ms();
    for (;;) {
        uint32_t ready_n = 0, first = 0xFFFFFFFFu;
        for (uint32_t i = 0; i < in.fence_count; i++)
            if (done((int)f[i].ring, (uint32_t)f[i].seq_no)) { ready_n++; if (first == 0xFFFFFFFFu) first = i; }
        int ok = in.wait_all ? ready_n == in.fence_count : ready_n > 0;
        if (ok || (ms != WAIT_FOREVER_MS && timer_ms() - t0 >= ms)) {
            w->out.status = (uint32_t)ok;                    /* (1: signaled - as Linux) */
            w->out.first_signaled = ok && first != 0xFFFFFFFFu ? first : 0;
            kfree(f);
            return 0;
        }
        unlock();
        task_sleep_ms(1);
        lock();
    }
}

static int sync_wait(int owner, struct drm_syncobj_wait* w) {
    if (!w->count_handles || w->count_handles > 1024) return -E_FAULT;
    int rc = 0;
    uint32_t* hs = (uint32_t*)u_array(w->handles, (uint64_t)w->count_handles * 4, &rc);
    if (!hs) return rc;
    int all = (w->flags & DRM_SYNCOBJ_WAIT_FLAGS_WAIT_ALL) != 0;
    uint32_t ms = w->timeout_nsec < 0 ? 0 : ms_until((uint64_t)w->timeout_nsec), t0 = timer_ms();
    for (;;) {
        uint32_t n = 0, first = 0, unsubmitted = 0;
        for (uint32_t k = 0; k < w->count_handles; k++) {
            sync_t* y = sync_get(owner, hs[k]);
            if (!y) { rc = -E_INVAL; goto out; }             /* (or destroyed meanwhile) */
            if (!y->signaled && !y->seq) unsubmitted = 1;
            if (sync_done(y)) { if (!n) first = k; n++; }
        }
        if (all ? n == w->count_handles : n > 0) { w->first_signaled = first; break; }
        if (unsubmitted && !(w->flags & DRM_SYNCOBJ_WAIT_FLAGS_WAIT_FOR_SUBMIT)) { rc = -E_INVAL; break; }
        if (ms != WAIT_FOREVER_MS && timer_ms() - t0 >= ms) { rc = -E_TIME; break; }
        unlock();
        task_sleep_ms(1);
        lock();
    }
out:
    kfree(hs);
    return rc;
}

/* ── the requests ──────────────────────────────────────────────────── */
static int copy_str(uint64_t len, uint64_t dst, const char* s) {
    uint64_t n = strlen(s);
    if (dst && len) {
        if (!app_user_write(dst, s, n < len ? n : len)) return -1;
    }
    return (int)n;
}

static int ioctl_amdgpu(int owner, unsigned nr, void* arg, uspace_t* us) {
    switch (nr) {
    case DRM_AMDGPU_GEM_CREATE: return obj_create(owner, (union drm_amdgpu_gem_create*)arg);
    case DRM_AMDGPU_GEM_MMAP: {
        union drm_amdgpu_gem_mmap* m = (union drm_amdgpu_gem_mmap*)arg;
        obj_t* o = lookup(owner, m->in.handle);
        if (!o) return -E_NOENT;
        if (!o->phys || !us) return -E_INVAL;               /* (video memory past the CPU's window) */
        if (!o->map) {
            o->map = uvm_map_frames(us, o->phys, o->pages, UVM_READ | UVM_WRITE, o->domain == AMDGPU_GEM_DOMAIN_VRAM);
            if (!o->map) return -E_NOMEM;
        }
        m->out.addr_ptr = (uint64_t)o->map;                 /* (Banana OS: the address itself) */
        return 0;
    }
    case DRM_AMDGPU_CTX: {
        union drm_amdgpu_ctx* c = (union drm_amdgpu_ctx*)arg;
        struct drm_amdgpu_ctx_in in = c->in;
        memset(&c->out, 0, sizeof(c->out));
        switch (in.op) {
        case AMDGPU_CTX_OP_ALLOC_CTX:
            for (int i = 0; i < CTX_MAX; i++)
                if (!g_ctx[i].owner) { g_ctx[i] = (ctx_t){ owner, { { 0 } }, ++g_ctx_ids, 0 }; c->out.alloc.ctx_id = (uint32_t)i + 1; return 0; }
            return -E_NOMEM;
        case AMDGPU_CTX_OP_FREE_CTX: {
            ctx_t* x = ctx_get(owner, in.ctx_id);
            if (!x) return -E_INVAL;
            memset(x, 0, sizeof(*x));
            return 0;
        }
        case AMDGPU_CTX_OP_QUERY_STATE: case AMDGPU_CTX_OP_QUERY_STATE2:
            if (!ctx_get(owner, in.ctx_id)) return -E_INVAL;
            return 0;                                       /* (never reset: no hang recovery yet) */
        case AMDGPU_CTX_OP_GET_STABLE_PSTATE: case AMDGPU_CTX_OP_SET_STABLE_PSTATE:
            return ctx_get(owner, in.ctx_id) ? 0 : -E_INVAL;
        }
        return -E_INVAL;
    }
    case DRM_AMDGPU_BO_LIST: return bo_list(owner, (union drm_amdgpu_bo_list*)arg);
    case DRM_AMDGPU_CS: return cs_submit(owner, (union drm_amdgpu_cs*)arg);
    case DRM_AMDGPU_INFO: return info((struct drm_amdgpu_info*)arg);
    case DRM_AMDGPU_GEM_METADATA: {
        struct drm_amdgpu_gem_metadata* m = (struct drm_amdgpu_gem_metadata*)arg;
        obj_t* o = lookup(owner, m->handle);
        if (!o) return -E_NOENT;
        if (m->op == AMDGPU_GEM_METADATA_OP_SET_METADATA) {
            if (m->data.data_size_bytes > sizeof(m->data.data)) return -E_INVAL;
            uint32_t* d = m->data.data_size_bytes ? (uint32_t*)kmalloc(m->data.data_size_bytes) : NULL;
            if (m->data.data_size_bytes && !d) return -E_NOMEM;
            if (d) memcpy(d, m->data.data, m->data.data_size_bytes);
            kfree(o->meta);
            o->meta = d;
            o->meta_n = m->data.data_size_bytes;
            o->tiling = m->data.tiling_info;
            return 0;
        }
        if (m->op == AMDGPU_GEM_METADATA_OP_GET_METADATA) {
            m->data.flags = 0;
            m->data.tiling_info = o->tiling;
            m->data.data_size_bytes = o->meta_n;
            if (o->meta_n) memcpy(m->data.data, o->meta, o->meta_n);
            return 0;
        }
        return -E_INVAL;
    }
    case DRM_AMDGPU_GEM_WAIT_IDLE: {
        union drm_amdgpu_gem_wait_idle* w = (union drm_amdgpu_gem_wait_idle*)arg;
        obj_t* o = lookup(owner, w->in.handle);
        if (!o) return -E_NOENT;
        uint32_t ms = ms_until(w->in.timeout);
        int busy = wait_fset(&o->last, ms) != 0;
        o = &g_obj[w->in.handle - 1];
        uint32_t dom = o->domain;
        w->out.status = (uint32_t)busy;                     /* (1: still busy - as Linux) */
        w->out.domain = dom;
        return 0;
    }
    case DRM_AMDGPU_GEM_VA: return gem_va(owner, (struct drm_amdgpu_gem_va*)arg);
    case DRM_AMDGPU_WAIT_CS: {
        union drm_amdgpu_wait_cs* w = (union drm_amdgpu_wait_cs*)arg;
        struct drm_amdgpu_wait_cs_in in = w->in;
        ctx_t* x = ctx_get(owner, in.ctx_id);
        int rg = ring_of(in.ip_type, in.ip_instance, in.ring);
        if (!x || rg < 0) return -E_INVAL;
        uint32_t seq = in.handle == ~0ull ? x->last.s[rg] : (uint32_t)in.handle;
        int busy = wait_one(rg, seq, ms_until(in.timeout)) != 0;
        w->out.status = (uint64_t)busy;                     /* (1: not yet) */
        return 0;
    }
    case DRM_AMDGPU_GEM_OP: {
        struct drm_amdgpu_gem_op* op = (struct drm_amdgpu_gem_op*)arg;
        obj_t* o = lookup(owner, op->handle);
        if (!o) return -E_NOENT;
        if (op->op == AMDGPU_GEM_OP_GET_GEM_CREATE_INFO) {
            struct drm_amdgpu_gem_create_in c = o->made;
            c.bo_size = obj_bytes(o);
            return app_user_write(op->value, &c, sizeof(c)) ? 0 : -E_FAULT;
        }
        if (op->op == AMDGPU_GEM_OP_SET_PLACEMENT) {
            if (op->value & ~(uint64_t)(AMDGPU_GEM_DOMAIN_CPU | AMDGPU_GEM_DOMAIN_GTT | AMDGPU_GEM_DOMAIN_VRAM)) return -E_INVAL;
            o->made.domains = op->value;                     /* (kept where it is: no moving yet) */
            return 0;
        }
        return -E_INVAL;
    }
    case DRM_AMDGPU_GEM_USERPTR: return -E_INVAL;          /* (not there: Mesa then copies) */
    case DRM_AMDGPU_WAIT_FENCES: return wait_fences(owner, (union drm_amdgpu_wait_fences*)arg);
    case DRM_AMDGPU_VM: {
        union drm_amdgpu_vm* v = (union drm_amdgpu_vm*)arg;
        if (v->in.op != AMDGPU_VM_OP_RESERVE_VMID && v->in.op != AMDGPU_VM_OP_UNRESERVE_VMID) return -E_INVAL;
        return space_of(owner, 1) ? 0 : -E_NOSPC;           /* (an app keeps its context anyway) */
    }
    case DRM_AMDGPU_FENCE_TO_HANDLE: {
        union drm_amdgpu_fence_to_handle* f = (union drm_amdgpu_fence_to_handle*)arg;
        int rg = ring_of(f->in.fence.ip_type, f->in.fence.ip_instance, f->in.fence.ring);
        if (!ctx_get(owner, f->in.fence.ctx_id) || rg < 0) return -E_INVAL;
        if (f->in.what != AMDGPU_FENCE_TO_HANDLE_GET_SYNCOBJ) return -E_OPNOTSUPP;   /* (no file descriptors for them) */
        uint32_t seq = (uint32_t)f->in.fence.seq_no, h;
        int r = sync_new(owner, rg, seq, seq == 0, &h);
        if (r) return r;
        memset(f, 0, sizeof(*f));
        f->out.handle = h;
        return 0;
    }
    case DRM_AMDGPU_SCHED: return -E_PERM;                  /* (DRM master's: priorities) */
    }
    return -E_INVAL;
}

static int ioctl_core(int owner, unsigned nr, void* arg, uspace_t* us) {
    switch (nr) {
    case DRM_NR_VERSION: {
        struct drm_version* v = (struct drm_version*)arg;
        v->version_major = 3; v->version_minor = 27; v->version_patchlevel = 0;   /* (what radeonsi needs: Linux 4.20's) */
        int a = copy_str(v->name_len, v->name, "amdgpu");
        int b = copy_str(v->date_len, v->date, "20150101");
        int c = copy_str(v->desc_len, v->desc, "AMD GPU (Banana OS)");
        if (a < 0 || b < 0 || c < 0) return -E_FAULT;
        v->name_len = (uint64_t)a; v->date_len = (uint64_t)b; v->desc_len = (uint64_t)c;
        return 0;
    }
    case DRM_NR_GEM_CLOSE: {
        uint32_t h = ((struct drm_gem_close*)arg)->handle;
        obj_t* o = lookup(owner, h);
        if (!o) return -E_NOENT;
        if (wait_fset(&o->last, 10000) != 0) return -E_BUSY;    /* (its mappings go: its jobs done first) */
        if (!(o = lookup(owner, h))) return -E_NOENT;           /* (another thread of the app's closed it meanwhile) */
        return obj_close(owner, o, us);
    }
    case DRM_NR_GET_CAP: {
        struct drm_get_cap* c = (struct drm_get_cap*)arg;
        c->value = c->capability == DRM_CAP_SYNCOBJ ? 1 : 0;
        return 0;
    }
    case DRM_NR_SET_CLIENT_CAP: return 0;
    case DRM_NR_SYNCOBJ_CREATE: {
        struct drm_syncobj_create* c = (struct drm_syncobj_create*)arg;
        return sync_new(owner, POL_RING_GFX, 0, (c->flags & DRM_SYNCOBJ_CREATE_SIGNALED) != 0, &c->handle);
    }
    case DRM_NR_SYNCOBJ_DESTROY: {
        sync_t* y = sync_get(owner, ((struct drm_syncobj_destroy*)arg)->handle);
        if (!y) return -E_INVAL;
        memset(y, 0, sizeof(*y));
        return 0;
    }
    case DRM_NR_SYNCOBJ_RESET: case DRM_NR_SYNCOBJ_SIGNAL: {
        struct drm_syncobj_array* a = (struct drm_syncobj_array*)arg;
        if (a->count_handles > 1024) return -E_FAULT;
        if (!a->count_handles) return 0;
        int rc = 0;
        uint32_t* hs = (uint32_t*)u_array(a->handles, (uint64_t)a->count_handles * 4, &rc);
        if (!hs) return rc;
        for (uint32_t k = 0; k < a->count_handles; k++) if (!sync_get(owner, hs[k])) { kfree(hs); return -E_INVAL; }
        for (uint32_t k = 0; k < a->count_handles; k++) { g_sync[hs[k] - 1].seq = 0; g_sync[hs[k] - 1].signaled = nr == DRM_NR_SYNCOBJ_SIGNAL; }
        kfree(hs);
        return 0;
    }
    case DRM_NR_SYNCOBJ_WAIT: return sync_wait(owner, (struct drm_syncobj_wait*)arg);
    case DRM_NR_GET_MAGIC: case DRM_NR_GEM_FLINK: case DRM_NR_GEM_OPEN:
    case DRM_NR_PRIME_TO_FD: case DRM_NR_PRIME_TO_HANDLE: case DRM_NR_SYNCOBJ_TO_FD: case DRM_NR_SYNCOBJ_FROM_FD:
        return -E_OPNOTSUPP;
    }
    return -E_NOTTY;
}

int amd_drm_ioctl(int owner, unsigned long req, void* arg) {
    if (DRM_TYPE(req) != 'd') return -E_NOTTY;
    unsigned nr = DRM_NR(req), size = DRM_SIZE(req);
    /* (the request is copied: the app's other threads may change theirs meanwhile) */
    uint64_t k[64];
    memset(k, 0, sizeof(k));
    if (size > sizeof(k) || !app_user_read(k, (uint64_t)(uintptr_t)arg, size)) return -E_FAULT;
    lock();
    int r = ready();
    if (r) { unlock(); return r; }
    uspace_t* us = app_user_space();
    if (nr >= DRM_COMMAND_BASE && nr < DRM_COMMAND_BASE + 0x40) r = ioctl_amdgpu(owner, nr - DRM_COMMAND_BASE, k, us);
    else r = ioctl_core(owner, nr, k, us);
    uint32_t vmid; uint64_t va;
    while (pol_vm_fault(&vmid, &va)) {                      /* (an app's job reached outside its space) */
        g_faults++;
        klog("amdgpu drm: a job in VM context %u reached %llx, outside its mappings\n", vmid, (unsigned long long)va);
    }
    unlock();
    if (((req >> 30) & 2) && !app_user_write((uint64_t)(uintptr_t)arg, k, size)) return -E_FAULT;    /* (_IOC_READ: the answer back) */
    return r;
}

int amd_drm_active(void) {
    radeon_t* c = gpu_radeon_card();
    return c && RAD_IS_POLARIS(c->family);
}

void amd_drm_release(int owner) {
    if (!g_up) return;
    lock();
    space_t* s = space_of(owner, 0);
    if (s) wait_fset(&s->last, 10000);                      /* (its jobs done before its space goes) */
    for (uint32_t i = 0; i < g_nobj; i++)
        if (g_obj[i].owner == owner) { g_obj[i].map = 0; obj_close(owner, &g_obj[i], NULL); }   /* (its address space is going away) */
    for (int i = 0; i < CTX_MAX; i++) if (g_ctx[i].owner == owner) memset(&g_ctx[i], 0, sizeof(ctx_t));
    for (int i = 0; i < LIST_MAX; i++) if (g_list[i].owner == owner) { kfree(g_list[i].h); memset(&g_list[i], 0, sizeof(list_t)); }
    for (int i = 0; i < SYNC_MAX; i++) if (g_sync[i].owner == owner) memset(&g_sync[i], 0, sizeof(sync_t));
    for (uint32_t i = 0; i < g_nva; i++) if (g_va[i].owner == owner) memset(&g_va[i], 0, sizeof(va_t));   /* (PRT ones) */
    while (g_nva && !g_va[g_nva - 1].owner) g_nva--;
    s = space_of(owner, 0);
    if (s) {                                                /* (its context back) */
        pol_vm_destroy(s->vm);
        memset(s, 0, sizeof(*s));
    }
    retire();
    unlock();
}

void amd_drm_stats(char* buf, int cap) {
    uint32_t live = 0, spaces = 0;
    for (uint32_t i = 0; g_obj && i < g_nobj; i++) if (g_obj[i].owner > 0) live++;
    for (int i = 0; i < SPACES; i++) if (g_space[i].owner) spaces++;
    ksnprintf(buf, (size_t)cap, "%u buffers, video memory %llu KiB, GTT %llu KiB; %u apps' address spaces; %u submissions (%u refused), %u faults",
              live, (unsigned long long)(g_vram_used >> 10), (unsigned long long)(g_gtt_used >> 10), spaces, g_submits, g_rejected, g_faults);
}

#else
int  amd_drm_ioctl(int owner, unsigned long req, void* arg) { (void)owner; (void)req; (void)arg; return -19; }
int  amd_drm_active(void) { return 0; }
void amd_drm_release(int owner) { (void)owner; }
void amd_drm_stats(char* buf, int cap) { ksnprintf(buf, (size_t)cap, "64-bit Banana OS only"); }
#endif

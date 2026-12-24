/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifdef __x86_64__
#include "kshm.h"
#include "kheap.h"
#include "kstring.h"
#include "spinlock.h"
#include "upage.h"
#include "uvm.h"

struct kshm {
    volatile int refs;
    spinlock_t   lock;
    uint64_t     size;                 /* bytes (ftruncate, writes) */
    uint32_t     pages, cap;           /* pages made; room in phys[] */
    uint64_t*    phys;                 /* each page's address (the kernel's: identity) */
    int          maps;                 /* mappings of it now (kshm_map - kshm_unmap / release) */
    int          wmaps;                /* ... of them writable (no KSHM_SEAL_WRITE while there are) */
    int          seals;                /* KSHM_SEAL_* */
    void*        block;                /* (kshm_wrap: the pages are this block's, */
    void         (*gone)(void*);       /*  given back with this) */
    char         name[32];
};

#define MAPS 2048
typedef struct { uspace_t* us; uintptr_t addr; uint32_t pages, first; uint64_t frame0; kshm_t* s; int w; } map_t;
static map_t g_map[MAPS];
static spinlock_t g_map_lock;
static volatile uint64_t g_total;      /* bytes of pages all memory files hold */

kshm_t* kshm_new(const char* name) {
    kshm_t* s = (kshm_t*)kmalloc(sizeof(kshm_t));
    if (!s) return NULL;
    memset(s, 0, sizeof(*s));
    s->refs = 1;
    if (name) {
        size_t n = strlen(name);
        if (n >= sizeof(s->name)) n = sizeof(s->name) - 1;
        memcpy(s->name, name, n);
    }
    return s;
}

kshm_t* kshm_wrap(void* mem, size_t bytes, void (*gone)(void*)) {
    if (!mem || !bytes || !gone || ((uintptr_t)mem & 4095) || (bytes & 4095) || bytes > KSHM_MAX_BYTES) return NULL;
    uint32_t n = (uint32_t)(bytes / 4096);
    kshm_t* s = kshm_new("");
    if (!s) return NULL;
    s->phys = (uint64_t*)kmalloc(sizeof(uint64_t) * n);
    if (!s->phys) { kfree(s); return NULL; }
    for (uint32_t i = 0; i < n; i++) s->phys[i] = (uint64_t)(uintptr_t)mem + (uint64_t)i * 4096u;
    s->pages = s->cap = n;
    s->size = bytes;
    s->seals = KSHM_SEAL_SEAL | KSHM_SEAL_SHRINK | KSHM_SEAL_GROW;
    s->block = mem;
    s->gone = gone;
    __sync_fetch_and_add(&g_total, (uint64_t)bytes);
    return s;
}

void kshm_ref(kshm_t* s) { if (s) __sync_fetch_and_add(&s->refs, 1); }

void kshm_put(kshm_t* s) {
    if (!s || __sync_sub_and_fetch(&s->refs, 1) > 0) return;
    if (s->block) s->gone(s->block);
    else for (uint32_t i = 0; i < s->pages; i++) upage_free((void*)(uintptr_t)s->phys[i]);
    __sync_fetch_and_sub(&g_total, (uint64_t)s->pages * 4096u);
    kfree(s->phys);
    kfree(s);
}

uint64_t kshm_size(kshm_t* s) { return s ? s->size : 0; }

int kshm_seals(kshm_t* s) { return s ? s->seals : 0; }

int kshm_add_seals(kshm_t* s, int seals) {
    if (!s) return -9;
    if (seals & ~(KSHM_SEAL_SEAL | KSHM_SEAL_SHRINK | KSHM_SEAL_GROW | KSHM_SEAL_WRITE)) return -22;
    uintptr_t fl = spin_lock_irq(&s->lock);
    int rc = 0;
    if (s->seals & KSHM_SEAL_SEAL) rc = -1;
    else if ((seals & KSHM_SEAL_WRITE) && s->wmaps) rc = -16;
    else s->seals |= seals;
    spin_unlock_irq(&s->lock, fl);
    return rc;
}
uint64_t kshm_total(void) { return g_total; }

int kshm_resize(kshm_t* s, uint64_t size) {
    if (!s) return -9;
    if (size > KSHM_MAX_BYTES) return -27;
    uint32_t want = (uint32_t)((size + 4095) / 4096);
    uintptr_t fl = spin_lock_irq(&s->lock);
    uint32_t have = s->pages;
    if ((size < s->size && (s->seals & KSHM_SEAL_SHRINK)) || (size > s->size && (s->seals & KSHM_SEAL_GROW))) {
        spin_unlock_irq(&s->lock, fl);
        return -1;
    }
    if (want < have && s->maps) { spin_unlock_irq(&s->lock, fl); return -16; }   /* (mapped: its pages stay) */
    if (want <= have) {
        /* smaller: the pages past the end go; the last one's tail is cleared
         * (a later growth shows zeros there, as on Linux) */
        uint64_t* gone = NULL;
        uint32_t ng = have - want;
        if (ng) {
            gone = (uint64_t*)kmalloc(sizeof(uint64_t) * ng);
            if (!gone) { spin_unlock_irq(&s->lock, fl); return -12; }
            memcpy(gone, s->phys + want, sizeof(uint64_t) * ng);
            s->pages = want;
        }
        if (size & 4095) memset((uint8_t*)(uintptr_t)s->phys[want - 1] + (size & 4095), 0, 4096 - (size & 4095));
        s->size = size;
        spin_unlock_irq(&s->lock, fl);
        for (uint32_t i = 0; i < ng; i++) upage_free((void*)(uintptr_t)gone[i]);
        if (ng) __sync_fetch_and_sub(&g_total, (uint64_t)ng * 4096u);
        kfree(gone);
        return 0;
    }
    spin_unlock_irq(&s->lock, fl);
    /* bigger: the new pages (zeroed) made first, without the lock */
    uint32_t add = want - have;
    if (g_total + (uint64_t)add * 4096u > KSHM_MAX_TOTAL) return -12;
    uint64_t* np = (uint64_t*)kmalloc(sizeof(uint64_t) * add);
    if (!np) return -12;
    uint32_t got = 0;
    for (; got < add; got++) {
        void* pg = upage_alloc();
        if (!pg) break;
        memset(pg, 0, 4096);
        np[got] = (uint64_t)(uintptr_t)pg;
    }
    uint64_t* arr = NULL;
    if (got == add && want > s->cap) {
        uint32_t cap = want < 16 ? 16 : want + want / 2;
        arr = (uint64_t*)kmalloc(sizeof(uint64_t) * cap);
        if (arr) {
            fl = spin_lock_irq(&s->lock);
            if (s->pages == have) {
                if (have) memcpy(arr, s->phys, sizeof(uint64_t) * have);
                uint64_t* old = s->phys;
                s->phys = arr;
                s->cap = cap;
                arr = old;                               /* (freed below) */
            }
            spin_unlock_irq(&s->lock, fl);
        } else got = 0;
    }
    int rc = -12;
    if (got == add) {
        fl = spin_lock_irq(&s->lock);
        if (s->pages == have && want <= s->cap) {        /* (nobody resized it meanwhile) */
            memcpy(s->phys + have, np, sizeof(uint64_t) * add);
            s->pages = want;
            s->size = size;
            rc = 0;
        } else rc = -16;
        spin_unlock_irq(&s->lock, fl);
    }
    if (rc) for (uint32_t i = 0; i < got; i++) upage_free((void*)(uintptr_t)np[i]);
    else __sync_fetch_and_add(&g_total, (uint64_t)add * 4096u);
    kfree(np);
    kfree(arr);
    return rc;
}

static long copy(kshm_t* s, uint64_t pos, void* buf, unsigned long n, int wr) {
    uintptr_t fl = spin_lock_irq(&s->lock);
    if (pos >= s->size) { spin_unlock_irq(&s->lock, fl); return 0; }
    if (n > s->size - pos) n = (unsigned long)(s->size - pos);
    unsigned long done = 0;
    while (done < n) {
        uint64_t at = pos + done;
        uint32_t in = (uint32_t)(at & 4095), chunk = 4096 - in;
        if (chunk > n - done) chunk = (uint32_t)(n - done);
        uint8_t* k = (uint8_t*)(uintptr_t)s->phys[at >> 12] + in;
        if (wr) memcpy(k, (const uint8_t*)buf + done, chunk);
        else memcpy((uint8_t*)buf + done, k, chunk);
        done += chunk;
    }
    spin_unlock_irq(&s->lock, fl);
    return (long)done;
}

long kshm_read(kshm_t* s, uint64_t pos, void* buf, unsigned long n) {
    if (!s) return -9;
    return copy(s, pos, buf, n, 0);
}

long kshm_write(kshm_t* s, uint64_t pos, const void* buf, unsigned long n) {
    if (!s) return -9;
    if (s->seals & KSHM_SEAL_WRITE) return -1;
    if (!n) return 0;
    if (pos + n < pos || pos + n > KSHM_MAX_BYTES) return -27;
    if (pos + n > s->size) {
        int rc = kshm_resize(s, pos + n);
        if (rc) return rc;
    }
    return copy(s, pos, (void*)buf, n, 1);
}

uintptr_t kshm_map(kshm_t* s, uspace_t* us, uint64_t off, uint64_t len, int prot) {
    if (!s || !us || !len || (off & 4095)) return 0;
    uint64_t pages64 = (len + 4095) / 4096, first64 = off / 4096;
    uintptr_t fl = spin_lock_irq(&s->lock);
    if (first64 + pages64 > s->pages) { spin_unlock_irq(&s->lock, fl); return 0; }   /* (past its end: Linux's SIGBUS - refused here) */
    int w = (prot & UVM_WRITE) != 0;
    if (w && (s->seals & KSHM_SEAL_WRITE)) { spin_unlock_irq(&s->lock, fl); return 0; }
    uint32_t first = (uint32_t)first64, pages = (uint32_t)pages64;
    s->maps++;                                       /* (its pages stay while it is being mapped) */
    s->wmaps += w;
    uint64_t* frames = s->phys + first;
    uint64_t frame0 = frames[0];
    spin_unlock_irq(&s->lock, fl);
    /* (a copy of the list: phys[] may be moved by a growth meanwhile) */
    uint64_t* list = (uint64_t*)kmalloc(sizeof(uint64_t) * pages);
    uintptr_t a = 0;
    if (list) {
        fl = spin_lock_irq(&s->lock);
        memcpy(list, s->phys + first, sizeof(uint64_t) * pages);
        spin_unlock_irq(&s->lock, fl);
        a = uvm_map_frames(us, list, pages, prot & (UVM_READ | UVM_WRITE), 0);
        kfree(list);
    }
    int slot = -1;
    if (a) {
        fl = spin_lock_irq(&g_map_lock);
        for (int i = 0; i < MAPS && slot < 0; i++)
            if (!g_map[i].s) {
                slot = i;
                g_map[i] = (map_t){ us, a, pages, first, frame0, s, w };
            }
        spin_unlock_irq(&g_map_lock, fl);
        if (slot < 0) { uvm_unmap_frames(us, a, pages, frame0); a = 0; }
    }
    if (!a) {
        fl = spin_lock_irq(&s->lock);
        s->maps--;
        s->wmaps -= w;
        spin_unlock_irq(&s->lock, fl);
        return 0;
    }
    kshm_ref(s);                                      /* (the mapping's own reference) */
    return a;
}

kshm_t* kshm_at(uspace_t* us, uintptr_t addr, uint64_t len, uint64_t* off) {
    kshm_t* s = NULL;
    if (!us || !len || addr + len < addr) return NULL;
    uintptr_t fl = spin_lock_irq(&g_map_lock);
    for (int i = 0; i < MAPS && !s; i++) {
        if (!g_map[i].s || g_map[i].us != us || addr < g_map[i].addr || addr + len > g_map[i].addr + (uintptr_t)g_map[i].pages * 4096u) continue;
        s = g_map[i].s;
        *off = (uint64_t)g_map[i].first * 4096u + (addr - g_map[i].addr);
        kshm_ref(s);
    }
    spin_unlock_irq(&g_map_lock, fl);
    return s;
}

/* a mapping let go: out of us's tables if it is still there (unmap), its reference dropped */
static void let_go(map_t m, int unmap) {
    if (unmap) uvm_unmap_frames(m.us, m.addr, m.pages, m.frame0);
    uintptr_t fl = spin_lock_irq(&m.s->lock);
    m.s->maps--;
    m.s->wmaps -= m.w;
    spin_unlock_irq(&m.s->lock, fl);
    kshm_put(m.s);
}

static int release(uspace_t* us, uintptr_t lo, uintptr_t hi, int unmap) {
    int any = 0;
    for (;;) {
        map_t m = { 0 };
        uintptr_t fl = spin_lock_irq(&g_map_lock);
        for (int i = 0; i < MAPS; i++) {
            if (!g_map[i].s || g_map[i].us != us) continue;
            uintptr_t end = g_map[i].addr + (uintptr_t)g_map[i].pages * 4096u;
            if (g_map[i].addr < lo || end > hi) continue;
            m = g_map[i];
            g_map[i].s = NULL;
            break;
        }
        spin_unlock_irq(&g_map_lock, fl);
        if (!m.s) return any;
        let_go(m, unmap);
        any = 1;
    }
}

int kshm_unmap(uspace_t* us, uintptr_t addr, uint64_t len) {
    if (!us || !len || addr + len < addr) return 0;
    return release(us, addr, addr + (uintptr_t)((len + 4095) & ~4095ull), 1);
}

void kshm_release(uspace_t* us) {
    if (us) release(us, 0, ~(uintptr_t)0, 0);       /* (its tables are gone: nothing to take out) */
}

/* ── selftest ──────────────────────────────────────────────────────── */

void kshm_tests(void (*report)(const char*, int, const char*)) {
#define CHECK(c) report("memfd: " #c, (c) != 0, NULL)
    uint64_t t0 = kshm_total();
    kshm_t* s = kshm_new("test");
    CHECK(s && kshm_size(s) == 0);
    CHECK(kshm_resize(s, 10000) == 0 && kshm_size(s) == 10000 && kshm_total() == t0 + 3 * 4096);
    char buf[16];
    CHECK(kshm_write(s, 9998, "abcd", 4) == 4 && kshm_size(s) == 10002);
    CHECK(kshm_read(s, 9998, buf, 16) == 4 && !memcmp(buf, "abcd", 4));
    CHECK(kshm_read(s, 0, buf, 4) == 4 && !buf[0] && !buf[3]);          /* zeroed */
    CHECK(kshm_resize(s, 9999) == 0 && kshm_read(s, 9998, buf, 16) == 1);
    CHECK(kshm_resize(s, 10002) == 0 && kshm_read(s, 9998, buf, 4) == 4 && buf[0] == 'a' && !buf[1]);   /* the tail cleared */
    CHECK(kshm_resize(s, 4096 * 40) == 0 && kshm_read(s, 9998, buf, 1) == 1 && buf[0] == 'a');   /* (grown past its list) */
    CHECK(kshm_resize(s, KSHM_MAX_BYTES + 1) == -27);
    CHECK(kshm_write(s, 4096 * 40, "z", 1) == 1 && kshm_size(s) == 4096 * 40 + 1);
    CHECK(kshm_resize(s, 0) == 0 && kshm_total() == t0);
    kshm_ref(s);
    kshm_put(s);
    CHECK(kshm_resize(s, 4096) == 0);
    kshm_put(s);
    CHECK(kshm_total() == t0);
    /* seals: what Ladybird's IPC does with a large message (written, then sealed) */
    s = kshm_new("seals");
    CHECK(s && kshm_write(s, 0, "payload", 7) == 7 && kshm_seals(s) == 0);
    CHECK(kshm_add_seals(s, KSHM_SEAL_WRITE | KSHM_SEAL_SHRINK | KSHM_SEAL_GROW | KSHM_SEAL_SEAL) == 0);
    CHECK(kshm_seals(s) == (KSHM_SEAL_WRITE | KSHM_SEAL_SHRINK | KSHM_SEAL_GROW | KSHM_SEAL_SEAL));
    CHECK(kshm_write(s, 0, "x", 1) == -1 && kshm_resize(s, 4) == -1 && kshm_resize(s, 9000) == -1);
    CHECK(kshm_read(s, 0, buf, 16) == 7 && !memcmp(buf, "payload", 7) && kshm_size(s) == 7);
    CHECK(kshm_add_seals(s, KSHM_SEAL_GROW) == -1 && kshm_add_seals(s, 64) == -22);
    kshm_put(s);
    CHECK(kshm_total() == t0);
#undef CHECK
}
#endif

/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifdef __x86_64__
#include "kshm.h"
#include "ubuf.h"
#include "uaccess.h"
#include "kheap.h"
#include "kstring.h"
#include "spinlock.h"
#include "umem.h"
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
    uint8_t*     dirty;                /* (kshm_track: a file's) which pages were written */
    uint32_t     tracked;              /* ... room in it */
    void*        block;                /* (kshm_wrap: the pages are this block's, */
    void         (*gone)(void*);       /*  given back with this) */
    char         name[32];
};

#define MAPS 16384            /* of all programs; the table grows up to it */
#define OWN  4096             /* of one: it may not take everybody's */
/* (w: writable, or was; ro: may not be made so; gone: its space's tables are
 * going; past: beyond the memory file's end - addresses only, prot what they
 * will have when it is longer: SIGBUS until then) */
typedef struct { uspace_t* us; uintptr_t addr; uint32_t pages, first; kshm_t* s; uint8_t w, ro, gone, past, prot; } map_t;
static map_t* g_map;                   /* (looked at with the lock held: it moves when it grows) */
static volatile int g_maps;            /* its places */
static volatile int g_top;             /* none used from here on */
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
    kfree(s->dirty);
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
        void* pg = upage_alloc_fixed();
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
    if (!rc && !s->dirty) kshm_reach(s);             /* (a file's: once they are read in, kernel/fshare.c) */
    return rc;
}

static long copy_part(kshm_t* s, uint64_t pos, void* buf, unsigned long n, int wr) {
    uintptr_t fl = spin_lock_irq(&s->lock);
    if (pos >= s->size) { spin_unlock_irq(&s->lock, fl); return 0; }
    if (n > s->size - pos) n = (unsigned long)(s->size - pos);
    unsigned long done = 0;
    while (done < n) {
        uint64_t at = pos + done;
        uint32_t in = (uint32_t)(at & 4095), chunk = 4096 - in;
        if (chunk > n - done) chunk = (uint32_t)(n - done);
        uint8_t* k = (uint8_t*)(uintptr_t)s->phys[at >> 12] + in;
        if (wr) user_copy(k, (const uint8_t*)buf + done, chunk);
        else user_copy((uint8_t*)buf + done, k, chunk);
        done += chunk;
    }
    spin_unlock_irq(&s->lock, fl);
    return (long)done;
}

/* (a program's buffer: a page at a time through the kernel's memory, kernel/ubuf.h) */
static long copy(kshm_t* s, uint64_t pos, void* buf, unsigned long n, int wr) {
    if (!n || !ubuf_is(buf)) return copy_part(s, pos, buf, n, wr);
    uint32_t room = n < 4096 ? (uint32_t)n : 4096;
    uint8_t* k = ubuf_alloc(&room, 1);
    if (!k) return -12;
    unsigned long done = 0;
    while (done < n) {
        uint32_t m = n - done < room ? (uint32_t)(n - done) : room;
        if (wr) user_copy(k, (const uint8_t*)buf + done, m);
        long r = copy_part(s, pos + done, k, m, wr);
        if (r <= 0) break;
        if (!wr) user_copy((uint8_t*)buf + done, k, (size_t)r);
        done += (unsigned long)r;
        if ((uint32_t)r < m) break;
    }
    kfree(k);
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

/* g_map had `had` places: twice as many now (or somebody made them meanwhile): 0, or -1 */
static int more(int had) {
    int n = had ? had * 2 : 256;
    if (n > MAPS) return -1;
    map_t* t = (map_t*)kmalloc((size_t)n * sizeof(map_t));
    if (!t) return -1;
    memset(t, 0, (size_t)n * sizeof(map_t));
    uintptr_t fl = spin_lock_irq(&g_map_lock);
    if (g_maps == had) {
        map_t* old = g_map;
        if (had) memcpy(t, old, (size_t)had * sizeof(map_t));
        g_map = t;
        g_maps = n;
        t = old;
    }
    spin_unlock_irq(&g_map_lock, fl);
    kfree(t);
    return 0;
}

/* places in g_map for the n of m (1 or 2): 0, or -1 (full, or us has its share: most) */
static int map_note(const map_t* m, int n, int most) {
    for (;;) {
        int at[2], k = 0, own = 0;
        uintptr_t fl = spin_lock_irq(&g_map_lock);
        int had = g_maps;
        for (int i = 0; i < had && (i < g_top || k < n); i++) {
            if (!g_map[i].s) { if (k < n) at[k++] = i; }
            else if (g_map[i].us == m->us) own++;
        }
        for (int i = 0; k == n && own + n <= most && i < n; i++) {
            g_map[at[i]] = m[i];
            if (at[i] >= g_top) g_top = at[i] + 1;
        }
        spin_unlock_irq(&g_map_lock, fl);
        if (own + n > most) return -1;
        if (k == n) return 0;
        if (more(had)) return -1;
    }
}

/* one mapping more or fewer of s */
static void count(kshm_t* s, int maps, int w) {
    uintptr_t fl = spin_lock_irq(&s->lock);
    s->maps += maps;
    s->wmaps += w;
    spin_unlock_irq(&s->lock, fl);
}

/* past: it may go past the end */
static uintptr_t map_it(kshm_t* s, uspace_t* us, uintptr_t at, uint64_t off, uint64_t len, int prot, int ro, int past) {
    if (!s || !us || !len || (off & 4095) || len > UVM_SIZE) return 0;
    uint64_t pages64 = (len + 4095) / 4096, first64 = off / 4096;
    if (first64 + pages64 > 0xFFFFFFFFull) return 0;
    uint32_t first = (uint32_t)first64, pages = (uint32_t)pages64;
    uintptr_t fl = spin_lock_irq(&s->lock);
    uint32_t there = first >= s->pages ? 0 : s->pages - first < pages ? s->pages - first : pages;
    if (there < pages && !past) { spin_unlock_irq(&s->lock, fl); return 0; }
    int w = (prot & UVM_WRITE) != 0, parts = (there != 0) + (there != pages);
    if (w && (s->seals & KSHM_SEAL_WRITE)) { spin_unlock_irq(&s->lock, fl); return 0; }
    s->maps += parts;                                /* (its pages stay while it is being mapped) */
    s->wmaps += parts * w;
    spin_unlock_irq(&s->lock, fl);
    /* (a copy of the list: phys[] may be moved by a growth meanwhile) */
    uint64_t* list = there ? (uint64_t*)kmalloc(sizeof(uint64_t) * there) : NULL;
    uintptr_t a = 0;
    if (list || !there) {
        if (there) {
            fl = spin_lock_irq(&s->lock);
            memcpy(list, s->phys + first, sizeof(uint64_t) * there);
            spin_unlock_irq(&s->lock, fl);
        }
        a = uvm_map_frames_past(us, at, list, there, pages - there, prot & (UVM_READ | UVM_WRITE), 0);
        map_t m[2] = { { us, a, there, first, s, (uint8_t)w, (uint8_t)(ro != 0), 0, 0, (uint8_t)(prot & (UVM_READ | UVM_WRITE)) } };
        m[1] = m[0];
        map_t* rest = &m[there != 0];                /* (what is past the end: the second one, or all of it) */
        if (there != pages) {
            rest->addr = a + (uintptr_t)there * 4096u;
            rest->first = first + there;
            rest->pages = pages - there;
            rest->past = 1;
        }
        if (a && map_note(m, parts, OWN)) {
            if (there != pages) uvm_unmap(us, NULL, rest->addr, (uint64_t)rest->pages * 4096u);
            if (there && uvm_forget_frames(us, a, list, there)) kshm_ref(s);    /* (they stay there: never given back) */
            a = 0;
        }
        kfree(list);
    }
    if (!a) { count(s, -parts, -parts * w); return 0; }
    while (parts--) kshm_ref(s);                      /* (each part's own reference) */
    if (there != pages && !s->dirty && first + there < s->pages) kshm_reach(s);     /* (it grew meanwhile) */
    return a;
}
uintptr_t kshm_map_at(kshm_t* s, uspace_t* us, uintptr_t at, uint64_t off, uint64_t len, int prot) { return map_it(s, us, at, off, len, prot, 0, 0); }
uintptr_t kshm_map_past(kshm_t* s, uspace_t* us, uintptr_t at, uint64_t off, uint64_t len, int prot, int ro) { return map_it(s, us, at, off, len, prot, ro, 1); }
uintptr_t kshm_map(kshm_t* s, uspace_t* us, uint64_t off, uint64_t len, int prot) { return kshm_map_at(s, us, 0, off, len, prot); }

kshm_t* kshm_at(uspace_t* us, uintptr_t addr, uint64_t len, uint64_t* off) {
    kshm_t* s = NULL;
    if (!us || !len || addr + len < addr) return NULL;
    uintptr_t fl = spin_lock_irq(&g_map_lock);
    for (int i = 0; i < g_top && !s; i++) {
        if (!g_map[i].s || g_map[i].past || g_map[i].us != us || addr < g_map[i].addr || addr + len > g_map[i].addr + (uintptr_t)g_map[i].pages * 4096u) continue;
        s = g_map[i].s;
        *off = (uint64_t)g_map[i].first * 4096u + (addr - g_map[i].addr);
        kshm_ref(s);
    }
    spin_unlock_irq(&g_map_lock, fl);
    return s;
}

/* us's next mapping from the i-th place on that touches [lo, hi): its place,
 * -1 if none. ref: with a reference of its own to the memory file */
static int next_map(uspace_t* us, uintptr_t lo, uintptr_t hi, int i, map_t* out, int ref) {
    uintptr_t fl = spin_lock_irq(&g_map_lock);
    int top = g_top;
    for (; i < top; i++) {
        const map_t* m = &g_map[i];
        if (m->s && m->us == us && m->addr < hi && m->addr + (uintptr_t)m->pages * 4096u > lo) { *out = *m; break; }
    }
    if (i < top && ref) kshm_ref(out->s);
    spin_unlock_irq(&g_map_lock, fl);
    return i < top ? i : -1;
}

/* what [lo, hi) covers of one of us's mappings, taken off the list: *out, a
 * mapping of its own from here on (let_go ends it); what stays before and
 * after it goes on. 1, 0: none there, -1: no room for the second */
static int take_now(uspace_t* us, uintptr_t lo, uintptr_t hi, map_t* out) {
    int rc = 0;
    uintptr_t fl = spin_lock_irq(&g_map_lock);
    for (int i = 0; i < g_top && !rc; i++) {
        map_t m = g_map[i];
        uintptr_t end = m.addr + (uintptr_t)m.pages * 4096u;
        if (!m.s || m.us != us || m.addr >= hi || end <= lo) continue;
        uint32_t from = lo > m.addr ? (uint32_t)((lo - m.addr) / 4096u) : 0;
        uint32_t upto = hi < end ? (uint32_t)((hi - m.addr) / 4096u) : m.pages;
        map_t rest = m;
        rest.addr += (uintptr_t)upto * 4096u;
        rest.first += upto;
        rest.pages -= upto;
        if (from && rest.pages) {
            int k = 0;
            while (k < g_maps && g_map[k].s) k++;
            if (k == g_maps) { rc = -1; break; }
            g_map[k] = rest;
            if (k >= g_top) g_top = k + 1;
            kshm_ref(m.s);
            count(m.s, 1, m.w);
        }
        if (from) g_map[i].pages = from;
        else if (rest.pages) g_map[i] = rest;
        else {
            g_map[i].s = NULL;
            while (g_top && !g_map[g_top - 1].s) g_top--;
        }
        if (from || rest.pages) { kshm_ref(m.s); count(m.s, 1, m.w); }
        *out = m;
        out->addr += (uintptr_t)from * 4096u;
        out->first += from;
        out->pages = upto - from;
        rc = 1;
    }
    spin_unlock_irq(&g_map_lock, fl);
    return rc;
}

static int take(uspace_t* us, uintptr_t lo, uintptr_t hi, map_t* out) {
    for (;;) {
        int had = g_maps, rc = take_now(us, lo, hi, out);
        if (rc >= 0 || more(had)) return rc;
    }
}

/* A mapping's pages, each looked at before it is touched: the program's other
 * threads may have unmapped some, or mapped something else there, behind the
 * list's back. Out of us's tables (prot -1), or with new protection. How many
 * were gone through: fewer than all if that failed */
#define PART 256
static uint32_t each_page(const map_t* m, int prot) {
    uint64_t part[PART];
    uint32_t k = 0;
    for (uint32_t n; k < m->pages; k += n) {
        n = m->pages - k < PART ? m->pages - k : PART;
        uintptr_t fl = spin_lock_irq(&m->s->lock);          /* (its list moves when it grows) */
        memcpy(part, m->s->phys + m->first + k, sizeof(uint64_t) * n);
        spin_unlock_irq(&m->s->lock, fl);
        uintptr_t at = m->addr + (uintptr_t)k * 4096u;
        if (prot < 0 ? uvm_forget_frames(m->us, at, part, n) : uvm_protect_frames(m->us, at, part, n, prot)) break;
    }
    return k;
}

/* a mapping taken off the list goes: out of us's tables if it is still there
 * (unmap). -1: some of it could not be (no room for one more range): that
 * part is on the list again, its pages are not anybody else's yet */
static int let_go(map_t m, int unmap) {
    uint32_t done = m.pages;
    if (unmap && m.past) { if (uvm_unmap(m.us, NULL, m.addr, (uint64_t)m.pages * 4096u)) done = 0; }
    else if (unmap) {
        if (m.s->dirty && m.w) uvm_written_frames(m.us, m.addr, m.pages, m.s->dirty + m.first);
        done = each_page(&m, -1);
    }
    if (done < m.pages) {
        m.addr += (uintptr_t)done * 4096u;
        m.first += done;
        m.pages -= done;
        map_note(&m, 1, MAPS);                              /* (no place at all: then they are never given back) */
        return -1;
    }
    count(m.s, -1, -m.w);
    kshm_put(m.s);
    return 0;
}

int kshm_unmap(uspace_t* us, uintptr_t addr, uint64_t len) {
    if (!us || !len || addr + len < addr || !g_top) return 0;
    uintptr_t lo = addr & ~(uintptr_t)4095, hi = addr + (uintptr_t)((len + 4095) & ~4095ull);
    int any = 0, rc;
    for (map_t m; (rc = take(us, lo, hi, &m)) > 0; any = 1) if (let_go(m, 1)) return -1;
    return rc < 0 ? -1 : any;
}

int kshm_protect(uspace_t* us, uintptr_t addr, uint64_t len, int prot) {
    if (!us || !len || (addr & 4095) || addr + len < addr || !g_top) return 0;
    uintptr_t hi = addr + (uintptr_t)((len + 4095) & ~4095ull);
    map_t m;
    int any = 0, w = (prot & UVM_WRITE) != 0;
    for (int i = 0; any >= 0 && (i = next_map(us, addr, hi, i, &m, 1)) >= 0; i++) {
        uintptr_t lo = m.addr > addr ? m.addr : addr, end = m.addr + (uintptr_t)m.pages * 4096u;
        if (end > hi) end = hi;
        any = 1;
        if (w && !m.w) {
            uintptr_t fl = spin_lock_irq(&g_map_lock);
            if (m.ro || (m.s->seals & KSHM_SEAL_WRITE)) any = -13;
            else if (g_map[i].s == m.s && g_map[i].us == us && !g_map[i].w) { g_map[i].w = 1; count(m.s, 0, 1); }
            spin_unlock_irq(&g_map_lock, fl);
        }
        if (m.past) {                                /* (for later; a part of it: as the whole was) */
            uintptr_t fl = spin_lock_irq(&g_map_lock);
            if (any > 0 && lo == m.addr && end == m.addr + (uintptr_t)m.pages * 4096u && g_map[i].s == m.s && g_map[i].us == us && g_map[i].addr == lo)
                g_map[i].prot = (uint8_t)(prot & (UVM_READ | UVM_WRITE));
            spin_unlock_irq(&g_map_lock, fl);
        } else if (any > 0) {
            map_t part = m;
            part.addr = lo;
            part.first += (uint32_t)((lo - m.addr) / 4096u);
            part.pages = (uint32_t)((end - lo) / 4096u);
            if (each_page(&part, prot & (UVM_READ | UVM_WRITE)) < part.pages) any = -12;
        }
        kshm_put(m.s);
    }
    return any;
}

int kshm_fork(uspace_t* from, uspace_t* to) {
    map_t m;
    int rc = 0;
    for (int i = 0; !rc && from && to && (i = next_map(from, 0, ~(uintptr_t)0, i, &m, 1)) >= 0; i++) {
        if (m.s->block) { kshm_put(m.s); continue; }   /* (the screen's, a driver's: the parent's only) */
        /* (as its pages are now: some may have been made read-only) */
        int prot = m.past ? -1 : uvm_prot_at(from, m.addr);
        if (!map_it(m.s, to, m.addr, (uint64_t)m.first * 4096u, (uint64_t)m.pages * 4096u,
                    m.past ? m.prot : (m.w ? UVM_WRITE : 0) | UVM_READ, m.ro, m.past)) rc = -1;
        m.us = to;
        if (!rc && prot >= 0 && (prot & (UVM_READ | UVM_WRITE)) != ((m.w ? UVM_WRITE : 0) | UVM_READ)) each_page(&m, prot & (UVM_READ | UVM_WRITE));
        kshm_put(m.s);
    }
    return rc;
}

/* us's tables are about to go: what it wrote is noted, nobody looks there again */
void kshm_leaving(uspace_t* us) {
    map_t m;
    for (int i = 0; us && (i = next_map(us, 0, ~(uintptr_t)0, i, &m, 0)) >= 0; i++) {
        if (m.s->dirty && m.w && !m.past) uvm_written_frames(us, m.addr, m.pages, m.s->dirty + m.first);
        uintptr_t fl = spin_lock_irq(&g_map_lock);
        if (g_map[i].us == us) g_map[i].gone = 1;
        spin_unlock_irq(&g_map_lock, fl);
    }
}

void kshm_release(uspace_t* us) {
    for (map_t m; us && take(us, 0, ~(uintptr_t)0, &m) > 0; ) let_go(m, 0);   /* (its tables are gone: nothing to take out) */
}

int kshm_track(kshm_t* s) {
    if (s->dirty && s->tracked >= s->pages) return 0;
    uint32_t n = s->pages ? s->pages : 1;            /* (none yet: it is a file's all the same) */
    uint8_t* d = (uint8_t*)kmalloc(n);
    if (!d) return -1;
    memset(d, 0, n);
    if (s->dirty) memcpy(d, s->dirty, s->tracked);
    kfree(s->dirty);
    s->dirty = d;
    s->tracked = s->pages;
    return 0;
}

uint8_t* kshm_written(kshm_t* s, uint32_t first, uint32_t n) {
    if (!s->dirty) return NULL;
    uintptr_t fl = spin_lock_irq(&g_map_lock);
    for (int i = 0; i < g_top; i++) {
        const map_t* m = &g_map[i];
        if (m->s != s || !m->w || m->gone || m->past) continue;
        uint32_t lo = m->first > first ? m->first : first;
        uint32_t hi = m->first + m->pages < first + n ? m->first + m->pages : first + n;
        if (lo < hi) uvm_written_frames(m->us, m->addr + (uintptr_t)(lo - m->first) * 4096u, hi - lo, s->dirty + lo);
    }
    spin_unlock_irq(&g_map_lock, fl);
    return s->dirty;
}

int kshm_maps(kshm_t* s) { return s->maps; }

int kshm_past(uspace_t* us, uintptr_t addr, int write) {
    map_t m;
    if (!us || !g_top || next_map(us, addr, addr + 1, 0, &m, 0) < 0 || !m.past) return 0;
    return m.prot & (write ? UVM_WRITE : UVM_READ | UVM_WRITE) ? 1 : -1;
}

uint32_t kshm_beyond(kshm_t* s) {
    uint32_t most = 0;
    uintptr_t fl = spin_lock_irq(&g_map_lock);
    for (int i = 0; i < g_top; i++)
        if (g_map[i].s == s && g_map[i].past && g_map[i].first + g_map[i].pages > most) most = g_map[i].first + g_map[i].pages;
    spin_unlock_irq(&g_map_lock, fl);
    return most;
}

void kshm_reach(kshm_t* s) {
    if (g_top && g_top == g_maps) more(g_maps);       /* (a part may need a place) */
    uintptr_t fl = spin_lock_irq(&g_map_lock);
    for (int i = 0; i < g_top; i++) {
        map_t* m = &g_map[i];
        if (m->s != s || !m->past || m->gone || m->first >= s->pages) continue;
        uint32_t n = s->pages - m->first < m->pages ? s->pages - m->first : m->pages;
        /* joined to the one that ends there; or, if some stays past the end, in a place of its own */
        int to = -1, room = -1;
        for (int k = 0; k < g_maps && to < 0; k++) {
            const map_t* o = &g_map[k];
            if (!o->s) { if (room < 0) room = k; }
            else if (o->s == s && o->us == m->us && !o->past && !o->gone && o->w == m->w && o->ro == m->ro &&
                     o->first + o->pages == m->first && o->addr + (uintptr_t)o->pages * 4096u == m->addr) to = k;
        }
        if (to < 0 && room < 0 && n < m->pages) continue;
        uintptr_t f2 = spin_lock_irq(&s->lock);
        int no = uvm_fill_frames(m->us, m->addr, s->phys + m->first, n, m->prot);
        spin_unlock_irq(&s->lock, f2);
        if (no) continue;                            /* (no memory for its tables: as it was) */
        map_t made = *m;
        made.pages = n;
        made.past = 0;
        if (n < m->pages) {
            m->addr += (uintptr_t)n * 4096u;
            m->first += n;
            m->pages -= n;
            if (to < 0) {
                g_map[room] = made;
                if (room >= g_top) g_top = room + 1;
                kshm_ref(s);
                count(s, 1, made.w);
            }
        } else if (to < 0) *m = made;
        else {
            m->s = NULL;                             /* (the other's now) */
            count(s, -1, -made.w);
            __sync_fetch_and_sub(&s->refs, 1);
        }
        if (to >= 0) g_map[to].pages += n;
    }
    spin_unlock_irq(&g_map_lock, fl);
}

int kshm_tracked_at(uspace_t* us, uintptr_t addr, uint64_t len) {
    map_t m;
    int yes = 0;
    for (int i = 0; !yes && g_top && us && (i = next_map(us, addr, addr + len, i, &m, 1)) >= 0; i++) {
        yes = m.s->dirty != NULL;
        kshm_put(m.s);
    }
    return yes;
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
    /* mapped by a program at its limit of ranges: a part in the middle cannot
     * be taken out (one more range), so its pages are still the program's */
    uspace_t* us = uspace_create();
    umem_t* mem = us ? umem_create(us) : NULL;
    s = kshm_new("ranges");
    int rw = UVM_READ | UVM_WRITE, limit = 1;
    uintptr_t a = mem && s && kshm_resize(s, 5 * 4096) == 0 ? kshm_map(s, us, 0, 5 * 4096, rw) : 0;
    CHECK(a && uvm_owns(us, (void*)a, 5 * 4096));
    while (a && limit < 64 && uvm_limit(us, mem, 64u << 20, limit)) limit++;
    CHECK(limit < 64 && kshm_unmap(us, a + 4096, 4096) == -1);
    kshm_put(s);                                                        /* (only its mapping holds it now) */
    CHECK(kshm_total() == t0 + 5 * 4096 && uvm_owns(us, (void*)a, 5 * 4096));
    CHECK(a && kshm_unmap(us, a, 5 * 4096) == 1 && !uvm_owns(us, (void*)(a + 4096), 4096) && kshm_total() == t0);
    /* a page of a mapping gone, or something else in its place, behind the list's back */
    if (mem) umem_destroy(mem);                                         /* (a program without that limit) */
    if (us) uspace_destroy(us);
    us = uspace_create();
    mem = us ? umem_create(us) : NULL;
    s = kshm_new("holes");
    a = a && s && kshm_resize(s, 3 * 4096) == 0 ? kshm_map(s, us, 0, 3 * 4096, rw) : 0;
    CHECK(a && uvm_unmap(us, NULL, a, 4096) == 0 && uvm_owns(us, (void*)(a + 4096), 8192));
    kshm_t* other = kshm_new("read-only");
    CHECK(a && other && kshm_resize(other, 4096) == 0 && kshm_map_past(other, us, a, 0, 4096, UVM_READ, 1) == a);
    CHECK(a && kshm_protect(us, a, 3 * 4096, rw) == -13 && !uvm_user_writable(us, NULL, a, 4096));      /* (not made writable by the first's) */
    kshm_put(s);
    kshm_put(other);
    CHECK(a && kshm_unmap(us, a, 3 * 4096) == 1 && !uvm_owns(us, (void*)a, 4096) && !uvm_owns(us, (void*)(a + 4096), 4096) && kshm_total() == t0);
    if (mem) umem_destroy(mem);
    if (us) uspace_destroy(us);
#undef CHECK
}
#endif

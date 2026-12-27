/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "upage.h"
#include "kheap.h"
#include "hmem.h"
#include "kstring.h"
#include "spinlock.h"

#define CHUNK   (2u * 1024u * 1024u)
#define PER     (CHUNK / 4096u)          /* 512 pages */

typedef struct pchunk {
    uintptr_t      base;
    uint32_t       npages;               /* 512 (2 MiB), or fewer when the heap had no 2 MiB in one piece */
    uint64_t       used[PER / 64];
    uint64_t       fixed[PER / 64];      /* those that cannot move (upage_alloc_fixed) */
    uint16_t       extra[PER];           /* references past the first (pages a fork shares) */
    uint32_t       nused, nfixed;
    int            high;                 /* from hmem (else the kernel heap: this is in the block's last 4 KiB) */
    struct pchunk* hnext;                /* the chunks that start in the same 2 MiB of memory (g_at) */
    struct pchunk* prev, *next;          /* those with a free page (g_room) */
    uint8_t        list;                 /* the one of g_room it is in, or NOWHERE */
    uint8_t        drain;                /* its pages are on their way to others (upage_drain) */
    void**         to;                   /* (then) each shared page's copy, NULL: none yet */
} pchunk_t;

/* A page's chunk is found by its address and one with room is at the front
 * of a list: neither gets slower with more memory in use. (All chunks were
 * one list, looked through for each page given, shared or taken back: a fork
 * or the end of a big program took seconds, with interrupts off.)
 * Those with room are sorted by how full they are and a new page comes from
 * the fullest: the others empty in time and go back. The pages that cannot
 * move are together, in as few chunks as can be. */
#define AT_N    4096u
#define ROOMS   8u                       /* g_room[7]: 7/8 full or more */
#define DRAIN   ROOMS                    /* being emptied: no new pages while there is another place */
#define FIXED   (ROOMS + 1u)             /* has pages that cannot move: the last ones are kept for more of them */
#define KEPT    64u
#define NOWHERE 0xFFu                    /* full */
static pchunk_t*  g_at[AT_N];
static pchunk_t*  g_room[ROOMS + 2];
static uint64_t   g_used, g_held;
static spinlock_t g_lock = SPINLOCK_INIT; /* (apps fault pages in on every core; taken after the heap's, never before it) */

static uint32_t   slot_of(uintptr_t a) { return (uint32_t)(a / CHUNK) % AT_N; }
static pchunk_t** at_of(uintptr_t a) { return &g_at[slot_of(a)]; }

/* (the lock held) c into the list its pages in use say; gone: into none */
static void place(pchunk_t* c, int gone) {
    uint8_t l = gone || c->nused == c->npages ? NOWHERE : c->drain ? DRAIN : c->nfixed ? FIXED : (uint8_t)(c->nused * ROOMS / c->npages);
    if (l == c->list) return;
    if (c->list != NOWHERE) {
        if (c->prev) c->prev->next = c->next; else g_room[c->list] = c->next;
        if (c->next) c->next->prev = c->prev;
    }
    c->list = l;
    c->prev = c->next = NULL;
    if (l == NOWHERE) return;
    c->next = g_room[l];
    if (c->next) c->next->prev = c;
    g_room[l] = c;
}

/* the fullest chunk with room, of those with pages that can move */
static pchunk_t* fullest(void) {
    for (int l = ROOMS - 1; l >= 0; l--) if (g_room[l]) return g_room[l];
    return NULL;
}

/* no chunk of the right kind, and no memory for one: another kind's */
static pchunk_t* any_room(int fixed) {
    pchunk_t* c = g_room[FIXED];
    if (c && (fixed || c->npages - c->nused > KEPT)) return c;
    c = fullest();
    return c ? c : g_room[DRAIN];
}

static pchunk_t* new_chunk(void) {
    uintptr_t mem = 0;
    uint32_t n = PER;
    pchunk_t* c = NULL;
#ifdef __x86_64__
    mem = (uintptr_t)hmem_alloc(1);
    if (mem && !(c = (pchunk_t*)kmalloc(sizeof(pchunk_t)))) { hmem_free(mem, 1); return NULL; }
#endif
    int high = mem != 0;
    /* the heap: 2 MiB - or, when it is in pieces (compressed pages in it), less;
     * never its last 1/32 (4 MiB at least): what compressing apps' pages needs
     * (kernel/zswap.c: its entries, the compressed data), or nothing could
     * ever be freed again. A block is the pages, this one's pchunk_t after
     * them and the heap's header: whole 4 KiB, so that chunks lie side by
     * side (upage_drain_for: room in one piece where some were) */
    static const uint32_t sizes[] = { PER, 64, 16 };
    uint32_t total = kheap_total_bytes(), used = kheap_used_bytes();
    uint32_t keep = total / 32u > (4u << 20) ? total / 32u : (4u << 20);
    uint32_t avail = total - used > keep ? total - used - keep : 0;
    for (int k = 0; !mem && k < 3; k++) {
        n = sizes[k];
        if ((n + 1u) * 4096u > avail) continue;
        mem = (uintptr_t)kmalloc_aligned((size_t)(n + 1u) * 4096u - KHEAP_HEADER, 4096);
    }
    if (!mem) return NULL;
    if (!high) c = (pchunk_t*)(mem + (uintptr_t)n * 4096u);
    memset(c, 0, sizeof(*c));
    c->base = mem;
    c->npages = n;
    c->high = high;
    c->list = NOWHERE;
    /* (the pages past npages: marked used, never handed out) */
    for (uint32_t i = n; i < PER; i++) c->used[i / 64] |= 1ull << (i % 64);
    return c;
}
_Static_assert(sizeof(pchunk_t) <= 4096u - 32u, "a chunk's pchunk_t is in the last 4 KiB of its block");

static void free_chunk(pchunk_t* c) {
    kfree(c->to);
#ifdef __x86_64__
    if (c->high) {
        hmem_free(c->base, 1);
        kfree(c);
        return;
    }
#endif
    kfree((void*)c->base);
}

#define RESERVE 16u                              /* pages: see upage_alloc_reserve */

/* (the lock held) one of c's free pages */
static void* take(pchunk_t* c) {
    for (uint32_t w = 0; w < PER / 64; w++) {
        if (c->used[w] == ~0ull) continue;
        uint32_t b = (uint32_t)__builtin_ctzll(~c->used[w]);
        c->used[w] |= 1ull << b;
        c->nused++;
        place(c, 0);
        g_used += 4096;
        return (void*)(c->base + (uintptr_t)(w * 64 + b) * 4096u);
    }
    return NULL;                                     /* (not reached: nused < PER) */
}

/* (the lock not held) a new chunk among the others, the lock held then (*f): NULL if none */
static pchunk_t* add_chunk(uintptr_t* f) {
    pchunk_t* n = new_chunk();                       /* (the heap takes its own lock) */
    *f = spin_lock_irq(&g_lock);
    if (!n) return NULL;
    n->hnext = *at_of(n->base);
    *at_of(n->base) = n;
    place(n, 0);
    g_held += (uint64_t)n->npages * 4096u;
    return n;
}

static void* alloc(int reserve, int fixed) {
    uintptr_t f = spin_lock_irq(&g_lock);
    pchunk_t* c = fixed ? g_room[FIXED] : fullest();
    if (!c || (!reserve && g_held - g_used <= RESERVE * 4096u)) {
        spin_unlock_irq(&g_lock, f);
        c = add_chunk(&f);
        if (!c && (reserve || g_held - g_used > RESERVE * 4096u)) {         /* (as they are now) */
            if (!fixed) c = fullest();
            if (!c) c = any_room(fixed);
        }
        if (!c) {
            spin_unlock_irq(&g_lock, f);
            return NULL;
        }
    }
    void* p = take(c);
    if (fixed) {
        uint32_t i = (uint32_t)(((uintptr_t)p - c->base) / 4096u);
        c->fixed[i / 64] |= 1ull << (i % 64);
        c->nfixed++;
        place(c, 0);
    }
    spin_unlock_irq(&g_lock, f);
    return p;
}

void* upage_alloc(void) { return alloc(0, 0); }
void* upage_alloc_fixed(void) { return alloc(0, 1); }
void* upage_alloc_reserve(void) { return alloc(1, 1); }

/* the chunk holding page a and its index there (lock held): NULL if none */
static pchunk_t* chunk_of(uintptr_t a, uint32_t* idx) {
    /* (it is 2 MiB at most: it starts in the page's 2 MiB or in those before) */
    for (int k = 0; k < 2 && a / CHUNK >= (uintptr_t)k; k++)
        for (pchunk_t* c = *at_of(a - (uintptr_t)k * CHUNK); c; c = c->hnext) {
            if (a < c->base || a >= c->base + (uintptr_t)c->npages * 4096u) continue;
            uint32_t i = (uint32_t)((a - c->base) / 4096u);
            if (!(c->used[i / 64] & (1ull << (i % 64)))) return NULL;
            *idx = i;
            return c;
        }
    return NULL;
}

int upage_ref(void* p) {
    uint32_t i;
    uintptr_t f = spin_lock_irq(&g_lock);
    pchunk_t* c = chunk_of((uintptr_t)p, &i);
    int ok = c && c->extra[i] < 0xFFFF;
    if (ok) c->extra[i]++;
    spin_unlock_irq(&g_lock, f);
    return ok ? 0 : -1;
}

uint32_t upage_refs(void* p) {
    uint32_t i, n = 0;
    uintptr_t f = spin_lock_irq(&g_lock);
    pchunk_t* c = chunk_of((uintptr_t)p, &i);
    if (c) n = 1u + c->extra[i];
    spin_unlock_irq(&g_lock, f);
    return n;
}

/* (the lock held) c, nothing in it, out of the lists: the caller frees it */
static void take_out(pchunk_t* c) {
    pchunk_t** pp = at_of(c->base);
    while (*pp != c) pp = &(*pp)->hnext;
    *pp = c->hnext;
    place(c, 1);
    g_held -= (uint64_t)c->npages * 4096u;
}

void upage_free(void* p) {
    pchunk_t* drop = NULL;
    uint32_t i;
    uintptr_t f = spin_lock_irq(&g_lock);
    pchunk_t* c = chunk_of((uintptr_t)p, &i);         /* (NULL: not handed out - ignored) */
    if (c && c->extra[i]) c->extra[i]--;             /* (still another's: only one reference goes) */
    else if (c) {
        c->used[i / 64] &= ~(1ull << (i % 64));
        g_used -= 4096;
        c->nused--;
        if (c->fixed[i / 64] & (1ull << (i % 64))) { c->fixed[i / 64] &= ~(1ull << (i % 64)); c->nfixed--; }
        place(c, 0);
        /* empty: back to the system (one being emptied: when all are, upage_drain_end) */
        if (!c->nused && !c->drain) { take_out(c); drop = c; }
    }
    spin_unlock_irq(&g_lock, f);
    if (drop) free_chunk(drop);
}

uint64_t upage_used_bytes(void) { return g_used; }
uint64_t upage_held_bytes(void) { return g_held; }

/* ── chunks that hold only a few pages, or are in the way ──────────────
 * Programs that stay (init, a shell) have pages of theirs anywhere: after
 * bigger ones ended, or while memory is short, a few of them kept hundreds
 * of chunks from going back - most of the RAM taken for nothing. And a
 * program could not be started for want of memory in one piece, with much of
 * it free. kernel/uspace.c moves pages away (uvm_compact, uvm_make_room). */

#define DRAIN_MAX 512u
static uintptr_t g_draining[DRAIN_MAX];
static uint32_t  g_ndrain;
static uint16_t  g_mark[AT_N];                       /* by address, as g_at: how many of them may have a page there */

static void mark(pchunk_t* c, int by) {
    uint32_t a = slot_of(c->base), b = slot_of(c->base + (uintptr_t)c->npages * 4096u - 1u);
    g_mark[a] = (uint16_t)(g_mark[a] + by);
    if (b != a) g_mark[b] = (uint16_t)(g_mark[b] + by);
}
static int marked(void* p) { return __atomic_load_n(&g_mark[slot_of((uintptr_t)p)], __ATOMIC_RELAXED) != 0; }

/* (the lock held) c is to be emptied, to: the place for its shared pages' copies */
static void begin(pchunk_t* c, void** to) {
    c->drain = 1;
    c->to = to;
    mark(c, 1);
    place(c, 0);
    g_draining[g_ndrain++] = c->base;
}

uint32_t upage_drain(void) {
    uint32_t pages = 0, room = 0;
    uintptr_t f = spin_lock_irq(&g_lock);
    for (uint32_t l = 0; l < ROOMS; l++)
        for (pchunk_t* c = g_room[l]; c; c = c->next) room += c->npages - c->nused;
    spin_unlock_irq(&g_lock, f);
    /* the emptiest first (those half full or more stay), as long as what is
     * in them fits into the rest; 256 MiB at a time */
    while (g_ndrain < 128u) {
        void** to = (void**)kzalloc(PER * sizeof(void*));   /* (none: its shared pages stay) */
        f = spin_lock_irq(&g_lock);
        pchunk_t* c = NULL;
        for (uint32_t l = 0; !c && l < ROOMS / 2; l++) c = g_room[l];
        uint32_t mine = c ? c->npages - c->nused : 0;
        if (!c || pages + c->nused + mine + RESERVE > room) {
            spin_unlock_irq(&g_lock, f);
            kfree(to);
            break;
        }
        room -= mine;
        pages += c->nused;
        begin(c, to);
        spin_unlock_irq(&g_lock, f);
    }
    return g_ndrain;
}

/* (the lock held) the chunk that starts at base */
static pchunk_t* chunk_at(uintptr_t base) {
    pchunk_t* c = *at_of(base);
    while (c && c->base != base) c = c->hnext;
    return c;
}

/* how many pages must leave heap block p: -1: it is none of ours, or one that stays (kheap_reach: the heap's lock held) */
static int cost(void* p) {
    uintptr_t f = spin_lock_irq(&g_lock);
    pchunk_t* c = chunk_at((uintptr_t)p);
    int n = c && !c->high && !c->nfixed ? (int)c->nused : -1;
    spin_unlock_irq(&g_lock, f);
    return n;
}

int upage_drain_for(uint32_t need, void** own, int max, int* nown) {
    uintptr_t best = 0, lo, hi, f;
    int least = -1;
    for (uint32_t k = 0; k < AT_N && least; k++) {
        uintptr_t at[32];
        int n = 0;
        f = spin_lock_irq(&g_lock);
        for (pchunk_t* c = g_at[k]; c && n < 32; c = c->hnext) if (!c->high && !c->nfixed) at[n++] = c->base;
        spin_unlock_irq(&g_lock, f);
        for (int i = 0; i < n; i++) {
            int c = kheap_reach((void*)at[i], need, cost, NULL, 0, NULL, &lo, &hi);
            if (c >= 0 && (least < 0 || c < least)) { least = c; best = at[i]; }
        }
    }
    if (!best) return -1;
    least = kheap_reach((void*)best, need, cost, own, max, nown, &lo, &hi);
    if (least < 0) return -1;
    for (uintptr_t a = lo & ~(uintptr_t)(CHUNK - 1u); a < hi; a += CHUNK)
        for (;;) {
            void** to = (void**)kzalloc(PER * sizeof(void*));
            f = spin_lock_irq(&g_lock);
            pchunk_t* c = *at_of(a);
            while (c && (c->base <= lo || c->base >= hi || c->drain)) c = c->hnext;
            if (c && g_ndrain < DRAIN_MAX) begin(c, to); else c = NULL;
            spin_unlock_irq(&g_lock, f);
            if (!c) { kfree(to); break; }
        }
    return least;
}

int upage_draining(void* p) {
    if (!marked(p)) return 0;
    uint32_t i;
    uintptr_t f = spin_lock_irq(&g_lock);
    pchunk_t* c = chunk_of((uintptr_t)p, &i);
    int yes = c && c->drain && !c->extra[i];
    spin_unlock_irq(&g_lock, f);
    return yes;
}

void* upage_alloc_beside(void) {
    uintptr_t f = spin_lock_irq(&g_lock);
    pchunk_t* c = fullest();
    if (!c) {
        spin_unlock_irq(&g_lock, f);
        c = add_chunk(&f);
    }
    void* p = c ? take(c) : NULL;
    spin_unlock_irq(&g_lock, f);
    return p;
}

void* upage_move(void* p, int alone) {
    if (!marked(p)) return NULL;
    void* n = NULL, *spare = NULL;
    uint32_t i, k;
    for (int again = 0; ; again = 1) {
        uintptr_t f = spin_lock_irq(&g_lock);
        pchunk_t* c = chunk_of((uintptr_t)p, &i);
        int ask = 0;
        if (c && c->drain && c->to) {
            if (!c->to[i] && (c->extra[i] || alone) && c->extra[i] < 0xFFFF) {
                if (spare) {
                    memcpy(spare, p, 4096);
                    c->to[i] = spare;                /* (a reference on each: both stay as they are till the end) */
                    c->extra[i]++;
                    spare = NULL;
                } else ask = !again;
            }
            pchunk_t* d = c->to[i] ? chunk_of((uintptr_t)c->to[i], &k) : NULL;
            if (d && d->extra[k] < 0xFFFF) { d->extra[k]++; n = c->to[i]; }
        }
        spin_unlock_irq(&g_lock, f);
        if (!ask || !(spare = upage_alloc_beside())) break;
    }
    if (spare) upage_free(spare);                    /* (another core moved it, or it went, meanwhile) */
    return n;
}

void upage_drain_end(void) {
    for (uint32_t k = 0; k < g_ndrain; k++) {
        void** to = NULL;
        uint32_t n = 0;
        uintptr_t f = spin_lock_irq(&g_lock);
        pchunk_t* c = chunk_at(g_draining[k]);
        if (c && c->drain) {
            to = c->to;
            n = c->npages;
            c->to = NULL;
            c->drain = 0;
            mark(c, -1);
            place(c, 0);
            if (c->nused) c = NULL;
            else take_out(c);
        } else c = NULL;
        spin_unlock_irq(&g_lock, f);
        if (c) free_chunk(c);
        for (uint32_t i = 0; to && i < n; i++)
            if (to[i]) { upage_free(to[i]); upage_free((void*)(g_draining[k] + (uintptr_t)i * 4096u)); }
        kfree(to);
    }
    g_ndrain = 0;
}

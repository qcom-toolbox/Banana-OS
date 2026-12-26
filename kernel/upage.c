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
    uint16_t       extra[PER];           /* references past the first (pages a fork shares) */
    uint32_t       nused;
    int            high;                 /* from hmem (else the kernel heap) */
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
 * the fullest: the others empty in time and go back. */
#define AT_N    4096u
#define ROOMS   8u                       /* g_room[7]: 7/8 full or more */
#define DRAIN   ROOMS                    /* being emptied: no new pages while there is another place */
#define NOWHERE 0xFFu                    /* full */
static pchunk_t*  g_at[AT_N];
static pchunk_t*  g_room[ROOMS + 1];
static uint64_t   g_used, g_held;
static spinlock_t g_lock = SPINLOCK_INIT; /* (apps fault pages in on every core) */

static pchunk_t** at_of(uintptr_t a) { return &g_at[(uint32_t)(a / CHUNK) % AT_N]; }

/* (the lock held) c into the list its pages in use say; gone: into none */
static void place(pchunk_t* c, int gone) {
    uint8_t l = gone || c->nused == c->npages ? NOWHERE : c->drain ? DRAIN : (uint8_t)(c->nused * ROOMS / c->npages);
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

/* the fullest chunk with room - one being emptied only if there is no other */
static pchunk_t* fullest(void) {
    for (int l = ROOMS - 1; l >= 0; l--) if (g_room[l]) return g_room[l];
    return g_room[DRAIN];
}

static pchunk_t* new_chunk(void) {
    pchunk_t* c = (pchunk_t*)kzalloc(sizeof(pchunk_t));
    if (!c) return NULL;
    uintptr_t mem = 0;
    c->list = NOWHERE;
    c->npages = PER;
#ifdef __x86_64__
    mem = (uintptr_t)hmem_alloc(1);
    c->high = mem != 0;
#endif
    /* the heap: 2 MiB - or, when it is in pieces (compressed pages in it), less;
     * never its last 1/32 (4 MiB at least): what compressing apps' pages needs
     * (kernel/zswap.c: its entries, the compressed data), or nothing could
     * ever be freed again */
    static const uint32_t sizes[] = { PER, 64, 16 };
    uint32_t total = kheap_total_bytes(), used = kheap_used_bytes();
    uint32_t keep = total / 32u > (4u << 20) ? total / 32u : (4u << 20);
    uint32_t avail = total - used > keep ? total - used - keep : 0;
    for (int k = 0; !mem && k < 3; k++) {
        if ((size_t)sizes[k] * 4096u > avail) continue;
        mem = (uintptr_t)kmalloc_aligned((size_t)sizes[k] * 4096u, 4096);
        c->npages = sizes[k];
    }
    if (!mem) { kfree(c); return NULL; }
    c->base = mem;
    /* (the pages past npages: marked used, never handed out) */
    for (uint32_t i = c->npages; i < PER; i++) c->used[i / 64] |= 1ull << (i % 64);
    return c;
}

static void free_chunk(pchunk_t* c) {
#ifdef __x86_64__
    if (c->high) hmem_free(c->base, 1);
    else
#endif
        kfree((void*)c->base);
    kfree(c->to);
    kfree(c);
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

static void* alloc(int reserve) {
    uintptr_t f = spin_lock_irq(&g_lock);
    pchunk_t* c = fullest();
    if (!c || (!reserve && g_held - g_used <= RESERVE * 4096u)) {
        spin_unlock_irq(&g_lock, f);
        pchunk_t* n = new_chunk();                   /* (the heap takes its own lock) */
        f = spin_lock_irq(&g_lock);
        if (n) {
            n->hnext = *at_of(n->base);
            *at_of(n->base) = n;
            place(n, 0);
            g_held += (uint64_t)n->npages * 4096u;
            c = n;
        } else if (!c || !reserve) {
            spin_unlock_irq(&g_lock, f);
            return NULL;
        }
    }
    void* p = take(c);
    spin_unlock_irq(&g_lock, f);
    return p;
}

void* upage_alloc(void) { return alloc(0); }
void* upage_alloc_reserve(void) { return alloc(1); }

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
        place(c, !c->nused);
        if (!c->nused) {                             /* empty: back to the system */
            pchunk_t** pp = at_of(c->base);
            while (*pp != c) pp = &(*pp)->hnext;
            *pp = c->hnext;
            g_held -= (uint64_t)c->npages * 4096u;
            drop = c;
        }
    }
    spin_unlock_irq(&g_lock, f);
    if (drop) free_chunk(drop);
}

uint64_t upage_used_bytes(void) { return g_used; }
uint64_t upage_held_bytes(void) { return g_held; }

/* ── chunks that hold only a few pages ─────────────────────────────────
 * Programs that stay (init, a shell) have pages of theirs anywhere: after
 * bigger ones ended, or while memory is short, a few of them kept hundreds
 * of chunks from going back - most of the RAM taken for nothing.
 * kernel/uspace.c moves them together (uvm_compact). */

#define DRAIN_MAX 128u                               /* chunks at a time (256 MiB) */
static uintptr_t g_draining[DRAIN_MAX];
static uint32_t  g_ndrain;

uint32_t upage_drain(void) {
    uint32_t pages = 0, room = 0;
    uintptr_t f = spin_lock_irq(&g_lock);
    for (uint32_t l = 0; l < ROOMS; l++)
        for (pchunk_t* c = g_room[l]; c; c = c->next) room += c->npages - c->nused;
    spin_unlock_irq(&g_lock, f);
    /* the emptiest first (those half full or more stay), as long as what is
     * in them fits into the rest */
    g_ndrain = 0;
    while (g_ndrain < DRAIN_MAX) {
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
        c->drain = 1;
        c->to = to;
        place(c, 0);
        g_draining[g_ndrain++] = c->base;
        spin_unlock_irq(&g_lock, f);
    }
    return g_ndrain;
}

int upage_draining(void* p) {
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
    void* p = c && !c->drain ? take(c) : NULL;
    spin_unlock_irq(&g_lock, f);
    return p;
}

void* upage_move(void* p, int alone) {
    void* n = NULL;
    uint32_t i, k;
    uintptr_t f = spin_lock_irq(&g_lock);
    pchunk_t* c = chunk_of((uintptr_t)p, &i);
    if (c && c->drain && c->to) {
        if (!c->to[i] && (c->extra[i] || alone) && c->extra[i] < 0xFFFF) {
            pchunk_t* d = fullest();
            void* t = d && !d->drain ? take(d) : NULL;
            if (t) {
                memcpy(t, p, 4096);
                c->to[i] = t;                        /* (a reference on each: both stay as they are till the end) */
                c->extra[i]++;
            }
        }
        pchunk_t* d = c->to[i] ? chunk_of((uintptr_t)c->to[i], &k) : NULL;
        if (d && d->extra[k] < 0xFFFF) { d->extra[k]++; n = c->to[i]; }
    }
    spin_unlock_irq(&g_lock, f);
    return n;
}

void upage_drain_end(void) {
    for (uint32_t k = 0; k < g_ndrain; k++) {
        void** to = NULL;
        uint32_t n = 0;
        uintptr_t f = spin_lock_irq(&g_lock);
        for (pchunk_t* c = *at_of(g_draining[k]); c; c = c->hnext)
            if (c->base == g_draining[k] && c->drain) {
                to = c->to;
                n = c->npages;
                c->to = NULL;
                c->drain = 0;
                place(c, 0);
                break;
            }                                        /* (gone already, and another there by now: not that one) */
        spin_unlock_irq(&g_lock, f);
        for (uint32_t i = 0; to && i < n; i++)
            if (to[i]) { upage_free(to[i]); upage_free((void*)(g_draining[k] + (uintptr_t)i * 4096u)); }
        kfree(to);
    }
    g_ndrain = 0;
}

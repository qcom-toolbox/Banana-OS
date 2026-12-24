/* SPDX-License-Identifier: GPL-3.0-or-later */
/* audiomix.h. A queue is a ring of frames that grows while its program is
 * ahead of the card: a beep takes 64 KB, a player 1 MB. The program writes
 * at head, the timer interrupt reads at tail; both only grow. g_lock is for
 * what both look at: which queues there are, and their buffers. */
#include "audiomix.h"
#ifndef MIX_TEST
#include "../kernel/kheap.h"
#include "../kernel/kstring.h"
#include "../kernel/spinlock.h"
#include "../kernel/task.h"
#include "../kernel/timer.h"
#endif

#define QUEUES   32
#define FIRST    16384u                   /* frames: 0.34 s, 64 KB */
#define LARGEST  262144u
#define AT_MOST  (MIX_RATE * 4u)          /* 4 s are queued at most */
#define PIECE    1024u

typedef struct {
    uint32_t who;
    int      used, ended;
    volatile int writing;                 /* one of its threads queues a sound */
    char     name[24];
    int16_t (*q)[2];
    uint32_t cap;                         /* frames, a power of two */
    volatile uint32_t head, tail;
    uint32_t last;                        /* ms: when it was last taken from */
    uint64_t end;                         /* the place after its last frame that was taken */
} queue_t;

static queue_t    g_queues[QUEUES];
static spinlock_t g_lock;

/* (g_lock held) */
static queue_t* of(uint32_t who) {
    for (int i = 0; i < QUEUES; i++) if (g_queues[i].used && !g_queues[i].ended && g_queues[i].who == who) return &g_queues[i];
    return NULL;
}

/* the buffers nobody needs any more: the program ended and was heard to its
 * end, or it has been quiet for a while (its next sound gets another) */
static void reap(void) {
    for (int i = 0; i < QUEUES; i++) {
        uintptr_t f = spin_lock_irq(&g_lock);
        queue_t* s = &g_queues[i];
        void* q = NULL;
        if (s->used && !s->writing && s->head == s->tail && (s->ended || timer_ms() - s->last > 3000)) { q = s->q; s->used = 0; s->q = NULL; }
        spin_unlock_irq(&g_lock, f);
        kfree(q);
    }
}

/* who's queue, made if there is none, for one of its threads to write to:
 * the others wait (s->writing) */
static queue_t* claim(uint32_t who, const char* name) {
    int16_t (*b)[2] = NULL;
    for (;;) {
        uintptr_t f = spin_lock_irq(&g_lock);
        queue_t* s = of(who);
        int busy = s && s->writing;
        for (int i = 0; !s && b && i < QUEUES; i++) {
            if (g_queues[i].used) continue;
            s = &g_queues[i];
            memset(s, 0, sizeof(*s));
            s->who = who;
            s->used = 1;
            s->last = timer_ms();
            s->q = b;
            s->cap = FIRST;
            kstrlcpy(s->name, name, sizeof(s->name));
            b = NULL;
        }
        if (s && !busy) s->writing = 1;
        spin_unlock_irq(&g_lock, f);
        if (busy) { task_sleep_ms(2); continue; }
        if (s || b) { kfree(b); return s; }                /* (b left and no s: all are taken) */
        reap();
        if (!(b = kmalloc(FIRST * sizeof(*b)))) return NULL;
    }
}

/* a queue twice as long: 0, or -1 */
static int grow(queue_t* s) {
    uint32_t cap = s->cap * 2;
    int16_t (*b)[2] = cap <= LARGEST ? kmalloc(cap * sizeof(*b)) : NULL, (*old)[2] = s->q;
    if (!b) return -1;
    /* (only this thread writes; what the interrupt takes meanwhile is copied for nothing) */
    for (uint32_t i = s->tail, end = s->head; i != end; i++) { b[i & (cap - 1)][0] = old[i & (s->cap - 1)][0]; b[i & (cap - 1)][1] = old[i & (s->cap - 1)][1]; }
    uintptr_t f = spin_lock_irq(&g_lock);
    s->q = b;
    s->cap = cap;
    spin_unlock_irq(&g_lock, f);
    kfree(old);
    return 0;
}

static int sample_at(const uint8_t* p, int bits) {
    return bits == 8 ? ((int)p[0] - 128) * 256 : (int16_t)(p[0] | p[1] << 8);
}

int mix_play(uint32_t who, const char* name, const void* pcm, uint32_t bytes, int rate, int channels, int bits, int (*on)(void)) {
    if ((bits != 8 && bits != 16) || channels < 1 || channels > 2 || rate < 1000 || rate > 192000 || !on()) return -1;
    const uint8_t* src = (const uint8_t*)pcm;
    uint32_t fsz = (uint32_t)(channels * bits / 8), frames = bytes / fsz, right = channels == 2 ? (uint32_t)bits / 8 : 0;
    if (!frames) return 0;
    queue_t* s = claim(who, name);
    if (!s) return -1;
    /* resampled with linear interpolation: pos goes on by rate / 48000 for each frame (16.16) */
    uint64_t step = ((uint64_t)rate << 16) / MIX_RATE, end = (uint64_t)frames << 16;
    int rc = 0;
    for (uint64_t pos = 0; pos < end && !rc;) {
        while (s->cap - (s->head - s->tail) < PIECE || s->head - s->tail >= AT_MOST) {
            if (!on()) { rc = -1; break; }
            if (s->head - s->tail >= AT_MOST || grow(s) != 0) task_sleep_ms(10);        /* full: let it play */
        }
        uint32_t h = s->head;
        for (uint32_t n = 0; !rc && n < PIECE && pos < end; n++, pos += step, h++) {
            uint32_t i = (uint32_t)(pos >> 16);
            int fr = (int)(pos & 0xFFFF);
            const uint8_t *a = src + i * fsz, *b = i + 1 < frames ? a + fsz : a;
            for (int c = 0; c < 2; c++) {
                int v0 = sample_at(c ? a + right : a, bits), v1 = sample_at(c ? b + right : b, bits);
                s->q[h & (s->cap - 1)][c] = (int16_t)(v0 + (int)(((int64_t)(v1 - v0) * fr) >> 16));
            }
        }
        __sync_synchronize();
        s->head = h;
    }
    s->last = timer_ms();
    __sync_lock_release(&s->writing);
    return rc;
}

uint32_t mix_take(int16_t* out, uint32_t frames, uint64_t at, int vol) {
    static int32_t sum[PIECE][2];             /* (one interrupt at a time) */
    uint32_t most = 0;
    if (frames > PIECE) frames = PIECE;
    memset(sum, 0, frames * sizeof(sum[0]));
    uintptr_t f = spin_lock_irq(&g_lock);
    for (int i = 0; i < QUEUES; i++) {
        queue_t* s = &g_queues[i];
        if (!s->used) continue;
        uint32_t t = s->tail, n = s->head - t;
        if (!n) continue;
        if (n > frames) n = frames;
        for (uint32_t k = 0; k < n; k++, t++) { sum[k][0] += s->q[t & (s->cap - 1)][0]; sum[k][1] += s->q[t & (s->cap - 1)][1]; }
        s->tail = t;
        s->end = at + n;
        s->last = timer_ms();
        if (n > most) most = n;
    }
    spin_unlock_irq(&g_lock, f);
    for (uint32_t k = 0; k < frames * 2; k++) {
        int32_t v = sum[k / 2][k & 1] * vol / 100;
        out[k] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
    }
    return most;
}

uint64_t mix_left(uint32_t who, uint64_t played) {
    uintptr_t f = spin_lock_irq(&g_lock);
    queue_t* s = of(who);
    uint64_t n = s ? s->head - s->tail + (s->end > played ? s->end - played : 0) : 0;
    spin_unlock_irq(&g_lock, f);
    return n;
}

void mix_stop(uint32_t who) {
    uintptr_t f = spin_lock_irq(&g_lock);
    queue_t* s = of(who);
    if (s) { s->tail = s->head; s->end = 0; }
    spin_unlock_irq(&g_lock, f);
}

void mix_end(uint32_t who, int drop) {
    uintptr_t f = spin_lock_irq(&g_lock);
    queue_t* s = of(who);
    if (s) {
        s->ended = 1;
        s->writing = 0;
        if (drop) s->tail = s->head;
    }
    spin_unlock_irq(&g_lock, f);
    if (s) reap();
}

void mix_print(textbuf_t* tb, uint64_t played) {
    for (int i = 0; i < QUEUES; i++) {
        char line[96];
        uintptr_t f = spin_lock_irq(&g_lock);
        const queue_t s = g_queues[i];
        spin_unlock_irq(&g_lock, f);
        uint64_t n = s.head - s.tail + (s.end > played ? s.end - played : 0);
        if (!s.used || !n) continue;
        ksnprintf(line, sizeof(line), "plays:      %s, %u ms queued", s.who ? s.name : "the system", (uint32_t)(n * 1000 / MIX_RATE));
        tb_line(tb, line);
    }
}

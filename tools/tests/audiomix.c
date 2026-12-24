/* SPDX-License-Identifier: GPL-3.0-or-later */
/* drivers/audiomix.c on the build computer: tools/test_audiomix.py */
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define MIX_TEST
#define TYPES_H                                            /* (<stdint.h> has them) */
#include "textbuf.h"

typedef pthread_mutex_t spinlock_t;
static uintptr_t spin_lock_irq(spinlock_t* l) { pthread_mutex_lock(l); return 0; }
static void spin_unlock_irq(spinlock_t* l, uintptr_t f) { (void)f; pthread_mutex_unlock(l); }
static int g_live;                                         /* buffers there are */
static void* kmalloc(size_t n) { __sync_fetch_and_add(&g_live, 1); return malloc(n); }
static void kfree(void* p) { if (p) __sync_fetch_and_sub(&g_live, 1); free(p); }
static volatile uint32_t g_ms;
static uint32_t timer_ms(void) { return g_ms; }
static void (*g_asleep)(void);
static void task_sleep_ms(uint32_t ms) { g_ms += ms; if (g_asleep) g_asleep(); else usleep(100); }
static size_t kstrlcpy(char* d, const char* s, size_t n) { return (size_t)snprintf(d, n, "%s", s); }
#define ksnprintf snprintf

#include "../../drivers/audiomix.c"

static int bad;
#define CHECK(what, ok) do { int ok_ = (ok); printf("%s %s\n", ok_ ? "ok  " : "FAIL", what); bad |= !ok_; } while (0)

static int g_card = 1;
static int on(void) { return g_card; }
static uint64_t g_at;                                      /* the place the card's ring is filled to */
static int16_t out[1024][2];
static uint32_t take(uint32_t n, int vol) { uint32_t k = mix_take(out[0], n, g_at, vol); g_at += n; return k; }

/* n frames of one value */
static int play(uint32_t who, uint32_t n, int v) {
    int16_t (*b)[2] = malloc(n * sizeof(*b));
    for (uint32_t i = 0; i < n; i++) b[i][0] = (int16_t)v, b[i][1] = (int16_t)-v;
    int rc = mix_play(who, "prog", b, n * 4, 48000, 2, 16, on);
    free(b);
    return rc;
}

static int slept;
static void drain(void) { slept++; take(480, 100); }
static void unplug(void) { g_card = 0; }

/* a player ahead of the card, its queue growing, while the card plays */
#define LONG 400000u
static void* player(void* a) {
    (void)a;
    for (uint32_t i = 0; i < LONG;) {
        int16_t b[700][2];
        uint32_t n = LONG - i < 700 ? LONG - i : 700;
        for (uint32_t k = 0; k < n; k++, i++) b[k][0] = (int16_t)i, b[k][1] = (int16_t)(i >> 16);
        if (mix_play(9, "long", b, n * 4, 48000, 2, 16, on)) return (void*)1;
    }
    return NULL;
}

int main(void) {
    CHECK("nothing queued: silence", take(100, 100) == 0 && out[0][0] == 0 && mix_left(1, 0) == 0);
    g_card = 0;
    CHECK("no card: refused", play(1, 10, 5) == -1 && g_live == 0);
    g_card = 1;
    CHECK("no such format", mix_play(1, "x", out, 40, 48000, 3, 16, on) == -1 && mix_play(1, "x", out, 40, 48000, 2, 24, on) == -1 && mix_play(1, "x", out, 40, 100, 2, 16, on) == -1);

    play(1, 2000, 1000);
    play(2, 500, 300);
    CHECK("two programs: added up", take(400, 100) == 400 && out[0][0] == 1300 && out[399][1] == -1300);
    CHECK("... until one has no more", take(400, 100) == 400 && out[99][0] == 1300 && out[100][0] == 1000);
    CHECK("the volume, at once", take(400, 50) == 400 && out[0][0] == 500 && out[0][1] == -500);
    CHECK("what is left of each", mix_left(1, g_at - 1200) == 2000 && mix_left(2, g_at - 1200) == 500 && mix_left(1, g_at) == 800 && mix_left(2, g_at) == 0);
    play(2, 5000, 7);
    mix_stop(1);
    CHECK("one stopped, the other goes on", mix_left(1, 0) == 0 && take(100, 100) == 100 && out[0][0] == 7 && mix_left(2, g_at) == 4900);
    char text[200];
    textbuf_t tb = { text, 0, sizeof(text) };
    mix_print(&tb, g_at);
    CHECK("who plays", !strcmp(text, "plays:      prog, 102 ms queued\n"));

    play(3, 1500, 30000);
    play(4, 1500, 30000);
    take(100, 100);
    CHECK("too loud together: cut off, not turned over", out[0][0] == 32767 && out[0][1] == -32768);
    mix_end(3, 0);
    mix_end(4, 1);
    CHECK("one ended still plays, one killed does not", take(1000, 100) == 1000 && out[0][0] == 30007 && mix_left(3, 0) == 0);
    while (take(1000, 100)) { }
    mix_end(2, 0);
    CHECK("... and their buffers are given back", g_live == 1);     /* (1's: it lives, and was not quiet for long) */
    g_ms += 4000;
    play(5, 10, 1);
    CHECK("... also those of one that is quiet", g_live == 1 && play(1, 10, 9) == 0 && take(10, 100) == 10 && out[0][0] == 10);
    mix_end(1, 1);
    mix_end(5, 1);
    CHECK("all given back", g_live == 0);

    uint8_t b8[1000];
    for (int i = 0; i < 1000; i++) b8[i] = (uint8_t)(i < 500 ? 128 : 192);
    mix_play(6, "beep", b8, 1000, 24000, 1, 8, on);
    CHECK("8 bits, one channel, half the rate: twice as many frames", mix_left(6, g_at) == 2000);
    take(998, 100);
    CHECK("... silence first", out[0][0] == 0 && out[997][1] == 0);
    take(1000, 100);
    CHECK("... between two samples, their middle", out[0][0] == 0 && out[1][0] == 8192 && out[2][0] == 16384 && out[2][1] == 16384);
    mix_end(6, 1);

    CHECK("3 s queued without waiting", play(7, 144000, 1) == 0 && !slept && mix_left(7, g_at) == 144000);
    g_asleep = drain;
    CHECK("more than 4 s: waits for the card", play(7, 96000, 2) == 0 && slept > 50 && mix_left(7, g_at) <= 192000 + 1024);
    g_asleep = unplug;
    CHECK("the card goes meanwhile: refused, not waited for", play(7, 96000, 2) == -1);
    g_card = 1;
    mix_end(7, 1);

    int left = 0;
    for (uint32_t i = 0; i < 40; i++) left += play(100 + i, 10, 1) != 0;
    CHECK("more programs than queues", left == 8);
    for (uint32_t i = 0; i < 40; i++) mix_end(100 + i, 1);
    CHECK("... all given back", g_live == 0);

    g_asleep = NULL;
    pthread_t t;
    void* rc;
    uint32_t next = 0, wrong = 0;
    pthread_create(&t, NULL, player, NULL);
    while (next < LONG) {
        uint32_t n = take(1 + next % 1000, 100);
        for (uint32_t k = 0; k < n; k++, next++) wrong += out[k][0] != (int16_t)next || out[k][1] != (int16_t)(next >> 16);
        if (n < 100) usleep(300);
    }
    pthread_join(t, &rc);
    CHECK("every frame of a long sound, once and in its order", !rc && !wrong && mix_left(9, g_at) == 0);
    mix_end(9, 0);
    CHECK("no buffer left", g_live == 0);
    printf(bad ? "audiomix: FAILED\n" : "audiomix: all passed\n");
    return bad;
}

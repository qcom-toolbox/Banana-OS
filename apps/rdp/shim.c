/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * What kernel/rdpclient.c, net/tls12.c and net/credssp.c call in the
 * kernel, from the app API: the window (appwin_*), the keyboard as
 * scancodes (keyboard_*_raw: BANANA_EV_SCANCODE after win_raw_keys), the
 * log (to stderr). TCP and DNS: sock.c.
 */
#include <banana.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "appwin.h"
#include "keyboard.h"
#include "net.h"
#include "serial.h"
#include "random.h"

/* ── the window ────────────────────────────────────────────────────── */

static uint16_t g_keys[256];                /* scancodes come with the other events */
static int      g_kh, g_kt, g_raw_win = -1;

int appwin_open(int owner, const char* title, int w, int h) {
    (void)owner;
    int win = __banana->win_open(title, w, h);
    g_raw_win = win;
    return win;
}
uint32_t* appwin_pixels(int id, int owner) { (void)owner; return (uint32_t*)__banana->win_pixels(id); }
void appwin_update(int id, int owner) { (void)owner; __banana->win_update(id); }
void appwin_close(int id, int owner) { (void)owner; __banana->win_close(id); }
void appwin_set_title(int id, int owner, const char* title) { (void)owner; __banana->win_set_title(id, title); }
void appwin_size(int id, int owner, int* w, int* h) { (void)owner; __banana->win_size(id, w, h); }
int  appwin_kill_requested(int owner) { (void)owner; return 0; }
int  appwin_event(int id, int owner, banana_event_t* ev) {
    (void)owner;
    while (__banana->win_event(id, ev)) {
        if (ev->type != BANANA_EV_SCANCODE) return 1;
        int next = (g_kh + 1) % 256;
        if (next != g_kt) { g_keys[g_kh] = (uint16_t)(ev->key | (ev->x ? 0x200 : 0)); g_kh = next; }
    }
    return 0;
}

/* the keys as scancodes while the window has the focus */
void keyboard_capture_raw(int on) {
    if (g_raw_win >= 0) __banana->win_raw_keys(g_raw_win, on);
    if (!on) g_kh = g_kt = 0;
}
int keyboard_poll_raw(uint8_t* code, int* down, int* e0) {
    if (g_kt == g_kh) return 0;
    uint16_t v = g_keys[g_kt];
    g_kt = (g_kt + 1) % 256;
    *code = (uint8_t)(v & 0x7F);
    *e0 = (v >> 8) & 1;
    *down = (v >> 9) & 1;
    return 1;
}

/* (net/tls12.c: long sums let other tasks in) an app's thread is preempted anyway */
void task_maybe_yield(void) {}

void random_bytes(void* out, uint32_t len) {
    uint8_t* p = (uint8_t*)out;
    while (len) {
        unsigned int r = __banana->random();
        for (int i = 0; i < 4 && len; i++, len--) { *p++ = (uint8_t)r; r >>= 8; }
    }
}

void net_wait(uint32_t max_ms) { __banana->sleep_ms(max_ms); }

void klog(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
}

/* ── the kernel library calls ──────────────────────────────────────── */

void* kmalloc(size_t n) { return malloc(n ? n : 1); }
void* kzalloc(size_t n) { return calloc(1, n ? n : 1); }
void* krealloc(void* p, size_t n) { return realloc(p, n); }
void  kfree(void* p) { free(p); }
int kvsnprintf(char* b, size_t n, const char* f, va_list ap) { return vsnprintf(b, n, f, ap); }
int ksnprintf(char* b, size_t n, const char* f, ...) {
    va_list ap;
    va_start(ap, f);
    int r = vsnprintf(b, n, f, ap);
    va_end(ap);
    return r;
}
uint32_t timer_ms(void) { return __banana->ticks_ms(); }

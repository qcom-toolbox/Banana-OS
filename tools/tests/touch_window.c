/* SPDX-License-Identifier: GPL-3.0-or-later */
/* For tools/test_touchscreen_vm.py: a window that says which mouse events it
 * gets, a line each; `q` ends it. No library: gcc -static -nostdlib. */
#include "../../sdk/include/banana_api.h"
__asm__(".section .note.banana,\"a\",@note\n.balign 4\n.long 7\n.long 4\n.long 1\n.asciz \"Banana\"\n.balign 4\n.long 2\n.text\n"
        ".globl _start\n_start:\n and $-16, %rsp\n call start\n");
static long call(long n, long a, long b, long c) {
    long r;
    __asm__ volatile("syscall" : "=a"(r) : "a"(n), "D"(a), "S"(b), "d"(c) : "rcx", "r8", "r9", "r10", "r11", "memory");
    return r;
}
static char g_line[160];
static long g_n;
static void say(const char* s) {
    for (; *s && g_n < (long)sizeof(g_line); s++) g_line[g_n++] = *s;
    if (g_line[g_n - 1] == '\n') { call(5, 1, (long)g_line, g_n); g_n = 0; }
}
static void num(int v) {
    char b[24], *p = b + 23;
    unsigned u = v < 0 ? -(unsigned)v : (unsigned)v;
    *p = 0;
    do *--p = (char)('0' + u % 10); while (u /= 10);
    if (v < 0) *--p = '-';
    say(p);
}
__attribute__((used)) void start(void) {
    int w = (int)call(32, (long)"Touch test", 700, 440), held = 0;
    if (w < 0) { say("window none\n"); call(4, 1, 0, 0); }
    unsigned* px = (unsigned*)call(33, w, 0, 0);
    for (int i = 0; i < 700 * 440; i++) px[i] = 0x203040;
    call(34, w, 0, 0);
    call(82, w, 0, 0);
    say("window open\n");
    for (;;) {
        banana_event_t ev;
        while (call(35, w, (long)&ev, 0) == 1) {
            if (ev.type == BANANA_EV_CLOSE || (ev.type == BANANA_EV_KEY && ev.key == 'q')) { say("window closed\n"); call(4, 0, 0, 0); }
            if (ev.type == BANANA_EV_MOUSE_MOVE && !held) continue;
            const char* what = ev.type == BANANA_EV_MOUSE_DOWN ? "down " : ev.type == BANANA_EV_MOUSE_UP ? "up " :
                               ev.type == BANANA_EV_MOUSE_MOVE ? "move " : ev.type == BANANA_EV_WHEEL ? "wheel " : 0;
            if (!what) continue;
            if (ev.type == BANANA_EV_MOUSE_DOWN) held = 1;
            if (ev.type == BANANA_EV_MOUSE_UP) held = 0;
            say("ev "); say(what);
            if (ev.type != BANANA_EV_MOUSE_MOVE && ev.type != BANANA_EV_WHEEL) { num(ev.button); say(" "); }
            if (ev.type != BANANA_EV_WHEEL) { num(ev.x); say(" "); }
            num(ev.y); say("\n");
        }
        call(28, 5, 0, 0);
    }
}

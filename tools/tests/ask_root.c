/* SPDX-License-Identifier: GPL-3.0-or-later */
/* For tools/test_hardening_vm.py: a program that is not doas and asks to be
 * root as doas does - `ask_root COMMAND FILE [args...]`: for COMMAND, then
 * says who it is and starts FILE; `ask_root ? PASSWORD` tries that one for
 * its own user. No library: gcc -static -nostdlib. */
#include <stdint.h>
__asm__(".section .note.banana,\"a\",@note\n.balign 4\n.long 7\n.long 4\n.long 1\n.asciz \"Banana\"\n.balign 4\n.long 2\n.text\n"
        ".globl _start\n_start:\n mov %rsp, %rdi\n and $-16, %rsp\n call start\n");
static long call(long n, long a, long b, long c, long d) {
    register long r10 __asm__("r10") = d;
    long r;
    __asm__ volatile("syscall" : "=a"(r) : "a"(n), "D"(a), "S"(b), "d"(c), "r"(r10) : "rcx", "r11", "memory");
    return r;
}
static char g_line[200];
static long g_n;
static void say(const char* s) {                    /* (a line at a time: the kernel's log is on that terminal too) */
    for (; *s && g_n < (long)sizeof(g_line); s++) g_line[g_n++] = *s;
    if (g_line[g_n - 1] == '\n') { call(5, 1, (long)g_line, g_n, 0); g_n = 0; }
}
static void num(int v) {
    char b[24], *p = b + 23;
    unsigned u = v < 0 ? -(unsigned)v : (unsigned)v;
    *p = 0;
    do *--p = (char)('0' + u % 10); while (u /= 10);
    if (v < 0) *--p = '-';
    say(p);
}
__attribute__((used)) void start(long* sp) {
    long argc = sp[0];
    char** argv = (char**)(sp + 1);
    char** envp = argv + argc + 1;
    uint32_t ids[8] = { 9, 9, 9, 9, 9, 9, 9, 9 };
    if (argc < 3) call(4, 2, 0, 0, 0);
    if (argv[1][0] == 63) {                                           /* ? */
        say("guess "); num((int)call(168, 4, 0, (long)argv[2], 0)); say("\n");   /* BANANA_AUTH_CHECK */
        call(4, 0, 0, 0, 0);
    }
    say("auth "); num((int)call(168, 1, 0, 0, (long)argv[1]));            /* BANANA_AUTH_DOAS, root, no password */
    call(167, 0, (long)ids, sizeof(ids), 0);                                    /* BANANA_CRED_GET */
    say(" uid "); num((int)ids[0]); say(","); num((int)ids[1]); say("\n");
    say("exec "); num((int)call(138, (long)argv[2], (long)(argv + 2), (long)envp, 0)); say("\n");
    call(4, 1, 0, 0, 0);
}

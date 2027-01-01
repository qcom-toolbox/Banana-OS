/* SPDX-License-Identifier: GPL-3.0-or-later */
/* For tools/test_hardening_vm.py: a program that is not doas and asks to be
 * root as doas does - `ask_root COMMAND FILE [args...]`: for COMMAND, then
 * says who it is and starts FILE; `ask_root ? PASSWORD` tries that one for
 * its own user; `ask_root fd FILE`: opens it to read and asks for its mode, its
 * owner and its dates through the descriptor; `ask_root pty HOW`: makes a terminal, says its
 * number, then what is written there; `ask_root img FILE FOLDER`: has the
 * system decode a picture and asks whether a folder is there. No library: gcc -static -nostdlib. */
#include <stdint.h>
__asm__(".section .note.banana,\"a\",@note\n.balign 4\n.long 7\n.long 4\n.long 1\n.asciz \"Banana\"\n.balign 4\n.long 2\n.text\n"
        ".globl _start\n_start:\n mov %rsp, %rdi\n and $-16, %rsp\n call start\n");
static long call5(long n, long a, long b, long c, long d, long e) {
    register long r10 __asm__("r10") = d;
    register long r8 __asm__("r8") = e;
    long r;
    __asm__ volatile("syscall" : "=a"(r) : "a"(n), "D"(a), "S"(b), "d"(c), "r"(r10), "r"(r8) : "rcx", "r11", "memory");
    return r;
}
static long call(long n, long a, long b, long c, long d) { return call5(n, a, b, c, d, 0); }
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
    if (argv[1][0] == 'f' && argv[1][1] == 'd' && !argv[1][2]) {
        long f = call(16, (long)argv[2], 1, 0, 0);                        /* open, to read */
        say(f < 3 ? "fd closed" : "fd open");
        say(" mode "); num((int)call(153, f, 1, 0666, 0));                /* fs_fdattr: fchmod, fchown, futimens */
        say(" owner "); num((int)call(153, f, 2, 1001, 1001));
        say(" group "); num((int)call(153, f, 2, -1, 10));
        say(" date "); num((int)call(153, f, 4, 5, 5));
        say(" touch "); num((int)call(153, f, 4, -1, -1)); say("\n");
        call(4, 0, 0, 0, 0);
    }
    if (argv[1][0] == 'p' && argv[1][1] == 't') {
        static char b[512];
        int n = 0, m = (int)call(16, (long)"/dev/ptmx", 3, 0, 0);
        call(144, m, 0x40045431, (long)&n, 0);                            /* TIOCSPTLCK, TIOCGPTN */
        call(144, m, 0x80045430, (long)&n, 0);
        say("pty "); num(n); say("\n");
        for (;;) {
            long k = call(17, m, (long)b, sizeof(b), 0);
            if (k > 0) call(5, 1, (long)b, k, 0);
            else call(28, 100, 0, 0, 0);                                  /* (nobody has it open) */
        }
    }
    if (argv[1][0] == 'i' && argv[1][1] == 'm' && argc > 3) {
        static int w, h;
        static long st[4];
        static char why[96];
        say("image "); num(call5(78, (long)argv[2], (long)&w, (long)&h, (long)why, sizeof(why)) ? w : -1);
        say(" folder "); num((int)call(23, (long)argv[3], (long)st, 0, 0)); say(" "); say(why); say("\n");
        call(4, 0, 0, 0, 0);
    }
    say("auth "); num((int)call(168, 1, 0, 0, (long)argv[1]));            /* BANANA_AUTH_DOAS, root, no password */
    call(167, 0, (long)ids, sizeof(ids), 0);                                    /* BANANA_CRED_GET */
    say(" uid "); num((int)ids[0]); say(","); num((int)ids[1]); say("\n");
    say("exec "); num((int)call(138, (long)argv[2], (long)(argv + 2), (long)envp, 0)); say("\n");
    call(4, 1, 0, 0, 0);
}

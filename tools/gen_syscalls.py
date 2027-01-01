#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Banana OS's system call numbers (64-bit): the frozen list and what is made from it.

A call's number is the index of its field in banana_api_t (the table the
kernel gives a program): the kernel's stub for it is "mov eax, N; syscall".
abi/syscalls.list freezes them: a number never moves and is never given to
another call; a call that goes away stays listed and answers -ENOSYS; a new
call takes the next number (new fields only ever go at the end of the table).

  gen_syscalls.py --check            the table still matches the list (the build runs it)
  gen_syscalls.py --add              list the table's new calls (after adding them to banana_api.h)
  gen_syscalls.py --header OUT       write banana/syscall.h: SYS_banana_* and the inline calls
  gen_syscalls.py --table OUT.c      write a program's own table (mlibc: no table from the kernel)
  gen_syscalls.py --cancel OUT.c     write the stubs a thread can be cancelled in (mlibc)

The numbers are computed by the host's gcc (offsetof in an x86_64 build of
banana_api.h), so they are the kernel's own and not a parse of the header.
"""
import argparse, os, re, subprocess, sys, tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
API = ROOT / 'sdk/include/banana_api.h'
LIST = ROOT / 'abi/syscalls.list'
# the calls that may wait for good
CANCEL = ('write open read wait sleep_ms poll poll_mask poll_word proc_wait sig_suspend fd_fcntl '
          'sock_connect sock_accept sock_send sock_recv fd_sendfds fd_recvfds ipc').split()


def fields():
    """(name, is_function) for each member of banana_api_t, in order."""
    text = API.read_text()
    m = re.search(r'typedef struct banana_api \{(.*?)\n\} banana_api_t;', text, re.S)
    if not m:
        sys.exit('gen_syscalls: no banana_api_t in ' + str(API))
    body = re.sub(r'/\*.*?\*/', ' ', m.group(1), flags=re.S)
    body = re.sub(r'//[^\n]*', ' ', body)
    out = []
    depth, cur = 0, ''
    for ch in body:
        if ch == '(':
            depth += 1
        elif ch == ')':
            depth -= 1
        if ch == ';' and depth == 0:
            decl = ' '.join(cur.split())
            cur = ''
            if not decl:
                continue
            f = re.match(r'[^(]*\(\s*\*\s*(\w+)\s*\)', decl)
            if f:
                out.append((f.group(1), True))
            else:
                for part in decl.split(','):
                    n = re.findall(r'(\w+)\s*(?:\[[^\]]*\])?\s*$', part.strip())
                    if n:
                        out.append((n[0], False))
        else:
            cur += ch
    return out


def numbers():
    """{function field: its number} - offsetof / 8, by the host's gcc."""
    fns = [n for n, f in fields() if f]
    src = '#include <stddef.h>\n#include <stdio.h>\n#include "banana_api.h"\nint main(void) {\n'
    src += '    printf("%zu\\n", sizeof(banana_api_t) / sizeof(void*));\n'
    for n in fns:
        src += '    printf("%%zu %s\\n", offsetof(banana_api_t, %s) / sizeof(void*));\n' % (n, n)
    src += '    return 0;\n}\n'
    with tempfile.TemporaryDirectory(dir=os.environ.get('GEN_SYSCALLS_TMP') or None) as d:
        c, exe = Path(d) / 'n.c', Path(d) / 'n'
        c.write_text(src)
        subprocess.run([os.environ.get('HOSTCC', 'gcc'), '-m64', '-std=gnu11', '-I', str(API.parent), '-o', str(exe), str(c)], check=True)
        lines = subprocess.run([str(exe)], check=True, capture_output=True, text=True).stdout.split('\n')
    slots = int(lines[0])
    num = {}
    for ln in lines[1:]:
        if ln.strip():
            k, n = ln.split()
            num[n] = int(k)
    return num, slots


def read_list():
    out = []
    for ln in LIST.read_text().splitlines():
        ln = ln.split('#', 1)[0].strip()
        if ln:
            k, n = ln.split()[:2]
            out.append((int(k), n))
    return out


def check(num):
    bad = []
    listed = read_list()
    names = {n for _, n in listed}
    seen = set()
    for k, n in listed:
        if k in seen:
            bad.append('number %d is listed twice' % k)
        seen.add(k)
        if n.startswith('gone_'):
            continue
        if n not in num:
            bad.append('%s (%d) is not in banana_api_t any more: keep its field, or rename it gone_%s in the list' % (n, k, n))
        elif num[n] != k:
            bad.append('%s moved from %d to %d: fields of banana_api_t never move (new ones go at the end)' % (n, k, num[n]))
    top = max(seen) if seen else -1
    for n, k in sorted(num.items(), key=lambda x: x[1]):
        if n not in names:
            if k <= top:
                bad.append('%s (%d) is new but not after the last listed number %d' % (n, k, top))
            else:
                bad.append('%s (%d) is new: run tools/gen_syscalls.py --add' % (n, k))
    return bad


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--check', action='store_true')
    ap.add_argument('--add', action='store_true')
    ap.add_argument('--header')
    ap.add_argument('--table')
    ap.add_argument('--cancel')
    ap.add_argument('--stamp', help='touch this file when --check passes')
    a = ap.parse_args()
    num, slots = numbers()
    if a.add:
        names = {n for _, n in read_list()}
        new = sorted((k, n) for n, k in num.items() if n not in names)
        with LIST.open('a') as f:
            for k, n in new:
                f.write('%d %s\n' % (k, n))
        print('gen_syscalls: %d new call(s) listed' % len(new))
    bad = check(num)
    if bad:
        for b in bad:
            print('gen_syscalls: ' + b, file=sys.stderr)
        sys.exit(1)
    if a.stamp:
        Path(a.stamp).parent.mkdir(parents=True, exist_ok=True)
        Path(a.stamp).write_text('ok\n')
    listed = read_list()
    if a.header:
        h = ['/* SPDX-License-Identifier: BSD-2-Clause */',
             '/* Banana OS system call numbers (x86_64). Generated by tools/gen_syscalls.py',
             ' * from abi/syscalls.list: do not edit. See docs/ABI.md.',
             ' *',
             ' * A call: its number in rax, its arguments in rdi rsi rdx r10 r8 r9, then',
             ' * the syscall instruction; the result comes back in rax (rcx and r11 are',
             ' * lost). A number the running system does not have answers -ENOSYS (-38)',
             ' * to a program marked with the abi note (BANANA_ABI_NOTE). The arguments',
             ' * and results are those of the matching field of banana_api_t. */',
             '#ifndef BANANA_SYSCALL_H', '#define BANANA_SYSCALL_H', '',
             '#define BANANA_ABI 1', '',
             '/* the note that marks a program as calling by number: it then gets no table',
             ' * (_banana_start is passed NULL), and unknown numbers answer -ENOSYS */',
             '#define BANANA_ABI_NOTE_NAME "Banana"',
             '#define BANANA_ABI_NOTE_TYPE 1', '']
        for k, n in listed:
            h.append('#define SYS_banana_%s %d' % (n, k))
        h.append('#define SYS_banana_COUNT %d' % (max(k for k, _ in listed) + 1))
        h += ['',
              '#if defined(__x86_64__) && !defined(__ASSEMBLER__)',
              'static inline long __banana_syscall6(long n, long a, long b, long c, long d, long e, long f) {',
              '    register long r10 __asm__("r10") = d;',
              '    register long r8 __asm__("r8") = e;',
              '    register long r9 __asm__("r9") = f;',
              '    long ret;',
              '    __asm__ volatile("syscall" : "=a"(ret) : "a"(n), "D"(a), "S"(b), "d"(c), "r"(r10), "r"(r8), "r"(r9)',
              '                     : "rcx", "r11", "memory");',
              '    return ret;',
              '}',
              '#define __banana_syscall(n, ...) __banana_syscall_n(n, __VA_ARGS__, 0, 0, 0, 0, 0, 0)',
              '#define __banana_syscall_n(n, a, b, c, d, e, f, ...) \\',
              '    __banana_syscall6((n), (long)(a), (long)(b), (long)(c), (long)(d), (long)(e), (long)(f))',
              '#endif', '', '#endif', '']
        Path(a.header).parent.mkdir(parents=True, exist_ok=True)
        Path(a.header).write_text('\n'.join(h))
    if a.table:
        live = [(k, n) for k, n in listed if not n.startswith('gone_')]
        t = ['/* SPDX-License-Identifier: BSD-2-Clause */',
             '/* A program\'s own call table: banana_api_t filled with stubs that make',
             ' * each call by its number, for a program the kernel gives no table (the',
             ' * abi note). Generated by tools/gen_syscalls.py: do not edit. */',
             '#include <banana_api.h>', '',
             '__asm__(".pushsection .text.banana_stubs,\\"ax\\",@progbits\\n"']
        for k, n in live:
            t.append('        ".p2align 4\\n.local __bsys_%s\\n.type __bsys_%s,@function\\n__bsys_%s:\\n'
                     'mov %%rcx, %%r10\\nmov $%d, %%eax\\nsyscall\\nret\\n.size __bsys_%s, .-__bsys_%s\\n"' % (n, n, n, k, n, n))
        t.append('        ".popsection\\n");')
        t.append('')
        for k, n in live:
            t.append('extern char __bsys_%s[] __asm__("__bsys_%s") __attribute__((visibility("hidden")));' % (n, n))
        # a thread made by the system's own call: with mlibc's record of it
        # (thread.cpp), without which errno and the like are not there
        t += ['', 'int __banana_thread_create(int (*fn)(void*), void* arg) __attribute__((visibility("hidden")));',
              '__attribute__((visibility("hidden"))) int __banana_thread_create_raw(int (*fn)(void*), void* arg) {',
              '    return ((int (*)(int (*)(void*), void*))(void*)__bsys_thread_create)(fn, arg);', '}',
              'extern const unsigned char __banana_font8x8[128][8];', '',
              '/* the release: filled in at the start (entry.cpp). Not a pointer set there: a',
              ' * static program\'s start relocates this table once more */',
              '__attribute__((visibility("hidden"))) char __banana_release[16];', '',
              'banana_api_t __banana_own = {',
              '    .magic = BANANA_API_MAGIC,',
              '    .version = BANANA_API_VERSION,',
              '    .size = sizeof(banana_api_t),',
              '    .arch = "x86_64",',
              '    .os_version = __banana_release,',
              '    .font8x8 = &__banana_font8x8[0][0],']
        for k, n in live:
            stub = '__banana_thread_create' if n == 'thread_create' else '__bsys_' + n
            t.append('    .%s = (__typeof__(((banana_api_t*)0)->%s))(void*)%s,' % (n, n, stub))
        t += ['};', '']
        Path(a.table).parent.mkdir(parents=True, exist_ok=True)
        Path(a.table).write_text('\n'.join(t))
    if a.cancel:
        num = {n: k for k, n in listed}
        t = ['/* SPDX-License-Identifier: BSD-2-Clause */',
             '/* The calls that may wait, for a thread that is in a cancellation point',
             ' * (ports/mlibc: generic/cancel.cpp): with a request there already they',
             ' * answer -EINTR and are not made. 0x30 and 0x34: Tcb::cancelBits, of which',
             ' * 1 is "enabled" and 4 "asked for", and Tcb::cancelPoint (mlibc/tcb.hpp).',
             ' * Generated by tools/gen_syscalls.py: do not edit. */',
             '__asm__(".pushsection .text.banana_cancel,\\"ax\\",@progbits\\n"',
             '        ".globl __bcan_begin\\n.hidden __bcan_begin\\n__bcan_begin:\\n"']
        for n in CANCEL:
            t.append('        ".p2align 4\\n.globl __bcan_%s\\n.hidden __bcan_%s\\n.type __bcan_%s,@function\\n__bcan_%s:\\n"' % (n, n, n, n))
            t.append('        "mov %fs:0, %r11\\ncmpl $0, 0x34(%r11)\\nje 1f\\nmov 0x30(%r11), %r11d\\nand $5, %r11d\\n"')
            t.append('        "cmp $5, %%r11d\\nje __bcan_cut\\n1: mov %%rcx, %%r10\\nmov $%d, %%eax\\nsyscall\\nret\\n.size __bcan_%s, .-__bcan_%s\\n"' % (num[n], n, n))
        t += ['        ".globl __bcan_end\\n.hidden __bcan_end\\n__bcan_end:\\n"',
              '        ".globl __bcan_cut\\n.hidden __bcan_cut\\n__bcan_cut: mov $-4, %rax\\nret\\n.popsection\\n");', '']
        Path(a.cancel).parent.mkdir(parents=True, exist_ok=True)
        Path(a.cancel).write_text('\n'.join(t))


if __name__ == '__main__':
    main()

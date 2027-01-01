#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""cxref (apps/unixtools): who declares and who uses each name of a C program, the
#if's followed, old C, the forms of the table, and text that is no C at all."""
import os, random, re, subprocess
from pathlib import Path

root = Path(__file__).resolve().parents[1]
out = root / 'build/test/cxref'
out.mkdir(parents=True, exist_ok=True)
(out / 'm.c').write_text('int cxref_main(int, char**);\nint main(int c, char** v) { return cxref_main(c, v); }\n')
subprocess.run(['cc', '-Wall', '-Wextra', '-Werror', '-O1', '-g', '-fsanitize=address,undefined', '-fno-sanitize-recover', '-D_GNU_SOURCE', f'-I{root / "apps/unixtools"}',
                '-o', str(out / 'cxref'), str(out / 'm.c'), str(root / 'apps/unixtools/cxref.c')], check=True)
# (it ends right after: what it still holds is not a leak)
env = dict(os.environ, ASAN_OPTIONS='detect_leaks=0', LC_ALL='C.UTF-8')
bad = 0


def check(name, ok, got=''):
    global bad
    bad += not ok
    print(('PASS ' if ok else 'FAIL ') + name + ('' if ok else f'\n     {got}'))


def run(*args):
    r = subprocess.run([str(out / 'cxref'), *args], cwd=out, env=env, capture_output=True, text=True, errors='replace', timeout=60)
    return r.returncode, r.stdout, r.stderr


def table(text, *args):
    """{(name, function): 'lines'}"""
    (out / 'a.c').write_text(text)
    rc, o, e = run('-s', '-w', '1000', *args, 'a.c')
    rows = [l.split(None, 3) for l in o.splitlines()[3:] if l]
    return {(r[0], r[2]): r[3] for r in rows} if rc == 0 and not e else (rc, e)


T = table('''/* a comment: not_me */
#include <stdio.h>
#define MAX(a, b) ((a) > (b) ? (a) : (b)) + LIMIT
#define LIMIT 10
#if LIMIT > 5 && !defined(SMALL)
typedef struct node { struct node* next; int value : 3; } node_t;
#else
int never;
#endif
enum color { RED, GREEN = LIMIT, BLUE };
static int total, table[LIMIT] = { RED, GREEN };
extern int puts(const char*);
int add(node_t* n, int (*f)(int x), unsigned v) {
    node_t* p = n;
    size_t k = sizeof(*p);
    for (int i = 0; i < 10; i++) { total += f(i) * v; table[i] = p->value; }
again:
    if (k) { const char* s = "total"; puts(s); goto again; }
    switch (v) { case RED: return MAX(total, 1); default: break; }
    p = (node_t*)0;
    return total;
}
int old(a, b) int a; char* b; { return a + *b; }
''')
WANT = {('BLUE', '--'): '*10', ('GREEN', '--'): '*10 11', ('LIMIT', '--'): '3 *4 5 10 11', ('MAX', '--'): '*3', ('MAX', 'add'): '19', ('RED', '--'): '*10 11',
        ('RED', 'add'): '19', ('SMALL', '--'): '5', ('a', 'old'): '*23', ('add', '--'): '*13', ('again', 'add'): '*17 18', ('b', 'old'): '*23', ('color', '--'): '*10',
        ('f', 'add'): '*13 16', ('i', 'add'): '*16', ('k', 'add'): '*15 18', ('n', 'add'): '*13 14', ('next', '--'): '*6', ('node', '--'): '*6', ('node_t', '--'): '*6',
        ('node_t', 'add'): '13 14 20', ('old', '--'): '*23', ('p', 'add'): '*14 15 16 20', ('puts', '--'): '*12', ('puts', 'add'): '18', ('s', 'add'): '*18',
        ('size_t', 'add'): '15', ('table', '--'): '*11', ('table', 'add'): '16', ('total', '--'): '*11', ('total', 'add'): '16 19 21', ('v', 'add'): '*13 16 19',
        ('value', '--'): '*6', ('value', 'add'): '16', ('x', 'add'): '*13'}
check('a program: each name, its function, its lines, "*" where it is declared', T == WANT, {k: (T.get(k), WANT.get(k)) for k in set(T) | set(WANT) if T.get(k) != WANT.get(k)} if isinstance(T, dict) else T)

IFS = '#if A\nint a;\n#elif B == 2\nint b;\n#elif defined(C) || D(1)\nint c;\n#else\nint e;\n#endif\n#ifndef A\nint n;\n#endif\n#undef A\n#ifdef A\nint u;\n#endif\n'
names = lambda t: ''.join(sorted(k[0] for k in t if k[0].islower()))
got = [names(table(IFS, *a)) for a in ((), ('-DA',), ('-D', 'B=2'), ('-DB=1+1', '-DA=0'), ('-DA', '-UA'))]
check("#if, -D and -U: the part that is read (what is not known is)", got == ['cn', 'a', 'bn', 'b', 'cn'], got)
E = [('1 + 2 * 3 == 7', 1), ('(1 ? 0 : 1)', 0), ("'a' == 97", 1), ('-1 > 0', 0), ('1 << 3 == 8 && ~0', 1), ('5 % 0', 0), ('1/0', 0), ('0x10 == 16UL', 1), ('NOTHING', 0), ('!defined NOTHING', 1), ('(((1)))', 1), ('1 ||', 1)]
got = [e for e, v in E if (('y', '--') in table(f'#if {e}\nint y;\n#endif\n')) != bool(v)]
check('what an #if may say', not got, got)
check('a macro that is itself: no end to look for', ('z', '--') in table('#define X X\n#if X\nint w;\n#else\nint z;\n#endif\n'))

# the forms of the table
(out / 'b.c').write_text('int one; int g(void) { return one; }\n')
(out / 'c.c').write_text('extern int one; int h(void) { return one; }\n' + 'int long_one(void) { return\n' + 'one +\n' * 60 + '1; }\n')
rc, o, e = run('b.c', 'c.c')
check('a table for each file, its name first', rc == 0 and re.findall(r'^(\S+):$', o, re.M) == ['b.c', 'c.c'] and o.count('NAME ') == 2, o[:300])
check('80 columns', max(map(len, o.splitlines())) <= 80 and '           ' + '   ' in o, max(map(len, o.splitlines())))
rc, o, e = run('-c', '-w', '60', 'b.c', 'c.c')
check('-c: one table; -w: its width', rc == 0 and o.count('NAME ') == 1 and max(map(len, o.splitlines())) <= 60 and [l.split()[1] for l in o.splitlines() if l.startswith('one ')] == ['b.c', 'b.c', 'c.c', 'c.c', 'c.c'], o[:400])
rc, o, e = run('-cs', '-o', 'x.out', 'b.c')
check('-s: no file names; -o: into a file', rc == 0 and not o and 'b.c:' not in (out / 'x.out').read_text() and '\none ' in (out / 'x.out').read_text())
rc, o, e = run('nosuch.c', 'b.c')
check('a file that is not there: said, the others done', rc == 1 and 'nosuch.c' in e and '\none ' in o, (rc, e))
check('no file: how to use it', run()[0] == 2 and run('-z', 'b.c')[0] == 2)

# this system's own sources: every function ctags' plain look finds is declared somewhere
look = re.compile(r'^(?:static )?(?:inline )?(?:const )?(?:struct )?[a-z_0-9]+\*? ([a-z_0-9]+)\([^;]*\{(?: .*)?$')
for d in ('kernel', 'fs', 'net'):
    files = sorted((root / d).glob('*.c'))
    want = {m.group(1) for f in files for l in f.read_text(errors='replace').splitlines() if '= {' not in l and (m := look.match(l))} - {'__attribute__'}
    rc, o, e = run('-c', '-s', *([] if d == 'net' else ['-D__x86_64__']), '-D__STDC_HOSTED__=0', '-w', '100000', *map(str, files))
    have, name = set(), ''
    for l in o.splitlines():
        if l[:1].strip(): name = l.split()[0]
        if '*' in l: have.add(name)
    left = want - have                          # (in a part of an #if that is not read)
    check(f'{d}: {len(want)} functions, {len(left)} of them in parts for other systems', rc == 0 and len(want) > 200 and len(left) < len(want) // 12, sorted(left)[:30])

# no C at all
rnd = random.Random(7)
src = ''.join(f.read_text(errors='replace')[:20000] for f in sorted((root / 'fs').glob('*.c'))[:4])
odd = ['(', ')', '{', '}', '[', ';', ',', '*', 'int ', 'struct ', 'enum {', '#if ', '#define A(', '\\\n', '/*', '"', "'", ':', '=', 'x ', '\n', '#endif\n', '#else\n', 'typedef ', 'for (', '?', '...']
fail = ''
for i in range(250):
    if i % 2: t = ''.join(rnd.choice(odd) for _ in range(rnd.randrange(1, 400)))
    else:
        a = rnd.randrange(len(src) - 3000); t = list(src[a:a + 3000])
        for _ in range(rnd.randrange(1, 30)): t[rnd.randrange(len(t))] = rnd.choice(odd)
        t = ''.join(t)
    (out / 'f.c').write_text(t)
    rc, o, e = run('f.c')
    if rc: fail = f'{i}: {rc} {e[-600:]}'; break
for t in ('(' * 50000, '{' * 50000, 'int ' + '(*' * 20000, '#if ' + '(' * 50000 + '\n', '#if ' + '!' * 50000 + '1\n', 'struct {' * 20000, 'int f(' * 20000):
    (out / 'f.c').write_text(t)
    rc, o, e = run('f.c')
    if rc: fail = f'{t[:12]}...: {rc} {e[-600:]}'
check('text that is no C: no harm', not fail, fail)
raise SystemExit(1 if bad else 0)

#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""ctags (apps/unixtools): what it finds in C, C++, Python, shell, Go, Fortran
and Rust, the file `tags` it writes, and every function of this system's own C."""
import os, re, subprocess, sys
from pathlib import Path

root = Path(__file__).resolve().parents[1]
out = root / 'build/test/ctags'
out.mkdir(parents=True, exist_ok=True)
(out / 'm.c').write_text('int ctags_main(int, char**);\nint main(int c, char** v) { return ctags_main(c, v); }\n')
subprocess.run(['cc', '-Wall', '-Wextra', '-Werror', '-O1', '-g', '-fsanitize=address,undefined', '-D_GNU_SOURCE', f'-I{root / "apps/unixtools"}',
                '-o', str(out / 'ctags'), str(out / 'm.c'), str(root / 'apps/unixtools/ctags.c')], check=True)
# (it ends right after: what it still holds is not a leak)
env = dict(os.environ, ASAN_OPTIONS='detect_leaks=0', LC_ALL='C.UTF-8')
bad = 0


def check(name, ok, got=''):
    global bad
    bad += not ok
    print(('PASS ' if ok else 'FAIL ') + name + ('' if ok else f'\n     {got}'))


def run(*args):
    r = subprocess.run([str(out / 'ctags'), *args], cwd=out, env=env, capture_output=True, text=True)
    return r.returncode, r.stdout, r.stderr


def found(name, text):
    (out / name).write_text(text)
    rc, o, e = run('-x', name)
    return ' '.join(':'.join(l.split()[:2]) for l in o.splitlines()) if rc == 0 and not e else f'rc {rc}: {e}'


FILES = {
    'a.c': (r'''/* a comment { */
#include <stdio.h>
#define ONE 1
#define TWO(a, b) ((a) + \
   (b))
typedef struct { int x; } point_t;
typedef struct node { struct node* next; int v[3]; } node_t, *node_p;
typedef int (*callback)(int, char*);
typedef unsigned long word;
struct plain { int a; struct inner { int q; } i; };
enum color { RED, GREEN };
union u { int a; float b; };
static const char* names[] = { "a{", "b" };
int proto(int a);
struct plain* make(int a, int (*f)(int)) {
    if (a) { return 0; }
    for (;;) { f(a); }
}
#ifdef X
int cond(void) {
#else
int cond(int y) {
#endif
    return 0;
}
static int table[2] = { 1, 2 };
int kr(a, b)
    int a;
    char* b;
{
    return a;
}
__attribute__((noinline)) void attr(void) { }
static struct plain g = { .a = 1 };
int main(int argc, char** argv) { char c = '\'' == 1; return c; }
''', 'ONE:3 TWO:4 attr:33 callback:8 color:11 cond:20 cond:22 inner:10 kr:27 main:35 make:15 node:7 node_p:7 node_t:7 plain:10 point_t:6 u:12 word:9'),
    'm1.c': ('''DECLARE(x)
int foo(int a) {
}
MOD(b)
MOD(c)
static void bar(void)
{
}
#if A
int both(void) {
#elif B
int both(int a) {
#endif
}
int last(void) { }
''', 'bar:6 both:10 both:12 foo:2 last:15'),
    'b.cpp': ('''extern "C" {
int c_fn(void) { return 1; }
}
namespace foo {
class Bar : public Base {
public:
    Bar() : x(1) { }
    int get() const { return x; }
    int noex() noexcept(true) { return x; }
    void decl();
private:
    int x;
};
int Bar::out(int a) { return a; }
template <typename T> T twice(T a) { return a + a; }
}
int after() { return 0; }
''', 'Bar:5 Bar:7 after:17 c_fn:2 get:8 noex:9 out:14 twice:15'),
    'c.py': ('import os\nclass A(object):\n    def m(self): pass\nasync def go(x):\n    pass\n', 'A:2 go:4 m:3'),
    'd.sh': ('foo() {\n :\n}\nfunction bar {\n :\n}\n', 'bar:4 foo:1'),
    'e.go': ('package main\nfunc (t *T) Run(a int) {\n}\ntype T struct {\n}\n', 'Run:2 T:4'),
    'f.f': ('      SUBROUTINE HELLO(A)\n      END SUBROUTINE HELLO\n      integer function two(x)\n', 'HELLO:1 two:3'),
    'g.rs': ('pub async fn go() {}\nimpl X {\n    fn inner(&self) {}\n}\nmacro_rules! mm {\n', 'go:1 inner:3 mm:5'),
}
for name, (text, want) in FILES.items():
    got = found(name, text)
    check(f'{name}: {len(want.split())} names', got == want, got)

# the file `tags`: sorted, a pattern that finds the line, -a keeps what is there
(out / 's.c').write_text('int slash(void) { return 4 / 2; } /* back\\slash */\n')
t = out / 'tags'
t.unlink(missing_ok=True)
rc, o, e = run('s.c', 'c.py')
want = ['A\tc.py\t/^class A(object):$/', 'go\tc.py\t/^async def go(x):$/', 'm\tc.py\t/^    def m(self): pass$/',
        'slash\ts.c\t/^int slash(void) { return 4 \\/ 2; } \\/* back\\\\slash *\\/$/']
check('tags: the names in order, the lines they are on', rc == 0 and t.read_text().splitlines() == want, t.read_text())
rc, o, e = run('-a', 'd.sh', 'c.py')
lines = t.read_text().splitlines()
check('-a adds, and nothing twice', rc == 0 and lines == sorted(lines) and len(lines) == 6 and set(want) < set(lines), lines)
rc, o, e = run('-f', 'other', 'nosuch.c', 'd.sh')
check('a file that is not there: said, the others done', rc == 1 and 'nosuch.c' in e and len((out / 'other').read_text().splitlines()) == 2, (rc, e))
check('no file: how to use it', run()[0] == 2)

# this system's sources: each function a plain look at the lines finds
look = re.compile(r'^(?:static )?(?:inline )?(?:const )?(?:struct )?[a-z_0-9]+\*? ([a-z_0-9]+)\([^;]*\{(?: .*)?$')
for d in ('kernel', 'fs', 'net', 'gui', 'apps/sheets'):
    files = sorted((root / d).glob('*.c'))
    want = {m.group(1) for f in files for l in f.read_text(errors='replace').splitlines() if '= {' not in l and (m := look.match(l))} - {'__attribute__'}
    rc, o, e = run('-f', 'all', *map(str, files))
    have = {l.split('\t')[0] for l in (out / 'all').read_text(errors='replace').splitlines()}
    check(f'{d}: all {len(want)} functions', rc == 0 and len(want) > 300 and want <= have, sorted(want - have)[:20])

print('all passed' if not bad else f'{bad} failed')
sys.exit(1 if bad else 0)

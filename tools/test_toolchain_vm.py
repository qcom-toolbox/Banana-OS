#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""GCC and what goes with it, inside Banana OS (ports/gcc, binutils, libc-dev,
nasm, make): C and C++ programs compiled there, and run - dynamically linked,
static, with threads, exceptions, shared libraries, -m32 objects. And the
other tools of the system's own build: mtools, xorriso, ninja, meson. Then what
other software is built with: Perl and its modules in C, CMake, /usr/local; and
the autotools, bison, flex and pkg-config, for sources from a repository.

  tools/test_toolchain_vm.py [--iso Banana_OS.iso] [--bpk X.bpk ...] [--only tools|gcc|build|autotools]

--bpk: these packages instead of the image's own (the ones not given are
installed from the image: apt install NAME). One that no part lists, as mlibc,
is installed first."""
import argparse, http.server, os, re, socket, subprocess, sys, tempfile, threading, time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser()
ap.add_argument('--iso', default='Banana_OS.iso')
ap.add_argument('--bpk', action='append', default=[])
ap.add_argument('--mem', default='2048')
ap.add_argument('--only', choices=['tools', 'gcc', 'build', 'autotools'])
a = ap.parse_args()
OUT = ROOT / 'build/logs/toolchain'
OUT.mkdir(parents=True, exist_ok=True)
KVM = os.access('/dev/kvm', os.R_OK | os.W_OK)
T = 1 if KVM else 6
RES = []
TMP = Path(tempfile.mkdtemp(prefix='tc-'))        # (sockets: a short path)
WWW = TMP / 'www'
# (in this order: what they depend on first)
PACKAGES = {'tools': ['binutils', 'nasm', 'mtools', 'xorriso', 'ninja'], 'gcc': ['binutils', 'libc-dev', 'gcc', 'nasm', 'make', 'python', 'ninja', 'meson'],
            'build': ['binutils', 'libc-dev', 'gcc', 'make', 'ninja', 'perl', 'cmake'],
            'autotools': ['binutils', 'libc-dev', 'gcc', 'make', 'perl', 'm4', 'bison', 'flex', 'pkgconf', 'autoconf', 'automake', 'libtool']}

HEAD = r'''
rm -rf /tmp/tc; mkdir -p /tmp/tc; cd /tmp/tc
t() { local n=$1; shift; if "$@" > out 2>&1; then echo "ok $n"; else echo "BAD $n (rc $?)"; tail -8 out; fi; }
is() { if [ "$2" = "$3" ]; then echo "ok $1"; else echo "BAD $1: '$2', not '$3'"; fi; }
'''
TOOLS = r'''
printf 'bits 32\nglobal go\nsection .text\ngo: mov eax, 0x1234\n ret\nsection .data\nd: dd go\n' > a.asm
t nasm nasm -f elf32 -o a.o a.asm
is objdump "$(objdump -d -M intel a.o | grep -c 'mov *eax,0x1234')" 1
t ld ld -m elf_i386 -Ttext 0x100000 -e go -o a.elf a.o
is readelf "$(readelf -h a.elf | grep -c 'Entry point.*0x100000$')" 1
t objcopy objcopy -O binary -j .text a.elf a.bin
is ndisasm "$(ndisasm -b 32 a.bin | head -1 | tr -s ' ' | cut -d' ' -f3-)" 'mov eax,0x1234'
printf 'global f\nsection .text\nf: ret\n' > b.asm; nasm -f elf64 -o b.o b.asm
t ar ar rcs libb.a b.o
is nm "$(nm libb.a | grep -c ' T f$')" 1
mkdir -p d/sub; seq 1 60000 > d/sub/n.txt; echo hello > d/h.txt
dd if=/dev/zero of=fat.img bs=1024 count=4096 2> /dev/null
t mformat mformat -i fat.img -T 8192 -h 64 -s 32 ::
t mmd mmd -i fat.img ::/EFI ::/EFI/BOOT
t mcopy mcopy -i fat.img d/sub/n.txt d/h.txt ::/EFI/BOOT/
is mtype "$(mtype -i fat.img ::/EFI/BOOT/h.txt)" hello
mcopy -i fat.img ::/EFI/BOOT/n.txt back.txt; is mcopy-back "$(cmp back.txt d/sub/n.txt && echo same)" same
t xorriso xorriso -as mkisofs -quiet -o x.iso -R -J -V TEST -graft-points /z=d -- -zisofs level=9:block_size=128k -set_filter_r --zisofs /z --
is iso-list "$(xorriso -indev x.iso -find /z -type f 2> /dev/null | sort | tr '\n' ' ')" "'/z/h.txt' '/z/sub/n.txt' "
t osirrox osirrox -indev x.iso -extract /z e
is iso-same "$(diff -r d e && echo same)" same
cat > build.ninja <<'E'
rule c
  command = sleep 0.2; cat $in > $out
build o1: c d/h.txt
build o2: c d/h.txt
build o3: c o1 o2
E
t ninja ninja
is ninja-built "$(cat o3 | tr '\n' ' ')$(ninja | tail -1)" 'hello hello ninja: no work to do.'
echo tools-end
'''
GCC = r'''
cat > hello.c <<'E'
#include <stdio.h>
#include <math.h>
#include <stdlib.h>
#ifndef __BANANA_OS__
#error not for Banana OS
#endif
#ifdef __linux__
#error this is no Linux
#endif
int main(int argc, char** argv) {
    double x = argc > 1 ? atof(argv[1]) : 2;
    printf("hello, sqrt %.6f gcc %d\n", sqrt(x), __GNUC__);
    return 3;
}
E
is target "$(gcc -dumpmachine)" x86_64-pc-banana
t compile gcc -Wall -O2 -o hello hello.c -lm
is run "$(./hello 9; echo $?)" "hello, sqrt 3.000000 gcc 14
3"
is interpreter "$(readelf -l hello | grep -c /lib/ld-banana.so)" 1
t static gcc -static -O2 -o hello-s hello.c -lm
is static-run "$(./hello-s 16)" 'hello, sqrt 4.000000 gcc 14'
is static-alone "$(readelf -l hello-s | grep -c interpreter)" 0
t no-pie gcc -no-pie -fno-PIE -O2 -o hello-n hello.c -lm
is no-pie-run "$(./hello-n 25)" 'hello, sqrt 5.000000 gcc 14'
t strip strip hello-s
is stripped-run "$(./hello-s 16)" 'hello, sqrt 4.000000 gcc 14'
cat > err.c <<'E'
int main(void) { return x; }
E
gcc err.c -o err 2> err.txt; is error "$? $(grep -c "'x' undeclared" err.txt)" '1 1'
cat > thr.c <<'E'
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
static _Thread_local int mine;
static atomic_int sum;
static void* go(void* p) { for (int i = 0; i < 1000; i++) mine += (int)(long)p; sum += mine; return NULL; }
int main(void) {
    pthread_t t[4];
    for (long i = 0; i < 4; i++) pthread_create(&t[i], NULL, go, (void*)(i + 1));
    for (int i = 0; i < 4; i++) pthread_join(t[i], NULL);
    printf("%d %d\n", (int)sum, mine);
}
E
t threads gcc -O2 -pthread -o thr thr.c
is threads-run "$(./thr)" '10000 0'
cat > lib.c <<'E'
#include <stdio.h>
static int n;
__attribute__((constructor)) static void up(void) { n = 40; }
int lib_add(int x) { return n + x; }
E
cat > use.c <<'E'
#include <dlfcn.h>
#include <stdio.h>
int lib_add(int);
int main(void) {
    void* h = dlopen("/tmp/tc/libt2.so", RTLD_NOW);
    int (*f)(int) = h ? (int (*)(int))dlsym(h, "lib_add") : NULL;
    printf("%d %d\n", lib_add(2), f ? f(3) : -1);
}
E
t shared gcc -shared -fPIC -o libt.so lib.c
cp libt.so libt2.so
t shared-link gcc -o use use.c -L. -lt -Wl,-rpath,/tmp/tc
is shared-run "$(./use)" '42 43'
cat > cxx.cpp <<'E'
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <future>
#include <iostream>
#include <map>
#include <memory>
#include <regex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>
struct Up { std::string s = "ctor"; ~Up() { std::cout << "dtor\n"; } } up;
int main() {
    std::vector<int> v{3, 1, 2};
    std::ranges::sort(v);
    std::map<std::string, int> m{{"b", 2}, {"a", 1}};
    std::ostringstream o;
    for (int x : v) o << x << ' ';
    for (auto& [k, n] : m) o << k << n << ' ';
    try { throw std::runtime_error("thrown"); } catch (const std::exception& e) { o << e.what() << ' '; }
    try { std::string("abc").at(9); } catch (const std::out_of_range&) { o << "range "; }
    auto f = std::async(std::launch::async, [] { std::this_thread::sleep_for(std::chrono::milliseconds(5)); return 7; });
    o << f.get() << ' ' << std::regex_replace(std::string("a1b22"), std::regex("[0-9]+"), "#");
    { std::ofstream w("/tmp/tc/f.txt"); w << "line\n"; }
    o << ' ' << std::filesystem::file_size("/tmp/tc/f.txt") << ' ' << std::format("{:04x}", 255);
    std::cout << o.str() << std::endl;
}
E
t c++ g++ -std=c++20 -O2 -o cxx cxx.cpp
is c++-run "$(./cxx)" '1 2 3 a1 b2 thrown range 7 a#b# 5 00ff
dtor'
t c++-static g++ -std=c++20 -static -o cxx-s cxx.cpp
is c++-static-run "$(./cxx-s | head -1)" '1 2 3 a1 b2 thrown range 7 a#b# 5 00ff'
cat > cl.cpp <<'E'
#include <iostream>
#include <stdexcept>
#include <string>
static thread_local int calls;
std::string cl_say(int n) { calls++; if (n < 0) throw std::out_of_range("below " + std::to_string(calls)); return std::to_string(n * 2); }
void cl_print(const std::string& s) { std::cout << s << std::endl; }
E
cat > cu.cpp <<'E'
#include <iostream>
#include <stdexcept>
#include <string>
std::string cl_say(int n);
void cl_print(const std::string& s);
int main() {
    cl_print(cl_say(21));
    try { cl_say(-1); } catch (const std::out_of_range& e) { std::cout << e.what() << std::endl; }
}
E
t c++-shared g++ -shared -fPIC -O2 -o libcl.so cl.cpp
t c++-shared-link g++ -O2 -o cu cu.cpp -L. -lcl -Wl,-rpath,/tmp/tc
is c++-shared-run "$(./cu)" '42
below 2'
cat > div.c <<'E'
unsigned long long q(unsigned long long a, unsigned long long b) { return a / b; }
E
t m32 gcc -m32 -ffreestanding -fno-pic -nostdlib -nostdinc -O2 -c -o div32.o div.c
t m32-link ld -m elf_i386 -Ttext 0x100000 -e q -o div32 div32.o $(gcc -m32 -print-libgcc-file-name)
is m32-elf "$(readelf -h div32 | grep -c 'Intel 80386')" 1
printf 'global answer\nsection .text\nanswer: mov eax, 42\n ret\n' > a.asm
printf 'int answer(void); int main(void) { return answer(); }\n' > m.c
t nasm nasm -f elf64 -o a.o a.asm
t nasm-link gcc -o a m.c a.o
./a; is nasm-run $? 42
printf 'O = 1.o 2.o 3.o 4.o\nall: prog\nprog: $(O) m.o\n\t$(CC) -o $@ $^\n%%.o: %%.c\n\t$(CC) -O2 -c -o $@ $<\n' > Makefile
printf 'int f1(void); int f2(void); int f3(void); int f4(void); int main(void) { return f1() + f2() + f3() + f4(); }\n' > m.c
for i in 1 2 3 4; do echo "int f$i(void) { return $i; }" > $i.c; done
t make make -j4
./prog; is make-run $? 10
is libm "$(echo 'int main(){return 0;}' > z.c; gcc z.c -lm -lpthread -ldl -lrt -o z && ./z; echo $?)" 0
is getconf "$(getconf PAGE_SIZE)" 4096
printf '#include <stdio.h>\nint main(void) { printf("%%ld", (long)__STDC_VERSION__); return 0; }\n' > cv.c
is c99 "$(c99 -O 1 cv.c -o cv && ./cv)+$(c17 cv.c -o cv && ./cv)" 199901+201710
mkdir -p mp; cd mp
printf "project('p', 'c', 'cpp', default_options: ['cpp_std=c++20'])\nl = static_library('l', 'l.c')\nexecutable('p', 'p.cpp', link_with: l, dependencies: dependency('threads'))\n" > meson.build
echo 'int l(void) { return 5; }' > l.c
printf '#include <iostream>\nextern "C" int l(void);\nint main() { std::cout << l() << std::endl; }\n' > p.cpp
t meson meson setup b
t meson-ninja ninja -C b
is meson-run "$(b/p)" 5
echo gcc-end
'''

BUILD = r'''
is egrep "$(printf 'ab\ncd\n' | egrep 'a|x'; printf 'a.b\naxb\n' | fgrep a.b)" 'ab
a.b'
is grep-null "$(printf 'x\ny\n' | grep y > /dev/null; echo $?)" 0
is perl "$(perl -MPOSIX=floor -MList::Util=sum -MDigest::SHA=sha1_hex -e 'print floor(sum(1.5, 2.6)), " ", substr(sha1_hex("abc"), 0, 8), " $^O"')" '4 a9993e36 banana'
is perl-fork "$(perl -e 'pipe(R, W); if (!fork) { print W "child\n"; exit 3 } close W; print scalar <R>; wait; print $? >> 8')" 'child
3'
mkdir -p xs/t; cd xs
printf 'use ExtUtils::MakeMaker;\nWriteMakefile(NAME => "Tw", VERSION => "1.0");\n' > Makefile.PL
printf 'package Tw;\nour $VERSION = "1.0";\nrequire XSLoader;\nXSLoader::load("Tw", $VERSION);\n1;\n' > Tw.pm
printf '#include "EXTERN.h"\n#include "perl.h"\n#include "XSUB.h"\nMODULE = Tw PACKAGE = Tw\nint\ntwice(x)\n int x\nCODE:\n RETVAL = 2 * x;\nOUTPUT:\n RETVAL\n' > Tw.xs
printf 'use Test::More tests => 1;\nuse Tw;\nis(Tw::twice(21), 42);\n' > t/a.t
t perl-module sh -c 'perl Makefile.PL && make'
is perl-module-test "$(make test 2>&1 | grep -c '^All tests successful')" 1
cd ..
mkdir -p cm; cd cm
cat > CMakeLists.txt <<'E'
cmake_minimum_required(VERSION 3.16)
project(cm VERSION 1.2 LANGUAGES C CXX)
if(NOT CMAKE_SYSTEM_NAME STREQUAL "Banana" OR NOT UNIX OR CMAKE_CROSSCOMPILING)
  message(FATAL_ERROR "${CMAKE_SYSTEM_NAME} ${UNIX} ${CMAKE_CROSSCOMPILING}")
endif()
find_package(Threads REQUIRED)
include(CheckIncludeFile)
check_include_file(sys/epoll.h HAVE_EPOLL)
check_include_file(no/such.h HAVE_NOTHING)
add_library(cmt SHARED t.c)
add_executable(cmp p.cpp)
target_compile_definitions(cmp PRIVATE SAYS="${HAVE_EPOLL} ${HAVE_NOTHING}")
target_link_libraries(cmp cmt Threads::Threads)
install(TARGETS cmp cmt)
enable_testing()
add_test(NAME runs COMMAND cmp)
E
echo 'int cmt(int x) { return 3 * x; }' > t.c
printf '#include <iostream>\nextern "C" int cmt(int);\nint main() { std::cout << cmt(14) << " " << SAYS << std::endl; }\n' > p.cpp
t cmake cmake -B b -DCMAKE_BUILD_TYPE=Release
t cmake-make cmake --build b -j4
is cmake-run "$(b/cmp)" '42 1 '
t cmake-ninja sh -c 'cmake -G Ninja -B n && cmake --build n'
is ctest "$(cd n && ctest 2>&1 | grep -c '100% tests passed')" 1
# (installed where make install puts things: found by its name, its library too)
t cmake-install doas cmake --install b
cd /; is usr-local "$(command -v cmp; hash -r; cmp 2>/dev/null | head -1; /usr/local/bin/cmp)" '/usr/local/bin/cmp
42 1 
42 1 '; cd /tmp/tc/cm
printf 'int cmt(int); int main(void) { return cmt(5); }\n' > l.c
t link-usr-local gcc -o l l.c -lcmt
./l; is link-usr-local-run $? 15
doas rm -f /usr/local/bin/cmp /usr/local/lib/libcmt.so; cd ..
is configure-site "$(build_alias=; . "$CONFIG_SITE"; echo $ac_cv_build $ac_cv_func_splice $ac_cv_func_inotify_init)" 'x86_64-pc-linux-mlibc no'
echo build-end
'''

AUTOTOOLS = r'''
mkdir -p au/m4 au/pc; cd au
cat > configure.ac <<'E'
AC_INIT([au], [1.0])
AC_CONFIG_AUX_DIR([aux])
AC_CONFIG_MACRO_DIRS([m4])
AM_INIT_AUTOMAKE([foreign])
AM_PROG_AR
LT_INIT
AC_PROG_CC
AC_PROG_YACC
AM_PROG_LEX([noyywrap])
PKG_CHECK_MODULES([DEP], [dep >= 1.2])
AC_CONFIG_FILES([Makefile])
AC_OUTPUT
E
cat > Makefile.am <<'E'
ACLOCAL_AMFLAGS = -I m4
lib_LTLIBRARIES = libau.la
libau_la_SOURCES = au.c
bin_PROGRAMS = calc
calc_SOURCES = calc.y scan.l
calc_CFLAGS = $(DEP_CFLAGS)
calc_LDADD = libau.la
E
printf 'Name: dep\nDescription: d\nVersion: 1.3\nCflags: -DDEP=100\nLibs: -lm\n' > pc/dep.pc
echo 'int au(int x) { return x + 1; }' > au.c
cat > calc.y <<'E'
%{
#include <stdio.h>
int au(int); int yylex(void); void yyerror(const char *s) { puts(s); }
%}
%token NUM
%left '+'
%left '*'
%%
all: e '\n' { printf("%d\n", au($1) + DEP); }
e: NUM | e '+' e { $$ = $1 + $3; } | e '*' e { $$ = $1 * $3; } | '(' e ')' { $$ = $2; }
%%
int main(void) { return yyparse(); }
E
cat > scan.l <<'E'
%option noyywrap nounput noinput
%{
#include <stdlib.h>
#include "calc.h"
extern int yylval;
%}
%%
[0-9]+ { yylval = atoi(yytext); return NUM; }
[ ]+ ;
.|\n return yytext[0];
%%
E
sed -i 's/calc_SOURCES = .*/&\nAM_YFLAGS = -d\nBUILT_SOURCES = calc.h/' Makefile.am
export PKG_CONFIG_PATH=$PWD/pc
is pkg-config "$(pkg-config --cflags --libs dep | tr -s ' ' | sed 's/ $//')" '-DDEP=100 -lm'
is pkg-config-not "$(pkg-config --exists 'dep >= 2'; echo $?)" 1
t autoreconf autoreconf -i
t autotools-configure ./configure
t autotools-make make -j4
is autotools-run "$(echo '2 * (3 + 4) + 1' | ./calc)" 116
is libtool-shared "$(readelf -d .libs/libau.so | grep -c 'SONAME.*libau.so.0')" 1
t autotools-install doas make install
cd /; is autotools-installed "$(echo 5 | /usr/local/bin/calc)" 106; cd /tmp/tc/au
doas make uninstall > /dev/null 2>&1; cd ..
printf '%%option c++ noyywrap\n%%%%\n[0-9]+ std::cout << "n" << yytext << " ";\n[ \\n]+ ;\n[a-z]+ std::cout << "w ";\n%%%%\nint main() { yyFlexLexer l; while (l.yylex()) ; std::cout << std::endl; }\n' > s.l
t flex-c++ flex++ -o s.cc s.l
t flex-c++-compile g++ -O1 -o s s.cc
is flex-c++-run "$(echo 'ab 12 c 3' | ./s)" 'w n12 w n3 '
echo autotools-end
'''

PARTS = {k: v for k, v in (('tools', TOOLS), ('gcc', GCC), ('build', BUILD), ('autotools', AUTOTOOLS)) if a.only in (None, k)}
LEAST = {'tools': 19, 'gcc': 37, 'build': 16, 'autotools': 11}


class Web(http.server.SimpleHTTPRequestHandler):
    def __init__(self, *x, **k): super().__init__(*x, directory=str(WWW), **k)
    def log_message(self, *_): pass


class Machine:
    def __init__(self):
        self.buf, self.count, self.scanned = b'', 0, 0
        ser = TMP / 'ser'
        self.q = subprocess.Popen(['qemu-system-x86_64', '-m', a.mem, '-smp', '2', '-display', 'none', '-no-reboot', '-cdrom', a.iso, '-boot', 'd', '-nic', 'user,model=e1000',
                                   '-monitor', 'none', '-chardev', f'socket,id=ser,path={ser},server=on,wait=off', '-serial', 'chardev:ser']
                                  + (['-enable-kvm', '-cpu', 'host'] if KVM else ['-cpu', 'max,avx2=off']), stdout=subprocess.DEVNULL, stderr=(OUT / 'qemu.log').open('wb'))
        self.s = socket.socket(socket.AF_UNIX)
        for _ in range(200):
            try: self.s.connect(str(ser)); break
            except OSError: time.sleep(0.05)
        self.s.settimeout(0.1)

    def text(self, at): return re.sub(r'\x1b\[[0-9;?]*[A-Za-z]', '', self.buf[at:].decode(errors='replace')).replace('\r', '')

    def wait(self, rx, secs, at):
        end = time.monotonic() + secs * T
        while time.monotonic() < end:
            try: self.buf += self.s.recv(65536)
            except socket.timeout: pass
            m = re.search(rx, self.text(at))
            if m or self.q.poll() is not None: return m
        return None

    def cmd(self, line, secs=20):
        self.count += 1
        at = len(self.buf)
        self.s.sendall(f'{line}; echo rc-$? E{self.count}_$((40+2))\r'.encode())
        self.wait(r'E%d_42' % self.count, secs, at)
        t = self.text(at)
        return t[t.rfind('$((40+2))') + 9:]


def check(what, ok, out=''):
    RES.append(bool(ok))
    print(('PASS ' if ok else 'FAIL ') + what, flush=True)
    if not ok and out: print('       ' + str(out).strip()[-1500:].replace('\n', '\n       '), flush=True)


m = None
try:
    WWW.mkdir()
    srv = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Web)
    srv.daemon_threads = True
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    H = f'http://10.0.2.2:{srv.server_address[1]}'
    for part, text in PARTS.items(): (WWW / f'{part}.sh').write_text(HEAD + text)
    given = {}
    for f in a.bpk:
        n = re.sub(r'(-x86_64)?\.bpk$', '', Path(f).name)
        given[n] = 1
        os.symlink(Path(f).resolve(), WWW / f'{n}.bpk')
    m = Machine()
    check('starts', m.wait(r'banana@[\w-]+:[^\n]*\$ ', 120, 0), m.text(0))
    m.cmd('cd; for i in $(seq 100); do ifconfig | grep -q "inet 10.0.2.15" && break; sleep 0.1; done')
    m.cmd('cd /tmp; for f in ' + ' '.join(PARTS) + f'; do curl -s -o $f.sh {H}/$f.sh; done')
    listed = list(dict.fromkeys(n for p in PARTS for n in PACKAGES[p]))
    for n in [n for n in given if n not in sum(PACKAGES.values(), [])] + listed:       # (first a C library, say)
        t0 = time.monotonic()
        out = m.cmd(f'curl -s -o /tmp/{n}.bpk {H}/{n}.bpk && pkg install /tmp/{n}.bpk; rm -f /tmp/{n}.bpk' if n in given else f'apt install -y {n}', 120)
        check(f'{n} installs ({time.monotonic() - t0:.0f} s)', re.search(rf'^\W*{n}\b', m.cmd('pkg list'), re.M), out)
    if 'gcc' in given:                    # (an image from before pkg kept a ZIP's x bits)
        m.cmd("doas sh -c 'chmod +x /usr/lib/gcc/*/*/cc1* /usr/lib/gcc/*/*/collect2'")
    for part in PARTS:
        t0 = time.monotonic()
        out = m.cmd(f'bash /tmp/{part}.sh', 400)
        ok = re.findall(r'^ok (.*)$', out, re.M)
        for l in ok: check(f'{part}: {l}', True)
        for l in re.findall(r'^BAD .*(?:\n(?!ok |BAD ).*)*', out, re.M): check(f'{part}: {l}', False)
        check(f'{part}: all of it ran ({time.monotonic() - t0:.0f} s)', f'{part}-end' in out and len(ok) >= LEAST[part], out)
    if 'gcc' in PARTS:
        out = m.cmd('time gcc -O2 -c -o /tmp/tc/again.o /tmp/tc/hello.c')
        print('one file of C: ' + ' '.join(re.findall(r'(?:real|user|sys)\s+\S+', out)))
    out = m.cmd('dmesg | grep -ci "crashed\\|panic"')
    check('no crash', re.search(r'^0$', out, re.M), m.cmd('dmesg | grep -i "crashed\\|panic" | tail'))
finally:
    if m:
        (OUT / 'serial.log').write_bytes(m.buf)
        m.q.kill()
    subprocess.run(['rm', '-rf', str(TMP)])
print(f'{sum(RES)} of {len(RES)} checks passed')
sys.exit(0 if RES and all(RES) else 1)

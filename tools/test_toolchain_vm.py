#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""GCC and what goes with it, inside Banana OS (ports/gcc, binutils, libc-dev,
nasm, make): C and C++ programs compiled there, and run - dynamically linked,
static, with threads, exceptions, shared libraries, -m32 objects. And the
other tools of the system's own build: mtools, xorriso, ninja, meson.

  tools/test_toolchain_vm.py [--iso Banana_OS.iso] [--bpk X.bpk ...] [--only tools|gcc]

--bpk: these packages instead of the image's own (the ones not given are
installed from the image: apt install NAME)."""
import argparse, http.server, os, re, socket, subprocess, sys, tempfile, threading, time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser()
ap.add_argument('--iso', default='Banana_OS.iso')
ap.add_argument('--bpk', action='append', default=[])
ap.add_argument('--mem', default='2048')
ap.add_argument('--only', choices=['tools', 'gcc'])
a = ap.parse_args()
OUT = ROOT / 'build/logs/toolchain'
OUT.mkdir(parents=True, exist_ok=True)
KVM = os.access('/dev/kvm', os.R_OK | os.W_OK)
T = 1 if KVM else 6
RES = []
TMP = Path(tempfile.mkdtemp(prefix='tc-'))        # (sockets: a short path)
WWW = TMP / 'www'
# (in this order: what they depend on first)
PACKAGES = {'tools': ['binutils', 'nasm', 'mtools', 'xorriso', 'ninja'], 'gcc': ['binutils', 'libc-dev', 'gcc', 'nasm', 'make', 'python', 'ninja', 'meson']}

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
mkdir -p mp; cd mp
printf "project('p', 'c', 'cpp', default_options: ['cpp_std=c++20'])\nl = static_library('l', 'l.c')\nexecutable('p', 'p.cpp', link_with: l, dependencies: dependency('threads'))\n" > meson.build
echo 'int l(void) { return 5; }' > l.c
printf '#include <iostream>\nextern "C" int l(void);\nint main() { std::cout << l() << std::endl; }\n' > p.cpp
t meson meson setup b
t meson-ninja ninja -C b
is meson-run "$(b/p)" 5
echo gcc-end
'''

PARTS = {k: v for k, v in (('tools', TOOLS), ('gcc', GCC)) if a.only in (None, k)}
LEAST = {'tools': 19, 'gcc': 32}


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
    for n in dict.fromkeys(n for p in PARTS for n in PACKAGES[p]):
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

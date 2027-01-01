#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Programs built on mlibc (ports/mlibc, docs/LIBC.md) run on Banana OS, in
QEMU: ports/mlibc/build.sh's tests and the SDK's examples built with it are
served over HTTP to a live system (--iso), downloaded and run there:
  - test/hello and test/systest, and test/hello as the app package
    mlibc-hello (the SDK's mlibc.mk), installed with pkg and run;
  - test/systest: 35 checks of threads, files, folders, pipes, fork and
    exec, signals, sockets;
  - the SDK's hello, languages, threads; systest's modes (memory, threads,
    files, pipes, every core, the TLB, descriptor calls); shelltest's
    scripts, interactive bash and editors (its package for the scripts).
  - test/same.c: 1,400 answers of the C library (numbers read and printed,
    scanf, dates, letters beyond ASCII...), the same as glibc's on this
    machine;
  - test/ufdtest.c: eventfd, timerfd and epoll (with a pipe, a thread, TCP);
  - test/ipctest.c: message queues, System V's IPC, signals with a value,
    timers, asynchronous I/O, catalogues, crypt, <ndbm.h> (what needs the `ipc`
    call is left out on a system that has not got it);
  - test/cxxtest.cpp: C++ (GNU libstdc++) with banana-mlibc-c++;
  - GNU sed, grep, diff and gawk built with banana-mlibc-cc.
  - ports/mlibc/either's library for both C libraries, loaded by a program
    built with the SDK's library and by one built with mlibc; libraries that
    lack something, which dlopen must refuse and not end the program;
  - with Mesa in the image: gl3test and glinfo built with mlibc;
  - the SDK's posixtest (an app package, with its libraries for dlopen):
    77 checks, section by section.
Run ports/mlibc/build.sh and ports/mlibc/ports.sh first."""
import argparse, functools, http.server, os, subprocess, sys, threading
from pathlib import Path

root = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser(description=__doc__)
ap.add_argument('--iso', default='Banana_OS.iso')
ap.add_argument('--accel', default='tcg')
ap.add_argument('--memory', default='1G')
a = ap.parse_args()
build = root / 'ports/mlibc/build'
progs = {'hello': build / 'hello.elf', 'mltest': build / 'systest.elf',
         'mlibc-hello.bpk': build / 'mlibc-hello.bpk', 'cxxtest': build / 'cxxtest.elf',
         'ufdtest': build / 'ufdtest.elf', 'ipctest': build / 'ipctest.elf', 'conftest': build / 'conftest.elf', 'same': build / 'same.elf',
         # dynamically linked (docs/ABI.md, step 3): its interpreter is /tmp/mx/ld.so
         'hello-dyn': build / 'hello-dyn.elf', 'ld-banana.so': build / 'sysroot/lib/dynamic/ld-banana.so',
         'libc.so': build / 'sysroot/lib/dynamic/libc.so',
         # banana-mlibc-cc -dynamic: its interpreter is the image's /lib/ld-banana.so
         'hello-cc-dyn': build / 'hello-cc-dyn.elf',
         'same-dyn': build / 'same-dyn.elf',
         'ownmalloc': build / 'ownmalloc.elf', 'ownmalloc-dyn': build / 'ownmalloc-dyn.elf',
         'posixtest-dyn': build / 'posixtest-dyn.elf', 'cxxtest-dyn': build / 'cxxtest-dyn.elf'}
for n in ('hello', 'languages', 'threads', 'systest', 'shelltest'):
    progs['sdk-' + n] = build / 'examples' / (n + '.elf')
for n in ('libeithertest.so', 'badsym.so', 'badlib.so', 'fine-glibc.so'):
    progs[n] = build / 'either' / n
for n in ('eithertest-sdk', 'eithertest-mlibc'):
    progs[n] = build / 'either' / (n + '.elf')
for n in ('gl3test', 'glinfo'):
    progs['ml-' + n] = build / 'examples' / (n + '.elf')
# the SDK's POSIX test, as an app package (its dlopen checks need its libraries)
progs['posixtest.bpk'] = build / 'examples' / 'posixtest.bpk'
# GNU programs built with banana-mlibc-cc (ports/mlibc/ports.sh)
for n in ('sed', 'grep', 'diffutils', 'gawk'):
    progs['gnu-' + n] = build / 'ports' / (n + '.elf')
# the image's own programs (coreutils, findutils, sed, grep, diffutils, gawk,
# bash - built with mlibc since docs/ABI.md step 4), as scripts use them
progs['smoke.sh'] = root / 'ports/mlibc/test/smoke.sh'
missing = [str(p) for p in progs.values() if not p.exists()]
if missing:
    sys.exit('test_mlibc_vm: not built (ports/mlibc/build.sh, ports.sh): ' + ', '.join(missing))
serve = build / 'serve'
serve.mkdir(exist_ok=True)
for n, p in progs.items():
    (serve / n).write_bytes(p.read_bytes())
# These run with the ld.so and libc.so built with them, not the image's: CI's
# image is the last release, whose libc.so may lack what a newer one has.
for n in ('ownmalloc-dyn', 'posixtest-dyn', 'cxxtest-dyn'):
    old, new = b'/lib/ld-banana.so\0', b'/tmp/ld-banana.so\0'
    data = (serve / n).read_bytes()
    assert data.count(old) == 1 and len(old) == len(new)
    (serve / n).write_bytes(data.replace(old, new))
# test/same.c's answers from this machine's glibc (new files with the rights they have there: umask 022)
SAME = ('scanf', 'printf', 'numbers', 'math', 'strings', 'wide', 'patterns', 'time', 'getopt', 'letters', 'files', 'tables', 'locale', 'abi', 'more', 'paths', 'folders', 'fifo', 'splice', 'gone', 'shut', 'cut', 'shared', 'nosock', 'limits', 'threads', 'hosts')
subprocess.run(['gcc', '-std=gnu11', '-O1', '-fno-builtin', '-fstack-protector-strong', '-w', '-o', str(build / 'same-host'),
                str(root / 'ports/mlibc/test/same.c'), '-lm', '-lresolv'], check=True)
for s in SAME:
    (serve / ('same.' + s)).write_bytes(subprocess.run([str(build / 'same-host'), s], stdout=subprocess.PIPE, umask=0o022, check=True,
                                        env={**os.environ, 'LC_ALL': 'C.UTF-8', 'TZ': 'UTC0'}).stdout)

handler = functools.partial(http.server.SimpleHTTPRequestHandler, directory=str(serve))
handler.log_message = lambda *args: None
srv = http.server.ThreadingHTTPServer(('127.0.0.1', 0), handler)
port = srv.server_address[1]
threading.Thread(target=srv.serve_forever, daemon=True).start()

M = '/tmp/mx'
files = [*progs, *('same.' + s for s in SAME)]
fetch = f'for n in {" ".join(files)}; do curl -sf -o {M}/$n http://10.0.2.2:{port}/$n || echo missing-$n; done'
cmds = [
    f'mkdir -p {M}; {fetch}; chmod +x {M}/*; ls {M} | wc -l ## {len(files)}',
    # (ld.so takes a library beside the program first: hello-cc-dyn, which is to
    # run with the image's, leaves the folder of the new libc.so)
    f'mkdir -p {M}/i && mv {M}/hello-cc-dyn {M}/i/ && cp {M}/ld-banana.so /tmp/ && echo own""-ok ## own-ok',
    f'{M}/hello a b ## mlibc-hello: ok',
    f'{M}/hello | grep -c "^uname: .* $(cat /proc/sys/kernel/osrelease) x86_64$" ## 1',
    # (a system that reads the abi note - ABI 2, docs/ABI.md - gives these
    # programs no table: they call by number, an unknown number answers
    # -ENOSYS, and they start with the System V stack and its auxiliary
    # vector; an older one starts them the old way, through its table)
    f'a=$(cat /proc/sys/kernel/banana_abi 2>/dev/null); {M}/hello > {M}/h.txt; '
    f'c=$(grep -c "by number (no table), unknown call -38" {M}/h.txt); '
    f'x=$(grep -c "auxv: phdr set, phnum [1-9][0-9]*, entry _start, random set, execfn {M}/hello" {M}/h.txt); '
    f'{{ [ "${{a:-0}}" -ge 2 ] && [ "$c$x" = 11 ]; }} || {{ [ "${{a:-0}}" -lt 2 ] && [ "$c$x" = 00 ]; }} && echo calls""-ok-$a$c$x ## calls-ok',
    # (a kernel that runs dynamic linkers - ABI 3 - starts it with ld.so,
    # which loads libc.so; run again from a shell: fork and exec)
    f'a=$(cat /proc/sys/kernel/banana_abi 2>/dev/null); if [ "${{a:-0}}" -ge 3 ]; then '
    f'LD_LIBRARY_PATH={M} {M}/hello-dyn d > {M}/d.txt 2>&1; '
    f'LD_LIBRARY_PATH={M} sh -c "{M}/hello-dyn e" > {M}/e.txt 2>&1; '
    f'grep -q "^mlibc-hello: ok" {M}/d.txt && grep -q "auxv: phdr set, phnum [1-9][0-9]*, entry _start, random set" {M}/d.txt '
    f'&& grep -q "^mlibc-hello: ok" {M}/e.txt && echo dyn""-ok-$a; else echo dyn""-ok-old$a; fi; cat {M}/d.txt | tail -3 ## dyn-ok',
    # (an image with mlibc installed: /lib/ld-banana.so and /lib/libc.so,
    # and the command mlibc, a program linked against them from there)
    'if [ -e /lib/ld-banana.so ]; then ls -l /lib/ld-banana.so /lib/libc.so; { mlibc-dyn x; /tmp/mx/i/hello-cc-dyn y; } | grep -c "^mlibc-hello: ok" | sed "s/^2$/lib-o""k/"; '
    'else echo lib""-ok-none; fi ## lib-ok',
    # an app package built with the SDK's mlibc.mk, installed and run as any app
    f'pkg install {M}/mlibc-hello.bpk',
    'pkg list | grep -c mlibc-hello ## 1',
    'mlibc-hello x ## mlibc-hello: ok',
    f'{M}/mltest ## passed, 0 failed',
    f'{M}/ownmalloc ## ownmalloc: ok',
    f'if [ -e /lib/ld-banana.so ]; then {M}/ownmalloc-dyn; else echo ownmalloc: ok; fi ## ownmalloc: ok',
    f'{M}/cxxtest ## mlibc-cxx: 10 passed, 0 failed',
    f'{M}/ufdtest ## passed, 0 failed',
    f'{M}/ipctest ## passed, 0 failed',
    f'{M}/conftest ## passed, 0 failed',
    *(f'TZ=UTC0 {M}/same {s} > {M}/same.out; {{ diff {M}/same.{s} {M}/same.out || grep -q "^old system" {M}/same.out; }} && echo same-""{s} ## same-{s}' for s in SAME),
    f"{M}/eithertest-sdk {M}/libeithertest.so ## either (the SDK's C library): 32 passed, 0 failed",
    f'{M}/eithertest-sdk {M}/fine-glibc.so ## the SDK',
    f'a=$(cat /proc/sys/kernel/banana_abi 2>/dev/null); if [ "${{a:-0}}" -ge 3 ]; then export LD_LIBRARY_PATH={M}; '
    f'{M}/eithertest-mlibc {M}/libeithertest.so {M}/badsym.so {M}/badlib.so {M}/none.so > {M}/ei.txt; cat {M}/ei.txt; '
    f'grep -q "undefined symbol: nobody_has_this" {M}/ei.txt && grep -q "cannot open a library it needs: libnobody.so" {M}/ei.txt && '
    f'grep -q "none.so: cannot open shared object file" {M}/ei.txt && grep -q "either (mlibc): 32 passed, 0 failed" {M}/ei.txt && '
    f'{M}/eithertest-mlibc {M}/fine-glibc.so && echo either""-ok; unset LD_LIBRARY_PATH; else echo either""-ok-old$a; fi ## either-ok',
    f'if [ -e /lib/libOSMesa.so ]; then {M}/ml-gl3test && {M}/ml-glinfo && echo gl""-ok; else echo gl""-ok-none; fi 2>&1 | tail -6 ## gl-ok',
    f'{M}/sdk-hello ## Hello from a Banana OS app!',
    f'{M}/sdk-languages; echo rc=$? ## rc=0',
    f'{M}/sdk-threads 4 200000; echo rc=$? ## rc=0',
]
# the GNU programs, on a small file and on piped input
G = M + '/gnu-'
cmds += [
    f'printf "a1\\nb2\\nc3\\n" > {M}/t.txt && printf "a1\\nb9\\nc3\\n" > {M}/u.txt',
    f'{G}sed -n "s/b/B=/p" {M}/t.txt ## B=2',
    f'seq 1 50000 | {G}sed -n "\\$s/^/last=/p" ## last=50000',
    f'{G}grep -E "^(b|c)[0-9]$" {M}/t.txt | tr "\\n" " " ## b2 c3',
    f'{G}grep -rn b2 {M} --include=t.txt ## t.txt:2:b2',
    f'{G}diffutils {M}/t.txt {M}/u.txt; echo rc=$? ## > b9',
    f"{G}gawk '{{ n += substr($0, 2) }} END {{ print \"sum=\" n }}' {M}/t.txt ## sum=6",
    f"seq 1 20000 | {G}gawk '{{ s += $1 }} END {{ print \"big=\" s }}' ## big=200010000",
]
for mode in ('ring', 'mem 64', 'threads 8', 'files 16', 'pipe 4', 'pipes 2 4', 'fdcalls 500'):
    cmds.append(f'{M}/sdk-systest {mode}; echo rc=$? ## rc=0')
for mode in ('cores', 'tlb'):                   # (100 + the cores it saw)
    cmds.append(f'{M}/sdk-systest {mode}; echo rc=$? ## rc=10')
cmds += [
    'apt install shelltest',
    f'{M}/sdk-shelltest -s ## shelltest: all passed (0 failed)',
    f'{M}/sdk-shelltest -i ## shelltest: all passed (0 failed)',
    f'{M}/sdk-shelltest -e ## shelltest: all passed (0 failed)',
    # the SDK's POSIX test (77 checks), section by section
    f'pkg install {M}/posixtest.bpk',
    'posixtest dlopen ## posixtest: 7 passed, 0 failed',
    'posixtest files time memory ## posixtest: 21 passed, 0 failed',
    'posixtest proc ## posixtest: 11 passed, 0 failed',
    'posixtest ipc libc ## posixtest: 19 passed, 0 failed',
    'posixtest tty bash ## posixtest: 19 passed, 0 failed',
    'posixtest mmap threads sockets epoll signals ## passed, 0 failed',
    f'if [ -e /lib/ld-banana.so ]; then {M}/posixtest-dyn mmap threads sockets epoll signals; else echo "passed, 0"" failed"; fi ## passed, 0 failed',
    f'if [ -e /lib/ld-banana.so ]; then {M}/same-dyn shut > {M}/sd.txt; fi; {{ cmp {M}/sd.txt {M}/same.shut || grep -q "^old system" {M}/sd.txt; }} && echo shut""-dyn-ok; cat {M}/sd.txt ## shut-dyn-ok',
    # the same, and the C++ test, linked dynamically
    # (banana-mlibc-cc -dynamic): every section passes
    'if [ -e /lib/ld-banana.so ]; then for s in dlopen "files time memory" proc "ipc libc" "tty bash"; do '
    f'{M}/posixtest-dyn $s; done > {M}/pd.txt 2>&1; {M}/cxxtest-dyn > {M}/cd.txt 2>&1; '
    f'grep "^posixtest:" {M}/pd.txt; tail -1 {M}/cd.txt; '
    f'[ "$(grep -c "^posixtest: [0-9]* passed, 0 failed" {M}/pd.txt)" = 5 ] && grep -q "10 passed, 0 failed" {M}/cd.txt && echo dynposix""-ok; grep -a FAIL {M}/pd.txt; '
    'else echo dynposix""-ok-none; fi ## dynposix-ok',
    f'sh {M}/smoke.sh ## ok, 0 failed',
]
logs = root / 'build/logs/mlibc'
logs.mkdir(parents=True, exist_ok=True)
cf = logs / 'commands.txt'
cf.write_text('\n'.join(cmds) + '\n')
rc = subprocess.call([sys.executable, str(root / 'tools/serialtest.py'), '--log', str(logs / 'serial.log'),
                      '--boot-timeout', '600', '--timeout', '600', '--cmds-file', str(cf), '--',
                      '-accel', a.accel, '-cpu', 'Nehalem', '-cdrom', a.iso, '-boot', 'd', '-m', a.memory,
                      '-smp', '2', '-nic', 'user,model=e1000'])
srv.shutdown()
sys.exit(rc)

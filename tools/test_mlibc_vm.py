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
Run ports/mlibc/build.sh first."""
import argparse, functools, http.server, subprocess, sys, threading
from pathlib import Path

root = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser(description=__doc__)
ap.add_argument('--iso', default='Banana_OS.iso')
ap.add_argument('--accel', default='tcg')
ap.add_argument('--memory', default='1G')
a = ap.parse_args()
build = root / 'ports/mlibc/build'
progs = {'hello': build / 'hello.elf', 'mltest': build / 'systest.elf',
         'mlibc-hello.bpk': build / 'mlibc-hello.bpk'}
for n in ('hello', 'languages', 'threads', 'systest', 'shelltest'):
    progs['sdk-' + n] = build / 'examples' / (n + '.elf')
missing = [str(p) for p in progs.values() if not p.exists()]
if missing:
    sys.exit('test_mlibc_vm: not built (ports/mlibc/build.sh): ' + ', '.join(missing))
serve = build / 'serve'
serve.mkdir(exist_ok=True)
for n, p in progs.items():
    (serve / n).write_bytes(p.read_bytes())

handler = functools.partial(http.server.SimpleHTTPRequestHandler, directory=str(serve))
handler.log_message = lambda *args: None
srv = http.server.ThreadingHTTPServer(('127.0.0.1', 0), handler)
port = srv.server_address[1]
threading.Thread(target=srv.serve_forever, daemon=True).start()

M = '/tmp/mx'
fetch = ' && '.join(f'curl -sf -o {M}/{n} http://10.0.2.2:{port}/{n}' for n in progs)
cmds = [
    f'mkdir -p {M} && {fetch} && chmod +x {M}/* && ls {M} | wc -l ## {len(progs)}',
    f'{M}/hello a b ## mlibc-hello: ok',
    # an app package built with the SDK's mlibc.mk, installed and run as any app
    f'pkg install {M}/mlibc-hello.bpk',
    'pkg list | grep -c mlibc-hello ## 1',
    'mlibc-hello x ## mlibc-hello: ok',
    f'{M}/mltest ## mlibc-systest: 35 passed, 0 failed',
    f'{M}/sdk-hello ## Hello from a Banana OS app!',
    f'{M}/sdk-languages; echo rc=$? ## rc=0',
    f'{M}/sdk-threads 4 200000; echo rc=$? ## rc=0',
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

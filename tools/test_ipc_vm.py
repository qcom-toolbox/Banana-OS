#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Descriptors along socket pairs (SCM_RIGHTS) and memory files
(memfd_create, MAP_SHARED), in QEMU with 2 cores - what Ladybird's
processes share with:
  - selftest pipes: the kernel's own checks (pipes, socket pairs, the
    descriptors in flight, memory files);
  - posixtest ipc: from an app - a memory file written, mapped twice,
    passed along a socket pair with a pipe's end, and across fork; a
    socket pair's end passed to a child that waits on it (epoll, poll);
    a sealed memory file as Ladybird's large messages go (seals,
    SEEK_HOLE, a read-only mapping);
  - numbers (posixtest ipcbench, 3 runs): 1000 socket pair round trips,
    the same with a descriptor each, 8 MiB through a pipe against a
    memory file; and a bash coprocess echoing 500 lines through pipes.
--before: an older build - only the bash coprocess (it has none of the rest)."""
import argparse, re, subprocess, sys
from pathlib import Path

root = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser(description=__doc__)
ap.add_argument('--iso', default='Banana_OS.iso')
ap.add_argument('--before', action='store_true')
a = ap.parse_args()
out = root / 'build/logs/ipc'
out.mkdir(parents=True, exist_ok=True)
US = '${EPOCHREALTIME/./}'
coproc = (f'coproc cat; s={US}; for ((i=0;i<500;i++)); do echo x >&${{COPROC[1]}}; read -u ${{COPROC[0]}} l; done; '
          f'echo "coproc-us $(( {US} - s ))"; kill $COPROC_PID')
cmds = [coproc, coproc]
if not a.before:
    cmds = ["selftest pipes", "apt install posixtest", "posixtest ipc"] + ['posixtest ipcbench'] * 3 + cmds
qemu = ['-accel', 'tcg,thread=multi', '-smp', '2', '-m', '2G', '-vga', 'std', '-cdrom', a.iso, '-boot', 'd']
log = out / (Path(a.iso).stem + ('-before' if a.before else '') + '-serial.log')
args = [sys.executable, 'tools/serialtest.py', '--log', str(log), '--boot-timeout', '900', '--timeout', '300']
for c in cmds: args += ['--cmd', c]
subprocess.run(args + ['--'] + qemu, cwd=root, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
text = re.sub(r'\x1b\[[0-9;?]*[A-Za-z]', '', log.read_text(errors='replace')).replace('\r', '')


def has(rx): return re.search(rx, text) is not None


checks = [('bash coprocess: 500 lines there and back', has(r'coproc-us \d+'))]
if not a.before:
    checks = [
        ('selftest pipes: the kernel\'s checks pass', has(r'selftest: \d+ passed, 0 failed') and has(r'memfd: ')),
        ('posixtest ipc: 7 passed, 0 failed', has(r'posixtest: 7 passed, 0 failed')),
        ('posixtest ipcbench: three runs', len(re.findall(r'ipc-bench memfd8m-us \d+', text)) == 3),
    ] + checks
bad = 0
for name, ok in checks:
    bad += not ok
    print(('PASS ' if ok else 'FAIL ') + name)
for rx in [r'selftest: \d+ passed, \d+ failed', r'posixtest: \d+ passed, \d+ failed', r'ipc-bench .*', r'coproc-us \d+', r'.*FAIL.*']:
    for mm in re.finditer(rx, text):
        print('  ' + mm.group(0).strip())
print(f'log: {log}')
sys.exit(1 if bad else 0)

#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""lscpu in ring 3 (util-linux's, ports/util-linux), in QEMU with 2 cores:
  - /bin/lscpu is util-linux's (not kcmd's);
  - lscpu: x86_64, 2 CPUs on line (0-1), the model name /proc/cpuinfo gives;
  - lscpu -e: a row a CPU; -p: the parseable list; -J: JSON;
  - numbers: 20 runs of lscpu.
--before: an older build (the kernel's lscpu): its output and the 20 runs."""
import argparse, re, subprocess, sys
from pathlib import Path

root = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser(description=__doc__)
ap.add_argument('--iso', default='Banana_OS.iso')
ap.add_argument('--before', action='store_true')
a = ap.parse_args()
out = root / 'build/logs/lscpu'
out.mkdir(parents=True, exist_ok=True)

US = '${EPOCHREALTIME/./}'
bench = f's={US}; for i in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20; do lscpu > /dev/null; done; echo "ls20-us $(( {US} - s ))"'
cmds = ['ls -l /bin/lscpu | sed "s/^/bin /"', 'lscpu | sed "s/^/l /"']
if not a.before:
    cmds += [
        'grep -m1 "model name" /proc/cpuinfo | sed "s/^.*: */mi /"',
        'lscpu -e | sed "s/^/e /"',
        'lscpu -p | grep -v "^#" | sed "s/^/p /"',
        'lscpu -J | grep -c "\\"field\\"" | sed "s/^/jn /"; lscpu -J | head -2 | tail -1 | sed "s/^/j /"',
    ]
cmds.append(bench)
qemu = ['-accel', 'tcg,thread=multi', '-smp', '2', '-m', '2G', '-vga', 'std', '-cdrom', a.iso, '-boot', 'd']
log = out / (Path(a.iso).stem + ('-before' if a.before else '') + "-serial.log")
args = [sys.executable, 'tools/serialtest.py', '--log', str(log), '--boot-timeout', '900', '--timeout', '180']
for c in cmds: args += ['--cmd', c]
subprocess.run(args + ['--'] + qemu, cwd=root, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
text = re.sub(r'\x1b\[[0-9;?]*[A-Za-z]', '', log.read_text(errors='replace')).replace('\r', '')

def has(rx): return re.search(rx, text) is not None
m = re.search(r'\nmi (.+)\n', text)
model = m.group(1).strip() if m else None

if a.before:
    checks = [("the kernel's lscpu answered", has(r'\nl Logical processors:'))]
else:
    checks = [
        ("/bin/lscpu is util-linux's", has(r'bin .*/bin/lscpu -> /apps/util-linux/')),
        ('lscpu: x86_64, 2 CPUs, 0-1 on line', has(r'\nl Architecture:\s+x86_64\n') and has(r'\nl CPU\(s\):\s+2\n')
            and has(r'\nl On-line CPU\(s\) list:\s+0[,-]1\n')),
        ("lscpu: /proc/cpuinfo's model name", bool(model) and has(r'\nl\s+Model name:\s+' + re.escape(model) + r'\n')),
        ('lscpu -e: a row a CPU', has(r'\ne\s+CPU\b') and has(r'\ne\s+0\s') and has(r'\ne\s+1\s') and not has(r'\ne\s+2\s')),
        ('lscpu -p, -J', has(r'\np 0,0,0,') and has(r'\np 1,\d+,0,') and has(r'\nj\s+"lscpu": \[') and int((re.search(r'\njn (\d+)', text) or [0, 0])[1]) >= 5),
    ]
bad = 0
for name, ok in checks:
    bad += not ok
    print(('PASS ' if ok else 'FAIL ') + name)
for rx in [r'ls20-us \d+', r'\n(?:bin|l|mi|e|p|j|jn) .*']:
    for mm in re.finditer(rx, text):
        print('  ' + mm.group(0).strip())
print(f'log: {log}')
sys.exit(1 if bad else 0)

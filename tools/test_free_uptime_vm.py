#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""free and uptime in ring 3 (apps/procps, from /proc), in QEMU:
  - /bin/free and /bin/uptime are procps's (no longer the kernel's kcmd);
  - free: the Mem, Swap and Installed lines; -k and -m agree with
    /proc/meminfo's MemTotal; a bad option fails;
  - uptime: hours, minutes, seconds and the load average, the seconds
    those of /proc/uptime;
  - numbers: the time 20 runs of each take (run with --iso of an older
    build for the kernel's own)."""
import argparse, re, subprocess, sys
from pathlib import Path

root = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser(description=__doc__)
ap.add_argument('--iso', default='Banana_OS.iso')
ap.add_argument('--smp', default='2')
a = ap.parse_args()
out = root / 'build/logs/freeup'
out.mkdir(parents=True, exist_ok=True)

US = '${EPOCHREALTIME/./}'
cmds = [
    'ls -l /bin/free /bin/uptime | sed "s/^/bin /"',
    'free',
    'free -k | sed -n 2p | sed "s/^/fk /"; grep MemTotal /proc/meminfo | sed "s/^/mt /"',
    'free -m | sed -n 2p | sed "s/^/fm /"',
    'free -x > /dev/null 2>&1; echo "badopt-rc $?"',
    'uptime; cut -d. -f1 /proc/uptime | sed "s/^/pu /"',
    f's={US}; for i in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20; do free > /dev/null; done; echo "free20-us $(( {US} - s ))"',
    f's={US}; for i in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20; do uptime > /dev/null; done; echo "uptime20-us $(( {US} - s ))"',
]
qemu = ['-accel', 'tcg,thread=multi', '-smp', a.smp, '-m', '2G', '-vga', 'std', '-cdrom', a.iso, '-boot', 'd']
log = out / (Path(a.iso).stem + "-serial.log")
args = [sys.executable, 'tools/serialtest.py', '--log', str(log), '--boot-timeout', '900', '--timeout', '300']
for c in cmds: args += ['--cmd', c]
subprocess.run(args + ['--'] + qemu, cwd=root, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
text = re.sub(r'\x1b\[[0-9;?]*[A-Za-z]', '', log.read_text(errors='replace')).replace('\r', '')

def has(rx): return re.search(rx, text) is not None
fk = re.search(r'fk Mem:\s+(\d+)', text)
fm = re.search(r'fm Mem:\s+(\d+)', text)
mt = re.search(r'mt MemTotal:\s+(\d+) kB', text)
up = re.search(r' \d\d:\d\d:\d\d up (?: ?(\d+):(\d\d)|(\d+) min),  \d+ users?,  load average: \d+\.\d\d, \d+\.\d\d, \d+\.\d\d', text)
pu = re.search(r'pu (\d+)\n', text)
checks = [
    ('/bin/free and /bin/uptime are procps\'s', has(r'bin .*/bin/free.*procps') and has(r'bin .*/bin/uptime.*procps')),
    ('free: Mem, Swap, Installed', has(r'\n\s+total\s+used\s+free\s+files\s+available\n') and has(r'\nMem:\s+\S+\s+\S+\s+\S+\s+\S+\s+\S+\n')
        and has(r'\nSwap:\s+\S+ compressed in \S+ of RAM') and has(r'\nInstalled: \S+ - Banana OS runs in \S+ of it')),
    ('free -k and -m: MemTotal', bool(fk and fm and mt) and int(fk.group(1)) == int(mt.group(1)) and int(fm.group(1)) == int(mt.group(1)) >> 10),
    ('free: a bad option fails', has(r'badopt-rc 1\n')),
    ('uptime: time and load', bool(up and pu) and abs(int(up.group(1) or 0) * 60 + int(up.group(2) or up.group(3)) - int(pu.group(1)) // 60) <= 1),
]
bad = 0
for name, ok in checks:
    bad += not ok
    print(('PASS ' if ok else 'FAIL ') + name)
for rx in [r'free20-us \d+', r'uptime20-us \d+', r'bin .*/bin/free.*', r'Mem:.*', r'Swap:.*', r'.* load average:.*']:
    mm = re.search(rx, text)
    if mm: print('  ' + mm.group(0))
print(f'log: {log}')
sys.exit(1 if bad else 0)

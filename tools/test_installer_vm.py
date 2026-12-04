#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The live CD's installer in ring 3 (apps/installer), in QEMU with a blank 2 GB
disk:
  - `installer` opens its window (an app, in ring 3); /proc/sysinstall lists
    the disk, chosen, big enough;
  - driven by keys only (guikeys: End, Enter on each page - Next, Next,
    Next, Install): the install runs in the kernel (sysinstall), the window
    follows its progress, and ends on "installed" (/proc/sysinstall's
    state: ran, result empty);
  - the disk holds Banana OS afterwards (/proc/sysinstall after a scan:
    disk 0 with Banana OS on it);
  - `sysinstall` refuses nonsense (an unknown keyboard layout, no such
    disk) and the SSH server without a password;
  - Esc closes it;
  - numbers: the time from `installer` to its window, its memory, its CPU
    while open, the time the install took."""
import argparse, re, subprocess, sys
from pathlib import Path

root = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser(description=__doc__)
ap.add_argument('--iso', default='Banana_OS.iso')
ap.add_argument('--smp', default='2')
a = ap.parse_args()
out = root / 'build/logs/installer'
out.mkdir(parents=True, exist_ok=True)
disk = out / 'disk.img'
disk.unlink(missing_ok=True)
subprocess.run(['qemu-img', 'create', '-f', 'raw', str(disk), '2G'], check=True, stdout=subprocess.DEVNULL)

US = '${EPOCHREALTIME/./}'
W = 'grep "^win .* Install Banana OS$" /proc/sysload'
A = 'grep -c "^app .* installer$" /proc/sysload'
S = '/proc/sysinstall'
cmds = [
    'startx', 'sleep 6',
    f's={US}; installer; until {W} -q || [ $(( {US} - s )) -gt 90000000 ]; do :; done; echo "in-start-us $(( {US} - s ))"',
    'sleep 4', W, 'grep "^app .* installer$" /proc/sysload',
    f'cat {S}',
    'sleep 15', 'grep "^task .* installer$" /proc/sysload | sed "s/^/idle /"',
    'sleep 20', 'grep "^task .* installer$" /proc/sysload | sed "s/^/idle2 /"',
    # refused: before anything runs
    'sysinstall install 0 "XX" 1 0 0 0 0', 'sysinstall install 7 "FR" 1 0 0 0 0', 'sysinstall install 0 "FR" 1 0 0 1 0',
    # the pages, by keys: welcome Next, setup Next, apps Next, confirm Install
    r"guikeys '\e[F'", 'sleep 1', r"guikeys '\n'", 'sleep 2',
    r"guikeys '\e[F'", 'sleep 1', r"guikeys '\n'", 'sleep 2',
    r"guikeys '\e[F'", 'sleep 1', r"guikeys '\n'", 'sleep 2',
    f's={US}; ' + r"guikeys '\e[F'; sleep 1; guikeys '\n'; sleep 3; " +
    f'until grep -q "^state 0 1 " {S} || [ $(( {US} - s )) -gt 1500000000 ]; do sleep 2; done; echo "install-us $(( {US} - s ))"',
    f'grep -E "^(state|result)" {S}',
    'sleep 3', W,
    'sysinstall scan', f'grep "^disk " {S} | sed "s/^/after /"',
    r"guikeys '\e'", 'sleep 3', f'echo "after-close $({A})"',
]
qemu = ['-accel', 'tcg,thread=multi', '-smp', a.smp, '-m', '2G', '-vga', 'std', '-nic', 'none',
        '-cdrom', a.iso, '-boot', 'd', '-drive', f'file={disk},format=raw,if=ide']
log = out / 'serial.log'
args = [sys.executable, 'tools/serialtest.py', '--log', str(log), '--boot-timeout', '900', '--timeout', '1800']
for c in cmds: args += ['--cmd', c]
subprocess.run(args + ['--'] + qemu, cwd=root, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
text = re.sub(r'\x1b\[[0-9;?]*[A-Za-z]', '', log.read_text(errors='replace')).replace('\r', '')
disk.unlink(missing_ok=True)

def has(rx): return re.search(rx, text) is not None
checks = [
    ('its window', has(r'win \d+ \d+ \d+ Install Banana OS\n')),
    ('an app in ring 3', has(r'app \d+ \d+ \d+ \d+ installer')),
    ('/proc/sysinstall: the blank disk, chosen, big enough', has(r'\npick 0\n') and has(r'\ndisk 0 0 1 0\t')),
    ('refused: an unknown keyboard layout', 'sysinstall: unknown keyboard layout' in text),
    ('refused: no such disk', 'sysinstall: no such disk' in text),
    ('refused: SSH server without a password', 'sysinstall: the SSH server needs a password' in text),
    ('keys only: Next, Next, Next, Install - it ran and worked', has(r'\nstate 0 1 0 \d+ \d+\t') and has(r'\nresult\t\n')),
    ('the disk holds Banana OS afterwards', has(r'after disk 0 1 1 ')),
    ('Esc closes it', 'after-close 0' in text),
]
bad = 0
for name, ok in checks:
    bad += not ok
    print(('PASS ' if ok else 'FAIL ') + name)
for rx in [r'in-start-us \d+', r'app \d+ \d+ \d+ \d+ installer', r'idle task .*', r'idle2 task .*', r'install-us \d+']:
    mm = re.search(rx, text)
    if mm: print('  ' + mm.group(0))
print(f'log: {log}')
sys.exit(1 if bad else 0)

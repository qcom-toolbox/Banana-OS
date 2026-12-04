#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The Apps window in ring 3 (apps/launcher), in QEMU:
  - `apps` opens its window (an app, in ring 3); `apps` again while it is
    open raises that one: still one window;
  - keys (guikeys): Tab past the two buttons to the first app's tile,
    Enter starts that app (a window more on the desktop: the list was read
    and the app started from ring 3);
  - `apps` brings it to the front again, Esc closes it;
  - numbers: the time from `apps` to its window, its memory, its CPU while
    open."""
import argparse, re, subprocess, sys
from pathlib import Path

root = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser(description=__doc__)
ap.add_argument('--iso', default='Banana_OS.iso')
ap.add_argument('--smp', default='2')
a = ap.parse_args()
out = root / 'build/logs/launcher'
out.mkdir(parents=True, exist_ok=True)

US = '${EPOCHREALTIME/./}'
W = 'grep "^win .* Apps$" /proc/sysload'
A = 'grep -c "^app .* launcher$" /proc/sysload'
N = 'grep -c "^win " /proc/sysload'
cmds = [
    'startx', 'sleep 6',
    f's={US}; apps; until {W} -q || [ $(( {US} - s )) -gt 90000000 ]; do :; done; echo "ln-start-us $(( {US} - s ))"',
    'sleep 4', W, 'grep "^app .* launcher$" /proc/sysload',
    'sleep 15', 'grep "^task .* launcher$" /proc/sysload | sed "s/^/idle /"',
    'apps', 'sleep 3', f'echo "windows $({A})"',
    f'echo "wins-before $({N})"',
    r"guikeys '\t\t\t'", 'sleep 1', r"guikeys '\n'", 'sleep 8',
    f'echo "wins-after $({N})"', 'grep "^win " /proc/sysload | sed "s/^/w /"',
    'apps', 'sleep 3',                  # (the app started has the focus: Apps in front again)
    r"guikeys '\e'", 'sleep 3', f'echo "after-close $({A})"',
]
qemu = ['-accel', 'tcg,thread=multi', '-smp', a.smp, '-m', '2G', '-vga', 'std',
        '-cdrom', a.iso, '-boot', 'd']
log = out / 'serial.log'
args = [sys.executable, 'tools/serialtest.py', '--log', str(log), '--boot-timeout', '900', '--timeout', '300']
for c in cmds: args += ['--cmd', c]
subprocess.run(args + ['--'] + qemu, cwd=root, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
text = re.sub(r'\x1b\[[0-9;?]*[A-Za-z]', '', log.read_text(errors='replace')).replace('\r', '')

def has(rx): return re.search(rx, text) is not None
wb = re.search(r'wins-before (\d+)', text)
wa = re.search(r'wins-after (\d+)', text)
checks = [
    ('its window', has(r'win \d+ \d+ \d+ Apps\n')),
    ('an app in ring 3', has(r'app \d+ \d+ \d+ \d+ launcher')),
    ('`apps` while open: one window', has(r'windows 1\n')),
    ('keys: Tab to the first tile, Enter starts that app', bool(wb and wa and int(wa.group(1)) > int(wb.group(1)))),
    ('Esc closes it', 'after-close 0' in text),
]
bad = 0
for name, ok in checks:
    bad += not ok
    print(('PASS ' if ok else 'FAIL ') + name)
for rx in [r'ln-start-us \d+', r'app \d+ \d+ \d+ \d+ launcher', r'idle task .*']:
    mm = re.search(rx, text)
    if mm: print('  ' + mm.group(0))
print(f'log: {log}')
sys.exit(1 if bad else 0)

#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The Task Manager in ring 3 (apps/taskmgr), in QEMU:
  - /proc/sysload, what it reads: cores, memory, apps, windows, tasks, theme;
  - `taskmgr` starts it, its window comes up; `taskmgr gpu` replaces the
    running copy with one on that view;
  - what it asks the desktop for (taskctl): a window to the front, an app
    ended - the app and its window gone; renice of its task;
  - numbers: the time from `taskmgr` to its window, its memory, its CPU
    while open, the time to read /proc/sysload."""
import argparse, re, subprocess, sys
from pathlib import Path

root = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser(description=__doc__)
ap.add_argument('--iso', default='Banana_OS.iso')
ap.add_argument('--smp', default='2')
a = ap.parse_args()
out = root / 'build/logs/taskmgr'
out.mkdir(parents=True, exist_ok=True)

US = '${EPOCHREALTIME/./}'
cmds = [
    'startx', 'sleep 6',
    'grep -cE "^(cores|mem|app|win|task|theme|lang|font) " /proc/sysload',
    f's={US}; taskmgr; until grep -q "^win .*Task Manager" /proc/sysload; do :; done; echo "tm-start-us $(( {US} - s ))"',
    'sleep 5',
    'grep -E "^(app|win) " /proc/sysload',
    'grep "^task .* taskmgr$" /proc/sysload',
    f's={US}; for i in $(seq 100); do cat /proc/sysload >/dev/null; done; echo "sysload-100-us $(( {US} - s ))"',
    f's={US}; for i in $(seq 100); do cat /proc/version >/dev/null; done; echo "version-100-us $(( {US} - s ))"',
    'sleep 20', 'grep "^task .* taskmgr$" /proc/sysload | sed "s/^/idle /"',
    'taskmgr gpu', 'sleep 6',
    'echo "tm-count $(grep -c "^app .* taskmgr$" /proc/sysload)"',
    'for w in $(grep "^win .*Task Manager" /proc/sysload | cut -d" " -f2); do taskctl activate $w && echo activated; done',
    'renice 5 $(pidof taskmgr)',   # (util-linux renice takes the process id, not /proc/sysload's task id)
    'grep "^task .* taskmgr$" /proc/sysload',
    'echo "nice-now $(ps -o ni= -p $(pidof taskmgr))"',   # (/proc/sysload: the class's nice too - 6 in the background)
    'for i in $(grep "^app .* taskmgr$" /proc/sysload | cut -d" " -f2); do taskctl end $i; done', 'sleep 3',
    'echo "after-end apps=$(grep -c "^app .* taskmgr$" /proc/sysload) wins=$(grep -c "^win .*Task Manager" /proc/sysload)"',
    'taskctl end 999', 'taskctl bogus 1',
]
qemu = ['-accel', 'tcg,thread=multi', '-smp', a.smp, '-m', '2G', '-vga', 'std', '-cdrom', a.iso, '-boot', 'd']
log = out / 'serial.log'
args = [sys.executable, 'tools/serialtest.py', '--log', str(log), '--boot-timeout', '900', '--timeout', '300']
for c in cmds: args += ['--cmd', c]
subprocess.run(args + ['--'] + qemu, cwd=root, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
text = re.sub(r'\x1b\[[0-9;?]*[A-Za-z]', '', log.read_text(errors='replace')).replace('\r', '')

checks = [
    ('sysload: the lines it reads', r'\n([89]|[1-9]\d)\n'),
    ('taskmgr: its window', r'tm-start-us \d+'),
    ('taskmgr: an app in ring 3', r'app \d+ \d+ \d+ \d+ taskmgr'),
    ('taskmgr gpu: one copy', r'tm-count 1'),
    ('taskctl activate', r'activated'),
    ('renice: its task', r'nice-now\s+5\b'),
    ('taskctl end: app and window gone', r'after-end apps=0 wins=0'),
    ('taskctl: no such app', r'taskctl: no such app'),
    ('taskctl: usage', r'usage: taskctl end APP'),
]
bad = 0
for name, rx in checks:
    ok = re.search(rx, text) is not None
    bad += not ok
    print(('PASS ' if ok else 'FAIL ') + name)
for rx in [r'tm-start-us \d+', r'sysload-100-us \d+', r'version-100-us \d+', r'idle task .*', r'app \d+ \d+ \d+ \d+ taskmgr', r'task \d+ \w+ \d+ \d+ \d+ \d+ taskmgr']:
    m = re.search(rx, text)
    if m: print('  ' + m.group(0))
print(f'log: {log}')
sys.exit(1 if bad else 0)

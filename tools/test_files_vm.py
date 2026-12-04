#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Files in ring 3 (apps/files), in QEMU:
  - `files DIR` opens its window (an app, in ring 3) titled after the folder;
  - driven by keys (guikeys): Ctrl+N makes "New folder" (typed over: Enter
    keeps the name), Delete puts it in the Recycle Bin (~/.Trash);
  - a file made by a terminal meanwhile shows up (/proc/fsgen, the folder's
    date); End, Ctrl+C: it is on the clipboard shared with the desktop
    (/proc/fileclip); Home, Enter open the subfolder, Ctrl+V pastes it there;
  - /proc/volumes lists the system's disk;
  - a user who is no administrator: fileop refused; deskctl only for the
    desktop's user;
  - numbers: the time from `files` to its window, its memory, its CPU
    while open."""
import argparse, re, subprocess, sys
from pathlib import Path

root = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser(description=__doc__)
ap.add_argument('--iso', default='Banana_OS.iso')
ap.add_argument('--smp', default='2')
a = ap.parse_args()
out = root / 'build/logs/files'
out.mkdir(parents=True, exist_ok=True)

US = '${EPOCHREALTIME/./}'
D = '/home/banana/ft'
W = 'grep "^win .* ft$" /proc/sysload'
A = 'grep -c "^app .* files$" /proc/sysload'
cmds = [
    'startx', 'sleep 6',
    f'mkdir -p {D}/sub',
    f's={US}; files {D}; until {W} -q; do :; done; echo "fl-start-us $(( {US} - s ))"',
    'sleep 4', W, 'grep "^app .* files$" /proc/sysload',
    'sleep 15', 'grep "^task .* files$" /proc/sysload | sed "s/^/idle /"',
    r"guikeys '\x0e'", 'sleep 2', r"guikeys '\n'", 'sleep 2',
    f'echo "made [$(ls {D} | tr "\\n" ,)]"',
    r"guikeys '\e[3~'", 'sleep 3',
    f'echo "deleted [$(ls {D} | tr "\\n" ,)] trash [$(ls /home/banana/.Trash/files | tr "\\n" ,)]"',
    f'echo hello > {D}/a.txt', 'sleep 3',
    r"guikeys '\e[F'", 'sleep 1', r"guikeys '\x03'", 'sleep 2',
    'cat /proc/fileclip | sed "s/^/clip: /"',
    r"guikeys '\e[H'", 'sleep 1', r"guikeys '\n'", 'sleep 2', W.replace('ft$', 'sub$') + ' | sed "s/^/insub /"',
    r"guikeys '\x16'", 'sleep 3',
    f'echo "pasted [$(ls {D}/sub | tr "\\n" ,)]"',
    'grep "^root" /proc/volumes | cut -c1-60',
    'cat /proc/fsgen',
    'adduser --no-password alice', f'printf "mkdir {D}/x\\n" > /tmp/fl.list',
    'su -c "fileop /tmp/fl.list" alice', f'echo "alice-x $(ls -d {D}/x 2>/dev/null | wc -l)"',
    'su -c "deskctl clip clear" alice',
    r"guikeys '\x17'", 'sleep 3', f'echo "after-close $({A})"',
]
qemu = ['-accel', 'tcg,thread=multi', '-smp', a.smp, '-m', '2G', '-vga', 'std',
        '-cdrom', a.iso, '-boot', 'd']
log = out / 'serial.log'
args = [sys.executable, 'tools/serialtest.py', '--log', str(log), '--boot-timeout', '900', '--timeout', '300']
for c in cmds: args += ['--cmd', c]
subprocess.run(args + ['--'] + qemu, cwd=root, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
text = re.sub(r'\x1b\[[0-9;?]*[A-Za-z]', '', log.read_text(errors='replace')).replace('\r', '')

def has(rx): return re.search(rx, text) is not None
checks = [
    ('its window, titled after the folder', has(r'win \d+ \d+ \d+ ft\n')),
    ('an app in ring 3', has(r'app \d+ \d+ \d+ \d+ files')),
    ('Ctrl+N, Enter: "New folder"', has(r'made \[New folder,sub,\]')),
    ('Delete: to the Recycle Bin', has(r'deleted \[sub,\] trash \[New folder,\]')),
    ('Ctrl+C: on the shared clipboard', has(r'clip: clip 0 1\n+clip: /home/banana/ft/a\.txt')),
    ('Enter opens the subfolder', has(r'insub win \d+ \d+ \d+ sub')),
    ('Ctrl+V pastes it there', has(r'pasted \[a\.txt,\]')),
    ('/proc/volumes: the system disk', has(r'\nroot 0 disk \d+ \d+\t/\t')),
    ('/proc/fsgen', has(r'\ngen [0-9a-f]+\n')),
    ('not an administrator: fileop refused', 'alice is not an administrator' in text and 'alice-x 0' in text),
    ('deskctl: only the desktop\'s user', "deskctl: only the desktop's user or root" in text),
    ('Ctrl+W closes it', 'after-close 0' in text),
]
bad = 0
for name, ok in checks:
    bad += not ok
    print(('PASS ' if ok else 'FAIL ') + name)
for rx in [r'fl-start-us \d+', r'app \d+ \d+ \d+ \d+ files', r'idle task .*']:
    mm = re.search(rx, text)
    if mm: print('  ' + mm.group(0))
print(f'log: {log}')
sys.exit(1 if bad else 0)

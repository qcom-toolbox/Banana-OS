#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Notepad in ring 3 (apps/notepad), in QEMU, typed at with `guikeys`:
  - `notepad FILE` opens it in a window of its own, titled after it;
  - typing, an arrow key and Ctrl+S change the file;
  - Ctrl+O lists the folder (the file chooser), Esc closes it;
  - a file of root's: the user's changes are not saved;
  - Ctrl+W with unsaved changes asks; "n" closes without saving;
  - `notepad` alone: an Untitled window, and once open, the same window;
  - numbers: the time from `notepad FILE` to its window, its memory, its
    CPU while open."""
import argparse, re, subprocess, sys
from pathlib import Path

root = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser(description=__doc__)
ap.add_argument('--iso', default='Banana_OS.iso')
ap.add_argument('--smp', default='2')
a = ap.parse_args()
out = root / 'build/logs/notepad'
out.mkdir(parents=True, exist_ok=True)

US = '${EPOCHREALTIME/./}'
W = 'grep "^win .*Notepad" /proc/sysload'
cmds = [
    'startx', 'sleep 6',
    "printf 'hello\nsecond line\n' > ~/np1.txt",
    f's={US}; notepad ~/np1.txt; until {W} -q; do :; done; echo "np-start-us $(( {US} - s ))"',
    'sleep 4', W, 'grep "^app .* notepad$" /proc/sysload',
    r"guikeys '\e[BABC \x13'", 'sleep 3', 'echo "saved: $(sed -n 2p ~/np1.txt)"',
    r"guikeys '\x0f'", 'sleep 3', r"guikeys '\e'", 'sleep 2',
    'sleep 15', 'grep "^task .* notepad$" /proc/sysload | sed "s/^/idle /"',
    r"guikeys 'x\x17'", 'sleep 3', 'echo "asking: $(' + W + ' | cut -d" " -f5-)"',
    "guikeys 'n'", 'sleep 3',
    'echo "after-close apps=$(grep -c "^app .* notepad$" /proc/sysload) file=$(sed -n 2p ~/np1.txt)"',
    'cp /etc/hostname /tmp/h0; notepad /etc/hostname', 'sleep 6',
    r"guikeys 'zz\x13'", 'sleep 3', 'cmp -s /etc/hostname /tmp/h0 && echo "root-file unchanged"',
    r"guikeys '\x17n'", 'sleep 3',
    'notepad', 'sleep 6', 'notepad', 'sleep 4',
    'echo "untitled apps=$(grep -c "^app .* notepad$" /proc/sysload) title=$(' + W + ' | cut -d" " -f5-)"',
]
qemu = ['-accel', 'tcg,thread=multi', '-smp', a.smp, '-m', '2G', '-vga', 'std', '-cdrom', a.iso, '-boot', 'd']
log = out / 'serial.log'
args = [sys.executable, 'tools/serialtest.py', '--log', str(log), '--boot-timeout', '900', '--timeout', '300']
for c in cmds: args += ['--cmd', c]
subprocess.run(args + ['--'] + qemu, cwd=root, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
text = re.sub(r'\x1b\[[0-9;?]*[A-Za-z]', '', log.read_text(errors='replace')).replace('\r', '')

checks = [
    ('its window, titled after the file', r'win \d+ 0 1 np1\.txt - Notepad'),
    ('an app in ring 3', r'app \d+ \d+ \d+ \d+ notepad'),
    ('typed and saved (Down, ABC, Ctrl+S)', r'saved: ABC second line'),
    ('unsaved: the title says so', r'asking: \*np1\.txt - Notepad'),
    ("Don't Save: closed, the file as saved", r'after-close apps=0 file=ABC second line'),
    ("root's file: not changed by the user", r'root-file unchanged'),
    ('notepad alone: one Untitled window', r'untitled apps=1 title=Untitled - Notepad'),
]
bad = 0
for name, rx in checks:
    ok = re.search(rx, text) is not None
    bad += not ok
    print(('PASS ' if ok else 'FAIL ') + name)
for rx in [r'np-start-us \d+', r'app \d+ \d+ \d+ \d+ notepad', r'idle task .*']:
    m = re.search(rx, text)
    if m: print('  ' + m.group(0))
print(f'log: {log}')
sys.exit(1 if bad else 0)

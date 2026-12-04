#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Settings in ring 3 (apps/settings), in QEMU:
  - `settings` opens its window (an app, in ring 3); `settings about` while
    it is open asks that one (/proc/sysconf's `req`): still one window;
  - driven by keys (guikeys): Ctrl+K, "taskbar", Enter opens the Taskbar
    page; End, Enter click its last control - the desktop buttons switch
    (/proc/sysconf's `tb` line);
  - what the window changes, through the sysconf commands: a wallpaper
    preset, the volume, a theme, the taskbar style - each read back from
    /proc/sysconf; /proc/wpthumbs has the presets' pictures;
  - sysadm (an administrator's): root adds a user; a user who is no
    administrator is refused, and sysconf only for the desktop's user;
  - Ctrl+W closes it;
  - numbers: the time from `settings` to its window, its memory, its CPU
    while open."""
import argparse, re, subprocess, sys
from pathlib import Path

root = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser(description=__doc__)
ap.add_argument('--iso', default='Banana_OS.iso')
ap.add_argument('--smp', default='2')
a = ap.parse_args()
out = root / 'build/logs/settings'
out.mkdir(parents=True, exist_ok=True)

US = '${EPOCHREALTIME/./}'
W = 'grep "^win .* Settings$" /proc/sysload'
A = 'grep -c "^app .* settings$" /proc/sysload'
C = '/proc/sysconf'
cmds = [
    'startx', 'sleep 6',
    f's={US}; settings; until {W} -q || [ $(( {US} - s )) -gt 90000000 ]; do :; done; echo "st-start-us $(( {US} - s ))"',
    'sleep 4', W, 'grep "^app .* settings$" /proc/sysload',
    'sleep 15', 'grep "^task .* settings$" /proc/sysload | sed "s/^/idle /"',
    'settings about', 'sleep 3', f'echo "windows $({A})"', f'grep "^req " {C}',
    f'grep "^tb " {C} | sed "s/^/before /"',
    r"guikeys '\x0b'", 'sleep 1', "guikeys 'taskbar'", 'sleep 1', r"guikeys '\n'", 'sleep 2',
    r"guikeys '\e[F'", 'sleep 1', r"guikeys '\n'", 'sleep 3',
    f'grep "^tb " {C} | sed "s/^/after /"',
    f'sysconf wallpaper preset 2; grep "^wp " {C}',
    f'sysconf volume 37; grep "^vol " {C} | cut -f1',
    f'sysconf theme apply 1; grep "^th 1 " {C} | cut -c1-6',
    f'sysconf taskbar style 1; grep "^tb " {C} | sed "s/^/style /"',
    'grep -c "^wpt " /proc/wpthumbs | sed "s/^/thumbs /"',
    f'sysadm user add bob 0; grep "^user .*bob$" {C} | sed "s/^/added /"',
    'adduser --no-password alice',
    'su -c "sysadm hostname evil" alice', 'su -c "sysconf volume 5" alice',
    f'grep "^host" {C} | sed "s/^/host-after /"',
    'sleep 2', r"guikeys '\x17'", 'sleep 3', f'echo "after-close $({A})"',
]
qemu = ['-accel', 'tcg,thread=multi', '-smp', a.smp, '-m', '2G', '-vga', 'std',
        '-cdrom', a.iso, '-boot', 'd']
log = out / 'serial.log'
args = [sys.executable, 'tools/serialtest.py', '--log', str(log), '--boot-timeout', '900', '--timeout', '300']
for c in cmds: args += ['--cmd', c]
subprocess.run(args + ['--'] + qemu, cwd=root, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
text = re.sub(r'\x1b\[[0-9;?]*[A-Za-z]', '', log.read_text(errors='replace')).replace('\r', '')

def has(rx): return re.search(rx, text) is not None
before = re.search(r'before tb (\d+) (\d+)', text)
after = re.search(r'after tb (\d+) (\d+)', text)
checks = [
    ('its window', has(r'win \d+ \d+ \d+ Settings\n')),
    ('an app in ring 3', has(r'app \d+ \d+ \d+ \d+ settings')),
    ('`settings about` asks the open one: one window', has(r'windows 1\n') and has(r'req [1-9]\d* 13\t')),
    ('keys: Taskbar page, End, Enter switch the desktop buttons',
     bool(before and after and before.group(1) == after.group(1) and before.group(2) != after.group(2))),
    ('sysconf wallpaper preset', has(r'\nwp 2 ')),
    ('sysconf volume', has(r'\nvol 37')),
    ('sysconf theme apply', has(r'\nth 1 1\n')),
    ('sysconf taskbar style', has(r'style tb 1 ')),
    ('/proc/wpthumbs: the presets\' pictures', has(r'thumbs [1-9]')),
    ('sysadm user add (root)', has(r'added user \d+ 0 0\tbob')),
    ('not an administrator: sysadm refused', 'alice is not an administrator' in text and not has(r'host-after\tevil')),
    ('sysconf: only the desktop\'s user', "sysconf: only the desktop's user or root" in text),
    ('Ctrl+W closes it', 'after-close 0' in text),
]
bad = 0
for name, ok in checks:
    bad += not ok
    print(('PASS ' if ok else 'FAIL ') + name)
for rx in [r'st-start-us \d+', r'app \d+ \d+ \d+ \d+ settings', r'idle task .*']:
    mm = re.search(rx, text)
    if mm: print('  ' + mm.group(0))
print(f'log: {log}')
sys.exit(1 if bad else 0)

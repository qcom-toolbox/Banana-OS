#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Device Manager in ring 3 (apps/devmgr), in QEMU with a USB stick:
  - /proc/devscan: the devices `devmgr` lists, as many; /proc/devgen;
  - `devmgr gui` opens its window; once open, the same window again;
  - keys reach it (guikeys: arrows, Esc closes it);
  - `devmgr eject usb0` (its Eject): the stick safe to remove;
  - `settings screen` (its Screen resolution... button) opens Settings;
  - numbers: the time from `devmgr gui` to its window, its memory, its CPU
    while open, the time to read /proc/devscan and /proc/devgen."""
import argparse, re, subprocess, sys
from pathlib import Path

root = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser(description=__doc__)
ap.add_argument('--iso', default='Banana_OS.iso')
ap.add_argument('--smp', default='2')
a = ap.parse_args()
out = root / 'build/logs/devmgr'
out.mkdir(parents=True, exist_ok=True)
stick = out / 'stick.img'
subprocess.run(['dd', 'if=/dev/zero', f'of={stick}', 'bs=1M', 'count=16', 'status=none'], check=True)
subprocess.run(['/sbin/sfdisk', '-q', str(stick)], input=b'label: dos\nstart=2048, type=c\n', check=True)
subprocess.run(['mformat', '-i', f'{stick}@@1M', '-F', '-v', 'STICK', '::'], check=True)

US = '${EPOCHREALTIME/./}'
W = 'grep "^win .*Device Manager" /proc/sysload'
cmds = [
    'startx', 'sleep 6',
    'echo "devscan $(grep -c "^dev " /proc/devscan) devmgr $(devmgr | grep -cE "^  . +[0-9]+  ")"',
    'head -c 40 /proc/devgen; echo',
    'grep "USB" /proc/devscan | head -3 | cut -c1-90',
    f's={US}; devmgr gui; until {W} -q; do :; done; echo "dm-start-us $(( {US} - s ))"',
    'sleep 4', W, 'grep "^app .* devmgr$" /proc/sysload',
    'devmgmt.msc', 'sleep 3', 'echo "dm-apps $(grep -c "^app .* devmgr$" /proc/sysload)"',
    f's={US}; for i in $(seq 50); do cat /proc/devscan >/dev/null; done; echo "devscan-50-us $(( {US} - s ))"',
    f's={US}; for i in $(seq 50); do cat /proc/devgen >/dev/null; done; echo "devgen-50-us $(( {US} - s ))"',
    'sleep 15', 'grep "^task .* devmgr$" /proc/sysload | sed "s/^/idle /"',
    r"guikeys '\e[B\e[B\e[C'", 'sleep 2', 'echo "after-keys $(grep -c "^app .* devmgr$" /proc/sysload)"',
    r"guikeys '\e'", 'sleep 3', 'echo "after-esc $(grep -c "^app .* devmgr$" /proc/sysload)"',
    'lsblk | head -5', 'devmgr eject usb0', 'devmgr eject nope',
    'settings screen', 'sleep 3', 'echo "settings-win $(grep -c "^win .*Settings" /proc/sysload)"',
]
qemu = ['-accel', 'tcg,thread=multi', '-smp', a.smp, '-m', '2G', '-vga', 'std', '-device', 'qemu-xhci',
        '-drive', f'if=none,id=stick,format=raw,file={stick}', '-device', 'usb-storage,drive=stick',
        '-cdrom', a.iso, '-boot', 'd']
log = out / 'serial.log'
args = [sys.executable, 'tools/serialtest.py', '--log', str(log), '--boot-timeout', '900', '--timeout', '300']
for c in cmds: args += ['--cmd', c]
subprocess.run(args + ['--'] + qemu, cwd=root, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
text = re.sub(r'\x1b\[[0-9;?]*[A-Za-z]', '', log.read_text(errors='replace')).replace('\r', '')

m = re.search(r'devscan (\d+) devmgr (\d+)', text)
checks = [
    ('/proc/devscan: as many devices as devmgr lists', m is not None and int(m.group(1)) > 5 and m.group(1) == m.group(2)),
    ('/proc/devgen: its signature', re.search(r'\ngen [0-9a-f]+', text) is not None),
    ('its window', re.search(r'win \d+ 0 1 Device Manager', text) is not None),
    ('an app in ring 3', re.search(r'app \d+ \d+ \d+ \d+ devmgr', text) is not None),
    ('devmgmt.msc: the same window', 'dm-apps 1' in text),
    ('keys reach it; Esc closes it', 'after-keys 1' in text and 'after-esc 0' in text),
    ('devmgr eject usb0: safe to remove', re.search(r'usb0: safe to remove', text) is not None),
    ('devmgr eject: an unknown drive', 'usage: devmgr eject DRIVE' in text),
    ('settings screen: Settings opens', re.search(r'settings-win [1-9]', text) is not None),
]
bad = 0
for name, ok in checks:
    bad += not ok
    print(('PASS ' if ok else 'FAIL ') + name)
for rx in [r'devscan \d+ devmgr \d+', r'dm-start-us \d+', r'app \d+ \d+ \d+ \d+ devmgr', r'idle task .*', r'devscan-50-us \d+', r'devgen-50-us \d+']:
    mm = re.search(rx, text)
    if mm: print('  ' + mm.group(0))
print(f'log: {log}')
sys.exit(1 if bad else 0)

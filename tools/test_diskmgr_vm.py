#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Disk Management in ring 3 (apps/diskmgr), in QEMU with a 64 MiB USB stick:
  - /proc/diskscan: the disks `diskmgr` lists, the stick's partition;
  - `diskmgr gui` opens its window; diskmgmt.msc: the same window;
  - driven by keys (guikeys): Down chooses the stick's volume, Del asks,
    Enter deletes it - through the diskmgr command, as the user (an
    administrator's change: kernel/elevate.c) - the stick has no partition
    left; then the CLI makes one again;
  - a user who is no administrator: diskmgr delete refused;
  - numbers: the time from `diskmgr gui` to its window, its memory, its
    CPU while open."""
import argparse, re, subprocess, sys
from pathlib import Path

root = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser(description=__doc__)
ap.add_argument('--iso', default='Banana_OS.iso')
ap.add_argument('--smp', default='2')
a = ap.parse_args()
out = root / 'build/logs/diskmgr'
out.mkdir(parents=True, exist_ok=True)
stick = out / 'stick.img'
subprocess.run(['dd', 'if=/dev/zero', f'of={stick}', 'bs=1M', 'count=64', 'status=none'], check=True)
subprocess.run(['/sbin/sfdisk', '-q', str(stick)], input=b'label: dos\nstart=2048, type=c\n', check=True)
subprocess.run(['mformat', '-i', f'{stick}@@1M', '-F', '-v', 'STICK', '::'], check=True)

US = '${EPOCHREALTIME/./}'
W = 'grep "^win .*Disk Management" /proc/sysload'
A = 'grep -c "^app .* diskmgr$" /proc/sysload'
cmds = [
    'startx', 'sleep 6',
    'grep -E "^(disk|part)" /proc/diskscan | cut -c1-100',
    'diskmgr | head -6',
    f's={US}; diskmgr gui; until {W} -q; do :; done; echo "dk-start-us $(( {US} - s ))"',
    'sleep 4', W, 'grep "^app .* diskmgr$" /proc/sysload',
    'diskmgmt.msc', 'sleep 3', f'echo "dk-apps $({A})"',
    'sleep 15', 'grep "^task .* diskmgr$" /proc/sysload | sed "s/^/idle /"',
    'echo "before $(grep -c "^part " /proc/diskscan)"',
    r"guikeys '\e[B'", 'sleep 2', r"guikeys '\e[3~'", 'sleep 2', r"guikeys '\n'", 'sleep 6',
    'echo "after-delete $(grep -c "^part " /proc/diskscan)"',
    'diskmgr show usb0',
    r"guikeys '\e'", 'sleep 3', f'echo "after-esc $({A})"',
    'diskmgr create usb0 all fat32 BACK -y', 'echo "after-create $(grep -c "^part " /proc/diskscan)"',
    'adduser --no-password alice', 'su -c "diskmgr delete usb0p1 -y" alice',
    'echo "after-alice $(grep -c "^part " /proc/diskscan)"',
    'umount usb0; echo "um-$?"', 'mount | grep usb0', 'mount usb0p1 /mnt/here && echo hi > /mnt/here/t && cat /mnt/here/t', 'mkfifo /mnt/here/p; echo "ff-$?"', 'umount /mnt/here; echo "um2-$?"',
    'umount /home 2>&1; echo "um3-$?"', 'su -c "mount usb0p1" alice', 'diskmgr format usb0p1 exfat "TWO WORDS"', 'diskmgr format usb0p1 exfat "TWO WORDS" -y',
    'mkfs.fat -n STICK usb0p1', 'diskmgr init usb0 gpt -y', 'diskmgr create usb0 20M exfat A -y', 'mkfs.exfat usb0p9 2>&1; echo "mk-$?"',
    'su -c "echo delete usb0 1 > /proc/diskctl" alice; echo "order-$?"', 'diskmgr list | tail -4', 'echo "last $(grep -c "^part " /proc/diskscan)"',
]
qemu = ['-accel', 'tcg,thread=multi', '-smp', a.smp, '-m', '2G', '-vga', 'std', '-device', 'qemu-xhci',
        '-drive', f'if=none,id=stick,format=raw,file={stick}', '-device', 'usb-storage,drive=stick',
        '-cdrom', a.iso, '-boot', 'd']
log = out / 'serial.log'
args = [sys.executable, 'tools/serialtest.py', '--log', str(log), '--boot-timeout', '900', '--timeout', '300']
for c in cmds: args += ['--cmd', c]
subprocess.run(args + ['--'] + qemu, cwd=root, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
text = re.sub(r'\x1b\[[0-9;?]*[A-Za-z]', '', log.read_text(errors='replace')).replace('\r', '')

def num(rx):
    m = re.search(rx, text)
    return int(m.group(1)) if m else -1
before, after, again = num(r'before (\d+)'), num(r'after-delete (\d+)'), num(r'after-create (\d+)')
alice = num(r'after-alice (\d+)')
checks = [
    ('/proc/diskscan: the stick and its partition', re.search(r'disk \d+ 0 0 1 1 1\tusb0', text) is not None and re.search(r'part 1 2048 \d+ \d+ 0 \d+ \d+\t[^\t]*\tFAT', text) is not None),
    ('its window', re.search(r'win \d+ 0 1 Disk Management', text) is not None),
    ('an app in ring 3', re.search(r'app \d+ \d+ \d+ \d+ diskmgr', text) is not None),
    ('diskmgmt.msc: the same window', 'dk-apps 1' in text),
    ('keys: Down, Del, Enter delete the volume', before >= 1 and after == before - 1),
    ('Esc closes it', 'after-esc 0' in text),
    ('the CLI makes it again', again == before),
    ('umount a drive, mount says so', 'um-0' in text and re.search(r'usb0: .* unmounted \(', text) is not None),
    ('mount in a folder, a file there', 'usb0p1: mounted at /mnt/here' in text and re.search(r'^\s*hi$', text, re.M) is not None and 'um2-0' in text),
    ('umount: not a drive', 'umount: not a mounted drive' in text and 'um3-1' in text),
    ('no named pipe on FAT', re.search(r"cannot create fifo '/mnt/here/p': Operation not permitted\s+ff-1", text) is not None),
    ('anyone may mount', re.search(r'usb0p1: mounted at /mnt/(?!here)', text) is not None),
    ('format: asks for -y, then a label with a space', 'add -y to go ahead' in text and re.search(r'exFAT +TWO WORDS', text) is not None),
    ('mkfs.fat', 'formatted as FAT32' in text),
    ('init gpt, create', 'new partition table written' in text and re.search(r'usb0p1 +20 MB +exFAT +A ', text) is not None),
    ('mkfs: no such partition', 'mk-1' in text),
    ('an order from no administrator: refused', 'order-1' in text and 'last %d' % again in text),
    ('not an administrator: refused', 'alice is not an administrator' in text and alice == again),
]
bad = 0
for name, ok in checks:
    bad += not ok
    print(('PASS ' if ok else 'FAIL ') + name)
print(f'  partitions: before {before}, after the delete {after}, after create {again}')
for rx in [r'dk-start-us \d+', r'app \d+ \d+ \d+ \d+ diskmgr', r'idle task .*']:
    mm = re.search(rx, text)
    if mm: print('  ' + mm.group(0))
print(f'log: {log}')
sys.exit(1 if bad else 0)

#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Files in ring 3 (apps/files), in QEMU:
  - `files DIR` opens its window (an app, in ring 3) titled after the folder;
  - driven by keys (guikeys): Ctrl+N makes "New folder" (typed over: Enter
    keeps the name), Delete puts it in the Recycle Bin (~/.Trash);
  - a file made by a terminal meanwhile shows up (/proc/fsgen, the folder's
    date); End, Ctrl+C: it is on the clipboard shared with the desktop
    (/proc/fileclip); Home, Enter open the subfolder, Ctrl+V pastes it there;
  - ZIP: everything there selected, the menu's Compress (Shift+F10, from
    QEMU's keyboard) makes an archive unzip agrees with; Enter on an archive
    extracts it into a folder and opens it - names with a space, a [ and a
    leading dash; one that is no archive says so and leaves no folder;
  - /proc/volumes lists the system's disk;
  - a user who is no administrator: fileop refused; deskctl only for the
    desktop's user;
  - numbers: the time from `files` to its window, its memory, its CPU
    while open."""
import argparse, os, re, socket, subprocess, sys, threading, time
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
    f'mkdir {D}/sub/zdir; echo one > "{D}/sub/b [1].txt"; echo two > {D}/sub/-dash; echo three > "{D}/sub/zdir/in it.txt"', 'sleep 3',
    r"guikeys '\x01'", 'sleep 1', 'echo press-menu-$((40+2))', 'sleep 6',
    r"guikeys '\e[B\e[B\n'", 'sleep 5',
    f'Z=$(ls {D}/sub/*.zip); echo "zip-made [${{Z##*/}}] $(unzip -tqq "$Z" && echo sound)"; unzip -Z -1 "$Z" | sort | tr "\\n" , | sed "s/^/zip-holds [/; s/$/]/"; echo',
    f'mkdir {D}/ex; mv "$Z" {D}/ex/pack.zip; echo nothing > {D}/ex/zbad.zip; files {D}/ex', 'sleep 5',
    r"guikeys '\e[H'", 'sleep 1', r"guikeys '\n'", 'sleep 5',
    f'echo "zip-out [$(cd {D}/ex/pack && find . -type f | sort | tr "\\n" ,)] $(cat "{D}/ex/pack/zdir/in it.txt")"; grep "^win .* pack$" /proc/sysload | sed "s/^/zipwin /"',
    f'files {D}/ex', 'sleep 4', r"guikeys '\e[F'", 'sleep 1', r"guikeys '\n'", 'sleep 4',
    f'echo "zip-bad [$(ls {D}/ex | tr "\\n" ,)]"',
    'grep "^root" /proc/volumes | cut -c1-60',
    'cat /proc/fsgen',
    'adduser --no-password alice', f'printf "mkdir {D}/x\\n" > /tmp/fl.list',
    'su -c "fileop /tmp/fl.list" alice', f'echo "alice-x $(ls -d {D}/x 2>/dev/null | wc -l)"',
    'su -c "deskctl clip clear" alice',
    f'echo one > {D}/ex/s.txt; (cd {D}/ex; zip -q -P secret zlock.zip s.txt; rm s.txt)', 'sleep 3',
    r"guikeys '\e[F'", 'sleep 1', r"guikeys '\n'", 'sleep 4', f'echo "zip-locked [$(ls {D}/ex | tr "\\n" ,)]"',
    *[r"guikeys '\x17'", 'sleep 2'] * 3, 'sleep 1', f'echo "after-close $({A})"',
]
qemu = ['-accel', 'tcg,thread=multi', '-smp', a.smp, '-m', '2G', '-vga', 'std',
        '-cdrom', a.iso, '-boot', 'd']
log = out / 'serial.log'
log.unlink(missing_ok=True)
sock = out / 'mon'
qemu += ['-monitor', f'unix:{sock.relative_to(root)},server=on,wait=off']

def press_menu():                                    # Shift+F10, once the guest asks for it
    while not (log.exists() and 'press-menu-42' in log.read_text(errors='replace')):
        if over.wait(0.5): return
    s = socket.socket(socket.AF_UNIX)
    s.connect(str(sock.relative_to(root)))
    time.sleep(1)
    s.sendall(b'sendkey shift-f10 200\n')
    time.sleep(1)
    s.close()
over = threading.Event()
args = [sys.executable, 'tools/serialtest.py', '--log', str(log), '--boot-timeout', '900', '--timeout', '300']
for c in cmds: args += ['--cmd', c]
os.chdir(root)                                       # (a short name for the monitor's socket)
threading.Thread(target=press_menu, daemon=True).start()
subprocess.run(args + ['--'] + qemu, cwd=root, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
over.set()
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
    ('Compress to ZIP file: all that was selected', has(r'zip-made \[.+\.zip\] sound') and has(r'zip-holds \[-dash,a\.txt,b \[1\]\.txt,zdir/,zdir/in it\.txt,\]')),
    ('Enter on a ZIP: extracted, its folder opened', has(r'zip-out \[\./-dash,\./a\.txt,\./b \[1\]\.txt,\./zdir/in it\.txt,\] three') and has(r'zipwin win \d+ \d+ \d+ pack')),
    ('not a ZIP: no folder left', has(r'zip-bad \[pack,pack\.zip,zbad\.zip,\]')),
    ('a ZIP with a password: no folder left', has(r'zip-locked \[pack,pack\.zip,zbad\.zip,zlock\.zip,\]')),
    ('/proc/volumes: the system disk', has(r'\nroot 0 disk \d+ \d+\t/\t')),
    ('/proc/fsgen', has(r'\ngen [0-9a-f]+\n')),
    ('not an administrator: fileop refused', 'alice is not an administrator' in text and 'alice-x 0' in text),
    ('deskctl: only the desktop\'s user', "deskctl: only the desktop's user or root" in text),
    ('Ctrl+W closes them', 'after-close 0' in text),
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

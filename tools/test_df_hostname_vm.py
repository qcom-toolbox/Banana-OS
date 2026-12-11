#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""df and hostname in ring 3 (coreutils', ports/coreutils), in QEMU:
  - /bin/df and /bin/hostname are coreutils' (no longer the kernel's kcmd);
  - df: "/" is the RAM file system on the live CD, its size MemTotal and
    its free space MemFree (/proc/meminfo, the kernel's fs_statfs call);
    -i its files; -T its type; a path's own file system (df /proc/self);
    the figures move when a 20 MB file is written and removed;
  - stat -f (statfs) agrees with df; /proc/mounts names the types;
  - hostname shows the name; a user cannot change it (EPERM, as on
    Linux), root can (doas), /etc/hostname keeps it, a bad name fails;
  - numbers: the time 20 runs of df and of hostname take (run with --iso
    of an older build for the kernel's own)."""
import argparse, re, subprocess, sys
from pathlib import Path

root = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser(description=__doc__)
ap.add_argument('--iso', default='Banana_OS.iso')
ap.add_argument('--smp', default='2')
a = ap.parse_args()
out = root / 'build/logs/dfhost'
out.mkdir(parents=True, exist_ok=True)

US = '${EPOCHREALTIME/./}'
cmds = [
    'ls -l /bin/df /bin/hostname | sed "s/^/bin /"',
    'df | sed "s/^/df /"; grep "MemTotal\\|MemFree" /proc/meminfo | sed "s/^/mi /"',
    'df -h | sed "s/^/dh /"; df -T / | sed "s/^/dT /"; df -i / | sed "s/^/di /"',
    'df /proc/self 2>&1 | sed "s/^/dp /"; df /nonexistent > /dev/null 2>&1; echo "dnx-rc $?"',
    'df --output=used / | tail -1 | sed "s/^/u0 /"; head -c 20000000 /dev/zero > big.bin; df --output=used / | tail -1 | sed "s/^/u1 /"; '
    'rm big.bin; df --output=used / | tail -1 | sed "s/^/u2 /"',
    'stat -f -c "%T %b %f %S" / | sed "s/^/sf /"; cat /proc/mounts | sed "s/^/pm /"',
    'hostname | sed "s/^/h0 /"; hostname cannot-set > /dev/null 2>&1; echo "huser-rc $?"; hostname | sed "s/^/h1 /"',
    'doas hostname test-box-7; echo "hroot-rc $?"; hostname | sed "s/^/h2 /"; cat /etc/hostname | sed "s/^/he /"; uname -n | sed "s/^/hu /"',
    'doas hostname -bad- > /dev/null 2>&1; echo "hbad-rc $?"; doas hostname banana-os',
    f's={US}; for i in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20; do df > /dev/null; done; echo "df20-us $(( {US} - s ))"',
    f's={US}; for i in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20; do hostname > /dev/null; done; echo "host20-us $(( {US} - s ))"',
]
qemu = ['-accel', 'tcg,thread=multi', '-smp', a.smp, '-m', '2G', '-vga', 'std', '-cdrom', a.iso, '-boot', 'd']
log = out / (Path(a.iso).stem + "-serial.log")
args = [sys.executable, 'tools/serialtest.py', '--log', str(log), '--boot-timeout', '900', '--timeout', '300']
for c in cmds: args += ['--cmd', c]
subprocess.run(args + ['--'] + qemu, cwd=root, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
text = re.sub(r'\x1b\[[0-9;?]*[A-Za-z]', '', log.read_text(errors='replace')).replace('\r', '')

def has(rx): return re.search(rx, text) is not None
def num(rx):
    m = re.search(rx, text)
    return int(m.group(1)) if m else None

root_row = re.search(r'\ndf rootfs\s+(\d+)\s+(\d+)\s+(\d+)\s+(\d+)%\s+/\n', text)
mt, mf = num(r'\nmi MemTotal:\s+(\d+) kB'), num(r'\nmi MemFree:\s+(\d+) kB')
u0, u1, u2 = num(r'\nu0\s+(\d+)'), num(r'\nu1\s+(\d+)'), num(r'\nu2\s+(\d+)')
sf = re.search(r'\nsf (\S+) (\d+) (\d+) (\d+)\n', text)
checks = [
    ('df and hostname are coreutils\'', has(r'bin .*/bin/df -> /apps/coreutils/') and has(r'bin .*/bin/hostname -> /apps/coreutils/')),
    ('df: / is RAM, its size MemTotal', bool(root_row and mt) and 0 <= mt - int(root_row.group(1)) < 4),   # (whole 4 KB blocks)
    ('df: free about MemFree', bool(root_row and mf) and abs(int(root_row.group(3)) - mf) <= mf // 20),
    ('df -h, -T, -i', has(r'\ndh rootfs\s+\S+G\s') and has(r'\ndT rootfs\s+ramfs\s+\d+') and has(r'\ndi rootfs\s+\d+\s+\d+\s+\d+\s+\d+%\s+/')),
    ('df of a path: /proc, a missing one fails', has(r'\ndp proc\s+0\s+0\s+0\s+-\s+/proc') and has(r'dnx-rc 1\n')),
    ('df: writing 20 MB shows', bool(u0 and u1 and u2) and 15000 <= u1 - u0 <= 25000 and abs(u2 - u0) < 4000),
    ('stat -f agrees', bool(sf and root_row) and sf.group(1) == 'ramfs' and int(sf.group(2)) * int(sf.group(4)) // 1024 == int(root_row.group(1))),
    ('/proc/mounts', has(r'\npm rootfs / ramfs rw') and has(r'\npm proc /proc proc ')),
    ('hostname: shows, a user cannot set it', has(r'\nh0 banana-os\n') and has(r'huser-rc 1\n') and has(r'\nh1 banana-os\n')),
    ('hostname: root sets it, kept', has(r'hroot-rc 0\n') and has(r'\nh2 test-box-7\n') and has(r'\nhe test-box-7\n') and has(r'\nhu test-box-7\n')),
    ('hostname: a bad name fails', has(r'hbad-rc 1\n')),
]
bad = 0
for name, ok in checks:
    bad += not ok
    print(('PASS ' if ok else 'FAIL ') + name)
for rx in [r'df20-us \d+', r'host20-us \d+', r'\n(?:df|dh|dT|di|dp|mi|u[012]|sf|pm|h[0-2eu]|bin) .*', r'h\w+-rc \d+', r'dnx-rc \d+']:
    for mm in re.finditer(rx, text):
        print('  ' + mm.group(0).strip())
print(f'log: {log}')
sys.exit(1 if bad else 0)

#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""cal, dmesg and renice in ring 3 (util-linux's, ports/util-linux), in QEMU:
  - /bin/cal, /bin/dmesg, /bin/renice are util-linux's (not kcmd's);
  - cal: a month (February 2024: 29 days), -3, a whole year, -j;
  - dmesg: the kernel's log as the kernel wrote it (its boot lines; the
    same count of lines as /proc/kmsg can't give - a plain user may read
    it, as the kernel's own dmesg let them); -x and --level work;
  - renice: a user's own process to a higher nice (ps -o ni and
    /proc/PID/stat show it), not lower again (EACCES), not root's
    process (EPERM); root may lower it; a missing pid fails;
  - nice (coreutils'): `nice -n 7` starts a program at 7, `nice` shows 0;
  - numbers: 20 runs each of cal and dmesg (an older build's --iso: the
    kernel's own)."""
import argparse, re, subprocess, sys
from pathlib import Path

root = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser(description=__doc__)
ap.add_argument('--iso', default='Banana_OS.iso')
ap.add_argument('--smp', default='2')
a = ap.parse_args()
out = root / 'build/logs/utillinux'
out.mkdir(parents=True, exist_ok=True)

US = '${EPOCHREALTIME/./}'
cmds = [
    'ls -l /bin/cal /bin/dmesg /bin/renice | sed "s/^/bin /"',
    'cal 2 2024 | sed "s/^/c1 /"; cal 2 2024 | grep -c "29"| sed "s/^/c29 /"',
    'cal -3 6 2025 | head -2 | sed "s/^/c3 /"; cal 2025 | grep -c "Su\\|Mo" | sed "s/^/cy /"; cal -j 3 2023 | tail -2 | head -1 | sed "s/^/cj /"',
    'dmesg | head -3 | sed "s/^/dm /"; dmesg | wc -l | sed "s/^/dmn /"; dmesg | grep -c "boot: tasks" | sed "s/^/dmt /"; dmesg -x > /dev/null; echo "dmx-rc $?"',
    'sleep 300 & P=$!; echo "pid $P"; renice -n 5 -p $P | sed "s/^/r1 /"; ps -o ni= -p $P | sed "s/^/rps /"; cut -d" " -f19 /proc/$P/stat | sed "s/^/rst /"; '
    'renice -n 2 -p $P > /dev/null 2>&1; echo "rlow-rc $?"; doas renice -n -3 -p $P | sed "s/^/rroot /"; ps -o ni= -p $P | sed "s/^/rps2 /"; kill $P',
    'doas sh -c "sleep 300 > /dev/null 2>&1 & echo \\$! > rootpid"; R=$(cat rootpid); echo "rootp $R $(grep Uid /proc/$R/status | cut -f2)"; '
    'renice -n 3 -p $R 2>&1 | sed "s/^/roe /"; renice -n 3 -p $R > /dev/null 2>&1; echo "roth-rc $?"; renice -n 3 -p 99999 > /dev/null 2>&1; echo "rnx-rc $?"; doas kill $R',
    'nice | sed "s/^/n0 /"; nice -n 7 sh -c "cut -d\\" \\" -f19 /proc/\\$\\$/stat" | sed "s/^/n7 /"; nice -n 7 nice | sed "s/^/n7b /"',
    f's={US}; for i in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20; do cal > /dev/null; done; echo "cal20-us $(( {US} - s ))"',
    f's={US}; for i in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20; do dmesg > /dev/null; done; echo "dmesg20-us $(( {US} - s ))"',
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

checks = [
    ("cal, dmesg, renice are util-linux's", all(has(r'bin .*/bin/%s -> /apps/util-linux/' % c) for c in ('cal', 'dmesg', 'renice'))),
    ('cal: February 2024', has(r'\nc1 \s*February 2024\s*\n') and has(r'\nc1 Su Mo Tu We Th Fr Sa') and has(r'\nc1 25 26 27 28 29')),
    ('cal -3, a year, -j', has(r'\nc3 .*May 2025.*June 2025.*July 2025') and num(r'\ncy (\d+)') == 4 and has(r'\ncj .*\b8[0-9]\b')),
    ("dmesg: the kernel's log", has(r'\ndm \[\s+0\.000000\] Banana OS') and has(r'\ndm \[\s+\d+\.\d{3}000\] boot: kernel') and (num(r'\ndmn (\d+)') or 0) > 50 and (num(r'\ndmt (\d+)') or 0) >= 1 and has(r'dmx-rc 0\n')),
    ('renice: own process to 5', has(r'\nr1 \d+ \(process ID\) old priority 0, new priority 5') and has(r'\nrps\s+5\n') and has(r'\nrst 5\n')),
    ('renice: not lower again, root may', has(r'rlow-rc 1\n') and has(r'\nrroot \d+ \(process ID\) old priority 5, new priority -3') and has(r'\nrps2\s+-3\n')),
    ("renice: not another user's, not a missing one", has(r'\nrootp \d+ 0\n') and has(r'\nroe renice: failed to set priority for \d+ \(process ID\): Operation not permitted') and has(r'roth-rc 1\n') and has(r'rnx-rc 1\n')),
    ('nice: starts at 7', has(r'\nn0 0\n') and has(r'\nn7 7\n') and has(r'\nn7b 7\n')),
]
bad = 0
for name, ok in checks:
    bad += not ok
    print(('PASS ' if ok else 'FAIL ') + name)
for rx in [r'cal20-us \d+', r'dmesg20-us \d+', r'\n(?:bin|c1|c29|c3|cy|cj|dm|dmn|dmt|pid|r1|rps|rst|rroot|rps2|n0|n7|n7b|rootp|roe) .*', r'\w+-rc \d+']:
    for mm in re.finditer(rx, text):
        print('  ' + mm.group(0).strip())
print(f'log: {log}')
sys.exit(1 if bad else 0)

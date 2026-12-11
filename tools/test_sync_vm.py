#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""sync in ring 3 (GNU coreutils', ports/coreutils), in QEMU:
  - live CD (2 cores): /bin/sync is coreutils'; sync, sync FILE, sync -d
    FILE and sync -f DIR answer 0, sync of a missing file 1; 20 runs timed;
  - with --disk (an installed system, e.g. build/logs/update/disk.qcow2
    that tools/test_update_vm.py leaves): a file written, `sync`, then the
    kernel stopped at once (crashtest panic) - well inside the half second
    the disk is written out by itself; at the next start the file is there.
    And 20 runs of "append a line, sync" timed: real writes to the disk.
--before: the same on an older build (the kernel's sync)."""
import argparse, re, shutil, subprocess, sys
from pathlib import Path

root = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser(description=__doc__)
ap.add_argument('--iso', default='Banana_OS.iso')
ap.add_argument('--disk', default='', help='an installed system\'s disk (qcow2); used on a copy')
ap.add_argument('--before', action='store_true')
ap.add_argument('--ovmf', default='/usr/share/OVMF/OVMF_CODE_4M.fd')
ap.add_argument('--ovmf-vars', default='/usr/share/OVMF/OVMF_VARS_4M.fd')
a = ap.parse_args()
out = root / 'build/logs/sync'
out.mkdir(parents=True, exist_ok=True)
tag = Path(a.iso).stem + ('-before' if a.before else '')
US = '${EPOCHREALTIME/./}'
N20 = '1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20'


def clean(p): return re.sub(r'\x1b\[[0-9;?]*[A-Za-z]', '', p.read_text(errors='replace')).replace('\r', '')


def serial(name, cmds, qemu, timeout='180'):
    log = out / f'{tag}-{name}.log'
    args = [sys.executable, 'tools/serialtest.py', '--log', str(log), '--boot-timeout', '900', '--timeout', timeout]
    for c in cmds: args += ['--cmd', c]
    subprocess.run(args + ['--'] + qemu, cwd=root, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    return clean(log)


live = serial('live', [
    'ls -l /bin/sync | sed "s/^/bin /"',
    'sync; echo "rc-all $?"',
    'sync /etc/hostname; echo "rc-file $?"',
    'sync -d /etc/hostname; echo "rc-data $?"',
    'sync -f /etc; echo "rc-fs $?"',
    'sync /no/such/file 2>&1 | sed "s/^/err /"; sync /no/such/file 2>/dev/null; echo "rc-missing $?"',
    f's={US}; for i in {N20}; do sync; done; echo "s20-us $(( {US} - s ))"',
], ['-accel', 'tcg,thread=multi', '-smp', '2', '-m', '2G', '-vga', 'std', '-cdrom', a.iso, '-boot', 'd'])


def has(t, rx): return re.search(rx, t) is not None


checks = []
if not a.before:
    checks += [
        ("/bin/sync is coreutils'", has(live, r'bin .*/bin/sync -> /apps/coreutils/')),
        ('sync, sync FILE, -d, -f answer 0', all(has(live, rf'\nrc-{k} 0\n') for k in ('all', 'file', 'data', 'fs'))),
        ('sync of a missing file: an error, 1', has(live, r'\nerr sync: .*No such file') and has(live, r'\nrc-missing 1\n')),
    ]
else:
    checks.append(('sync answered', has(live, r'\nrc-all 0\n')))
texts = [live]

if a.disk:
    disk, vars_fd = out / f'{tag}-disk.qcow2', out / f'{tag}-vars.fd'
    shutil.copy(a.disk, disk)
    shutil.copy(a.ovmf_vars, vars_fd)
    q = ['-accel', 'tcg,thread=multi', '-smp', '2', '-m', '4G', '-vga', 'std',
         '-drive', f'if=pflash,format=raw,readonly=on,file={a.ovmf}',
         '-drive', f'if=pflash,format=raw,file={vars_fd}',
         '-drive', f'if=none,id=hd0,file={disk},format=qcow2', '-device', 'nvme,serial=banana0,drive=hd0,bootindex=1']
    d1 = serial('disk1', [
        f's={US}; for i in {N20}; do echo "line $i" >> ~/synclines; sync; done; echo "ds20-us $(( {US} - s ))"',
        f's={US}; for i in {N20}; do echo "line $i" >> ~/synclines; done; echo "dn20-us $(( {US} - s ))"',
        'm="mark-$RANDOM$RANDOM"; echo "mk $m"; echo "$m" > ~/syncmark; sync && crashtest panic ##? STOP CODE',
    ], q, timeout='240')
    d2 = serial('disk2', ['cat ~/syncmark 2>&1 | sed "s/^/rd /"'], q)
    mk = re.search(r'\nmk (mark-\d+)\n', d1)
    checks += [
        ('installed: the kernel stopped right after sync', has(d1, r'STOP CODE')),
        ('installed: the synced file is there at the next start', bool(mk) and has(d2, rf'\nrd {mk.group(1)}\n') if mk else False),
    ]
    texts += [d1, d2]

bad = 0
for name, ok in checks:
    bad += not ok
    print(('PASS ' if ok else 'FAIL ') + name)
for t in texts:
    for rx in [r"\bs20-us \d+", r"ds20-us \d+", r"dn20-us \d+", r"\n(?:bin|err|mk|rd|rc-\w+) .*"]:
        for mm in re.finditer(rx, t):
            print('  ' + mm.group(0).strip())
print(f'logs: {out}/{tag}-*.log')
sys.exit(1 if bad else 0)

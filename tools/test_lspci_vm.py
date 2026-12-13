#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""lspci in ring 3 (pciutils', ports/pciutils), in QEMU (2 cores, an e1000
and an AHCI controller besides the machine's own devices):
  - /proc/bus/pci (kernel/procfs.c): `devices` has a line per function,
    BB/DD.F is the function's configuration space - 64 bytes for a user,
    the vendor and device IDs at its start;
  - /bin/lspci is pciutils': `lspci` names every function from pci.ids,
    as many as /proc/bus/pci/devices lists; -n the IDs, -k the driver in
    use, -v the regions, -t a tree, -s one function; 20 runs timed.
--before: an older build (the kernel's lspci, through kcmd): the count, the
e1000's line and 20 runs timed."""
import argparse, re, subprocess, sys
from pathlib import Path

root = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser(description=__doc__)
ap.add_argument('--iso', default='Banana_OS.iso')
ap.add_argument('--before', action='store_true')
a = ap.parse_args()
out = root / 'build/logs/lspci'
out.mkdir(parents=True, exist_ok=True)
tag = Path(a.iso).stem + ('-before' if a.before else '')
US = '${EPOCHREALTIME/./}'
N20 = '1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20'


def clean(p): return re.sub(r'\x1b\[[0-9;?]*[A-Za-z]', '', p.read_text(errors='replace')).replace('\r', '')


qemu = ['-accel', 'tcg,thread=multi', '-smp', '2', '-m', '2G', '-vga', 'std', '-cdrom', a.iso, '-boot', 'd',
        '-device', 'ahci,id=ahci0']
if a.before:
    cmds = [
        'lspci > /tmp/l.txt; echo "rc-plain $?"; echo "count $(grep -c "^[0-9a-f][0-9a-f]:" /tmp/l.txt)"; sed "s/^/l /" /tmp/l.txt',
        f's={US}; for i in {N20}; do lspci > /dev/null; done; echo "s20-us $(( {US} - s ))"',
    ]
else:
    cmds = [
        'ls -l /bin/lspci | sed "s/^/bin /"',
        'ls /proc/bus/pci | tr "\\n" " " | sed "s/^/pcidir /"; echo',
        'echo "devlines $(wc -l < /proc/bus/pci/devices)"; sed -n 1,3p /proc/bus/pci/devices | sed "s/^/dev /"',
        'echo "cfgsize $(cat /proc/bus/pci/00/00.0 | wc -c)"; od -An -tx2 -N4 /proc/bus/pci/00/00.0 | sed "s/^/cfgid /"',
        'lspci > /tmp/l.txt; echo "rc-plain $?"; echo "count $(grep -c "^[0-9a-f][0-9a-f]:" /tmp/l.txt)"; sed "s/^/l /" /tmp/l.txt',
        'lspci -n | sed "s/^/n /"',
        'lspci -k 2>&1 | sed "s/^/k /"',
        'lspci -v -s 00:03.0 2>&1 | sed "s/^/v /"',
        'lspci -t 2>&1 | sed "s/^/t /"',
        'lspci -s 00:03.0; echo "rc-slot $?"',
        'lspci -s 1f:00.0 | wc -l | sed "s/^/noslot /"',
        f's={US}; for i in {N20}; do lspci > /dev/null; done; echo "s20-us $(( {US} - s ))"',
    ]
log = out / f'{tag}.log'
args = [sys.executable, 'tools/serialtest.py', '--log', str(log), '--boot-timeout', '900', '--timeout', '180']
for c in cmds: args += ['--cmd', c]
subprocess.run(args + ['--'] + qemu, cwd=root, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
t = clean(log)


def has(rx): return re.search(rx, t) is not None


def num(rx):
    m = re.search(rx, t)
    return int(m.group(1)) if m else None


count = num(r'\ncount (\d+)\n')
if a.before:
    checks = [('lspci answered', has(r'\nrc-plain 0\n') and (count or 0) > 3),
              ('the e1000 listed', has(r'\nl 00:03\.0 .*8086:100e'))]
else:
    checks = [
        ("/bin/lspci is pciutils'", has(r'\nbin .*/bin/lspci -> /apps/pciutils/')),
        ('/proc/bus/pci: devices and bus 00', has(r'\npcidir .*\b00\b') and has(r'\npcidir .*\bdevices\b')),
        ('/proc/bus/pci/devices: a line per function, as lspci counts', count is not None and num(r'\ndevlines (\d+)\n') == count),
        ('/proc/bus/pci/00/00.0: 64 bytes for a user, Intel\'s ID first', num(r'\ncfgsize (\d+)\n') == 64 and has(r'\ncfgid +8086 ')),
        ('lspci names the functions from pci.ids', has(r'\nl 00:00\.0 Host bridge: Intel Corporation 440FX') and
         has(r'\nl 00:03\.0 Ethernet controller: Intel Corporation 82540EM') and has(r'\nl \S+ SATA controller: Intel Corporation')),
        ('lspci -n: the IDs', has(r'\nn 00:03\.0 0200: 8086:100e')),
        ('lspci -k: the driver in use', has(r'\nk \s+Kernel driver in use: \S+')),
        ('lspci -v: regions and the interrupt', has(r'\nv \s+Memory at [0-9a-f]+ \(32-bit, non-prefetchable\)') and has(r'\nv \s+I/O ports at [0-9a-f]+')),
        ('lspci -t: a tree', has(r'\nt -\[0000:00\]-')),
        ('lspci -s: one function; none for a slot not there', has(r'\n00:03\.0 Ethernet controller[^\n]*\n+rc-slot 0\n') and has(r'\nnoslot 0\n')),
    ]
bad = 0
for name, ok in checks:
    bad += not ok
    print(('PASS ' if ok else 'FAIL ') + name)
s20 = num(r'\ns20-us (\d+)')
print(f'numbers: {count} functions; 20 runs of lspci {s20 / 1e6 if s20 else -1:.2f} s')
print(f'log: {log}')
sys.exit(1 if bad else 0)

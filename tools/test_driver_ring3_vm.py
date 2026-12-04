#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Driver Kit drivers in ring 3 (64-bit kernel), in QEMU:
  - the examples: edu (its registers, its interrupt, a task) and bochsfb
    (a display that replaces the built-in one: modes, a mode set);
  - drivers that misbehave: a write over the kernel's memory, cli / hlt, the
    keyboard controller's reset port and another device's configuration -
    each stopped or refused, the system going on (selftest boot);
  - --bench ISO: only dkbench (kernel calls, register reads, interrupts) on
    that ISO, to set a ring-3 build against a ring-0 one.
The packages are on a FAT32 virtio disk (/mnt/virtio)."""
import argparse, re, shutil, subprocess, sys
from pathlib import Path

root = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser(description=__doc__)
ap.add_argument('--iso', default='Banana_OS.iso')
ap.add_argument('--bench', action='store_true', help='only the benchmark driver')
ap.add_argument('--smp', default='2')
a = ap.parse_args()
out = root / 'build/logs' / ('driver-ring3-bench' if a.bench else 'driver-ring3')
if out.exists(): shutil.rmtree(out)
out.mkdir(parents=True)

def package(name, src, flags=''):
    d = out / name
    d.mkdir()
    (d / 'Makefile').write_text(f'DRIVER = {name}\nTITLE = {name}\nVERSION = 1.0\nSRCS = {src}\n'
                                f'CFLAGS += {flags}\ninclude {root}/driver-sdk/driver.mk\n')
    subprocess.run(['make', '-s', '-C', str(d)], check=True, stdout=subprocess.DEVNULL)
    return d / (name + '.bpk')

pkgs = []
if a.bench:
    pkgs.append(package('dkbench', root / 'tools/tests/drv_bench.c'))
else:
    for ex in ['edu', 'bochsfb']:
        subprocess.run(['make', '-s', '-C', str(root / 'driver-sdk/examples' / ex)], check=True, stdout=subprocess.DEVNULL)
        pkgs.append(root / 'driver-sdk/examples' / ex / (ex + '.bpk'))
    for mode, name in [(3, 'bad-port'), (1, 'bad-write'), (2, 'bad-cli')]:
        pkgs.append(package(name, root / 'tools/tests/drv_bad.c', f'-DBAD_MODE={mode}'))

img = out / 'pkgs.img'
subprocess.run(['dd', 'if=/dev/zero', f'of={img}', 'bs=1M', 'count=64', 'status=none'], check=True)
subprocess.run(['/sbin/sfdisk', '-q', str(img)], input=b'label: dos\nstart=2048, type=c\n', check=True)
subprocess.run(['mformat', '-i', f'{img}@@1M', '-F', '-v', 'PKGS', '::'], check=True)
for p in pkgs:
    subprocess.run(['mcopy', '-i', f'{img}@@1M', str(p), '::/'], check=True)

if a.bench:
    cmds = ['pkg install /mnt/virtio/dkbench.bpk', 'drivers']
else:
    cmds = ['pkg install /mnt/virtio/edu.bpk', 'sleep 8', 'pkg install /mnt/virtio/bochsfb.bpk', 'resolution 1280x720',
            'drivers', 'pkg install /mnt/virtio/bad-port.bpk', 'pkg install /mnt/virtio/bad-write.bpk',
            'pkg install /mnt/virtio/bad-cli.bpk', 'sleep 2', 'drivers', 'selftest boot']
qemu = ['-accel', 'tcg,thread=multi', '-smp', a.smp, '-m', '2G', '-vga', 'std', '-device', 'edu',
        '-drive', f'file={img},format=raw,if=virtio', '-cdrom', a.iso, '-boot', 'd']
log = out / 'serial.log'
args = [sys.executable, 'tools/serialtest.py', '--log', str(log), '--boot-timeout', '900', '--timeout', '600']
for c in cmds: args += ['--cmd', c]
subprocess.run(args + ['--'] + qemu, cwd=root, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
text = re.sub(r'\x1b\[[0-9;?]*[A-Za-z]', '', log.read_text(errors='replace')).replace('\r', '')

if a.bench:
    for l in text.splitlines():
        if 'dkbench:' in l and 'driver:' not in l: print(l.strip())
    sys.exit(0 if 'interrupts in' in text else 1)

checks = [
    ('edu: registers and its interrupt', r'edu: 5! = 120'),
    ('edu: its task', r'edu: 12! = 479001600'),
    ('edu: in ring 3', r'edu\s+loaded\s*\n\s+ring 3, app \d+'),
    ('bochsfb: the active display', r'display: Bochs display \(Driver Kit example\) \(active\)'),
    ('bochsfb: a mode set', r'1280x720'),
    ('bad-port: refused, the PC not reset', r'bad-port: port 0x64 read 0xffffffff, still running; command (\w+) -> \1'),
    ('bad-write: stopped', r'driver bad-write: its host ended'),
    ('bad-write: never ran on', r'^(?![\s\S]*bad-write: STILL RUNNING)'),
    ('bad-cli: stopped', r'driver bad-cli: its host ended'),
    ('bad-cli: never ran on', r'^(?![\s\S]*bad-cli: STILL RUNNING)'),
    ('drivers: why they stopped', r'bad-write[\s\S]*stopped:'),
    ('the system goes on', r'selftest: \d+ passed, 0 failed'),
]
bad = 0
for what, pat in checks:
    ok = re.search(pat, text, re.M) is not None
    bad += not ok
    print(('ok    ' if ok else 'FAIL  ') + what)
print(f'driver ring 3: {len(checks) - bad} passed, {bad} failed (log: {log})')
sys.exit(1 if bad else 0)

#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""edit in ring 3 (GNU nano, ports/nano), in QEMU, at the serial console
(a terminal like an SSH one - the kernel's editor refused both):
  - /bin/edit is nano's (not kcmd's), `edit --version` is GNU nano;
  - a new file: edit opens it, typed text, Ctrl+O writes it, Ctrl+X quits;
  - a file there: Ctrl+K cuts its first line, Ctrl+X asks to save, y keeps it;
  - numbers: 20 runs of `edit --version`.
--before: an older build (the kernel's edit): only what it says over serial,
and the same 20 runs."""
import argparse, re, subprocess, sys
from pathlib import Path

root = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser(description=__doc__)
ap.add_argument('--iso', default='Banana_OS.iso')
ap.add_argument('--smp', default='2')
ap.add_argument('--before', action='store_true')
a = ap.parse_args()
out = root / 'build/logs/editnano'
out.mkdir(parents=True, exist_ok=True)

US = '${EPOCHREALTIME/./}'
bench = f's={US}; for i in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20; do edit --version > /dev/null 2>&1; done; echo "ed20-us $(( {US} - s ))"'
if a.before:
    cmds = ['ls -l /bin/edit | sed "s/^/bin /"', 'edit old.txt 2>&1 | head -2 | sed "s/^/old /"', bench]
else:
    cmds = [
        'ls -l /bin/edit /bin/nano | sed "s/^/bin /"',
        'edit --version | head -1 | sed "s/^/ver /"',
        'rm -f nt.txt e2.txt; edit nt.txt ##? New File',
        'hello from nano ##? Modified',
        '\x0f ##? Wrote',
        '\x18',
        'cat nt.txt | sed "s/^/nt /"; wc -l < nt.txt | sed "s/^/ntl /"',
        'printf "one\\ntwo\\n" > e2.txt; edit e2.txt ##? two',
        '\x0b\x18 ##? Save modified buffer',
        'y',
        'cat e2.txt | sed "s/^/e2 /"',
        bench,
    ]
qemu = ['-accel', 'tcg,thread=multi', '-smp', a.smp, '-m', '2G', '-vga', 'std', '-cdrom', a.iso, '-boot', 'd']
log = out / (Path(a.iso).stem + ('-before' if a.before else '') + "-serial.log")
args = [sys.executable, 'tools/serialtest.py', '--log', str(log), '--boot-timeout', '900', '--timeout', '120']
for c in cmds: args += ['--cmd', c]
subprocess.run(args + ['--'] + qemu, cwd=root, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
text = re.sub(r'\x1b\[[0-9;?]*[A-Za-z]', '', log.read_text(errors='replace')).replace('\r', '')

def has(rx): return re.search(rx, text) is not None

if a.before:
    checks = [("the kernel's edit answered", has(r'\nold edit: ') or has(r'\nbin .*/bin/edit -> /apps/kcmd/'))]
else:
    checks = [
        ("/bin/edit is nano's", has(r'bin .*/bin/edit -> /apps/nano/') and has(r'bin .*/bin/nano -> /apps/nano/')),
        ('edit --version: GNU nano', has(r'\nver\s+GNU nano, version \d')),
        ('a new file: typed, Ctrl+O, Ctrl+X', has(r'\nnt hello from nano\n') and has(r'\nntl 2\n')),
        ('a file there: Ctrl+K, saved on Ctrl+X', has(r'\ne2 two\n') and not has(r'\ne2 one\n')),
    ]
bad = 0
for name, ok in checks:
    bad += not ok
    print(('PASS ' if ok else 'FAIL ') + name)
for rx in [r'ed20-us \d+', r'\n(?:bin|ver|nt|ntl|e2|old) .*']:
    for mm in re.finditer(rx, text):
        print('  ' + mm.group(0).strip())
print(f'log: {log}')
sys.exit(1 if bad else 0)

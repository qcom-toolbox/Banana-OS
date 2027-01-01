#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The USB core and its drivers (usb/, the network adapters in net/) against devices that lie:
tools/tests/usb_fuzz.c, on this PC, with AddressSanitizer and UBSan.

usage: tools/test_usb_fuzz.py [--seed N] [--runs N] [--rounds N]
  --runs     so many runs at once, each with its own seed (4)
  --rounds   in each: devices plugged in, used and pulled out (3000)"""
import argparse, os, shlex, subprocess, sys
from pathlib import Path

root = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
ap.add_argument('--seed', type=int, default=1)
ap.add_argument('--runs', type=int, default=4)
ap.add_argument('--rounds', type=int, default=3000)
a = ap.parse_args()

out = root / 'build/test/usb_fuzz'
out.mkdir(parents=True, exist_ok=True)
flags = ['-std=gnu11', '-O1', '-g', '-Wall', '-Wextra', '-ffunction-sections', '-fdata-sections', *(f'-I{d}' for d in 'kernel drivers gpu fs gui web net usb'.split()),
         '-include', 'web/test/shim/types.h', '-DUVC_HOST_TEST', '-fsanitize=address,undefined', '-fno-sanitize-recover=all', '-fno-omit-frame-pointer', '-fno-pie', '-no-pie']
cc = shlex.split(os.environ.get('CC', 'cc'))
own = ['-Dmemcpy=kernel_memcpy', '-Dmemmove=kernel_memmove', '-Dmemset=kernel_memset', '-Dmemcmp=kernel_memcmp']
objs, jobs = [], []
for src, more in (*((f'usb/{n}.c', []) for n in 'usbhid uaudio uvc xpad usbhub usbstorage adbdev'.split()), ('drivers/hidparse.c', []), ('drivers/touchscreen.c', []), ('drivers/gamepad.c', []),
                  *((f'net/{n}.c', []) for n in 'usbnet cdc_ecm cdc_ncm r8152 r8153 ax88179 ax88179a'.split()), ('kernel/kstring.c', own), ('tools/tests/host_locks.c', []),
                  ('tools/tests/usb_fuzz.c', ['-Wno-unused-function'])):
    objs.append(str(out / (Path(src).stem + '.o')))
    jobs.append(subprocess.Popen([*cc, *flags, *more, '-c', src, '-o', objs[-1]], cwd=root))
if any([j.wait() for j in jobs]): sys.exit('usb_fuzz: does not compile')
exe = out / 'usb_fuzz'
subprocess.run([*cc, *flags, *objs, '-Wl,--gc-sections', '-o', str(exe)], cwd=root, check=True)

runs = [(s, subprocess.Popen([str(exe), str(s), str(a.rounds)], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)) for s in range(a.seed, a.seed + a.runs)]
bad = 0
for s, p in runs:
    t = p.communicate()[0]
    print('\n'.join(t.splitlines()[:60]))
    if p.returncode:
        bad += 1
        print(f'FAILED ({p.returncode}{", it never ended" if p.returncode == -14 else ""}); again: {exe} {s} {a.rounds}')
sys.exit(1 if bad else 0)

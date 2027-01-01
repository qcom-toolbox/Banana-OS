#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""USB hubs on an xHCI controller (usb/xhci.c, usb/usbhub.c, usb/usbcore.c), on this PC:
tools/tests/xhci_sim.c is the controller, the hubs and the devices, AddressSanitizer and UBSan
look on. High-speed hubs with slower devices behind them and SuperSpeed hubs, which QEMU has
no model of; the full-speed ones are in tools/test_machines_vm.py.

usage: tools/test_xhci_sim.py [--log]      (--log: what the drivers say, too)"""
import os, shlex, subprocess, sys
from pathlib import Path

root = Path(__file__).resolve().parents[1]
out = root / 'build/test/xhci_sim'
out.mkdir(parents=True, exist_ok=True)

# the controller's registers answer: what reads and writes them is the test's
t = (root / 'usb/xhci.c').read_text()
for a, b in (('static inline uint32_t rd(volatile uint8_t* b, uint32_t off) { return *(volatile uint32_t*)(b + off); }',
              'uint32_t rd_sim(volatile uint8_t* b, uint32_t off);\n#define rd rd_sim'),
             ('static inline void wr(volatile uint8_t* b, uint32_t off, uint32_t v) { *(volatile uint32_t*)(b + off) = v; }',
              'void wr_sim(volatile uint8_t* b, uint32_t off, uint32_t v);\n#define wr wr_sim')):
    if t.count(a) != 1: sys.exit('test_xhci_sim: usb/xhci.c reads its registers in another way now')
    t = t.replace(a, b)
(out / 'xhci.c').write_text(t)

flags = ['-std=gnu11', '-O1', '-g', '-Wall', '-Wextra', '-Wno-unused-function', '-Wno-missing-field-initializers', '-ffunction-sections', '-fdata-sections',
         *(f'-I{d}' for d in 'usb kernel drivers gpu fs gui web net'.split()), '-include', 'web/test/shim/types.h',
         '-fsanitize=address,undefined', '-fno-sanitize-recover=all', '-fno-pie', '-no-pie']
cc = shlex.split(os.environ.get('CC', 'cc'))
own = ['-Dmemcpy=kernel_memcpy', '-Dmemmove=kernel_memmove', '-Dmemset=kernel_memset', '-Dmemcmp=kernel_memcmp']
objs, jobs = [], []
for src, more in ((str(out / 'xhci.c'), []), ('usb/usbhub.c', []), ('kernel/kstring.c', own), ('tools/tests/host_locks.c', []), ('tools/tests/xhci_sim.c', [])):
    objs.append(str(out / (Path(src).stem + '.o')))
    jobs.append(subprocess.Popen([*cc, *flags, *more, '-c', src, '-o', objs[-1]], cwd=root))
if any([j.wait() for j in jobs]): sys.exit('xhci_sim: does not compile')
exe = out / 'xhci_sim'
subprocess.run([*cc, *flags, *objs, '-Wl,--gc-sections', '-o', str(exe)], cwd=root, check=True)
bad = 0
for version, size in (('110', '32'), ('120', '64'), ('95', '32')):
    bad += subprocess.run([str(exe), version, size, *(['log'] if '--log' in sys.argv else [])], env={**os.environ, 'ASAN_OPTIONS': 'detect_leaks=0'}, timeout=300).returncode != 0
sys.exit(1 if bad else 0)

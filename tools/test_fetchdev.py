#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The web requests' device (net/fetchdev.c) on this machine: many callers,
the service, its processes, as threads; requests stopped, apps ended and
processes killed in the middle, the service restarted. Every byte checked;
nothing of the kernel's memory left behind."""
import subprocess, sys, tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
INC = [f'-I{d}' for d in ('net', 'kernel', 'drivers', 'gpu', 'fs', 'gui', 'shell', 'crypto', 'usb')]
with tempfile.TemporaryDirectory() as d:
    exe = Path(d) / 't'
    subprocess.run(['gcc', '-O1', '-g', '-Wall', '-pthread', '-fsanitize=address,undefined', '-DBANANA_USER_WORKER', '-fno-builtin', *INC,
                    'tools/tests/fetchdev.c', 'net/fetchdev.c', '-o', str(exe)], cwd=ROOT, check=True)
    bad = 0
    for args in (['12', '40'], ['30', '15'], ['8', '60', 'restart']):
        r = subprocess.run([str(exe), *args], capture_output=True, text=True, timeout=300)
        print(' '.join(args) + ':', (r.stdout + r.stderr[-3000:]).strip() or r.returncode)
        bad += r.returncode != 0
sys.exit(1 if bad else 0)

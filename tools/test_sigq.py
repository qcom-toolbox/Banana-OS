#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""What comes with a signal, and the programs' timers, on Linux: kernel/sigq.c
(tools/tests/sigq.c)."""
import argparse, os, shlex, subprocess
from pathlib import Path
root = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser(description=__doc__)
ap.add_argument('--sanitize', action='store_true')
a = ap.parse_args()
out = root / 'build/test/sigq'; out.mkdir(parents=True, exist_ok=True)
cc = shlex.split(os.environ.get('CC', 'cc'))
flags = ['-std=gnu11', '-O1', '-g', '-Wall', '-Wextra', '-Werror', '-Ikernel', '-Idrivers']
if a.sanitize: flags += ['-fsanitize=address,undefined', '-fno-sanitize-recover=all']
subprocess.run([*cc, *flags, 'tools/tests/sigq.c', '-o', str(out / 'test')], cwd=root, check=True)
subprocess.run([str(out / 'test')], cwd=root, check=True, timeout=120)

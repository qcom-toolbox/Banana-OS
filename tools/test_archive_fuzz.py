#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Archives that lie: the kernel's readers of .zip files, packages and themes
(kernel/zip.c, kernel/bpk.c, gui/theme.c) on spoiled ones
(tools/tests/archive_fuzz.c), on this PC, with AddressSanitizer and UBSan.

usage: tools/test_archive_fuzz.py [--seed N] [--runs N] [--rounds N]"""
import argparse, os, shlex, subprocess, sys
from pathlib import Path

root = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
ap.add_argument('--seed', type=int, default=1)
ap.add_argument('--runs', type=int, default=2)
ap.add_argument('--rounds', type=int, default=10000)
a = ap.parse_args()
out = root / 'build/test/archive_fuzz'; out.mkdir(parents=True, exist_ok=True)
exe = out / 'archive_fuzz'
subprocess.run([*shlex.split(os.environ.get('CC', 'cc')), '-std=gnu11', '-O1', '-g', '-Wall', '-Wextra', '-Wno-unused-function', '-Wno-format-truncation', '-Wno-stringop-truncation', '-include', 'web/test/shim/types.h', '-Ikernel', '-Idrivers', '-Igpu', '-Ifs', '-Igui',
                '-fsanitize=address,undefined', '-fno-sanitize-recover=all', '-fno-omit-frame-pointer', 'tools/tests/archive_fuzz.c', 'kernel/deflate.c', '-lm', '-o', str(exe)], cwd=root, check=True)
jobs = [subprocess.Popen([str(exe), str(s), str(a.rounds)]) for s in range(a.seed, a.seed + a.runs)]
bad = [j.args for j in jobs if j.wait()]
for b in bad: print('FAILED; again:', ' '.join(b))
sys.exit(1 if bad else 0)

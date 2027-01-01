#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Message queues, System V's messages, semaphores and shared memory on Linux:
kernel/ipc.c (tools/tests/ipc.c), against this computer's own."""
import argparse, os, shlex, subprocess
from pathlib import Path
root = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser(description=__doc__)
ap.add_argument('--sanitize', action='store_true')
a = ap.parse_args()
out = root / 'build/test/ipc'; out.mkdir(parents=True, exist_ok=True)
cc = shlex.split(os.environ.get('CC', 'cc'))
flags = ['-std=gnu11', '-O1', '-g', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function', '-Ikernel', '-Ifs', '-Idrivers']
if a.sanitize: flags += ['-fsanitize=address,undefined', '-fno-sanitize-recover=all']
subprocess.run([*cc, *flags, 'tools/tests/ipc.c', '-lrt', '-o', str(out / 'test')], cwd=root, check=True)
subprocess.run([str(out / 'test')], cwd=root, check=True, timeout=120)

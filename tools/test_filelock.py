#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""kernel/filelock.c (flock and fcntl locks) on the build computer, against
this computer's own answers: tools/tests/filelock.c."""
import shlex, os, subprocess
from pathlib import Path
root = Path(__file__).resolve().parents[1]
out = root / 'build/test/filelock'; out.mkdir(parents=True, exist_ok=True)
subprocess.run([*shlex.split(os.environ.get('CC', 'cc')), '-std=gnu11', '-O1', '-g', '-Wall', '-Wextra', '-Werror', '-Ikernel',
                '-fsanitize=address,undefined', '-fno-sanitize-recover=all', 'tools/tests/filelock.c', '-o', str(out / 'test')], cwd=root, check=True)
subprocess.run([str(out / 'test')], check=True)

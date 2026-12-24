#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""drivers/audiomix.c (the sound of several programs at once) on the build
computer: tools/tests/audiomix.c."""
import shlex, os, subprocess
from pathlib import Path
root = Path(__file__).resolve().parents[1]
out = root / 'build/test/audiomix'; out.mkdir(parents=True, exist_ok=True)
subprocess.run([*shlex.split(os.environ.get('CC', 'cc')), '-std=gnu11', '-O1', '-g', '-Wall', '-Wextra', '-Werror', '-Ikernel', '-pthread',
                '-fsanitize=address,undefined', '-fno-sanitize-recover=all', 'tools/tests/audiomix.c', '-o', str(out / 'test')], cwd=root, check=True)
subprocess.run([str(out / 'test')], check=True)

#!/usr/bin/env python3
"""The picture on the screen with two video pages: frames shown whole and in part (kernel/fb.c)."""
import os, shlex, subprocess
from pathlib import Path
root = Path(__file__).resolve().parents[1]
out = root / 'build/test/fb_pages'
out.mkdir(parents=True, exist_ok=True)
flags = ['-std=gnu11', '-O1', '-g', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined', '-fno-pie', '-no-pie',
         '-Ikernel', '-Idrivers', '-Igpu', '-Ifs', '-include', 'web/test/shim/types.h']
subprocess.run([*shlex.split(os.environ.get('CC', 'cc')), *flags, 'tools/tests/fb_pages.c', 'kernel/fb.c', 'gpu/gpu_surface.c',
                '-o', str(out / 'test')], cwd=root, check=True)
subprocess.run([str(out / 'test')], cwd=root, check=True)

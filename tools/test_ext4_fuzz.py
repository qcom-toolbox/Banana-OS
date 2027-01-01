#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""A damaged system disk, on Linux: fs/ext4.c with the sanitizers, on good
filesystems with some bytes changed (tools/ext4test/fuzz.c): one made by the
driver itself, one by mke2fs. --rounds N: for each of the two."""
import argparse, os, shlex, shutil, subprocess, sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
root = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
ap.add_argument('--rounds', type=int, default=2000)
ap.add_argument('--seed', type=int, default=1)
a = ap.parse_args()
out = root / 'build/test/ext4_fuzz'; out.mkdir(parents=True, exist_ok=True)
exe, img = out / 'fuzz', out / 'mke2fs.img'
subprocess.run([*shlex.split(os.environ.get('CC', 'cc')), '-std=gnu11', '-O1', '-g', '-Wall', '-Wextra', '-Wno-unused-function',
                '-Itools/ext4test/stub', '-Ifs', '-fsanitize=address,undefined', '-fno-sanitize-recover=all', '-fno-omit-frame-pointer',
                'tools/ext4test/fuzz.c', '-o', str(exe)], cwd=root, check=True)
img.unlink(missing_ok=True)
with open(img, 'wb') as f: f.truncate(48 << 20)
subprocess.run([shutil.which('mke2fs') or '/sbin/mke2fs', '-q', '-F', '-t', 'ext4', '-b', '4096', '-I', '256', '-N', '2048', '-O',
                'none,extent,flex_bg,filetype,sparse_super,large_file,dir_nlink,extra_isize,uninit_bg,has_journal', str(img)], check=True)
env = dict(os.environ, ASAN_OPTIONS='detect_leaks=0:handle_abort=1:malloc_context_size=12', UBSAN_OPTIONS='print_stacktrace=1')
def go(extra): return subprocess.run([str(exe), str(a.seed), str(a.rounds), *extra], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors='replace', env=env)
bad = 0
with ThreadPoolExecutor(2) as pool:
    for r in pool.map(go, ([], [str(img)])):
        bad += r.returncode != 0
        print(r.stdout[:6000] + '\n...\n' + r.stdout[-1500:] if r.returncode and len(r.stdout) > 7500 else r.stdout if r.returncode else r.stdout.strip().split('\n')[-1])
print('ext4_fuzz:', 'FAILED' if bad else 'both filesystems held')
sys.exit(1 if bad else 0)

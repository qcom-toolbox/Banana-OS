#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""USB sticks that lie, on Linux: fs/volume.c, fat32.c, exfat.c and fs.c with the
sanitizers, on images with some bytes changed (tools/tests/volume_fuzz.c).
Needs dosfstools, exfatprogs, mtools. --rounds N: for each of the images."""
import argparse, os, shlex, shutil, struct, subprocess, sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
root = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
ap.add_argument('--rounds', type=int, default=1500)
ap.add_argument('--seed', type=int, default=1)
ap.add_argument('--only', default='', help='fat12,fat16,fat32,exfat,mbr,gpt; with sectors of 4096 bytes: fat16-4k,exfat-4k,gpt-4k')
a = ap.parse_args()
out = root / 'build/test/volume_fuzz'; out.mkdir(parents=True, exist_ok=True)
cc = shlex.split(os.environ.get('CC', 'cc'))
flags = ['-std=gnu11', '-O1', '-g', '-Wall', '-Wextra', '-Wno-unused-function', '-Wno-missing-field-initializers', '-ffunction-sections', '-fdata-sections', '-Ikernel', '-Idrivers', '-Igpu', '-Ifs', '-Igui', '-Iweb', '-Inet',
         '-include', 'web/test/shim/types.h', '-fsanitize=address,undefined', '-fno-sanitize-recover=all', '-fno-omit-frame-pointer', '-fno-pie', '-no-pie']
rtc = (root / 'drivers/rtc.c').read_text()
(out / 'rtc_time.inc').write_text(rtc[rtc.index('static int32_t days_from_civil'):rtc.index("/* ── the system's time")])
objs = []
for src, extra in (('kernel/kstring.c', ['-Dmemcpy=kernel_memcpy', '-Dmemmove=kernel_memmove', '-Dmemset=kernel_memset', '-Dmemcmp=kernel_memcmp']),
                   ('fs/fat32.c', []), ('fs/exfat.c', []), ('fs/volume.c', [])):
    o = out / (Path(src).stem + '.o')
    subprocess.run([*cc, *flags, *extra, '-c', src, '-o', str(o)], cwd=root, check=True)
    objs.append(str(o))
exe = out / 'volume_fuzz'
subprocess.run([*cc, *flags, '-I', str(out), 'tools/tests/volume_fuzz.c', *objs, '-Wl,--gc-sections', '-o', str(exe)], cwd=root, check=True)


def run(*c, **k): subprocess.run([shutil.which(c[0]) or '/sbin/' + c[0], *map(str, c[1:])], check=True, stdout=subprocess.DEVNULL, **k)


# the good images: folders in folders, long names, files of a few clusters, one in pieces
tree = out / 'tree'; shutil.rmtree(tree, ignore_errors=True)
(tree / 'dir/sub/deeper').mkdir(parents=True)
for name, size in (('big.bin', 90000), ('SHORT.TXT', 20), ('dir/one', 5000), ('dir/sub/two', 513), ('dir/sub/deeper/three.txt', 4096), ('empty', 0), ('a long name with spaces and \u00e9\u00e8 in it.document', 700)):
    (tree / name).write_bytes(bytes(i * 7 & 255 for i in range(size)))
for i in range(40): (tree / f'dir/file number {i}.txt').write_text(str(i) * 50)
images = {}
env = dict(os.environ, MTOOLS_SKIP_CHECK='1', LC_ALL='C.UTF-8')
def fat(name, mb, bits, spc, bps=512):
    p = out / f'{name}.img'
    p.unlink(missing_ok=True)
    with open(p, 'wb') as f: f.truncate(mb << 20)
    run('mkfs.vfat', '-F', bits, '-S', bps, '-s', spc, '-n', 'STICK', p, stderr=subprocess.DEVNULL)
    run('mcopy', '-s', '-i', p, *sorted(tree.iterdir()), '::', env=env)
    images[name] = p
    return p
fat('fat12', 2, 12, 1)
fat('fat16', 9, 16, 1)
fat('fat32', 36, 32, 1)
fat('fat16-4k', 20, 16, 1, 4096)
for name, more in (('exfat', []), ('exfat-4k', ['-s', 4096])):
    p = out / f'{name}.img'; p.unlink(missing_ok=True)
    with open(p, 'wb') as f: f.truncate(8 << 20)
    try: run('mkfs.exfat', '-L', 'STICK', '-c', '4K', *more, p, stderr=subprocess.DEVNULL)
    except subprocess.CalledProcessError:
        if not more: raise
        print('(this mkfs.exfat knows sectors of 512 bytes only)'); continue
    subprocess.run([str(exe), str(p), 'fill'], check=True, env=env)
    if shutil.which('fsck.exfat') or os.path.exists('/sbin/fsck.exfat'): run('fsck.exfat', '-n', p)
    images[name] = p
part = images['fat16'].read_bytes()
mbr = bytearray(512 * 63) ; mbr[510:512] = b'\x55\xAA'
mbr[446:462] = struct.pack('<B3sB3sII', 0, b'\0' * 3, 0x0E, b'\0' * 3, 63, len(part) // 512)
images['mbr'] = out / 'mbr.img'; images['mbr'].write_bytes(mbr + part)
gpt = bytearray(512 * 64); gpt[510:512] = b'\x55\xAA'
gpt[446:462] = struct.pack('<B3sB3sII', 0, b'\0' * 3, 0xEE, b'\0' * 3, 1, 0xFFFFFFFF)
last = 64 + len(part) // 512
gpt[512:512 + 92] = struct.pack('<8sIIIIQQQQ16sQIII', b'EFI PART', 0x10000, 92, 0, 0, 1, last, 64, last - 1, b'\1' * 16, 2, 128, 128, 0)
gpt[1024:1024 + 128] = struct.pack('<16s16sQQQ72s', bytes.fromhex('a2a0d0ebe5b9334487c068b6b72699c7'), b'\2' * 16, 64, last - 1, 0, 'Basic data'.encode('utf-16le'))
images['gpt'] = out / 'gpt.img'; images['gpt'].write_bytes(gpt + part + bytes(512))
part = images['fat16-4k'].read_bytes()                  # the same on a drive of 4096-byte sectors: everything counts in them
gpt = bytearray(4096 * 16); gpt[510:512] = b'\x55\xAA'
gpt[446:462] = struct.pack('<B3sB3sII', 0, b'\0' * 3, 0xEE, b'\0' * 3, 1, 0xFFFFFFFF)
last = 16 + len(part) // 4096
gpt[4096:4096 + 92] = struct.pack('<8sIIIIQQQQ16sQIII', b'EFI PART', 0x10000, 92, 0, 0, 1, last, 16, last - 1, b'\1' * 16, 2, 128, 128, 0)
gpt[8192:8192 + 128] = struct.pack('<16s16sQQQ72s', bytes.fromhex('a2a0d0ebe5b9334487c068b6b72699c7'), b'\2' * 16, 16, last - 1, 0, 'Basic data'.encode('utf-16le'))
images['gpt-4k'] = out / 'gpt-4k.img'; images['gpt-4k'].write_bytes(gpt + part + bytes(4096))

names = [n for n in images if not a.only or n in a.only.split(',')]
renv = dict(os.environ, ASAN_OPTIONS='detect_leaks=0:abort_on_error=0:handle_abort=1:malloc_context_size=12', UBSAN_OPTIONS='print_stacktrace=1')
def go(n): return n, subprocess.run([str(exe), str(images[n]), str(a.seed), str(a.rounds)], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors='replace', env=renv)
bad = 0
with ThreadPoolExecutor(os.cpu_count()) as pool:
    for n, r in pool.map(go, names):
        bad += r.returncode != 0
        (out / f'{n}.log').write_text(r.stdout)
        if not r.returncode: print(r.stdout.split('\n')[0].replace(str(out) + '/', ''))
        print(r.stdout if r.returncode and len(r.stdout) < 9000 else r.stdout[:6000] + '\n...\n' + r.stdout[-1500:] if r.returncode else r.stdout.strip().split('\n')[-1].replace(str(out) + '/', ''))
print('volume_fuzz:', 'FAILED' if bad else 'all images held')
sys.exit(1 if bad else 0)

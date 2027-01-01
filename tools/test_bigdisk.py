#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Drives of more than 2 TiB and drives with sectors of 1024 to 4096 bytes, on
Linux: partition tables, FAT32 and exFAT written by fs/diskpart.c on files with
holes, read back by Banana OS's drivers, and looked at by Linux's tools - and
the other way round (tools/tests/bigdisk.c). Needs fdisk, dosfstools,
exfatprogs, mtools; a few hundred MB for a moment."""
import json, os, shlex, shutil, subprocess, sys
from pathlib import Path
root = Path(__file__).resolve().parents[1]
out = root / 'build/test/bigdisk'; out.mkdir(parents=True, exist_ok=True)
cc = shlex.split(os.environ.get('CC', 'cc'))
flags = ['-std=gnu11', '-D_GNU_SOURCE', '-O1', '-g', '-Wall', '-Wextra', '-Wno-unused-function', '-Wno-missing-field-initializers', '-ffunction-sections', '-fdata-sections', '-Ikernel', '-Idrivers', '-Igpu', '-Ifs', '-Igui', '-Iweb', '-Inet',
         '-include', 'web/test/shim/types.h', '-fsanitize=address,undefined', '-fno-sanitize-recover=all', '-fno-omit-frame-pointer', '-fno-pie', '-no-pie']
rtc = (root / 'drivers/rtc.c').read_text()
(out / 'rtc_time.inc').write_text(rtc[rtc.index('static int32_t days_from_civil'):rtc.index("/* ── the system's time")])
objs = []
for src, extra in (('kernel/kstring.c', ['-Dmemcpy=kernel_memcpy', '-Dmemmove=kernel_memmove', '-Dmemset=kernel_memset', '-Dmemcmp=kernel_memcmp']), ('CRC', []),
                   ('fs/fat32.c', []), ('fs/exfat.c', []), ('fs/volume.c', []), ('fs/blockdev.c', []), ('fs/diskpart.c', [])):
    if src == 'CRC': src = next(str(p.relative_to(root)) for d in ('kernel', 'crypto', 'fs', 'media') for p in sorted((root / d).glob('*.c')) if 'uint32_t crc32_update(' in p.read_text())
    o = out / (Path(src).stem + '.o')
    subprocess.run([*cc, *flags, *extra, '-c', src, '-o', str(o)], cwd=root, check=True)
    objs.append(str(o))
exe = out / 'bigdisk'
subprocess.run([*cc, *flags, '-I', str(out), 'tools/tests/bigdisk.c', *objs, '-Wl,--gc-sections', '-o', str(exe)], cwd=root, check=True)
os.environ['PATH'] += ':/usr/sbin:/sbin'
fails = 0
def report(name, ok, note=''):
    global fails
    fails += not ok
    print(('  ok    ' if ok else '  FAIL  ') + name + (f' - {note}' if note else ''), flush=True)
def our(img, native, *c):
    r = subprocess.run([str(exe), str(img), str(native), *map(str, c)], capture_output=True, text=True, timeout=300)
    return r.returncode, (r.stdout + r.stderr[-1500:]).strip()
def tool(*c):
    r = subprocess.run([shutil.which(c[0]) or c[0], *map(str, c[1:])], capture_output=True, text=True, env=dict(os.environ, LC_ALL='C.UTF-8', MTOOLS_SKIP_CHECK='1'))
    return r.returncode, (r.stdout + r.stderr).strip()
def blank(name, size):
    p = out / f'{name}.img'; p.unlink(missing_ok=True)
    with open(p, 'wb') as f: f.truncate(size)
    return p
def copy(src, at, dst, to, size):
    """the parts of src with something in them"""
    with open(src, 'rb') as f, open(dst, 'r+b') as g:
        o = at
        while o < at + size:
            try: o = os.lseek(f.fileno(), o, os.SEEK_DATA)
            except OSError: break
            e = min(os.lseek(f.fileno(), o, os.SEEK_HOLE), at + size)
            while o < e:
                b = os.pread(f.fileno(), min(1 << 20, e - o), o)
                os.pwrite(g.fileno(), b, to + o - at); o += len(b)
def piece(img, at, size):
    p = blank('piece', size); copy(img, at, p, 0, size); return p

T, G = 1 << 40, 1 << 30
for native in (1024, 2048, 4096):
    p = blank('pieces', 64 << 20)
    r = [our(p, native, 'pieces', s) for s in range(3)]
    report(f'sectors of {native} bytes: pieces of them read and written', all(x == (0, 'same') for x in r), '' if r[0][0] == 0 else r[0][1])
p = blank('odd', 64 << 20)
report('sectors of 520 bytes are refused', our(p, 520, 'list')[0] == 1)

# ours, looked at by Linux
CASES = [(512, 3 * T, 'gpt', [(2600 * 1024, 'exfat'), (200 * 1024, 'fat32'), (0, 'exfat')]), (4096, 3 * T, 'gpt', [(2100 * 1024, 'exfat'), (600 * 1024, 'fat32'), (0, 'exfat')]),
         (4096, 9 * T, 'mbr', [(300, 'fat32'), (8 * 1024 * 1024, 'exfat')]), (512, 600 * G, 'mbr', [(40, 'fat32'), (0, 'exfat')]), (2048, 5 * G, 'gpt', [(0, 'fat32')]), (4096, 5 * G, 'gpt', [(20, 'exfat'), (0, 'fat32')])]
for native, size, scheme, parts in CASES:
    what = f'{size / T:.1f} TiB' if size >= T else f'{size // G} GiB'
    print(f'{what}, sectors of {native} bytes, {scheme.upper()}')
    img = blank('drive', size)
    r = our(img, native, 'init', scheme)
    report('a new table', r[0] == 0, r[1])
    for i, (mib, fs) in enumerate(parts, 1):
        r = our(img, native, 'create', mib, fs, f'VOL{i}')
        report(f'partition {i}: {fs}', r[0] == 0 and r[1].startswith(f'p{i} '), r[1])
    r = tool('sfdisk', '--sector-size', native, '--json', img)
    try: t = json.loads(r[1][r[1].index('{'):])['partitiontable']['partitions'] if r[0] == 0 else []
    except (ValueError, KeyError) as e: t = []
    v = tool('sfdisk', '--sector-size', native, '--verify', img)
    report('sfdisk reads the table and finds nothing wrong', len(t) == len(parts) and v[0] == 0 and 'No errors detected' in v[1], '' if len(t) == len(parts) and 'No errors detected' in v[1] else (r[1] + v[1])[-400:])
    for i, (mib, fs) in enumerate(parts, 1):
        if i > len(t): break
        r = our(img, native, 'fill', i)
        report(f'partition {i}: files written', r[0] == 0, '; '.join(r[1].splitlines()[-4:]))
        r = our(img, native, 'check', i)
        report('... and read again after it was unmounted', r[0] == 0, '' if r[0] == 0 else r[1])
        at, n = t[i - 1]['start'] * native, t[i - 1]['size'] * native
        q = piece(img, at, n)
        r = tool('fsck.fat', '-n', q) if fs == 'fat32' else tool('fsck.exfat', '-n', q)
        report('... and fsck finds nothing wrong', r[0] == 0, '' if r[0] == 0 else r[1][-500:])
        q.unlink()
    far = sum(1 for x in t if x['start'] * native >= 2 * T)
    if size > 2 * T and scheme == 'gpt': report('a partition of it starts past 2 TiB', far > 0)
    r = our(img, native, 'format', 1, 'exfat', 'AGAIN')
    report('partition 1 formatted again', r[0] == 0, r[1])
    r = [our(img, native, 'check', i) for i in range(2, len(parts) + 1)]
    report('... the others are as they were', all(x[0] == 0 for x in r), '; '.join(x[1] for x in r if x[0]))
    img.unlink()

# one volume: files past 2 TiB in it
img = blank('drive', 3 * T)
our(img, 512, 'init', 'gpt'); r = our(img, 512, 'create', 0, 'exfat', 'ONE')
with open(img, 'r+b') as f:                           # everything before 2.2 TiB taken, as its bitmap says
    f.seek(1 << 20); b = f.read(512)
    heap, spc = int.from_bytes(b[88:92], 'little'), 1 << b[109]
    taken = int(2.2 * T) // (spc * 512) // 8
    f.seek((1 << 20) + heap * 512); old = f.read(1); f.seek(-1, 1); f.write(b'\xFF' * taken)
r = our(img, 512, 'fill', 1); s = our(img, 512, 'check', 1)
with open(img, 'rb') as f: far = os.lseek(f.fileno(), int(2.2 * T), os.SEEK_DATA)
report('files past 2 TiB of one volume', r[0] == 0 and s[0] == 0 and far < 2.3 * T, '; '.join((r[1] + ' ' + s[1]).splitlines()))
img.unlink()

# Linux's, read and written by ours
tree = out / 'tree'; shutil.rmtree(tree, ignore_errors=True); tree.mkdir()
for native, size in ((4096, 400 << 20), (2048, 300 << 20), (1024, 200 << 20), (512, 100 << 20)):
    q = blank('linux', size)
    r = tool('mkfs.vfat', '-F', 32, '-S', native, '-n', 'LINUX', q)
    s = our(q, 512, 'list'); w = our(q, 512, 'fill', 0); c = our(q, 512, 'check', 0); f = tool('fsck.fat', '-n', q)
    report(f"mkfs.fat's volume with sectors of {native} bytes", r[0] == 0 and 'FAT32' in s[1] and w[0] == 0 and c[0] == 0 and f[0] == 0, '' if f[0] == 0 and c[0] == 0 else ' | '.join(x[1][-300:] for x in (r, s, w, c, f)))
    r = tool('mkfs.exfat', '-L', 'LINUX', '-s', native, q)
    if r[0]: print(f'  skip  mkfs.exfat has no sectors of {native} bytes: {r[1][:80]}'); continue
    s = our(q, 512, 'list'); w = our(q, 512, 'fill', 0); c = our(q, 512, 'check', 0); f = tool('fsck.exfat', '-n', q)
    report(f"mkfs.exfat's volume with sectors of {native} bytes", 'exFAT' in s[1] and w[0] == 0 and c[0] == 0 and f[0] == 0, '' if f[0] == 0 and c[0] == 0 else ' | '.join(x[1][-300:] for x in (s, w, c, f)))
for p in out.glob('*.img'): p.unlink()
print(f'bigdisk: {fails} failed' if fails else 'bigdisk: all right')
sys.exit(bool(fails))

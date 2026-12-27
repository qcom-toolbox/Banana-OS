#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The package installer (apps/repod/inst.c) tested on this computer: what an
install, an upgrade and a removal leave, damaged packages, no room, and a
power cut at every step of them; its inflate (inflate.c) against zlib's."""
import argparse, io, os, random, re, shutil, struct, subprocess, sys, zipfile, zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / 'build/test/inst'
a = argparse.ArgumentParser(description=__doc__)
a.add_argument('--keep', action='store_true')
a = a.parse_args()
shutil.rmtree(OUT, ignore_errors=True)
OUT.mkdir(parents=True)
EXE, SYS = OUT / 'inst', OUT / 'root'
subprocess.run(['cc', '-std=gnu11', '-O1', '-g', '-Wall', '-Wextra', '-Werror', '-Wno-format-truncation', '-D_GNU_SOURCE', '-DINST_TEST', '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
                '-include', 'web/test/shim/types.h', '-Ikernel', '-Ifs', '-Iapps/repod', '-Isdk/include', 'tools/tests/inst.c', 'apps/repod/inst.c', 'apps/repod/files.c', 'apps/repod/inflate.c',
                'kernel/bpk.c', 'kernel/crc32c.c', 'kernel/deflate.c', '-o', str(EXE)], cwd=ROOT, check=True)
bad = 0


def check(what, ok, more=''):
    global bad
    if not ok:
        bad += 1
        print(f'FAIL {what}' + (f'\n     {str(more)[:1500]}' if more != '' else ''), flush=True)
    else:
        print(f'ok   {what}')


def crc32c(d, tab=[]):
    if not tab:
        for i in range(256):
            for _ in range(8): i = i >> 1 ^ (0x82F63B78 if i & 1 else 0)
            tab.append(i)
    c = 0xFFFFFFFF
    for b in d: c = tab[(c ^ b) & 255] ^ c >> 8
    return c ^ 0xFFFFFFFF


def bpk(name, files, version='1.0', kind='console', title=None, **mf):
    text = ''.join(f'{k}={v}\n' for k, v in {'name': name, 'title': title or name.capitalize(), 'version': version, 'type': kind, **mf}.items())
    files = {'manifest': text.encode(), **files}
    pos, table, body = 8 + 64 * len(files), b'', b''
    for n, d in files.items():
        table += struct.pack('<56sII', n.encode(), pos + len(body), len(d))
        body += d
    p = OUT / f'{name}-{version}.bpk'
    p.write_bytes(b'BPK1' + struct.pack('<I', len(files)) + table + body)
    return p


def zipped(files, how=zipfile.ZIP_DEFLATED):
    b = io.BytesIO()
    with zipfile.ZipFile(b, 'w', how) as z:
        for n, d in files.items():
            i = zipfile.ZipInfo(n, (2020, 5, 6, 7, 8, 10))
            i.compress_type = how if not n.endswith('/') else 0
            z.writestr(i, d)
    return b.getvalue()


def run(*args, **env):
    r = subprocess.run([EXE, *map(str, args)], capture_output=True, env={**os.environ, **env})
    if b'Sanitizer' in r.stderr or b'runtime error' in r.stderr or r.returncode not in (0, 1, 42): raise SystemExit(f'{args}: {r.returncode}\n{r.stderr.decode()}')
    return r.returncode, r.stdout.decode()


def tree():
    """what is there: files with their contents and x bit, links with where they go"""
    t = {}
    for d, ds, fs in os.walk(SYS):
        for n in ds + fs:
            p = Path(d) / n
            k = '/' + str(p.relative_to(SYS))
            t[k] = '->' + os.readlink(p) if p.is_symlink() else 'dir' if p.is_dir() else (p.read_bytes(), oct(p.stat().st_mode & 0o777))
    return t


def fresh(state=None):
    shutil.rmtree(SYS, ignore_errors=True)
    if state: shutil.copytree(state, SYS, symlinks=True)
    else: (SYS / 'bin').mkdir(parents=True)


def listed(name):
    """/apps/NAME/.files says what is there"""
    for l in (SYS / 'apps' / name / '.files').read_text().splitlines():
        crc, size, path = l.split(' ', 2)
        d = (SYS / path[1:] if path[0] == '/' else SYS / 'apps' / name / path).read_bytes()
        if int(size) != len(d) or int(crc, 16) != crc32c(d): return False
    return True


# ── inflate ──
rnd = random.Random(5)
def words(n): return b' '.join(rnd.choice([b'the', b'kernel', b'package', b'of', b'0x%x' % rnd.randrange(99), b'\n']) for _ in range(n))
samples = [b'', b'a', b'a' * 70000, bytes(range(256)) * 300, rnd.randbytes(200000), words(60000), words(30) + rnd.randbytes(9) * 9000 + words(9000)]
wrong = []
for i, s in enumerate(samples):
    for lvl in (0, 1, 6, 9):
        for st in (zlib.Z_DEFAULT_STRATEGY, zlib.Z_FIXED, zlib.Z_HUFFMAN_ONLY, zlib.Z_RLE):
            c = zlib.compressobj(lvl, zlib.DEFLATED, -15, 9, st)
            d = c.compress(s[:len(s) // 2]) + c.flush(zlib.Z_FULL_FLUSH) + c.compress(s[len(s) // 2:]) + c.flush()
            r = subprocess.run([EXE, '-', 'inflate'], input=d, capture_output=True)
            if r.returncode or r.stdout != s: wrong.append((i, lvl, st))
check('inflate gives back what zlib made', not wrong, wrong)
c = zlib.compressobj(9, zlib.DEFLATED, -15)
d = c.compress(words(4000)) + c.flush()
odd = []
for i in range(300):
    b = bytearray(d)
    if i % 3 == 0: b = b[:rnd.randrange(len(b))]
    else:
        for _ in range(rnd.randrange(1, 4)): b[rnd.randrange(len(b) if i % 3 == 1 else 200)] ^= 1 << rnd.randrange(8)
    r = subprocess.run([EXE, '-', 'inflate'], input=bytes(b), capture_output=True)
    if r.returncode not in (0, 1): odd.append((i, r.stderr[-300:]))
    try:
        z = zlib.decompressobj(-15)
        want = z.decompress(bytes(b))
        if not z.eof: want = None
    except zlib.error: want = None
    if (r.returncode == 0) != (want is not None) or (want is not None and r.stdout != want): odd.append(i)
check('... and says the same as zlib of damaged data', not odd, odd)

# ── an install ──
ELF, SO = b'\x7fELF' + bytes(12) + b'\x03\0' + b'prog' * 90000, b'\x7fELF' + bytes(12) + b'\x03\0' + b'lib'
one = bpk('demo', {'app-x86_64': ELF, 'other': ELF[:900], 'data/a/b.txt': b'text\n', 'COPYING': b'free', 'libdemo.so.1': SO, 'readme': b'x' * 700000}, bin='demo, d2,other,../x', lib='libdemo.so.1,libnone.so')
fresh()
(SYS / 'bin/d2').symlink_to('/apps/else/app-x86_64')
rc, out = run(SYS, 'install', one)
t = tree()
check('installed', rc == 1 and 'no such file' in out, out)            # (the path is the system's)
def give(p): shutil.copy(p, SYS / p.name); return '/' + p.name
def install(p, **env):
    rc, out = run(SYS, 'install', give(p), **env)
    (SYS / p.name).unlink()
    return rc, out
rc, out = install(one)
t = tree()
check('an app installed', rc == 0 and 'installed Demo 1.0 (console app) - type its name to run it' in out, out)
check('... its files', t['/apps/demo/data/a/b.txt'] == (b'text\n', '0o644') and t['/apps/demo/app-x86_64'] == (ELF, '0o755') and t['/apps/demo/other'][1] == '0o755' and len(t['/apps/demo/readme'][0]) == 700000)
check('... its commands and libraries', {k: v for k, v in t.items() if k.startswith(('/bin/', '/lib/'))} ==
      {'/bin/demo': '->/apps/demo/app-x86_64', '/bin/d2': '->/apps/demo/app-x86_64', '/bin/other': '->/apps/demo/other', '/lib/libdemo.so.1': '->/apps/demo/libdemo.so.1'}, sorted(t))
check('... its licence, its list', t['/usr/share/licenses/demo/COPYING'] == '->/apps/demo/COPYING' and listed('demo'))
check('... and nothing else', not [k for k in t if '.new' in k or '.old' in k or '.gone' in k], sorted(t))

two = bpk('demo', {'app-x86_64': ELF[:-4], 'NOTICE.txt': b'n'}, '1.1', bin='demo')
rc, out = install(two)
t2 = tree()
check('an upgrade', rc == 0 and 'upgraded Demo 1.1' in out and set(t2) == {'/bin', '/bin/demo', '/lib', '/usr', '/usr/share', '/usr/share/licenses', '/usr/share/licenses/demo',
      '/usr/share/licenses/demo/NOTICE.txt', '/apps', '/apps/demo', '/apps/demo/.files', '/apps/demo/manifest', '/apps/demo/app-x86_64', '/apps/demo/NOTICE.txt'}, (out, sorted(t2)))
(SYS / 'bin/demo').unlink()
(SYS / 'bin/demo').symlink_to('/apps/else/app-x86_64')
rc, out = run(SYS, 'remove', 'demo')
check('removed: not a link that is another\'s now', rc == 0 and 'removed Demo' in out and set(tree()) == {'/bin', '/bin/demo', '/lib', '/usr', '/usr/share', '/usr/share/licenses', '/apps'}, (out, sorted(tree())))
rc, out = run(SYS, 'remove', 'demo')
check('... twice', rc == 1 and 'demo is not installed' in out, out)
for n in ('../bin', 'bash', ''):
    rc, out = run(SYS, 'remove', n)
    check(f'remove {n!r}', rc == 1 and ('integrated' in out if n == 'bash' else 'not installed' in out), out)

# a command by its own name: only when there is none
fresh()
(SYS / 'bin/plain').write_bytes(b'mine')
plain = bpk('plain', {'app-x86_64': ELF})
install(plain)
check('no bin=: /bin has that name already', tree()['/bin/plain'][0] == b'mine')
(SYS / 'bin/plain').unlink()
install(plain)
check('... and when it has not', tree()['/bin/plain'] == '->/apps/plain/app-x86_64')
rc, out = install(bpk('win', {'app-x86_64': ELF}, kind='gui'))
check('a desktop app', 'open it from Apps on the desktop' in out and not (SYS / 'bin/win').is_symlink(), out)
rc, out = install(bpk('drv', {'driver-x86_64': b'd'}, kind='driver'))
check('a driver', 'driver drv\n' in out and 'installed driver Drv 1.0 - loaded (see: drivers)' in out, out)
rc, out = install(bpk('baddrv', {'driver-x86_64': b'd'}, kind='driver'))
check('... that does not load', rc == 0 and 'installed driver Baddrv 1.0 - it does not start' in out, out)

# ── unpack= ──
inside = {'a.txt': b'hello', 'lib/': b'', 'lib/big.bin': words(200000), 'lib/deep/er/x': rnd.randbytes(70000), 'LICENSES/gpl': b'gpl', './odd//name': b'odd', 'empty': b''}
flat = {k.replace('./', '').replace('//', '/'): v for k, v in inside.items() if not k.endswith('/')}
for how in (zipfile.ZIP_DEFLATED, zipfile.ZIP_STORED):
    fresh()
    (SYS / 'usr/tree').mkdir(parents=True)
    (SYS / 'usr/tree/stale').write_bytes(b'old')
    rc, out = install(bpk('tree', {'app-x86_64': ELF, 'files.zip': zipped(inside, how), 'last': b'z'}, unpack='files.zip:/usr/tree/'), **({'RAM': '1'} if how else {}))
    t = tree()
    check('a ZIP unpacked', rc == 0 and f'{len(flat)} files in /usr/tree' in out and {k[10:]: v[0] for k, v in t.items() if k.startswith('/usr/tree/') and v != 'dir'} == flat, out)
    check('... in its list, the ZIP itself gone', listed('tree') and '/usr/tree/lib/big.bin' in (SYS / 'apps/tree/.files').read_text() and '/apps/tree/files.zip' not in t and '/apps/tree/last' in t)
    check('... its licences and dates', t['/usr/share/licenses/tree/LICENSES'] == '->/usr/tree/LICENSES' and int((SYS / 'usr/tree/a.txt').stat().st_mtime) == 1588748890)
rc, out = run(SYS, 'remove', 'tree')
check('... and removed with it', rc == 0 and not [k for k in tree() if 'tree' in k], sorted(tree()))

# ── what is refused, and leaves the version there is ──
fresh()
install(one)
shutil.copytree(SYS, OUT / 'was', symlinks=True)
was = tree()
Z = zipped(inside)
def hurt(z, at, to): return z[:at] + to + z[at + len(to):]
cd = Z.rfind(b'PK\1\2')
def raw(b):
    raw.n = getattr(raw, 'n', 0) + 1
    p = OUT / f'raw{raw.n}.bpk'
    p.write_bytes(b)
    return p
G = {'app-x86_64': ELF}
data = one.read_bytes()
refused = [
    ('not a package', raw(b'hello world'), 'not a Banana OS package'),
    ('nothing', raw(b'B'), 'not a Banana OS package'),
    ('cut short', raw(data[:-10]), 'damaged package (bad file entry)'),
    ('a table that is not there', raw(b'BPK1' + struct.pack('<I', 200) + bytes(99)), 'bad file table'),
    ('..', bpk('demo', {**G, 'x/../../../bin/sh': b'x'}, '2'), 'unsafe file names'),
    ('/etc', bpk('demo', {**G, '/etc/x': b'x'}, '3'), 'unsafe file names'),
    ('.builtin', bpk('demo', {**G, '.builtin': b'x'}, '4'), 'unsafe file names'),
    ('a name', raw(bpk('demo', G, '5').read_bytes().replace(b'name=demo', b'name=De/o')), 'bad app name'),
    ('another CPU', bpk('demo', {'app-i686': b'x'}, '6'), 'has no x86_64 program'),
    ('unpack= out of /usr', bpk('demo', {**G, 'z': Z}, '7', unpack='z:/etc/x'), 'bad unpack='),
    ('unpack= over /usr/bin', bpk('demo', {**G, 'z': Z}, '8', unpack='z:/usr/bin'), 'bad unpack='),
    ('unpack= over all of /usr/share', bpk('demo', {**G, 'z': Z}, '8', unpack='z:/usr/share/'), 'bad unpack='),
    ('unpack= of nothing', bpk('demo', G, '9', unpack='z:/usr/x'), 'has no z to unpack'),
    ('no ZIP', bpk('demo', {**G, 'z': b'PK' * 99}, '10', unpack='z:/usr/x'), 'not a ZIP'),
    ('a ZIP cut short', bpk('demo', {**G, 'z': Z[:-30]}, '11', unpack='z:/usr/x'), 'not a ZIP'),
    ('a ZIP with damaged data', bpk('demo', {**G, 'z': hurt(Z, 5000, b'\xff\0\xff\0')}, '12', unpack='z:/usr/x'), 'is damaged'),
    ('a ZIP with a damaged directory', bpk('demo', {**G, 'z': hurt(Z, cd, b'xx')}, '13', unpack='z:/usr/x'), 'its directory'),
    ('a ZIP that leaves its folder', bpk('demo', {**G, 'z': zipped({'../../bin/sh': b'x'})}, '14', unpack='z:/usr/x'), 'unsafe name'),
    ('... from the root', bpk('demo', {**G, 'z': zipped({'/bin/sh': b'x'})}, '15', unpack='z:/usr/x'), 'unsafe name'),
]
for what, p, why in refused:
    rc, out = install(p)
    check(f'refused: {what}', rc == 1 and why in out and tree() == was, (out, set(tree()) ^ set(was)))
# (a folder of another package's)
other = bpk('other', {**G, 'z': zipped({'o': b'o'})}, unpack='z:/usr/x/their', bin='other')
install(other)
with_other = tree()
for folder in ('/usr/x/their', '/usr/x', '/usr/x/their/in'):
    rc, out = install(bpk('demo', {**G, 'z': Z}, '17', unpack=f'z:{folder}'))
    check(f'refused: {folder}, another package has /usr/x/their', rc == 1 and 'would replace files of other' in out and tree() == with_other, out)
rc, out = install(bpk('demo', {**G, 'z': Z}, '17', unpack='z:/usr/x/their2'))
check('a folder beside it', rc == 0, out)
rc, out = install(other)
check('its own folder again', rc == 0, out)
fresh(OUT / 'was')
folders = {}
for sh in sorted((ROOT / 'ports').glob('*/*.sh')):
    for d in re.findall(r'unpack=[\w.-]+:(/usr/[\w./-]+)', sh.read_text()): folders.setdefault(d.rstrip('/'), sh.parent.name)
clash = [(a_, b_) for a_ in folders for b_ in folders if a_ != b_ and (b_ + '/').startswith(a_ + '/')]
check(f'the folders of {len(folders)} ports are apart', len(folders) > 15 and not clash, clash)
rnd.seed(8)
odd = []
for i in range(120):
    b = bytearray(bpk('demo', {**G, 'z': Z[:9000] + Z[-900:]} if i % 2 else {**G, 'n': b'1'}, '16', unpack='z:/usr/x' if i % 2 else '').read_bytes())
    for _ in range(3): b[rnd.randrange(600)] ^= 1 << rnd.randrange(8)
    rc, out = install(raw(bytes(b)))
    if rc and tree() != was: odd.append((i, out))
    if not rc: fresh(OUT / 'was')
check('damaged tables and manifests', not odd, odd)
r = subprocess.run(['sh', '-c', f'ulimit -f 1000; trap "" XFSZ; cp "$1" "$2/p.bpk"; exec "$3" "$2" install /p.bpk', 'sh', one, SYS, EXE], capture_output=True, text=True)
(SYS / 'p.bpk').unlink(missing_ok=True)
check('a file that cannot be written whole', r.returncode == 1 and tree() == was, (r.stdout, r.stderr[-500:]))

# ── a power cut at each step ──
def cut(what, before, act, name, ends):
    """act() stopped at every step, then inst_recover: what is left is one of ends"""
    n = 0
    while True:
        n += 1
        fresh(before)
        rc, out = act(str(n))
        if rc != 42: break
        rc, log = run(SYS, 'recover')
        t = tree()
        if t not in ends: check(f'{what}, cut at step {n}', False, [sorted(set(t) ^ set(e)) or 'contents' for e in ends]); return
        if run(SYS, 'recover')[1].startswith('log'): check(f'{what}, cut at step {n}: clean after', False); return
    check(f'{what}, cut at each of {n - 1} steps', n > 3 and t in ends)

def states(*pkgs):
    fresh()
    for p in pkgs: install(p)
    d = OUT / f'state-{"-".join(p.stem for p in pkgs) or "none"}'
    shutil.rmtree(d, ignore_errors=True)
    shutil.copytree(SYS, d, symlinks=True)
    return d, tree()

u1 = bpk('demo', {**G, 'z': Z, 'COPYING': b'1'}, '1.2', unpack='z:/usr/x/one', bin='demo,d2')
u2 = bpk('demo', {**G, 'z': zipped({'only': b'two', 'LICENSES/l': b'l'}), 'v': b'2'}, '1.3', unpack='z:/usr/x/one', bin='demo,d3')
u3 = bpk('demo', {**G, 'z': zipped({'moved': b'3'})}, '1.4', unpack='z:/usr/x/three', bin='d3')
keep = bpk('keep', {**G, 'z': zipped({'k': b'k'})}, unpack='z:/usr/x/keep', lib='k.so')
def step_install(p): return lambda n: install(p, STEP=n)
for a_, b_ in ((one, two), (two, u1), (u1, u2), (u2, u3), (u3, one), (u1, u1)):
    sa, ta = states(keep, a_)
    give_ = step_install(b_)
    fresh(sa); install(b_); tb = tree()
    cut(f'{a_.stem} -> {b_.stem}', sa, give_, 'demo', (ta, tb))
s0, t0 = states(keep)
for b_ in (one, u1):
    fresh(s0); install(b_); tb = tree()
    # (an install cut short may leave empty folders it had to make)
    fresh(s0)
    for d in ('lib', 'usr/share/licenses', 'usr/x'): (SYS / d).mkdir(parents=True, exist_ok=True)
    cut(f'{b_.stem} on a system without it', s0, step_install(b_), 'demo', (t0, tb, tree()))
for a_ in (one, u1):
    sa, ta = states(keep, a_)
    fresh(sa); run(SYS, 'remove', 'demo'); tb = tree()
    cut(f'{a_.stem} removed', sa, lambda n: run(SYS, 'remove', 'demo', STEP=n), 'demo', (ta, tb))

if not a.keep: shutil.rmtree(OUT, ignore_errors=True)
print(f'{"FAILED: " + str(bad) if bad else "inst: all passed"}')
sys.exit(1 if bad else 0)

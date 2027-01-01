#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The apps that come with the system, on this computer: tools/mk_sysapps.py
makes the image's /system, init links them (apps/init/image.c), repod copies
them to the disk (apps/repod/image.c). A first start, an update to another
image, what the user removed or upgraded, a disk from before, damaged files,
and a power cut at every step."""
import argparse, io, os, shutil, struct, subprocess, sys, time, zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / 'build/test/sysapps'
a = argparse.ArgumentParser(description=__doc__)
a.add_argument('--keep', action='store_true')
a = a.parse_args()
shutil.rmtree(OUT, ignore_errors=True)
OUT.mkdir(parents=True)
SYS, SUM = OUT / 'root', OUT / 'crc32c_sum'
subprocess.run(['cc', '-O2', 'tools/crc32c_sum.c', '-o', str(SUM)], cwd=ROOT, check=True)
CC = ['cc', '-std=gnu11', '-O1', '-g', '-Wall', '-Wextra', '-Werror', '-Wno-format-truncation', '-D_GNU_SOURCE', '-DINST_TEST', '-fsanitize=address,undefined',
      '-fno-sanitize-recover=all', '-include', 'web/test/shim/types.h', '-Ikernel', '-Ifs', '-Iapps/repod', '-Isdk/include',
      '-Wl,--wrap=rename,--wrap=symlink,--wrap=unlink,--wrap=rmdir', 'tools/tests/sysapps.c', 'apps/repod/files.c', 'kernel/bpk.c']
for exe, more in (('init', ['-DINIT_SIDE', 'apps/init/image.c']), ('repod', ['apps/repod/inst.c', 'apps/repod/inflate.c', 'kernel/crc32c.c', 'kernel/deflate.c'])):
    subprocess.run(CC + more + ['-o', str(OUT / exe)], cwd=ROOT, check=True)
bad = 0


def check(what, ok, more=''):
    global bad
    if not ok:
        bad += 1
        print(f'FAIL {what}' + (f'\n     {str(more)[:1800]}' if more != '' else ''), flush=True)
    else:
        print(f'ok   {what}', flush=True)


def bpk(name, files, version='1.0', kind='console', out=None, **mf):
    text = ''.join(f'{k}={v}\n' for k, v in {'name': name, 'title': name.capitalize(), 'version': version, 'type': kind, **mf}.items())
    files = {'manifest': text.encode(), **files}
    pos, table, body = 8 + 64 * len(files), b'', b''
    for n, d in files.items():
        table += struct.pack('<56sII', n.encode(), pos + len(body), len(d))
        body += d
    p = OUT / (out or f'{name}-{version}.bpk')
    p.write_bytes(b'BPK1' + struct.pack('<I', len(files)) + table + body)
    return p


def zipped(files):
    b = io.BytesIO()
    with zipfile.ZipFile(b, 'w', zipfile.ZIP_DEFLATED) as z:
        for n, d in files.items(): z.writestr(zipfile.ZipInfo(n, (2020, 5, 6, 7, 8, 10)), d)
    return b.getvalue()


def image(name, pkgs, opt='', extras=()):
    d = OUT / f'image-{name}'
    subprocess.run([sys.executable, 'tools/mk_sysapps.py', str(d), str(SUM), *(['--opt', opt] if opt else []), *[x for e in extras for x in ('--extra', str(e))], '--', *map(str, pkgs)],
                   cwd=ROOT, check=True, capture_output=True)
    return d


def run(exe, *args, **env):
    r = subprocess.run([OUT / exe, SYS, *map(str, args)], capture_output=True, text=True, env={**os.environ, **env}, timeout=60)
    if 'Sanitizer' in r.stderr or 'runtime error' in r.stderr or r.returncode not in (0, 1, 42): raise SystemExit(f'{exe} {args}: {r.returncode}\n{r.stderr}')
    return r.returncode, r.stdout


def boot(**env): return run('init', **env)
def repod(*args, **env): return run('repod', *args, **env)


def tree(hidden=False):
    """the disk: files with their contents and x bit, links with where they go"""
    t = {}
    for d, ds, fs in os.walk(SYS):
        if Path(d) == SYS: ds[:] = [x for x in ds if x not in ('system', 'run')]
        for n in ds + fs:
            p = Path(d) / n
            k = '/' + str(p.relative_to(SYS))
            t[k] = '->' + os.readlink(p) if p.is_symlink() else 'dir' if p.is_dir() else (p.read_bytes(), oct(p.stat().st_mode & 0o777))
    left = ('.was', '.img', '.lnk', '.new', '.next')
    return t if hidden else {k: v for k, v in t.items() if not any(x.startswith('.') and x.endswith(left) for x in k.split('/'))}


def put_image(img):
    shutil.rmtree(SYS / 'system', ignore_errors=True)
    shutil.copytree(img, SYS / 'system')


def fresh(img, state=None):
    shutil.rmtree(SYS, ignore_errors=True)
    if state: shutil.copytree(state, SYS, symlinks=True)
    else: (SYS / 'etc').mkdir(parents=True)
    put_image(img)


def saved(name):
    d = OUT / f'state-{name}'
    shutil.rmtree(d, ignore_errors=True)
    shutil.copytree(SYS, d, symlinks=True, ignore=lambda p, ns: ['system', 'run'] if Path(p) == SYS else [])
    (d / 'system').mkdir()
    return d


def links(t, *under): return {k: v[2:] for k, v in t.items() if isinstance(v, str) and v.startswith('->') and k.startswith(under)}
def app(t, name): return {k[len(f'/apps/{name}/'):]: v for k, v in t.items() if k.startswith(f'/apps/{name}/')}
def same(name, img, folder=''):
    """the copy on the disk is the image's, file for file"""
    def of(d): return {str(p.relative_to(d)): (p.read_bytes(), p.stat().st_mode & 0o111, int(p.stat().st_mtime)) for p in d.rglob('*') if p.is_file()}
    p = SYS / 'apps' / name
    return not p.is_symlink() and of(p) == of(img / 'apps' / name) and (not folder or (not (SYS / folder[1:]).is_symlink() and of(SYS / folder[1:]) == of(img / 'unpack' / name)))


ELF, SO = b'\x7fELF' + bytes(12) + b'\x03\0' + b'prog' * 9000, b'\x7fELF' + bytes(12) + b'\x03\0' + b'lib'
G = {'app-x86_64': ELF}
Z = zipped({'a.txt': b'hello', 'lib/deep/x': b'x' * 90000, 'LICENSES/gpl': b'gpl'})
ex = bpk('hello', G, out='hello.bpk')
A = image('a', [
    bpk('init', G), bpk('alpha', {**G, 'libalpha.so': SO, 'COPYING': b'free', 'data/d.txt': b'd' * 300000, 'run': b'#!/bin/sh\necho\n'}, bin='alpha,al,both', lib='libalpha.so'),
    bpk('beta', G, kind='gui'), bpk('gamma', {**G, 'z': Z}, unpack='z:/usr/gam', bin='gam,both'), bpk('plain', G), bpk('zopt', G)], 'zopt', [ex])
B = image('b', [
    bpk('init', {**G, 'n': b'2'}, '2.0'), bpk('alpha', {'app-x86_64': ELF + b'2', 'libalpha.so': SO, 'NOTICE': b'n'}, '2.0', bin='alpha,al2', lib='libalpha.so'),
    bpk('gamma', {**G, 'z': zipped({'two': b'2'})}, '2.0', unpack='z:/usr/gam2', bin='gam,both'), bpk('delta', G, bin='delta'), bpk('plain', G), bpk('zopt', G)], 'zopt', [ex])

check('programs and scripts can be run, the rest not', [oct((A / 'apps/alpha' / f).stat().st_mode & 0o777) for f in ('app-x86_64', 'run', 'COPYING', 'data/d.txt')] == ['0o755', '0o755', '0o644', '0o644'])

# ── the first start, live or installed ──
fresh(A)
rc, out = boot()
t = tree()
LA = {'/apps/init': '/system/apps/init', '/apps/alpha': '/system/apps/alpha', '/apps/beta': '/system/apps/beta', '/apps/gamma': '/system/apps/gamma', '/apps/plain': '/system/apps/plain'}
check('a first start: every app a link to the image, not the optional one', links(t, '/apps/') == LA and '/apps/zopt' not in t, (out, sorted(t)))
check('... their unpacked folder, the examples', links(t, '/usr/gam', '/usr/share/extras') == {'/usr/gam': '/system/unpack/gamma', '/usr/share/extras/hello.bpk': '/system/extras/hello.bpk'}, links(t, '/usr'))
check('... their commands (the last of two), libraries and licences', links(t, '/bin/', '/lib/', '/usr/share/licenses/') == {
    '/bin/init': '/apps/init/app-x86_64', '/bin/alpha': '/apps/alpha/app-x86_64', '/bin/al': '/apps/alpha/app-x86_64', '/bin/gam': '/apps/gamma/app-x86_64', '/bin/both': '/apps/gamma/app-x86_64',
    '/bin/plain': '/apps/plain/app-x86_64', '/lib/libalpha.so': '/apps/alpha/libalpha.so', '/usr/share/licenses/alpha/COPYING': '/apps/alpha/COPYING',
    '/usr/share/licenses/gamma/LICENSES': '/usr/gam/LICENSES'}, links(t, '/bin/', '/lib/', '/usr/share/licenses/'))
check('... said once', '5 linked to its image, 0 newer from a repository, 1 left out' in out, out)
rc, out = boot()
check('a second start looks at nothing', out == '' and tree(True) == t, out)
rc, out = repod('settle', RAM='1')
check('a live system copies nothing', tree(True) == t, out)
live = saved('live')

# ── an installed system: copied ──
rc, out = repod('later')
ta = tree(True)
check('copied to the disk, the same as the image', all(same(n, A, '/usr/gam' if n == 'gamma' else '') for n in ('init', 'alpha', 'beta', 'gamma', 'plain')) and '5 apps copied' in out, out)
r = subprocess.run([sys.executable, 'tools/mk_sysapps.py', str(OUT / 'image-twice'), str(SUM), '--one-owner', '--',
                    str(bpk('one', {'app-x86_64': ELF}, bin='same')), str(bpk('two', {'app-x86_64': ELF}, bin='same'))], cwd=ROOT, capture_output=True, text=True)
check('--one-owner: two apps with one command make no image', r.returncode == 1 and "/bin/same is one's and two's" in r.stderr, r.stderr)
check('... and nothing else', not [k for k in ta if '/.' in k and not k.endswith(('/.files', '/.builtin'))] and links(ta, '/bin/', '/lib/', '/usr/share/') == links(t, '/bin/', '/lib/', '/usr/share/'), sorted(ta))
disk = saved('disk')
rc, out = repod('later')
check('the next time: looked at, nothing read of them', 'checked' not in out and 'damaged' not in out and tree(True) == ta, out)
CHECKED = SYS / 'var/lib/pkg/checked'
os.utime(CHECKED, (time.time() - 8 * 86400,) * 2)
rc, out = repod('later')
check('a week later: checked', 'checked in the background - 0 damaged' in out and 'notify' not in out and tree(True) == ta and time.time() - CHECKED.stat().st_mtime < 60, out)
rc, out = boot()
check('... and init has nothing to do', out == '' and tree(True) == ta, out)

# ── a folder of very many files (vim): their list is longer than a manifest may be ──
M = image('m', [bpk('init', G), bpk('many', {**G, 'z': zipped({'n' * 180 + str(i): b'%d' % i for i in range(1500)})}, unpack='z:/usr/many')])
fresh(M)
boot()
rc, out = repod('later')
check('an app of 1500 files copied', (M / 'apps/many/.files').stat().st_size > 256 << 10 and same('many', M, '/usr/many'), out)

# ── damaged files ──
for what, hurt in (('a program', lambda p: p.write_bytes(ELF[:-1] + b'!')), ('a program cut short', lambda p: p.write_bytes(ELF[:-9])), ('a program gone', lambda p: p.unlink())):
    fresh(A, disk)
    hurt(SYS / 'apps/alpha/app-x86_64')
    if what == 'a program': (SYS / 'var/lib/pkg/checked').unlink()      # (its size is right: the weekly check finds it)
    rc, out = repod('later')
    check(f'{what} damaged: the image\'s again', same('alpha', A) and 'notify' in out and '1 damaged' in out and tree(True) == ta, out)
fresh(A, disk)
(SYS / 'apps/gamma/app-x86_64').write_bytes(b'bad')
(SYS / 'etc').mkdir(exist_ok=True)
(SYS / 'etc/builtin-apps-repair').write_text('*\n')
rc, out = boot()
check('all of them to be repaired: links again', set(links(tree(), '/apps/')) == set(LA) and not (SYS / 'etc/builtin-apps-repair').exists(), out)
repod('later')
check('... and copied', tree(True) == ta, sorted(set(tree(True)) ^ set(ta)))
fresh(A, live)
(SYS / 'system/apps/beta/app-x86_64').write_bytes(ELF[:-1] + b'?')
rc, out = repod('settle')
check('a damaged file of the image is not copied', (SYS / 'apps/beta').is_symlink() and "the image's is damaged" in out and '4 apps copied from the image, 1 stay on it' in out and same('alpha', A), out)

# ── an update: another image ──
def after_update(t):
    return (links(t, '/bin/') == {'/bin/init': '/apps/init/app-x86_64', '/bin/alpha': '/apps/alpha/app-x86_64', '/bin/al2': '/apps/alpha/app-x86_64', '/bin/gam': '/apps/gamma/app-x86_64',
            '/bin/both': '/apps/gamma/app-x86_64', '/bin/plain': '/apps/plain/app-x86_64', '/bin/delta': '/apps/delta/app-x86_64'}
            and links(t, '/usr/share/licenses/') == {'/usr/share/licenses/alpha/NOTICE': '/apps/alpha/NOTICE'} and '/usr/gam' not in t and '/usr/share/licenses/gamma' not in t)
fresh(B, disk)
rc, out = boot()
t = tree()
check('an update: the new ones are links, the same one stays', links(t, '/apps/') == {f'/apps/{n}': f'/system/apps/{n}' for n in ('init', 'alpha', 'gamma', 'delta')} and same('plain', A), (out, links(t, '/apps/')))
check('... commands, licences, folders as the new ones have them', after_update(t) and links(t, '/usr/gam') == {'/usr/gam2': '/system/unpack/gamma'}, (links(t, '/bin/'), links(t, '/usr/')))
check('... an app this image has not stays on the disk', same('beta', A))
rc, out = repod('later')
tb = tree(True)
check('... copied, nothing of the old ones left', all(same(n, B, '/usr/gam2' if n == 'gamma' else '') for n in ('init', 'alpha', 'gamma', 'delta')) and after_update(tb) and tb == tree(), (out, sorted(tb)))
fresh(B, live)
boot()
check('an app this image has not, while it was a link: gone', '/apps/beta' not in tree() and after_update(tree()), sorted(tree()))

# ── an update the system makes of itself: the next image's apps are copied before the restart ──
def put_next(img):
    shutil.rmtree(SYS / 'run', ignore_errors=True)
    shutil.copytree(img, SYS / 'run/next-system')
def staged(t): return sorted({k.split('/')[2] for k in t if k.startswith('/apps/.') and k.split('/')[2].endswith('.next')})
fresh(A, disk)
put_next(B)
rc, out = repod('next')
t = tree(True)
check('the next image\'s apps, beside', rc == 0 and '4 of the new image\'s apps copied for the next start, 1 are the same as now' in out and staged(t) == ['.alpha.next', '.delta.next', '.gamma.next', '.init.next']
      and '/usr/.gam2.next/two' in t, (out, staged(t)))
check('... and the ones that run as they were', tree() == {k: v for k, v in ta.items()}, sorted(set(tree()) ^ set(ta)))
check('... said how far', 'copying 0 ' in out and out.rstrip().splitlines()[-1] != '' and 'copying 0 0' in out and not (SYS / 'var/lib/pkg/copying').exists(), out)
rc, out = repod('next')
check('... once', '0 of the new image\'s apps copied' in out and tree(True) == t, out)
next_ = saved('next')
put_image(B)
rc, out = boot()
check('the next start: in their places, nothing is a link', '4 apps the update had copied are in their places' in out and '0 linked' in out and not links(tree(), '/apps/') and all(same(n, B, '/usr/gam2' if n == 'gamma' else '') for n in ('init', 'alpha', 'gamma', 'delta'))
      and after_update(tree()), (out, links(tree(), '/apps/')))
rc, out = repod('later')
check('... nothing left to copy, nothing of the old ones', 'copied' not in out and tree(True) == tb, (out, sorted(set(tree(True)) ^ set(tb))))
fresh(A, disk)
repod('remove', 'alpha')
shutil.copy(bpk('gamma', {**G, 'mine': b'm'}, '9.0', bin='gam'), SYS / 'p.bpk')
repod('install', '/p.bpk')
put_next(B)
rc, out = repod('next')
check('one removed, one newer from a repository: not copied', staged(tree(True)) == ['.delta.next', '.init.next'], (out, staged(tree(True))))
put_image(B)
rc, out = boot()
check('... and left as they are', '/apps/alpha' not in tree() and 'mine' in app(tree(), 'gamma') and '1 newer from a repository' in out, out)
fresh(A, next_)                                   # (written, then the same image as before again: update taken back)
rc, out = boot()
rc, out = repod('later')
check('copies for an image that never started: gone', tree(True) == ta, sorted(set(tree(True)) ^ set(ta)))
fresh(A, next_)
(SYS / 'apps/.alpha.next/.builtin').unlink()
shutil.rmtree(SYS / 'usr/.gam2.next')
put_image(B)
rc, out = boot()
check('two that were cut off: links, the others in their places', links(tree(), '/apps/') == {f'/apps/{n}': f'/system/apps/{n}' for n in ('alpha', 'gamma')} and '2 linked' in out, out)
repod('later')
check('... copied later', tree(True) == tb, sorted(set(tree(True)) ^ set(tb)))
fresh(A, disk)
put_next(B)
(SYS / 'run/next-system/apps/delta/app-x86_64').write_bytes(ELF[:-1] + b'?')
rc, out = repod('next')
check('a damaged file of the next image is not copied', '.delta.next' not in staged(tree(True)) and "the image's is damaged" in out, out)

# ── removed, or newer ──
for state in (live, disk):
    fresh(A, state)
    rc, out = repod('remove', 'alpha')
    t = tree(True)
    check(f'{state.name}: an app removed', rc == 0 and not [k for k in t if 'alpha' in k or k in ('/bin/al',)] and (SYS / 'system/apps/alpha/app-x86_64').exists(), (out, [k for k in t if 'al' in k]))
    rc, out2 = repod('remove', 'gamma')
    check('... with its unpacked folder', rc == 0 and not [k for k in tree(True) if 'gam' in k] and (SYS / 'system/unpack/gamma/a.txt').exists(), (out2, [k for k in tree(True) if 'gam' in k]))
    put_image(B)
    rc, out = boot()
    check('... stays out after an update', not [k for k in tree() if 'alpha' in k or 'gam' in k] and '/apps/delta' in tree(), (out, sorted(tree())))
    rc, out = repod('builtin', 'alpha')
    check('... until it is installed again', rc == 0 and 'installed Alpha 2.0' in out and same('alpha', B) and (SYS / 'bin/al2').is_symlink() and 'alpha' not in (SYS / 'etc/builtin-apps-skip').read_text(), out)
fresh(A, disk)
rc, out = repod('builtin', 'zopt')
check('the optional one installed', rc == 0 and same('zopt', A) and (SYS / 'bin/zopt').is_symlink(), out)
put_image(B)
boot()
check('... stays after an update', (SYS / 'apps/zopt').exists() or (SYS / 'apps/zopt').is_symlink())
rc, out = repod('builtin', 'hello')
check('an example installed', rc == 0 and (SYS / 'apps/hello/app-x86_64').read_bytes() == ELF, out)
rc, out = repod('builtin', 'nothing')
check('... and none of that name', rc == 1, out)
for v, stays in (('9.0', True), ('1.5', False)):
    fresh(A, disk)
    p = bpk('alpha', {**G, 'mine': b'm'}, v, bin='alpha,mine')
    shutil.copy(p, SYS / 'p.bpk')
    rc, out = repod('install', '/p.bpk')
    put_image(B)
    boot()
    check(f'{v} from a repository, 2.0 in the image', rc == 0 and ('mine' in app(tree(), 'alpha')) == stays and (SYS / 'bin/mine').is_symlink() == stays, (out, app(tree(), 'alpha').keys()))
fresh(A, live)
shutil.copy(bpk('alpha', {**G, 'mine': b'm'}, '3.0', bin='alpha'), SYS / 'p.bpk')
rc, out = repod('install', '/p.bpk')
check('one that is a link upgraded', rc == 0 and app(tree(), 'alpha').keys() >= {'mine'} and '/bin/al' not in tree() and (SYS / 'system/apps/alpha/COPYING').exists(), (out, sorted(tree())))

# ── a disk from before (until build 583) ──
fresh(A, disk)
for n in ('init', 'alpha', 'beta', 'gamma', 'plain'): (SYS / 'apps' / n / '.builtin').write_text('kernel 12345678\n')
shutil.rmtree(SYS / 'apps/beta')
shutil.rmtree(SYS / 'var')
shutil.rmtree(SYS / 'usr/share/extras')
for p, text in (('etc/builtin-apps', 'init=1.0#1\nalpha=1.0#2\nbeta=1.0#3\ngamma=1.0#4\nplain=1.0#5~\n'), ('usr/share/builtin/x.bpk', 'x'), ('home/banana/Examples/hello.bpk', 'x'), ('usr/share/extras/hello.bpk', 'old')):
    (SYS / p).parent.mkdir(parents=True, exist_ok=True)
    (SYS / p).write_text(text)
rc, out = boot()
t = tree()
check('a disk from before: the image\'s in place of the kernel\'s', links(t, '/apps/') == {k: v for k, v in LA.items() if 'beta' not in k}, (out, links(t, '/apps/')))
check('... the one the user removed stays out', '/apps/beta' not in t and (SYS / 'etc/builtin-apps-skip').read_text() == 'beta\n')
check('... its lists and packages gone, the examples linked', '/etc/builtin-apps' not in t and '/usr/share/builtin' not in t and '/home/banana/Examples' not in t
      and t['/usr/share/extras/hello.bpk'] == '->/system/extras/hello.bpk', sorted(t))
repod('later')
check('... and then folders of the disk', all(same(n, A, '/usr/gam' if n == 'gamma' else '') for n in ('init', 'alpha', 'gamma', 'plain')) and tree(True) == tree(), [k for k in tree(True) if k not in tree()])

# ── a power cut at each step ──
def cut(what, img, state, act, ends, least=5):
    """act() stopped at every step; the next start, and then repod: one of ends"""
    n = 0
    while True:
        n += 1
        fresh(img, state)
        rc, out = act(str(n))
        if rc != 42: break
        missing = [x for x in ('init', 'alpha') if not os.path.lexists(SYS / 'apps' / x)]
        rc, log = boot()
        half = tree()
        repod('later')
        t = tree(True)
        if t not in ends:
            check(f'{what}, cut at step {n}', False, [sorted(set(t) ^ set(e)) or [k for k in t if t[k] != e[k]] for e in ends] + [missing, log, sorted(half)])
            return
    check(f'{what}, cut at each of {n - 1} steps', n > least, n)

fresh(B, disk); boot(); repod('later'); end = tree(True)
cut('the start after an update', B, disk, lambda n: boot(STEP=n), [end])
fresh(A, None); boot(); repod('later'); end = tree(True)
cut('the first start', A, None, lambda n: boot(STEP=n), [end])
cut('the copying', A, live, lambda n: repod('settle', STEP=n), [end])
def next_then_start(n):
    """the copies for the next start, cut; that start"""
    put_image(A)
    put_next(B)
    r = repod('next', STEP=n)
    put_image(B)
    return r
fresh(B, disk); boot(); repod('later'); end = tree(True)
cut('the copying for the next start', A, disk, next_then_start, [end], 3)
cut('the next start after it', B, next_, lambda n: boot(STEP=n), [end])
fresh(B, disk); boot(); b1 = saved('b1')
repod('later'); end = tree(True)
cut('the copying after an update', B, b1, lambda n: repod('later', STEP=n), [end])

if not a.keep: shutil.rmtree(OUT, ignore_errors=True)
print(f'{"FAILED: " + str(bad) if bad else "sysapps: all passed"}')
sys.exit(1 if bad else 0)

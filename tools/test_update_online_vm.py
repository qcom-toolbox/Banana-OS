#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""An installed system updated from the Internet (`update --online`), in QEMU
(UEFI, NVMe). The "Internet" is a server here that answers as GitHub's list of
releases does, named in the system's /etc/update.conf:
  - --iso is installed onto a blank disk, which then starts;
  - `update --check` finds the newer build; an older list, a server that is not
    there, a file that is missing, a damaged one, one too big for the boot area:
    each said, nothing written, nothing left behind;
  - the download is stopped, then goes on from there, with connections that
    are cut twice, as init's service `update` (what Settings starts); the
    system is written; asked again, it says to restart;
  - the apps: none is a link to the image after the installation, and those of
    the new image that differ (two are made to) are copied before the restart:
    the next start has them at once and nothing is copied after it;
  - the next start is the new system, with the old one's files; no newer one;
  - `update --daily`, the desktop's: once, then not again, nor when switched off.
--update: the newer image (default: --iso with another number on it)."""
import argparse, functools, hashlib, http.server, json, os, re, shutil, subprocess, sys, threading, time
from pathlib import Path

root = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
ap.add_argument('--iso', default='Banana_OS.iso')
ap.add_argument('--update', default='')
ap.add_argument('--smp', default='4')
ap.add_argument('--memory', default='4G')
KVM = os.access('/dev/kvm', os.R_OK | os.W_OK)
ap.add_argument('--accel', default='kvm' if KVM else 'tcg,thread=multi')
ap.add_argument('--ovmf', default='/usr/share/OVMF/OVMF_CODE_4M.fd')
ap.add_argument('--ovmf-vars', default='/usr/share/OVMF/OVMF_VARS_4M.fd')
a = ap.parse_args()
out = root / 'build/logs/update-online'
shutil.rmtree(out, ignore_errors=True)
out.mkdir(parents=True)


def build_of(iso):
    r = subprocess.run(['xorriso', '-osirrox', 'on', '-indev', iso, '-find', '/BUILD.TXT', '-exec', 'report_lba', '--'], capture_output=True, text=True).stdout
    m = re.search(r'File data lba:\s*\d+\s*,\s*(\d+)\s*,\s*\d+\s*,\s*(\d+)', r)
    with open(iso, 'rb') as f:
        f.seek(int(m[1]) * 2048)
        return int(m[1]) * 2048, f.read(int(m[2])).decode()


at, txt = build_of(a.iso)
old = int(txt.split()[0]) if txt.split()[0].isdigit() else 0
if a.update:
    new_iso, same_kernel = Path(a.update).resolve(), False
    new = int(build_of(a.update)[1].split()[0])
else:                              # the same system, with another number: one block of it differs
    new_iso, same_kernel = out / 'new.iso', True
    shutil.copyfile(a.iso, new_iso)
    new = old + 1 if len(str(old + 1)) == len(txt.split()[0]) else 999
    with open(new_iso, 'r+b') as f:
        f.seek(at)
        f.write((str(new) + txt[len(txt.split()[0]):]).encode())
size = new_iso.stat().st_size
h = hashlib.sha256()
with open(new_iso, 'rb') as f:
    while b := f.read(1 << 22): h.update(b)
sha = h.hexdigest()
small = os.urandom(3 << 20)
gets, cuts = [], {'n': 2}


class Web(http.server.BaseHTTPRequestHandler):
    protocol_version = 'HTTP/1.1'
    def log_message(self, *x): pass

    def releases(self):
        base = f'http://10.0.2.2:{port}'
        def rel(n, size, sha, path, **k):
            asset = lambda name, **q: dict(dict(name=name, size=size, digest='sha256:' + sha, state='uploaded', browser_download_url=base + path, uploader={'login': 'x', 'id': 1}), **q)
            return dict(dict(tag_name=f'build-{n}', draft=False, prerelease=True, published_at='2026-12-28T09:05:51Z', body='a "text" \\ with [ { \u00e9 }',
                             assets=[asset('Banana_OS-32.iso', size=1), asset('Banana_OS.iso'), asset('Banana_OS-full.iso'), asset('Banana_OS-mesa.iso')]), **k)
        older = [rel(max(old - 1, 1), 5000, '0' * 64, '/none'), rel(n=1, size=5000, sha='1' * 64, path='/none')]
        half = rel(new + 5, 5000, '2' * 64, '/none')                    # being uploaded: not one to offer
        for x in half['assets']: x['state'] = 'starter'
        return {'good': [rel(new + 7, 9, '3' * 64, '/none', draft=True), half, older[0], rel(new, size, sha, '/new.iso'), older[1]],
                'old': older, 'bad': [rel(new, len(small), '4' * 64, '/small')], 'gone': [rel(new, 5000, '5' * 64, '/none')],
                'big': [rel(new, 3 << 30, '6' * 64, '/new.iso')]}

    def do_GET(self):
        p = self.path.split('?')[0]
        m = re.fullmatch(r'/(\w+)/releases', p)
        if m:
            b = json.dumps(self.releases()[m[1]]).encode()
            self.send_response(200); self.send_header('Content-Length', str(len(b))); self.end_headers(); self.wfile.write(b)
            return
        if p not in ('/new.iso', '/small'): self.send_error(404); return
        total = size if p == '/new.iso' else len(small)
        m = re.fullmatch(r'bytes=(\d+)-', self.headers.get('Range', ''))
        first = int(m[1]) if m else 0
        self.send_response(206 if m else 200)
        if m: self.send_header('Content-Range', f'bytes {first}-{total - 1}/{total}')
        self.send_header('Content-Length', str(total - first)); self.end_headers()
        left = total - first
        if p == '/new.iso' and first and cuts['n'] > 0: cuts['n'] -= 1; left = min(left, 20 << 20)       # (the connection is cut)
        rec = [p, first, 0]; gets.append(rec)
        try:
            if p == '/small': self.wfile.write(small[first:]); rec[2] = total - first; return
            with open(new_iso, 'rb') as f:
                f.seek(first)
                while left:
                    b = f.read(min(left, 1 << 18)); self.wfile.write(b); left -= len(b); rec[2] += len(b)
        except OSError: pass
        self.close_connection = True


web = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Web)
port = web.server_address[1]
threading.Thread(target=web.serve_forever, daemon=True).start()

disk, vars_fd = out / 'disk.qcow2', out / 'vars.fd'
subprocess.run(['qemu-img', 'create', '-f', 'qcow2', str(disk), '16G'], check=True, stdout=subprocess.DEVNULL)
shutil.copy(a.ovmf_vars, vars_fd)
S = '/proc/sysinstall'


def run(name, cmds, cd=None):
    q = ['-accel', a.accel, '-cpu', 'host' if a.accel == 'kvm' else 'max,avx2=off', '-smp', a.smp, '-m', a.memory, '-vga', 'std',
         '-drive', f'if=pflash,format=raw,readonly=on,file={a.ovmf}', '-drive', f'if=pflash,format=raw,file={vars_fd}',
         '-drive', f'if=none,id=hd0,file={disk},format=qcow2', '-device', 'nvme,serial=banana0,drive=hd0,bootindex=1', '-nic', 'user,model=e1000']
    if cd: q += ['-drive', f'file={cd},media=cdrom,if=none,id=cd0', '-device', 'ide-cd,drive=cd0,bootindex=0']
    log = out / f'{name}.log'
    args = [sys.executable, 'tools/serialtest.py', '--log', str(log), '--boot-timeout', '900', '--timeout', '1500']
    for c in cmds: args += ['--cmd', c]
    t = time.time()
    subprocess.run(args + ['--'] + q, cwd=root, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    print(f'  ({name}: {time.time() - t:.0f} s)', flush=True)
    return re.sub(r'\x1b\[[0-9;?]*[A-Za-z]', '', log.read_text(errors='replace')).replace('\r', '')


LEFT = 'echo "links $(find /apps -maxdepth 1 -type l | wc -l) beside $(ls -A /apps | grep -c "^[.].*[.]next$")"'


def conf(what): return f"echo 'url=http://10.0.2.2:{port}/{what}/releases' | doas tee /etc/update.conf > /dev/null"
def go(what): return f'{conf(what)}; update --online --yes > /tmp/o 2>&1; echo "rc-{what} $?"; sed "s/^/{what}: /" /tmp/o'


t1 = run('install', ['sysinstall scan', f'sysinstall install 0 "EN (Default)" 1 0 0 0 0; for i in $(seq 700); do grep -q "^state 0 1 " {S} && break; sleep 1; done; grep -E "^result" {S} | sed "s/^/inst-/"'], cd=a.iso)
t2 = run('update', [
    'uname -a; echo mine > ~/kept; ls /var/cache/update 2>&1 | sed "s/^/no-cache /"', f'{LEFT} | sed "s/^/installed-/"',
    # (two apps are as if they were another image's: camera, and openssl with its folder /usr/lib/ssl)
    'doas sh -c "for n in camera openssl; do echo tree 0 > /apps/\\$n/.builtin; done; echo x >> /var/lib/pkg/image; grep -c . /apps/camera/.builtin"',
    conf('good'), 'update --check; echo "rc-check $?"', 'update --check --plain | sed "s/^/plain /"',
    'doas sh -c "mkdir -m 700 -p /var/cache/update; echo x > /var/cache/update/build-5.iso"',
    go('old') + '; echo "stale $(doas ls /var/cache/update | tr "\\n" " ")"', go('gone'), go('bad'), go('big'),
    'echo "left $(doas ls /var/cache/update | tr "\\n" " ")"',
    "echo 'url=http://10.0.2.2:9/x' | doas tee /etc/update.conf > /dev/null; update --check; echo \"rc-off $?\"",
    # (another HOME: the desktop does its own look, two minutes after its start)
    conf('good'), 'mkdir /tmp/h; HOME=/tmp/h update --daily | sed "s/^/daily /"; echo daily-1; HOME=/tmp/h update --daily | sed "s/^/daily-again /"; echo daily-2; rm /tmp/h/.cache/update-check',
    'doas sysadm update check off; HOME=/tmp/h update --daily | sed "s/^/daily-off /"; grep check /etc/update.conf | sed "s/^/conf-off /"; echo daily-3; doas sysadm update check on; grep -c "check=no" /etc/update.conf | sed "s/^/conf-on /"',
    'for i in $(seq 200); do [ -s ~/.cache/update-check ] && break; sleep 1; done; sed "s/^/desktop /" ~/.cache/update-check',
    # stopped in the middle...
    'doas update --online --yes > /tmp/o 2>&1 & for i in $(seq 1500); do read s n x < /run/update/state && [ "$s" = download ] && [ "$n" -gt 30 ] && break; sleep 0.1; done; '
    'echo "state $s $n"; doas pkill -TERM -x update; wait; sed "s/^/stop: /" /tmp/o; doas sh -c \'stat -c "part %s %a %u" /var/cache/update/build-*.iso\'; cut -f1 /run/update/state | sed "s/^/state-stopped /"',
    # ... then the service, to the end
    'doas sysadm update online; service update status; for i in $(seq 1200); do grep -q "^done\\|^error\\|^stopped" /run/update/state && ! service update status | grep -q " up" && break; sleep 1; done; '
    'cat /run/update/state | tr "\\t" "|"; service update status; sed "s/^/service: /" /var/log/update.log; doas ls /var/cache/update | sed "s/^/cache /"; echo service-end',
    f'{LEFT} | sed "s/^/written-/"; dmesg | grep "fsdisk: updated"', 'update --online --yes; echo "rc-again $?"', 'update --check', 'sync; dmesg | grep -i "app crashed\\|STOP" | head -3; echo alive-2'])
iso = [g for g in gets if g[0] == '/new.iso']
# (the same kernel under another number: it would be asked for again)
t3 = run('new', ['uname -a', 'cat ~/kept', f'{LEFT}; grep "apps the update had copied" /var/log/init.log | tail -n 1; for n in camera openssl; do cat /apps/$n/.builtin; done; '
                 'ls /usr/lib/ssl | head -n 2; echo | openssl sha256 | cut -c1-30; pkg verify | tail -n 1', 'update --check' + ('' if same_kernel else '; update --online --yes; echo "rc-new $?"'), 'fsck; echo "fsck-rc $?"', 'df -h / | tail -1', 'echo alive-3'])
web.shutdown()


def has(t, rx): return re.search(rx, t, re.M) is not None
part = int(m[1]) if (m := re.search(r'^part (\d+) 600 0$', t2, re.M)) else -1
checks = [
    ('installed onto the blank disk', has(t1, r'^inst-result\s*$')),
    (f'`update --check` finds build {new}, not the ones being uploaded', has(t2, rf'this system is build {old or "dev"}; the newest is build {new} \(2026-12-28') and has(t2, r'^rc-check 0')),
    ('... and says it on one line for Settings', has(t2, rf'^plain newer {new} {size >> 20} 2026-12-28$')),
    ('only older builds: up to date', has(t2, r'^rc-old 0') and has(t2, r'^old: .*up to date')),
    ('... a download of no use any more is deleted', has(t2, r'^stale lock $')),
    ('a file that is not there: said', has(t2, r'^rc-gone 1') and has(t2, r'^gone: .*404')),
    ('a damaged file: said, deleted, not used', has(t2, r'^rc-bad 1') and has(t2, r'^bad: .*SHA-256 differs')),
    ('one too big for the boot area: said before the download', has(t2, r'^rc-big 1') and has(t2, r"^big: .*bigger than the disk's boot area")),
    ('... nothing is left of them', has(t2, r'^left lock $')),
    ('no server: said', has(t2, r'^rc-off 1') and has(t2, r'(?i)^update: .*connect')),
    ('the daily look: once a day', has(t2, rf'^daily {new}$\n+daily-1') and not has(t2, r'^daily-again ')),
    ('... not when it is switched off, on again after', has(t2, r'^conf-off check=no$') and not has(t2, r'^daily-off ') and has(t2, r'^conf-on 0$')),
    ('... by the desktop itself', has(t2, r'^desktop \d+ \d+$')),
    ('the download can be stopped, its part stays, root\'s', has(t2, r'^state download \d+') and has(t2, r'^stop: update: stopped') and 30000000 < part < size and has(t2, r'^state-stopped stopped')),
    ('... and goes on from there', part > 0 and any(g[1] == part for g in iso)),
    ('... also when the connection is cut', len([g for g in iso if g[1]]) >= 3 and sum(g[2] for g in iso) < size + (40 << 20)),
    ('the service writes the new system', has(t2, rf'^done 0 0 {new} \d+\|$') and has(t2, r'^service: update: done') and has(t2, r'^update +down')),
    ('... and deletes the download', not has(t2, r'^cache build') and 'service-end\n' in t2),
    ('asked again: it starts at the next restart', has(t2, r'^rc-again 0') and has(t2, rf'build {new} is on the disk already')),
    ('the installed system: no app is left on the image', has(t2, r'^installed-links 0 beside 0$')),
    ('the new image\'s apps that differ are copied before the restart', has(t2, r"fsdisk: updated: [1-9]\d* of the new image's apps copied for the next start, \d+ are the same") and has(t2, r'^written-links 0 beside [1-9]')),
    ('... the next start has them in their places, nothing to copy', has(t3, r'^links 0 beside 0$') and has(t3, r'[1-9]\d* apps the update had copied are in their places') and not has(t3, r'^tree 0$') and has(t3, r', 0 damaged')),
    ('the next start is the new system', same_kernel or has(t3, rf'build {new} ')),
    ('... with the files of before', has(t3, r'^mine$')),
    ('... up to date', same_kernel or has(t3, r'^rc-new 0') and has(t3, r'up to date')),
    ('... and the disk is right', has(t3, r'^fsck-rc 0')),
    ('no app crashed, no kernel stop', not has(t2 + t3, r'app crashed: |STOP CODE|KERNEL PANIC') and 'alive-2\n' in t2 and 'alive-3\n' in t3),
]
fails = 0
for name, ok in checks:
    print(('  ok    ' if ok else '  FAIL  ') + name)
    fails += not ok
print('  requests: ' + ', '.join(f'{g[1] >> 20}+{g[2] >> 20} MB' for g in iso))
if not fails:
    for f in (disk, out / 'new.iso'): f.unlink(missing_ok=True)
print(f'update-online: {len(checks) - fails} passed, {fails} failed')
sys.exit(1 if fails else 0)

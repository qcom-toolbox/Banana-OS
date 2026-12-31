#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The package repositories as a program (apps/repod, a service of init's):
a repository this script serves (HTTP, HTTPS, signed), its packages installed
with what they need, upgraded, tampered with, stopped halfway; the service
killed and stopped; who may do what.

  tools/test_repod_vm.py [--iso Banana_OS.iso]"""
import argparse, http.server, importlib.machinery, importlib.util, io, json, os, re, shutil, socket, ssl, struct, subprocess, sys, tempfile, threading, time, zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser()
ap.add_argument('--iso', default='Banana_OS.iso')
a = ap.parse_args()
OUT = ROOT / 'build/logs/repod'
OUT.mkdir(parents=True, exist_ok=True)
KVM = os.access('/dev/kvm', os.R_OK | os.W_OK)
T = 1 if KVM else 4
RES = []
TMP = Path(tempfile.mkdtemp(prefix='repod-'))      # (sockets: a short path)


# ── the repository ──

D = TMP / 'repo'
sys.dont_write_bytecode = True
_l = importlib.machinery.SourceFileLoader('banana_repo', str(ROOT / 'tools/repo/banana-repo'))
BR = importlib.util.module_from_spec(importlib.util.spec_from_loader('banana_repo', _l))
_l.exec_module(BR)
OFFICIAL = re.search(r'define REPO_OFFICIAL +"([^"]+)"', (ROOT / 'kernel/repo.h').read_text())[1]
def repo(*args):
    r = subprocess.run([sys.executable, str(ROOT / 'tools/repo/banana-repo'), *map(str, args)], capture_output=True, text=True)
    if r.returncode: raise SystemExit(f'banana-repo {args}: {r.stdout}{r.stderr}')
    return r.stdout

def bpk(name, version, depends='', size=0, arch='x86_64', zipped=None, extra=None, **more):
    mf = ''.join(f'{k}={v}\n' for k, v in {'name': name, 'title': name.capitalize(), 'version': version, 'type': 'console', 'description': f'{name} of the test',
                                          'author': 'Test', 'category': 'Test', 'depends': depends, **more}.items())
    files = {'manifest': mf.encode(), f'app-{arch}': b'\x7fELF' + name.encode() * 40, 'data.txt': f'{name} {version}\n'.encode()}
    files.update(extra or {})
    if size: files['big.bin'] = os.urandom(65536) * (size // 65536)
    if zipped:
        z = io.BytesIO()
        with zipfile.ZipFile(z, 'w', zipfile.ZIP_DEFLATED) as f:
            for n, d in zipped.items(): f.writestr(n, d)
        files['grove.zip'] = z.getvalue()
    at, table, body = 8 + 64 * len(files), b'', b''
    for n, d in files.items():
        table += struct.pack('<56sII', n.encode(), at + len(body), len(d))
        body += d
    p = TMP / f'{name}-{version}.bpk'
    p.write_bytes(b'BPK1' + struct.pack('<I', len(files)) + table + body)
    return p


class Web(http.server.BaseHTTPRequestHandler):
    protocol_version = 'HTTP/1.1'
    slow, down, seen, cut = set(), False, [], []

    def log_message(self, *_): pass

    def do_GET(self):
        Web.seen.append((self.path, self.headers.get('User-Agent', '')))
        if self.path.startswith('/moved/'):
            self.send_response(302)
            self.send_header('Location', '/' + self.path[7:])
            self.send_header('Content-Length', '0')
            self.end_headers()
            return
        p = (D / self.path.split('?')[0].lstrip('/')).resolve()
        if Web.down or not p.is_file() or not str(p).startswith(str(D.resolve())):
            self.send_error(503 if Web.down else 404)
            return
        d = p.read_bytes()
        self.send_response(200)
        self.send_header('Content-Length', str(len(d)))
        self.end_headers()
        step = 262144 if any(s in self.path for s in Web.slow) else len(d) or 1
        try:
            for i in range(0, len(d), step):
                self.wfile.write(d[i:i + step])
                if step < len(d): time.sleep(0.1)
        except OSError:
            Web.cut.append(self.path)


def serve(tls=False):
    s = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Web)
    s.daemon_threads = True
    if tls:
        crt, key = TMP / 'c.pem', TMP / 'k.pem'
        subprocess.run(['openssl', 'req', '-x509', '-newkey', 'rsa:2048', '-nodes', '-days', '2', '-subj', '/CN=repo', '-keyout', key, '-out', crt], check=True, capture_output=True)
        c = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        c.load_cert_chain(crt, key)
        s.socket = c.wrap_socket(s.socket, server_side=True)
    threading.Thread(target=s.serve_forever, daemon=True).start()
    return s.server_address[1]


# ── the machine ──

class Machine:
    def __init__(self):
        self.buf, self.count = b'', 0
        ser = TMP / 'ser'
        self.q = subprocess.Popen(['qemu-system-x86_64', '-m', '1024', '-smp', '2', '-display', 'none', '-no-reboot', '-cdrom', a.iso, '-boot', 'd', '-nic', 'user,model=e1000',
                                   '-monitor', 'none', '-chardev', f'socket,id=ser,path={ser},server=on,wait=off', '-serial', 'chardev:ser']
                                  + (['-enable-kvm', '-cpu', 'host'] if KVM else ['-cpu', 'max,avx2=off']), stdout=subprocess.DEVNULL, stderr=(OUT / 'qemu.log').open('wb'))
        self.s = socket.socket(socket.AF_UNIX)
        for _ in range(200):
            try: self.s.connect(str(ser)); break
            except OSError: time.sleep(0.05)
        self.s.settimeout(0.1)

    def text(self, at): return re.sub(r'\x1b\[[0-9;?]*[A-Za-z]', '', self.buf[at:].decode(errors='replace')).replace('\r', '')

    def wait(self, rx, secs, at):
        end = time.monotonic() + secs * T
        while time.monotonic() < end:
            try: self.buf += self.s.recv(65536)
            except socket.timeout: pass
            m = re.search(rx, self.text(at))
            if m or self.q.poll() is not None: return m
        return None

    def send(self, s): self.s.sendall(s.encode())

    def cmd(self, line, secs=20):
        self.count += 1
        at = len(self.buf)
        self.send(f'{line}; echo rc-$? E{self.count}_$((40+2))\r')
        self.wait(r'E%d_42' % self.count, secs, at)
        t = self.text(at)
        return t[t.rfind('$((40+2))') + 9:]


m = Machine()
def check(what, ok, out=''):
    RES.append(bool(ok))
    print(('PASS ' if ok else 'FAIL ') + what, flush=True)
    if not ok and out: print('       ' + str(out).strip()[-1500:].replace('\n', '\n       '), flush=True)

def e(line, *want, secs=20, no=()):
    out = m.cmd(line, secs)
    miss = [w for w in want if not re.search(w, out)] + [f'not {w}' for w in no if re.search(w, out)]
    check(line if len(line) < 110 else line[:107] + '...', not miss, f'{out}\n(missing: {miss})')
    return out


try:
    key = TMP / 'repo.key'
    repo('init', D, '--key', key, '--name', 'test')
    repo('add', D, bpk('demo', '1.0', 'demolib (>= 1.1)'), bpk('demolib', '1.2'), bpk('demolib', '1.0'), bpk('needy', '1.0', 'nowhere'), bpk('other', '1.0', arch='i686'),
         bpk('huge', '1.0', size=32 << 20), bpk('bad', '1.0'))
    PUB = (D / 'repo.pub').read_text().strip()
    H, S = f'http://10.0.2.2:{serve()}', f'https://10.0.2.2:{serve(tls=True)}'

    check('starts', m.wait(r'banana@[\w-]+:[^\n]*\$ ', 120, 0), m.text(0))
    m.cmd('cd')
    e('for i in $(seq 100); do ifconfig | grep -q "inet 10.0.2.15" && break; sleep 0.1; done; service repod status', r'repod +up +process \d+ \(starts at boot\)')
    e('cat /dev/repo', 'Permission denied', 'rc-1')
    e('doas cat /dev/repo', 'busy', 'rc-1')
    e('cat /var/log/repod.log', r'\d\d packages known')
    e('apt sources', 'builtin:', re.escape(OFFICIAL) + r'  \(signed\)')

    # the official repository: a source once, and only once (this test does without it)
    restart = 'doas service repod restart; for i in $(seq 50); do [ -e /run/repod.pid ] && service repod status > /dev/null && break; sleep 0.1; done; '
    e(f'doas apt remove-repo {OFFICIAL}; {restart}apt sources; ls /var/lib/pkg', 'source removed', 'builtin:', 'official', no=[re.escape(OFFICIAL) + ' '])
    e(f'doas rm /var/lib/pkg/official; {restart}apt sources', re.escape(OFFICIAL) + r'  \(signed\)')
    e(f'doas apt remove-repo official; apt sources', 'source removed', no=[re.escape(OFFICIAL) + ' '])
    e('doas apt remove-repo official', 'is not a source', 'rc-1')
    e('doas apt add-repo official; apt sources', 'added ' + re.escape(OFFICIAL), re.escape(OFFICIAL) + r'  \(signed\)')
    e('doas apt add-repo official', 'is already a source', 'rc-1')
    e('doas apt remove-repo official; apt sources', 'source removed', no=[re.escape(OFFICIAL) + ' '])
    e('apt list | grep -c "^[a-z]" | awk \'{print ($1 > 40) ? "many" : "few"}\'', 'many')

    # a source with its key
    m.cmd('doas adduser --no-password bob')
    e(f"doas su bob -c 'apt add-repo {H} key={PUB}' < /dev/null; apt sources | grep -c {H}", r'\n0\n', no=['added'])
    e(f'doas apt add-repo {H}', 'needs its key', 'rc-1')
    e(f'doas apt add-repo {H} key={PUB}', 'added http', 'rc-0')
    e(f'doas apt add-repo {H} key={PUB}', 'already a source', 'rc-1')
    e('apt sources', re.escape(H))
    e('apt update', r'\d\d packages from 2 sources', 'rc-0', no=['failed'])
    check('   it says who it is', ('/Packages', 'BananaOS-apt/1.0') in Web.seen, Web.seen)
    e('apt show demo', r'1\.0', 'demo of the test', 'demolib')
    e('apt list | grep -c "^other "', r'\n?0\n')

    # one that needs another
    e('doas apt install demo', 'installed Demo 1.0 and 1 package it needs', 'rc-0')
    e('cat /apps/demo/data.txt /apps/demolib/data.txt; ls /var/cache/pkg/archives', r'demo 1\.0\ndemolib 1\.2\n', no=['bpk'])
    e('doas ls -ld /var/cache/pkg/archives; cat /apps/demo/.origin; echo', 'drwx------', re.escape(H))
    e('pkg list | grep "demo"', r'demo +1\.0', r'demolib +1\.2')
    e('doas apt install demo', r'already the newest version \(1\.0\)', 'rc-0')
    e('doas apt install needy', 'needy needs nowhere', 'rc-1')
    e('doas apt install other', 'not made for this computer', 'rc-1')
    e("doas su bob -c 'apt install bad' < /dev/null; ls /apps/bad", 'No such file')

    # what is not what the index says
    p = D / 'pool/bad_1.0.bpk'
    good = p.read_bytes()
    p.write_bytes(good[:-3] + b'xx\n')
    e('doas apt install bad', r'does not match the index \(SHA256\) - not installed', 'rc-1')
    p.write_bytes(good + b'more')
    e('doas apt install bad', r'bytes, the index says \d+ - not installed', 'rc-1')
    p.unlink()
    e('doas apt install bad', 'HTTP 404', 'rc-1')
    p.write_bytes(good)
    e('ls /apps/bad; doas ls -A /var/cache/pkg/archives | wc -l', 'No such file', r'\n0\n')

    # a new version; an index changed by someone else; no server
    repo('add', D, bpk('demo', '1.10', 'demolib (>= 1.1)'), bpk('demolib', '1.3'))
    e('apt update', '2 can be upgraded', 'rc-0')
    e('apt list --upgradable', r'demo .*1\.10', r'demolib .*1\.3')
    idx = (D / 'Packages').read_bytes()
    (D / 'Packages').write_bytes(idx.replace(b'demo_1.10', b'evil_6.66'))
    e('apt update', 'the signature does not match its key', no=['rc-1'])
    (D / 'Packages').write_bytes(idx)

    # the signature in it does, and the older way: Packages.sig alone
    (D / 'Packages.sig').write_text('0' * 128 + '\n')
    e('apt update', 'from 2 sources', no=['failed'])
    secret = bytes.fromhex(key.read_text().strip())
    old = idx[:idx.rindex(b'#signature ')]
    (D / 'Packages').write_bytes(old)
    e('apt update', 'the signature does not match its key')
    (D / 'Packages.sig').write_text(BR.ed25519_sign(secret, old).hex() + '\n')
    e('apt update', 'from 2 sources', no=['failed'])
    (D / 'Packages.sig').write_text(BR.ed25519_sign(secret, idx).hex() + '\n')
    (D / 'Packages').write_bytes(idx)

    # yesterday's list, well signed, once more: not taken (what is there stays)
    repo('add', D, bpk('future', '1.0'), bpk('future', '2.0', 'demolib, banana-os (>= 999999999)'), bpk('later', '1.0', 'banana-os (>= 999999999)'), bpk('soon', '1.0', 'banana-os (>= 5), later'))
    e('apt update; apt list | grep -c "^future "', 'from 2 sources', r'\n1\n', no=['failed'])
    new = (D / 'Packages').read_bytes(), (D / 'Packages.sig').read_bytes()
    (D / 'Packages').write_bytes(idx)
    e('apt update; apt list | grep -c "^future "; ls /var/lib/pkg/lists', 'from 2 sources', r'\n1\n', no=['failed', 'source[0-9]'])      # (a cache's, of a minute ago)
    old = re.sub(rb'# Serial: \d+', b'# Serial: 1700000000', old)
    (D / 'Packages').write_bytes(old + b'#signature ' + BR.ed25519_sign(secret, old).hex().encode() + b'\n')
    e('apt update; apt list | grep -c "^future "', 'its list is older than the one there is', r'\n1\n')
    (D / 'Packages').write_bytes(new[0])

    # what needs a newer system: said, or the version before it
    e('doas apt install future; cat /apps/future/data.txt', 'installed Future 1.0', r'future 1\.0\n', no=[r'2\.0'])
    e('doas apt install later', 'later needs a newer Banana OS than this one', 'update', 'rc-1')
    e('doas apt install soon', 'soon needs later, which needs a newer Banana OS', 'rc-1')
    repo('remove', D, 'soon')
    repo('add', D, bpk('soon', '1.1', 'banana-os (>= 5) , demolib'))
    e('apt update; apt show soon; doas apt install soon', r'Depends: demolib\n', 'installed Soon 1.1', 'rc-0', no=['failed'])
    e('doas apt remove soon future; doas apt autoremove; ls /apps | grep -c "soon\\|future"', 'removed Soon', 'removed Future', r'\n0\n')

    # two keys: the repository's, and one for the day that is lost
    spare, third = os.urandom(32), os.urandom(32)
    pub = BR.ed25519_public(spare).hex()
    e(f'doas apt remove-repo {H}; doas apt add-repo {H} key={PUB},{pub[:-1]}', 'a key is 64 hex digits', 'rc-1')
    e(f'doas apt add-repo {H} key={PUB} key={pub}; grep {H} /etc/pkg/sources.list; apt update', f'key={PUB},{pub}', 'from 2 sources', no=['failed'])
    for k, what in (spare, 'from 2 sources'), (third, 'the signature does not match its key'):
        (TMP / 'k').write_text(k.hex() + '\n')
        conf = json.loads((D / '.banana-repo.json').read_text())
        (D / '.banana-repo.json').write_text(json.dumps({**conf, 'key': str(TMP / 'k')}))
        repo('index', D)
        e('apt update', what)
        (D / '.banana-repo.json').write_text(json.dumps(conf))
    repo('index', D)
    e(f'doas apt remove-repo {H}; doas apt add-repo {H} key={PUB}; apt update', 'from 2 sources', no=['failed'])

    Web.down = True
    e('apt update', 'one failed: ' + re.escape(H) + r' - HTTP 503')
    Web.down = False
    e('apt show demo', r'1\.10')
    e('doas apt upgrade', '2 upgraded', 'rc-0', secs=40)
    e('cat /apps/demo/data.txt /apps/demolib/data.txt', r'demo 1\.10\ndemolib 1\.3\n')
    e('doas apt remove demo; doas apt autoremove; ls /apps | grep -c demo', 'remove', r'\n0\n')

    # a long download: seen, by a process without rights; Ctrl+C ends it
    Web.slow.add('huge')
    at = len(m.buf)
    m.send('doas apt install huge\r')
    check('a download shows', m.wait(r'Downloading huge', 20, at), m.text(at))
    time.sleep(1)
    m.send('\x03')
    check('   Ctrl+C', m.wait(r'\^C[^$]*\$ $', 10, at), m.text(at))
    end = time.monotonic() + 10 * T
    while time.monotonic() < end and not Web.cut: time.sleep(0.1)
    check('   the server sees it end', Web.cut, Web.seen[-3:])
    e('sleep 0.5; ls /apps/huge; tail -1 /var/log/repod.log', 'No such file', 'install huge: .*stopped')
    m.cmd('(doas apt install huge > out.txt 2>&1; echo rc-$? >> out.txt) & sleep 3')
    e('for p in /proc/[0-9]*; do grep -qa -- "--get" $p/cmdline 2>/dev/null && grep "Uid\\|Gid" $p/status; done', r'Uid:\s+65534\s+65534', r'Gid:\s+65534\s+65534')
    e('doas apt install bad', 'another install or update is running', 'rc-1')
    e('apt show huge', r'huge of the test')
    # its program killed meanwhile: said, and another one goes on
    e('P=$(cat /run/repod.pid); doas kill -9 $P; for i in $(seq 100); do N=$(cat /run/repod.pid 2>/dev/null); [ "$N" -gt "$P" ] 2>/dev/null && break; sleep 0.1; done; cat out.txt', r'service repod', 'rc-1')
    Web.slow.clear()
    e('doas apt install huge; ls -l /apps/huge/big.bin', 'installed Huge 1.0|Huge 1.0', '33554432', 'rc-0', secs=60)
    e('doas apt reinstall huge', 'rc-0', secs=60)

    # without it: said at once, and the list stays
    e('doas service repod stop; service repod status', r'repod +down')
    t0 = time.monotonic()
    e('apt update', 'does not run', 'service repod', 'rc-1', secs=15)
    check('   soon', time.monotonic() - t0 < 14 * T, time.monotonic() - t0)         # (it waits 10 s in the first minute after the boot, then 1.5)
    e('apt list | grep "^huge "; doas apt remove huge', 'huge', 'does not run', 'rc-1')
    e('doas service repod start; for i in $(seq 50); do service repod status > /dev/null && break; sleep 0.1; done; doas apt install bad', 'rc-0')
    e('cat /apps/bad/data.txt', r'bad 1\.0')

    # HTTPS, a server that sends elsewhere, sources.list by hand, a folder
    e(f'doas apt remove-repo {H}; doas sh -c "echo repo {S} key={PUB} >> /etc/pkg/sources.list; echo repo {H}/moved key={PUB} >> /etc/pkg/sources.list"; apt sources', re.escape(S), 'moved')
    e('apt update', 'from 3 sources', no=['failed'], secs=40)
    e('doas apt install demo', 'and 1 package it needs', secs=40)
    e(f'doas apt remove-repo {S}; doas apt remove-repo {H}/moved', r'source removed[^$]*source removed')
    e('mkdir -p folder; cp /usr/share/extras/threads.bpk folder; doas apt add-repo file:///home/banana/folder; apt update', 'from 2 sources', no=['failed'])
    e('doas apt reinstall threads; threads | head -3', 'rc-0', secs=40)
    # (the system's own packages have no source)
    e('cat /apps/threads/.origin 2>&1 || echo of-the-system', r'of-the-system|file:///home/banana/folder')
    e(f'doas apt add-repo {H} key={"0" * 64}; apt update', 'the signature does not match its key')

    # the installer (apps/repod/inst.c): a ZIP of a package unpacked, one of the image's
    # own apps replaced, a power cut's remains, a file that is no package
    repo('add', D, bpk('grove', '1.0', zipped={'one.txt': b'first', 'sub/two.txt': b'second' * 20000, 'LICENSES/free.txt': b'free'}, extra={'COPYING': b'free too'}, unpack='grove.zip:/usr/share/grove', bin='grove,trunk'),
         bpk('music', '99.0'))
    e(f'doas apt remove-repo {H}; doas apt add-repo {H} key={PUB}; apt update', 'added', 'rc-0', no=['failed'])
    e('doas apt install grove', 'installed Grove 1.0', '3 files in /usr/share/grove', 'rc-0')
    e('cat /usr/share/grove/one.txt; wc -c < /usr/share/grove/sub/two.txt; readlink /bin/grove /bin/trunk /usr/share/licenses/grove/COPYING /usr/share/licenses/grove/LICENSES; ls /apps/grove', r'first120000\n/apps/grove/app-x86_64\n/apps/grove/app-x86_64\n/apps/grove/COPYING\n/usr/share/grove/LICENSES\n', no=['zip'])
    e('pkg verify grove', '1 checked, 0 damaged', 'rc-0', no=['missing'])
    # (a link to a folder of the image: nothing in it can change, whoever asks)
    e('readlink /apps/music; touch /apps/music/x', '/system/apps/music', 'Read-only file system', 'rc-1')
    e('doas sh -c "mkdir /apps/music/d; rm /apps/music/manifest; mv /apps/music/manifest /apps/music/m; chmod 777 /apps/music/manifest; echo x > /apps/music/manifest" 2>&1 | grep -c Read-only', r'\n5\n')
    e('stat -c %U:%a /apps/music/manifest', r'root:444')
    e('doas apt install music; cat /apps/music/data.txt; readlink /apps/music; echo rl-$?', r'music 99\.0\nrl-1\n', secs=40)
    e('doas apt remove grove music; ls -d /usr/share/grove /apps/music /apps/grove /bin/grove /bin/trunk 2>&1 | grep -c "No such"', 'removed Grove', 'removed Music', r'\n5\n')
    e('doas pkg remove notepad; ls -d /apps/notepad; ls /system/apps/notepad | grep -c app-', 'removed Notepad', 'No such file', r'\n1\n')
    e('doas apt install notepad; readlink /apps/notepad; cat /etc/builtin-apps-skip', 'installed Notepad', '/system/apps/notepad', no=[r'\nnotepad\n'], secs=40)
    e(f'curl -s {H}/pool/grove_1.0.bpk -o t.bpk; doas pkg install t.bpk', 'installed Grove 1.0', 'rc-0')
    e('head -c 900 t.bpk > cut.bpk; doas pkg install cut.bpk; pkg list | grep " grove "', 'damaged package', r'1\.0')
    e('doas sh -c "mkdir /apps/.ghost.new /apps/.grove.old; echo x > /apps/.ghost.new/x; mv /apps/grove/* /apps/grove/.files /apps/.grove.old; rmdir /apps/grove"; doas service repod restart; '
      'for i in $(seq 50); do [ -e /run/repod.pid ] && service repod status > /dev/null && break; sleep 0.1; done; sleep 0.5; ls -A /apps | grep "^[.]"; cat /apps/grove/data.txt', r'grove 1\.0', no=['ghost'])
    e('doas pkg remove ../apps/grove; pkg list | grep " grove "', 'not installed', r'1\.0')

    # idle, it sleeps
    out = m.cmd('P=$(cat /run/repod.pid); u() { cut -d" " -f14,15 /proc/$P/stat; }; u; sleep 3; u')
    g = re.findall(r'^(\d+) (\d+)$', out, re.M)
    check('idle, it uses no processor time', len(g) == 2 and sum(map(int, g[1])) - sum(map(int, g[0])) <= 1, out)
    e('dmesg | grep -ic "page fault\\|panic"', r'\b0\b')
finally:
    m.q.kill()
    (OUT / 'serial.log').write_bytes(m.buf)
    shutil.rmtree(TMP, ignore_errors=True)
print(f'{sum(RES)}/{len(RES)} passed')
sys.exit(0 if RES and all(RES) else 1)

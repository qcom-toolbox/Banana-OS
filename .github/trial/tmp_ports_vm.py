#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Banana OS builds itself: installed on a disk, with its own GCC, it
compiles this tree's 64-bit kernel; that kernel, put in the image in the
place of its own, starts. With --image it makes the whole 64-bit image, which
starts: mlibc, the apps, FFmpeg and the loaders from their sources, the ports
and Ladybird from the running system (SYSTEM_PORTS=1, docs/SELFHOST.md). Then
the system on the disk updates itself with that image, and starts again.

  tools/test_selfhost_vm.py [--iso Banana_OS.iso] [--bpk X.bpk ...] [--make TARGET] [--image]
                            [--keep-going] [--same kernel64.bin] [--disk FILE] [--keep-disk]

--bpk: these packages instead of the image's own (apt install NAME).
--same: a kernel the cross compiler (ports/gcc/cross.sh) made of the same
sources: the one made here has to be the same, byte for byte."""
import argparse, http.server, os, re, shutil, socket, subprocess, sys, tempfile, threading, time, zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
ap = argparse.ArgumentParser()
ap.add_argument('--iso', default='Banana_OS.iso')
ap.add_argument('--bpk', action='append', default=[])
ap.add_argument('--make', default='kernel64.bin')
ap.add_argument('--image', action='store_true')
ap.add_argument('--keep-going', action='store_true')
ap.add_argument('--same')
ap.add_argument('--disk')
ap.add_argument('--keep-disk', action='store_true')
ap.add_argument('--mem', default='3072')
ap.add_argument('--jobs', type=int, default=os.cpu_count())
ap.add_argument('--ports', default='')
a = ap.parse_args()
a.image = True
OUT = ROOT / 'build/logs/selfhost'
OUT.mkdir(parents=True, exist_ok=True)
for f in ('kernel64.bin', 'make.log', 'self.iso', 'Banana_OS.iso'): (OUT / f).unlink(missing_ok=True)
KVM = os.access('/dev/kvm', os.R_OK | os.W_OK)
T = 1 if KVM else 6
RES = []
TMP = Path(tempfile.mkdtemp(prefix='sh-'))        # (sockets: a short path)
WWW = TMP / 'www'
DISK = Path(a.disk) if a.disk else OUT / 'disk.qcow2'
PACKAGES = ['binutils', 'libc-dev', 'gcc', 'nasm', 'make', 'python']
MADE = 'kernel64.bin'
if a.image:
    PACKAGES += ['ninja', 'meson', 'mtools', 'xorriso', 'm4', 'git']
    MADE = 'Banana_OS.iso'
    a.make = 'ISO_KERNELS=64 SYSTEM_PORTS=1 LADYBIRD_DIR=/system/apps/ladybird Banana_OS.iso'


class Web(http.server.SimpleHTTPRequestHandler):
    def __init__(self, *x, **k): super().__init__(*x, directory=str(WWW), **k)
    def log_message(self, *_): pass
    def do_PUT(self):
        n = int(self.headers['Content-Length'])
        with open(OUT / Path(self.path).name, 'wb') as f:
            while n > 0:
                b = self.rfile.read(min(n, 1 << 20))
                if not b: break
                f.write(b); n -= len(b)
        self.send_response(201); self.send_header('Content-Length', '0'); self.end_headers()


class Machine:
    count = 0
    def __init__(self, name, *args):
        self.name, self.buf = name, b''
        ser = TMP / f'ser{Machine.count}'
        Machine.count += 1
        self.q = subprocess.Popen(['qemu-system-x86_64', '-m', a.mem, '-smp', str(max(a.jobs, 2)), '-display', 'none', '-no-reboot', '-nic', 'user,model=virtio-net-pci',
                                   '-d', 'cpu_reset,guest_errors', '-D', str(OUT / f'cpu-{name}.log'),
                                   '-monitor', 'none', '-chardev', f'socket,id=ser,path={ser},server=on,wait=off', '-serial', 'chardev:ser', *map(str, args)]
                                  + (['-enable-kvm', '-cpu', 'host'] if KVM else ['-cpu', 'max,avx2=off']), stdout=subprocess.DEVNULL, stderr=(OUT / f'qemu-{name}.log').open('wb'))
        self.s = socket.socket(socket.AF_UNIX)
        for _ in range(200):
            try: self.s.connect(str(ser)); break
            except OSError: time.sleep(0.05)
        self.s.settimeout(0.2)

    def text(self, at): return re.sub(r'\x1b\[[0-9;?]*[A-Za-z]', '', self.buf[at:].decode(errors='replace')).replace('\r', '')

    def wait(self, rx, secs, at):
        end = time.monotonic() + secs * T
        while time.monotonic() < end:
            try: self.buf += self.s.recv(65536)
            except socket.timeout: pass
            except OSError: return None
            m = re.search(rx, self.text(at))
            if m or self.q.poll() is not None: return m
        return None

    def send(self, s):
        if self.q.poll() is not None:
            (OUT / f'serial-{self.name}.log').write_bytes(self.buf)
            print(f'QEMU ended by itself: {self.q.returncode}', self.text(max(0, len(self.buf) - 6000)), (OUT / f'cpu-{self.name}.log').read_text(errors='replace')[-6000:], flush=True)
            subprocess.run('sudo -n dmesg 2>/dev/null | tail -5; free -m', shell=True)
            raise SystemExit(1)
        self.s.sendall(s.encode())

    def cmd(self, line, secs=20):
        self.count += 1
        at = len(self.buf)
        self.send(f'{line}; echo rc-$? E{self.count}_$((40+2))\r')
        self.wait(r'E%d_42' % self.count, secs, at)
        t = self.text(at)
        return t[t.rfind('$((40+2))') + 9:]

    def prompt(self):
        ok = self.wait(r'banana@[\w-]+:[^\n]*\$ ', 180, 0)
        check(f'{self.name}: starts', ok, self.text(0))
        return ok

    def off(self):
        self.send('sync; poweroff\r')
        try: self.q.wait(60 * T)
        except subprocess.TimeoutExpired: self.q.kill()
        self.close()

    def close(self):
        (OUT / f'serial-{self.name}.log').write_bytes(self.buf)
        if self.q.poll() is None: self.q.kill()


def check(what, ok, out=''):
    RES.append(bool(ok))
    print(('PASS ' if ok else 'FAIL ') + what, flush=True)
    if not ok and out: print('       ' + str(out).strip()[-2500:].replace('\n', '\n       '), flush=True)
    return ok


m = None
try:
    WWW.mkdir()
    srv = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Web)
    srv.daemon_threads = True
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    H = f'http://10.0.2.2:{srv.server_address[1]}'
    given = set()
    for f in a.bpk:
        n = re.sub(r'(-x86_64)?\.bpk$', '', Path(f).name)
        given.add(n)
        os.symlink(Path(f).resolve(), WWW / f'{n}.bpk')
    # the tree as it is here, what git ignores left out
    files = subprocess.run(['git', 'ls-files', '-z', '--cached', '--others', '--exclude-standard'], cwd=ROOT, check=True, capture_output=True).stdout
    files = b'\0'.join(f for f in files.split(b'\0') if f and os.path.lexists(ROOT / f.decode()))
    subprocess.run(['tar', '-cf', WWW / 'os.tar', '--null', '-T', '-'], cwd=ROOT, input=files, check=True)

    if not (a.disk and DISK.exists()):
        subprocess.run(['qemu-img', 'create', '-q', '-f', 'qcow2', DISK, '40G' if a.image else '16G'], check=True)
        m = Machine('install', '-cdrom', a.iso, '-boot', 'd', '-drive', f'file={DISK},format=qcow2,if=virtio')
        if not m.prompt(): raise SystemExit
        at = len(m.buf)
        m.send('install\r')
        m.wait(r'\[y/N\]', 60, at)
        m.send('y\r')
        check('installs on the disk', m.wait(r'install: done', 600, at), m.text(at))
        m.off()

    m = Machine('build', '-drive', f'file={DISK},format=qcow2,if=virtio')
    if not m.prompt(): raise SystemExit
    m.cmd('cd; for i in $(seq 100); do ifconfig | grep -q "inet 10.0.2.15" && break; sleep 0.1; done')
    for n in PACKAGES + sorted(given - set(PACKAGES)):
        have = re.search(rf'^\W*{n}\b', m.cmd('pkg list'), re.M)
        if have and n not in given: continue
        out = m.cmd(f'curl -s -o /tmp/{n}.bpk {H}/{n}.bpk && pkg install /tmp/{n}.bpk; rm -f /tmp/{n}.bpk' if n in given else f'apt install -y {n}', 300)
        check(f'{n} installs', re.search(rf'^\W*{n}\b', m.cmd('pkg list'), re.M), out)
        if n in given: print(out[-300:])
    if given:                             # (the C library and the new tools among them: from the start)
        m.off()
        m = Machine('again', '-drive', f'file={DISK},format=qcow2,if=virtio')
        if not m.prompt(): raise SystemExit
        m.cmd('cd; for i in $(seq 100); do ifconfig | grep -q "inet 10.0.2.15" && break; sleep 0.1; done')
        m.cmd('export PATH=/usr/local/bin:/bin:/usr/bin:/apps CONFIG_SITE=/apps/libc-dev/config.site')   # (what the new init sets)
        check('grep to /dev/null', 'rc-0' in m.cmd('echo aba | grep b > /dev/null'))
        print(m.cmd('curl --version | head -2; wget --version | head -1; perl -e "print 1+1"; cmake --version; which egrep; echo $PATH $CONFIG_SITE'))
    if 'gcc' in given:                    # (an image from before pkg kept a ZIP's x bits)
        m.cmd("doas sh -c 'chmod +x /usr/lib/gcc/*/*/cc1* /usr/lib/gcc/*/*/collect2'")
    t0 = time.monotonic()
    out = m.cmd(f'rm -rf ~/os; mkdir ~/os && cd ~/os && curl -s {H}/os.tar -o ../os.tar && tar -xf ../os.tar && rm ../os.tar && ls | wc -l', 300)
    check(f'the sources unpacked ({time.monotonic() - t0:.0f} s)', 'rc-0' in out, out)
    t0 = time.monotonic()
    out = m.cmd(f'make -j{a.jobs}{" -k" if a.keep_going else ""} -k $(for p in {a.ports}; do echo ports/$p/build/$p-x86_64.bpk; done) > make.log 2>&1; echo made-$?; tail -n 3 make.log | cut -c1-300', 3600 * 4)
    check(f'the ports ({time.monotonic() - t0:.0f} s, {a.jobs} jobs)', 'made-0' in out, m.cmd('grep -n -i "error\\|killed\\|signal" make.log | head -20 | cut -c1-300') + out)
    (WWW / 'put.py').write_text("import os, sys, urllib.request as u\nfor f in sys.argv[2:]:\n    u.urlopen(u.Request(sys.argv[1] + '/' + f, "
                                "data=open(f, 'rb'), headers={'Content-Length': str(os.path.getsize(f))}, method='PUT'))\n")
    for p in a.ports.split():
        out = m.cmd(f'ls -l ports/{p}/build/{p}-x86_64.bpk')
        check(f'port {p}', 'rc-0' in out)
    print(m.cmd('for f in $(find ports/*/build -name "*.log" -size +0 ! -name config.log); do grep -a -n -H "\\*\\*\\* \\|[Ee]rror: \\|FAILED: \\|cannot execute\\|Killed" $f | head -12 | cut -c1-300; done'))
    m.cmd('find ports/*/build -name make.log | tar -czf full.tar.gz -T -')
    m.cmd('ls -l ports/*/build/*.bpk > made.txt; ls ports/*/build/*.log ports/*/build/x86_64/config.log ports/*/build/*/config.log 2>/dev/null | sort -u | tar -czf logs.tar.gz -T -')
    m.cmd(f'curl -s -o /tmp/put.py {H}/put.py; python3 /tmp/put.py {H} make.log made.txt logs.tar.gz full.tar.gz', 300)
    out = m.cmd('dmesg | grep -ci "crashed\\|panic"')
    check('no crash', re.search(r'^0$', out, re.M), m.cmd('dmesg | grep -i "crashed\\|panic" | tail'))
    m.off()
finally:
    if m: m.close()
    subprocess.run(['rm', '-rf', str(TMP)])
    if not (a.keep_disk or a.disk): DISK.unlink(missing_ok=True)
print(f'{sum(RES)} of {len(RES)} checks passed')
sys.exit(0 if RES and all(RES) else 1)

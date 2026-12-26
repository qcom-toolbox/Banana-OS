#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""An installed system whose memory runs out, in QEMU: programs that ask for
more than there is (tools/tests/memstress.c - each checks what it wrote), so
that apps' pages are compressed, written to the swap area and read back while
they fork, map, unmap and write files. Nothing may be read back wrong, the
kernel must not stop, and after it the system answers and has its memory back.

  tools/test_memory_vm.py [--iso Banana_OS.iso] [--mem 1024] [--smp 4] [--procs 8] [--each MB] [--secs 120]
                          [--disk FILE: installed already]

--each: what every program fills (default: 1.6 times the memory in all)."""
import argparse, http.server, os, re, shutil, socket, subprocess, sys, tempfile, threading, time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser()
ap.add_argument('--iso', default='Banana_OS.iso')
ap.add_argument('--mem', type=int, default=1024)
ap.add_argument('--smp', default='4')
ap.add_argument('--procs', type=int, default=8)
ap.add_argument('--each', type=int)
ap.add_argument('--secs', type=int, default=120)
ap.add_argument('--disk')
a = ap.parse_args()
EACH = a.each or a.mem * 8 // 5 // a.procs
OUT = ROOT / 'build/logs/memory'
OUT.mkdir(parents=True, exist_ok=True)
KVM = os.access('/dev/kvm', os.R_OK | os.W_OK)
T = 1 if KVM else 6
RES = []
TMP = Path(tempfile.mkdtemp(prefix='mem-'))          # (sockets: a short path)
DISK = Path(a.disk) if a.disk else OUT / 'disk.qcow2'
(TMP / 'app').mkdir()                                # (with the SDK's own small libc: CI has no mlibc here)
shutil.copy(ROOT / 'tools/tests/memstress.c', TMP / 'app')
(TMP / 'app/Makefile').write_text(f'APP = memstress\nTITLE = memstress\nVERSION = 1.0\nTYPE = console\nDESCRIPTION = test\nAUTHOR = test\nSRCS = memstress.c\nBANANA_LIBC = sdk\ninclude {ROOT}/sdk/banana.mk\n')
subprocess.run(['make', '-s', '-C', str(TMP / 'app'), 'memstress-x86_64.bpk'], check=True, stdout=subprocess.DEVNULL)
(TMP / 'www').mkdir()
shutil.copy(next((TMP / 'app').rglob('app-x86_64')), TMP / 'www/memstress')


class Web(http.server.SimpleHTTPRequestHandler):
    def __init__(self, *x, **k): super().__init__(*x, directory=str(TMP / 'www'), **k)
    def log_message(self, *_): pass


class Machine:
    count = 0
    def __init__(self, name, *args):
        self.name, self.buf = name, b''
        ser = TMP / f'ser-{name}'
        self.q = subprocess.Popen(['qemu-system-x86_64', '-m', str(a.mem), '-smp', a.smp, '-display', 'none', '-no-reboot', '-nic', 'user,model=virtio-net-pci',
                                   '-drive', f'file={DISK},format=qcow2,if=virtio', '-d', 'cpu_reset,guest_errors', '-D', str(OUT / f'cpu-{name}.log'),
                                   '-monitor', 'none', '-chardev', f'socket,id=ser,path={ser},server=on,wait=off', '-serial', 'chardev:ser', *map(str, args)]
                                  + (['-enable-kvm', '-cpu', 'host'] if KVM else ['-cpu', 'max,avx2=off']), stdout=subprocess.DEVNULL, stderr=(OUT / f'qemu-{name}.log').open('wb'))
        self.s = socket.socket(socket.AF_UNIX)
        for _ in range(200):
            try: self.s.connect(str(ser)); break
            except OSError: time.sleep(0.05)
        self.s.settimeout(0.2)

    def text(self, at=0): return re.sub(r'\x1b\[[0-9;?]*[A-Za-z]', '', self.buf[at:].decode(errors='replace')).replace('\r', '')

    def wait(self, rx, secs, at=0):
        end = time.monotonic() + secs * T
        while time.monotonic() < end:
            try: self.buf += self.s.recv(65536)
            except socket.timeout: pass
            except OSError: return None
            t = self.text(at)
            m = re.search(rx, t)
            if m or self.q.poll() is not None: return m
            if 'PANIC' in t and re.search(r'PANIC[\s\S]*(halted|Reset|CR4|Stack)', t):
                time.sleep(2)
                try: self.buf += self.s.recv(1 << 20)
                except OSError: pass
                return None
        return None

    def cmd(self, line, secs=20):
        self.count += 1
        at = len(self.buf)
        try: self.s.sendall(f'{line}; echo rc-$? E{self.count}_$((40+2))\r'.encode())
        except OSError: return ''
        self.wait(r'E%d_42' % self.count, secs, at)
        t = self.text(at)
        return t[t.rfind('$((40+2))') + 9:]

    def end(self, off=True):
        if off and self.q.poll() is None:
            try:
                self.s.sendall(b'sync; poweroff\r')
                self.q.wait(60 * T)
            except (OSError, subprocess.TimeoutExpired): pass
        if self.q.poll() is None: self.q.kill()
        (OUT / f'serial-{self.name}.log').write_bytes(self.buf)


def check(what, ok, out=''):
    RES.append(bool(ok))
    print(('PASS ' if ok else 'FAIL ') + what, flush=True)
    if not ok and out: print('       ' + str(out).strip()[-5000:].replace('\n', '\n       '), flush=True)
    return ok


PROMPT = r'banana@[\w-]+:[^\n]*\$ '
m = None
try:
    srv = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Web)
    srv.daemon_threads = True
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    if not (a.disk and DISK.exists()):
        subprocess.run(['qemu-img', 'create', '-q', '-f', 'qcow2', DISK, '24G'], check=True)
        m = Machine('install', '-cdrom', a.iso, '-boot', 'd')
        if not check('the live CD starts', m.wait(PROMPT, 180), m.text()): raise SystemExit
        at = len(m.buf)
        m.s.sendall(b'install\r')
        m.wait(r'\[y/N\]', 60, at)
        m.s.sendall(b'y\r')
        if not check('installs on the disk', m.wait(r'install: done', 600, at), m.text(at)): raise SystemExit
        m.end()
    m = Machine('run')
    if not check('starts from the disk', m.wait(PROMPT, 180), m.text()): raise SystemExit
    m.cmd('cd; for i in $(seq 100); do ifconfig | grep -q "inet 10.0.2.15" && break; sleep 0.1; done')
    m.cmd(f'curl -s -o ~/memstress http://10.0.2.2:{srv.server_address[1]}/memstress; chmod +x ~/memstress')
    m.wait('copied from the image', 0.1)
    used = lambda: int((re.search(r'Mem:\s+\d+\s+(\d+)', m.cmd('free -m', 60)) or [0, -1])[1])
    before = used()
    t0 = time.monotonic()
    out = m.cmd(f'~/memstress {a.procs} {EACH} {a.secs}', a.secs * 6 + 300)
    d = re.search(r'memstress-done (\d+) ok, (\d+) not', out)
    print(f'       {a.procs} programs of {EACH} MB in {a.mem} MB, {time.monotonic() - t0:.0f} s: {d[0] if d else "no end"}')
    check('the programs end', d, m.text()[-5000:])
    check('nothing read back wrong', d and 'WRONG' not in out, out[-1500:])
    check('most of them were kept', d and int(d[1]) * 2 >= a.procs, out[-3000:])
    time.sleep(3)
    print('       ' + m.cmd('dmesg | grep "zswap: memory low" | tail -n 3').strip().replace('\n', '\n       '))
    print('       ' + m.cmd('dmesg | grep "without letting" | sort -t" " -k7 -n | tail -n 5').strip().replace('\n', '\n       '))
    after = used()
    check(f'its memory is back ({before} MB in use before, {after} after)', 0 <= after < before + a.mem // 6, m.cmd('free -m'))
    out = m.cmd('selftest heap', 120)
    check('the kernel\'s heap is in order', re.search(r'\d+ passed, 0 failed', out), out)
    m.end()
finally:
    if m: m.end(False)
    shutil.rmtree(TMP, ignore_errors=True)
    if not a.disk: DISK.unlink(missing_ok=True)
print(f'{sum(RES)} of {len(RES)} checks passed')
sys.exit(0 if RES and all(RES) else 1)

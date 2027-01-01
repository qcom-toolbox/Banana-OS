#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""install, update, repair and checkmedium (apps/setup, /proc/setup), in QEMU:

live CD, two blank disks: the medium checked; the questions cancelled (which
disk, Continue); installed on the second disk; then `update` says it is the
same, `repair` marks the apps; another user may not. The CD taken out after
that: its commands still run, they are the disk's.
the installed disk, started: it runs from it; `repair` on itself; `update`
refuses a file that is no ISO; a named pipe made on it is still one after a
restart; with --other ISO (another build) in the drive,
`update` compares and writes it.
the live CD again, with that disk: `repair` marks its apps; restarted from
there with the CD left in the drive, the disk starts.

  tools/test_setup_vm.py [--iso Banana_OS.iso] [--other OTHER.iso]"""
import argparse, os, re, socket, subprocess, sys, time
from pathlib import Path

ap = argparse.ArgumentParser()
ap.add_argument('--iso', default='Banana_OS.iso')
ap.add_argument('--other')
a = ap.parse_args()
OUT = Path(__file__).resolve().parents[1] / 'build/logs/setup'
OUT.mkdir(parents=True, exist_ok=True)
KVM = os.access('/dev/kvm', os.R_OK | os.W_OK)
T = 1 if KVM else 5
RES = []


def check(what, ok, out=''):
    RES.append((what, bool(ok)))
    print(('PASS ' if ok else 'FAIL ') + what, flush=True)
    if not ok and out: print('       ' + out.strip()[-900:].replace('\n', '\n       '))
    return ok


class VM:
    def __init__(self, name, *args):
        self.name, self.buf, self.n = name, b'', 0
        sock = OUT / f'{name}.sock'
        sock.unlink(missing_ok=True)
        self.q = subprocess.Popen(['qemu-system-x86_64', *(['-accel', 'kvm', '-cpu', 'host'] if KVM else ['-cpu', 'max,avx2=off']), '-smp', '2', '-m', '2G',
                                   '-vga', 'std', '-display', 'none', '-nic', 'none', '-monitor', f'unix:{sock}-m,server,nowait', '-serial', f'unix:{sock},server,nowait', *args])
        for _ in range(100):
            if sock.exists(): break
            time.sleep(0.1)
        self.s = socket.socket(socket.AF_UNIX)
        self.s.connect(str(sock))
        self.s.settimeout(0.1)

    def monitor(self, line):
        with socket.socket(socket.AF_UNIX) as m:
            m.connect(str(OUT / f'{self.name}.sock-m'))
            m.sendall(line.encode() + b'\n')
            time.sleep(1)

    def read(self):
        try: d = self.s.recv(65536)
        except socket.timeout: return
        except OSError: d = b''
        if not d: time.sleep(0.1)
        self.buf += d

    def text(self, at): return re.sub(r'\x1b\[[0-9;?]*[A-Za-z]', '', self.buf[at:].decode(errors='replace')).replace('\r', '')

    def wait(self, rx, secs, at):
        end = time.monotonic() + secs * T
        while time.monotonic() < end:
            self.read()
            m = re.search(rx, self.text(at))
            if m or self.q.poll() is not None: return m
        return None

    def boot(self): return check(f'{self.name}: starts', self.wait(r'banana@[\w-]+:[^\n]*\$ ', 180, 0), self.text(0))

    def cmd(self, line, *talk, secs=30):
        """the line's output; talk: (what it asks, what to type)..."""
        self.n += 1
        at = len(self.buf)
        self.s.sendall(f'{line}; echo rc-$? E{self.n}_$((40+2))\r'.encode())
        done = r'E%d_42' % self.n
        for ask, key in talk:
            m = self.wait(f'(?s){ask}|{done}', secs, at)
            if not m or re.fullmatch(done, m[0]): break
            time.sleep(0.7)                                  # (an Enter at once is not an answer)
            self.s.sendall(key.encode())
        self.wait(done, secs, at)
        t = self.text(at)
        return t[t.rfind('$((40+2))') + 9:]

    def expect(self, line, *want, talk=(), secs=30):
        out = self.cmd(line, *talk, secs=secs)
        for w in want: check(f'{self.name}: {line}: {w}', re.search(w, out), out)
        return out

    def end(self):
        self.cmd('sync')
        self.q.kill()
        self.q.wait()
        (OUT / f'{self.name}.log').write_bytes(self.buf)


disks = [OUT / 'one.img', OUT / 'two.img']
for d in disks:
    d.unlink(missing_ok=True)
    with open(d, 'wb') as f: f.truncate(4 << 30)
drive = lambda d: ['-drive', f'file={d},format=raw,if=none,id=d{d.stem},cache=unsafe', '-device', f'virtio-blk-pci,drive=d{d.stem}']

v = VM('live', '-cdrom', a.iso, '-boot', 'd', *drive(disks[0]), *drive(disks[1]))
if v.boot():
    v.expect('checkmedium', r'reading the Banana OS CD', r'checkmedium: OK - ', 'rc-0', secs=120)
    v.expect('install', r'\[1\][^\n]*4096 MB', r'\[2\]', r'install: cancelled\.', 'rc-1', talk=[('Which disk', '\r')])
    v.expect('install', r'No disk 7', r'install: cancelled\.', 'rc-1', talk=[('Which disk', '7\r'), ('No disk 7', '\x03')])
    v.expect('install 9', r'no such disk number', 'rc-1')
    v.expect('install --minimal --big', r'usage: install', 'rc-2')
    v.expect('install 2 --minimal', r'This will ERASE', r'Apps: Minimal', r'install: cancelled\.', 'rc-1', talk=[('Continue', 'n')])
    v.expect('update', r'no disk with Banana OS installed', 'rc-1')
    v.expect('install 2', r'Apps: Full', r'install: wrote \d+ MB in', r'install: done\.', 'rc-0', talk=[('Continue', 'y')], secs=400)
    v.expect('install 2', r'\[2\] \(Banana OS\)', r'KEEP them', 'rc-1', talk=[('Continue', '\r')])
    v.expect('update', r'update: from the CD', r'compared \d+ MB', r'already the same', 'rc-0', secs=300)
    v.expect('repair', r'Repair Banana OS on this disk', r'will be installed again at the next start from the disk', 'rc-0', talk=[(r'kept\. \[y/N\]', 'y')], secs=300)
    v.expect('adduser --no-password lea | tail -1', 'uid 1001')
    v.expect("doas su lea -c 'install 1'", r'doas: ', 'rc-1')
    v.expect("doas su lea -c 'echo install 0 0 > /proc/setup'", 'ermission denied')
    v.cmd('doas deluser lea')                                # (what a live session changes after it installed goes to that disk too)
    v.expect('ls -l /apps | grep -c " -> "', r'\n0\n')
    v.monitor('eject -f ide1-cd0')
    v.expect('cal 2 2027; factor 2027; uptime', r'February 2027', r'2027: 2027', r'load average', 'rc-0')
    v.end()

v = VM('installed', *drive(disks[1]), *(['-cdrom', a.other] if a.other else []), '-boot', 'c')
if v.boot():
    v.expect('grep live /proc/setup', r'live 0 installed 1')
    v.expect('df / | tail -1', r'/dev/')
    v.expect('mkfifo -m 620 ~/pipe && ln ~/pipe ~/pipe2 && sync; stat -c "%F %a %h" ~/pipe', r'fifo 620 2', 'rc-0')
    v.expect('repair', r'every built-in app', r'Restart now', 'rc-0')
    v.expect('cat /etc/builtin-apps-repair', r'\*')
    v.expect('update /etc/passwd', r'not a Banana OS ISO', 'rc-1')
    v.expect('update nosuch.iso', r'[Nn]o such file', 'rc-1')
    if a.other:
        v.expect('update', r'update: from the CD', r'compared \d+ MB', r'Replace the Banana OS system', r'update: wrote \d+ MB', r'It starts\s+at the next restart', 'rc-0',
                 talk=[(r'kept\. \[y/N\]', 'y')], secs=500)
        v.expect('update', r'already the same', 'rc-0', secs=300)
    else: v.expect('update', r'no Banana OS CD or USB stick found|no answer from the Internet', 'rc-1', secs=60)    # (since build 609 it looks there)
    v.end()

v = VM('restarted', *drive(disks[1]), '-boot', 'c')      # a named pipe is a file of the disk's
if v.boot():
    v.expect('ls -l ~/pipe', r'prw--w---- +2 banana', 'rc-0', secs=300)
    v.expect('(echo through it > ~/pipe2) & cat ~/pipe; wait', r'\nthrough it')
    v.expect('rm ~/pipe && stat -c "%F %h" ~/pipe2 && rm ~/pipe2; ls ~/pipe2', r'fifo 1', 'No such file')
    v.end()

v = VM('again', '-cdrom', a.iso, '-boot', 'once=d,order=c', *drive(disks[1]))      # repair from the CD: the disk has started, its files are on ext4
if v.boot():
    v.expect('repair', r'Repair Banana OS on this disk', r'will be installed again at the next start from the disk', 'rc-0', talk=[(r'kept\. \[y/N\]', 'y')], secs=500)
    at = len(v.buf)
    v.s.sendall(b'reboot\r')
    m = v.wait(r'boot: kernel', 60, at)
    if check('again: reboot: the machine starts again', m, v.text(at)) and check('again: to a prompt', v.wait(r'boot: kernel(?s:.*)banana@[\w-]+:[^\n]*\$ ', 180, at), v.text(at)):
        v.expect('grep live /proc/setup', r'live 0 installed 1')
    v.end()

for d in disks: d.unlink(missing_ok=True)
bad = sum(not ok for _, ok in RES)
print(f'{len(RES) - bad} passed, {bad} failed; logs: {OUT}')
sys.exit(bool(bad))

#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Power and the desktop's start from the command line (apps/power,
apps/desktools; kernel/powerctl.c, /proc/power), in QEMU, two at once:

power: shutdown --show, +5, -c, a wrong time; another user is refused (the
command, and the order itself) and changes nothing; reboot starts the machine
again; `shutdown now` turns it off.
desktop: stopx and startx on the serial line; store, code FILE and music give
the terminal back at once and their windows' processes run; another user's
program opens no window.

  tools/test_power_vm.py [--iso Banana_OS.iso] [--part power|desktop]"""
import argparse, os, re, shutil, socket, subprocess, sys, threading, time
from pathlib import Path

ap = argparse.ArgumentParser()
ap.add_argument('--iso', default='Banana_OS.iso')
ap.add_argument('--part', choices=['power', 'desktop'])
a = ap.parse_args()
OUT = Path(__file__).resolve().parents[1] / 'build/logs/power'
OUT.mkdir(parents=True, exist_ok=True)
KVM = os.access('/dev/kvm', os.R_OK | os.W_OK)
T = 1 if KVM else 4                                                # (slower without KVM: more patience)


class VM:
    def __init__(self, name):
        self.name, self.buf, self.n, self.res = name, b'', 0, []
        sock = OUT / f'{name}.sock'
        sock.unlink(missing_ok=True)
        self.q = subprocess.Popen(['qemu-system-x86_64', *(['-accel', 'kvm', '-cpu', 'host'] if KVM else ['-cpu', 'max,avx2=off']), '-smp', '2', '-m', '2G',
                                   '-vga', 'std', '-cdrom', a.iso, '-boot', 'd', '-display', 'none', '-nic', 'none', '-monitor', f'unix:{OUT}/{name}.mon,server,nowait',
                                   '-serial', f'unix:{sock},server,nowait'])
        for _ in range(100):
            if sock.exists(): break
            time.sleep(0.1)
        self.s = socket.socket(socket.AF_UNIX)
        self.s.connect(str(sock))
        self.s.settimeout(0.1)

    def read(self):
        try: d = self.s.recv(65536)
        except socket.timeout: return
        except OSError: d = b''
        if not d: time.sleep(0.1)
        self.buf += d

    def wait(self, rx, secs, at=0):
        end = time.monotonic() + secs * T
        while time.monotonic() < end:
            self.read()
            m = re.search(rx, self.buf[at:])
            if m: return m
            if self.q.poll() is not None: return re.search(rx, self.buf[at:])
        return None

    def boot(self, at=0): return self.check('boots', bool(self.wait(rb'banana@banana-os[^\n]*\$ ', 120, at)))

    def send(self, line): self.s.sendall(line.encode() + b'\r')

    def cmd(self, line, secs=30):
        self.n += 1
        at = len(self.buf)
        self.send(f'{line}; echo rc-$? E{self.n}_$((40+2))')
        m = self.wait(rb'E%d_42' % self.n, secs, at)
        t = re.sub(r'\x1b\[[0-9;?]*[A-Za-z]', '', self.buf[at:at + m.end() if m else None].decode(errors='replace')).replace('\r', '')
        return t[t.rfind('$((40+2))') + 9:]

    def check(self, what, ok, out=''):
        self.res.append((what, bool(ok), out))
        return ok

    def expect(self, line, *want, secs=30):
        out = self.cmd(line, secs)
        self.check(line, all(re.search(w, out) for w in want), out)

    def off(self, secs):
        end = time.monotonic() + secs * T
        while time.monotonic() < end and self.q.poll() is None: self.read()
        return self.q.poll() is not None

    def where(self, at):
        """what it said since at, and where its processors are: for a machine that stopped answering"""
        said = self.buf[at:].decode(errors='replace')
        try:
            m = socket.socket(socket.AF_UNIX)
            m.settimeout(1)
            m.connect(f'{OUT}/{self.name}.mon')
            for c in ('info status', 'info registers -a', 'x/6i $pc'): m.sendall(c.encode() + b'\n')
            time.sleep(1)
            said += m.recv(1 << 20).decode(errors='replace')
        except OSError as e: said += f'\n(the monitor: {e})'
        (OUT / f'{self.name}-stopped.txt').write_text(said)
        return '\n'.join(l for l in said.replace('\r', '').split('\n') if re.search(r'^(\S.*|)(CPU#|[RE]IP=|[RE]SP=|CR0=|CS =|VM status|0x[0-9a-f]+: )', l) or 'boot' in l)

    def end(self):
        if self.q.poll() is None: self.q.kill()
        self.q.wait()
        (OUT / f'{self.name}.log').write_bytes(self.buf)
        (OUT / f'{self.name}.sock').unlink(missing_ok=True)
        (OUT / f'{self.name}.mon').unlink(missing_ok=True)


def power(v):
    if not v.boot(): return
    v.expect('shutdown --show', r'No shutdown pending', r'rc-0')
    v.expect('shutdown -c', r'No shutdown pending', r'rc-0')
    v.expect('shutdown +5', r'shutdown in 5 minutes', r'rc-0')
    v.expect('shutdown --show', r'Shutdown in (29\d|300) s')
    v.expect('cat /proc/power', r'off (29\d|300)')
    v.expect('shutdown -c', r'cancelled', r'rc-0')
    v.expect('shutdown -r', r'restart in 60 seconds')
    v.expect('shutdown --show; shutdown -c', r'Restart in (5\d|60) s', r'cancelled')
    v.expect('shutdown 25:00', r'not a time', r'rc-2')
    v.expect('shutdown soon', r'not a time', r'rc-2')
    v.expect('shutdown -x', r'usage', r'rc-2')
    v.expect('echo nonsense > /proc/power', r'Invalid argument', r'rc-1')
    v.expect('adduser --no-password bob | tail -1', r'uid 1001')
    for c in ('reboot', 'shutdown now', 'poweroff'):
        out = v.cmd(f"doas su bob -c '{c}'")
        v.check(f'another user: {c} refused, and not announced before', re.search(r'not permitted[^\n]*\n(.*\n)*rc-1', out) and not re.search(r'(Rebooting|Shutting down) now', out), out)
    v.expect("doas su bob -c 'echo off > /proc/power'", r'Permission denied', r'rc-1')
    v.expect('cat /proc/power', r'none')
    at = len(v.buf)
    v.send('reboot')
    v.check('reboot: it says so', v.wait(rb'Rebooting now', 10, at))
    if not v.wait(rb'boot: kernel', 60, at): return v.check('reboot: the machine starts again', False, v.where(at))
    v.check('reboot: the machine starts again', True)
    if not v.boot(at + v.wait(rb'boot: kernel', 1, at).end()): return
    v.expect('shutdown --show', r'No shutdown pending')
    v.send('shutdown now')
    v.check('shutdown now: the machine is off', v.off(30))


RUNS = 'n=0; until grep -q "^app .* %s$" /proc/sysload || [ $n = 40 ]; do sleep 0.5; n=$((n+1)); done; grep -c "^app .* %s$" /proc/sysload'


def desktop(v):
    if not v.boot(): return
    v.expect('store', r'start the desktop first', r'rc-1')
    v.expect('stopx', r'rc-0')
    v.expect('startx', r'GUI enabled', r'rc-0')
    v.expect('startx now', r'usage', r'rc-2')
    for app, args in (('store', ''), ('code', ' main.c'), ('music', '')):
        if app == 'code': v.cmd('cd; echo "int main(void) { return 0; }" > main.c')
        v.expect(app + args, r'rc-0', secs=10)
        v.expect(RUNS % (app, app), r'\n1\n', secs=40)
    v.expect('adduser --no-password bob | tail -1', r'uid 1001')
    v.expect("doas su bob -c 'timeout 5 /apps/mediaplayer/app-x86_64; echo mp-$?'; grep -c '^app .* mediaplayer$' /proc/sysload", r'mp-[1-9]', r'\n0\n')
    v.expect("doas su bob -c 'startx'", r'only the desktop', r'rc-1')
    v.expect('stopx', r'GUI disabled', r'rc-0')


def run(name, fn):
    v = VM(name)
    try: fn(v)
    except Exception as e: v.check(f'the test itself: {e!r}', False)
    finally: v.end()
    RES[name] = v.res


RES = {}
if not shutil.which('qemu-system-x86_64'): sys.exit('no qemu-system-x86_64')
th = [threading.Thread(target=run, args=(f.__name__, f)) for f in (power, desktop) if a.part in (None, f.__name__)]
for t in th: t.start()
for t in th: t.join()
bad = 0
for name, res in RES.items():
    for what, ok, out in res:
        print(f'{"PASS" if ok else "FAIL"} {name}: {what[:110]}')
        if not ok:
            bad += 1
            print('\n'.join('       ' + l for l in out.strip().split('\n')[-40:]))
sys.exit(1 if bad else 0)

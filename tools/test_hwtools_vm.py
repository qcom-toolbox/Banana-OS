#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The hardware's commands (apps/hwtools, apps/netconf's wifi, apps/doas;
kernel/hwctl.c, /proc/hw), in QEMU: what each shows, the switches (vmtools,
irqaffinity, latency, gpu3d, prof), wrong uses, and another user: reads
everything, changes nothing.

  tools/test_hwtools_vm.py [--iso Banana_OS.iso]"""
import argparse, os, re, socket, subprocess, sys, time
from pathlib import Path

ap = argparse.ArgumentParser()
ap.add_argument('--iso', default='Banana_OS.iso')
a = ap.parse_args()
OUT = Path(__file__).resolve().parents[1] / 'build/logs/hwtools'
OUT.mkdir(parents=True, exist_ok=True)
KVM = os.access('/dev/kvm', os.R_OK | os.W_OK)
T = 1 if KVM else 4                                                # (slower without KVM: more patience)


class VM:
    def __init__(self, name, *args):
        self.name, self.buf, self.n, self.res = name, b'', 0, []
        sock = OUT / f'{name}.sock'
        sock.unlink(missing_ok=True)
        self.q = subprocess.Popen(['qemu-system-x86_64', *(['-accel', 'kvm', '-cpu', 'host'] if KVM else ['-cpu', 'max,avx2=off']), '-smp', '2', '-m', '2G',
                                   '-vga', 'std', '-cdrom', a.iso, '-boot', 'd', '-display', 'none', *args, '-monitor', 'none',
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
        for w in want: self.check(f'{line}: {w}', re.search(w, out), out)
        return out

    def end(self):
        if self.q.poll() is None: self.q.kill()
        self.q.wait()
        (OUT / f'{self.name}.log').write_bytes(self.buf)


def hardware():
    v = VM('hardware', '-nic', 'user,model=e1000', '-device', 'qemu-xhci', '-device', 'usb-tablet')
    if not v.boot(): return v
    e = v.expect
    e('for c in laptop usbc gamepad irqaffinity drivers driver gpu gpu3d gpubench usb usbctl vmtools latency prof; do readlink /bin/$c; done | grep -c hwtools', r'\n14\n')
    e('readlink /bin/wifi /bin/doas /bin/su', r'netconf', r'doas/\S+\s+\S*doas/')
    e('ls /proc/hw', r'ctl', r'laptop', r'gpuload')
    e('laptop', r'ACPI AML: ready', 'rc-0')
    e('usbc', r'no ready ACPI UCSI interface', 'rc-0')
    e('usbc role 0 source', r'no ready port', 'rc-1')
    e('usbc role x source', r'usage: usbc', 'rc-2')
    e('gamepad', 'rc-0')
    e('usbctl', r'\S+', 'rc-0')
    e('usb rescan', r'looked again', 'rc-0')
    e('drivers', 'rc-0')
    e('driver load /no/such.bko', r'driver: \S+', 'rc-1')
    e('vmtools', r'\w+:', 'rc-0')
    e('vmtools off', r'off from the next start', 'rc-0')
    e('cat /etc/settings.conf', r'vmtools\s*=?\s*off')
    e('vmtools on', r'on from the next start', 'rc-0')
    e('grep -c vmtools.*off /etc/settings.conf', r'^\s*0')
    out = e('irqaffinity', r'core', 'rc-0')
    m = re.search(r'\birq (\d+)', out)
    if v.check('irqaffinity: an interrupt to move', m, out):
        e(f'irqaffinity {m[1]} 1', 'rc-0')
        e(f'irqaffinity {m[1]} 0', 'rc-0')
    e('irqaffinity 9999 0', r'irqaffinity: \S+', 'rc-1')
    e('irqaffinity bh off', r'bottom halves off', 'rc-0')
    e('irqaffinity bh on', r"on the interrupt's core", 'rc-0')
    e('latency on; latency; latency off', r'latency: ', r'sample written', 'rc-0')
    e('gpu3d', r'gpu3d: ', 'rc-0')
    e('gpu3d on; gpu3d off', r'gpu3d: on', r'gpu3d: off', 'rc-0')
    e('gpu3d test', r'gpu3d: testing', 'rc-')
    e('gpu load', r'not measured with this driver', 'rc-1')
    e('gpu experimental', r'gpu: ', 'rc-0')
    e('gpu radeon power', r'usage: gpu radeon power', 'rc-2')
    e('gpubench', r'\d', 'rc-0', secs=60)
    e('prof 2', r'looking at every core for 2 s', r'saved in /home/banana/prof.txt', 'rc-0')
    e('test -s ~/prof.txt; echo full-$?', 'full-0')
    e('prof 99', r'usage: prof', 'rc-2')
    e('wifi', r'no supported radio detected', 'rc-0')
    e('wifi scan', r'radio not found', 'rc-1')
    # the orders themselves, and what they said to whom
    e("doas sh -c 'echo nonsense > /proc/hw/ctl'", r'nvalid', 'rc-[12]')
    e("doas sh -c 'echo scan nope > /proc/net/wifi'", r'o such device', 'rc-[12]')
    # another user: reading is everyone's, changing is not
    e('adduser --no-password lea | tail -1', r'uid 1001')
    for c, want in (('laptop', 'ACPI AML: ready'), ('drivers', 'rc-0'), ('irqaffinity', 'core'), ('whoami', 'lea')): e(f"doas su lea -c '{c}'", want)
    e("doas su lea -c 'echo irq-bh off > /proc/hw/ctl'", r'not permitted|ermission denied', 'rc-[12]')
    e("doas su lea -c 'echo scan wlan0 > /proc/net/wifi'", r'not permitted|ermission denied', 'rc-[12]')
    e("doas su lea -c 'doas -n irqaffinity bh off'", r'doas', 'rc-1')
    e("doas su lea -c 'doas -n id'", 'rc-1')
    e('doas -u root whoami', 'root', 'rc-0')
    e('doas nosuchcommand', 'rc-1')
    return v


v = hardware()
v.end()
bad = 0
for what, ok, out in v.res:
    bad += not ok
    print(('PASS ' if ok else 'FAIL ') + what)
    if not ok: print('       ' + out.strip()[:600].replace('\n', '\n       '))
print(f'{len(v.res) - bad} passed, {bad} failed; log: {OUT}/hardware.log')
sys.exit(bool(bad))

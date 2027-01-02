#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The live CD on computers as different as QEMU can make them: old and new processors of both
makers, BIOS and UEFI, IDE, SATA, NVMe, SCSI and SD drives, every USB controller, sound, network
and graphics card there is a driver for. They start from a CD drive (IDE, SATA, SCSI, USB) or from
a USB stick. On each:
  - it starts, with the programs of its medium, and the desktop comes up on its screen;
  - every drive is formatted, written and read (what was written is looked for in its file, outside);
  - a file comes whole over the network;
  - hwtest finds nothing wrong, and sees the parts that are there;
  - what is typed on its keyboard arrives, its mouse or tablet moves the pointer.

usage: tools/test_machines_vm.py [--iso Banana_OS.iso] [--only NAME,...] [--jobs N] [--list]"""
import argparse, codecs, functools, hashlib, http.server, json, os, random, re, shutil, socket, subprocess, sys, threading, time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

root = Path(__file__).resolve().parents[1]
KVM = os.access('/dev/kvm', os.R_OK | os.W_OK)
OVMF = [('/usr/share/OVMF/OVMF_CODE_4M.fd', '/usr/share/OVMF/OVMF_VARS_4M.fd'), ('/usr/share/OVMF/OVMF_CODE.fd', '/usr/share/OVMF/OVMF_VARS.fd')]
AUDIO = '-audiodev none,id=a '
NET = '-netdev user,id=n -device '

# name: (what it is, QEMU's arguments, {the drives: image -> MB}, what hwtest has to say)
# {d}: the folder of the images
M = {
    'old-pc': ('a PC of 2006: one processor, BIOS, IDE, PS/2, AC97',
               '-M pc -cpu Conroe -smp 1 -m 1G -vga std ' + AUDIO + '-device AC97,audiodev=a ' + NET + 'rtl8139,netdev=n -drive file={d}/ide.img,format=raw,if=ide -cdrom {iso} '
               '-device mptsas1068,id=h -drive file={d}/lsi.img,format=raw,if=none,id=l -device scsi-hd,bus=h.0,scsi-id=3,drive=l',
               {'ide': 300, 'lsi': 200}, [r'ok +sound', r'ok +eth0 +.*8139']),
    'first-64-bit': ('the first 64-bit processors of AMD, UHCI keyboard and mouse, ES1370',
                     '-M pc -cpu Opteron_G1 -smp 2 -m 1G -vga std ' + AUDIO + '-device ES1370,audiodev=a ' + NET + 'pcnet,netdev=n -device piix3-usb-uhci,id=u -device usb-kbd,bus=u.0 -device usb-mouse,bus=u.0 '
                     '-drive file={d}/ide.img,format=raw,if=ide -cdrom {iso} '
                     '-device pvscsi,id=h -drive file={d}/pv.img,format=raw,if=none,id=l -device scsi-hd,bus=h.0,scsi-id=5,drive=l',
                     {'ide': 300, 'pv': 200}, [r'ok +sound', r'ok +eth0 +.*(PCnet|79C97)']),
    'uefi-nvme': ('a computer of today: UEFI, a DVD drive and a card reader with two slots on USB, NVMe, HD Audio, xHCI with everything on it',
                  '-M q35 {uefi} -cpu {max} -smp 4 -m 1G -vga std ' + AUDIO + '-device ich9-intel-hda -device hda-duplex,audiodev=a ' + NET + 'e1000e,netdev=n -device qemu-xhci,id=x,p2=8,p3=8 -device usb-kbd,bus=x.0 '
                  '-device usb-tablet,bus=x.0 -drive file={d}/stick.img,format=raw,if=none,id=s -drive file={d}/slot.img,format=raw,if=none,id=t -device usb-bot,bus=x.0,id=r '
                  '-device scsi-hd,bus=r.0,lun=0,drive=s,removable=on -device scsi-hd,bus=r.0,lun=1,drive=t,removable=on -drive file={d}/nvme.img,format=raw,if=none,id=d '
                  '-device nvme,drive=d,serial=1 -drive file={iso},format=raw,if=none,id=b,media=cdrom,readonly=on -device usb-storage,bus=x.0,drive=b,bootindex=0',
                  {'nvme': 300, 'stick': 200, 'slot': 150}, [r'ok +sound', r'ok +eth0 +.*8257']),
    'sata': ('from a USB stick on EHCI (BIOS); SATA, eight processors in two sockets, memory above 4 GB',
             '-M q35,max-ram-below-4g=512M -cpu Nehalem -smp 8,sockets=2,cores=2,threads=2 -m 1280M -vga vmware ' + AUDIO + '-device intel-hda -device hda-output,audiodev=a ' + NET + 'e1000,netdev=n '
             '-device usb-ehci,id=e -device usb-tablet,bus=e.0 -drive file={d}/stick.img,format=raw,if=none,id=s -device usb-storage,bus=e.0,drive=s '
             '-drive file={d}/sata.img,format=raw,if=none,id=d -device ide-hd,drive=d,bus=ide.1 {stick},bus=e.0',
             {'sata': 300, 'stick': 200}, [r'ok +sound', r'ok +eth0', r'processors +8 at work']),
    'virtio': ('a virtual server: everything virtio',
               '-M q35 -cpu {max} -smp 2 -m 1G -vga virtio ' + NET + 'virtio-net-pci,netdev=n -drive file={d}/blk.img,format=raw,if=none,id=d -device virtio-blk-pci,drive=d '
               '-device virtio-scsi-pci,id=h -drive file={d}/scsi.img,format=raw,if=none,id=c -device scsi-hd,bus=h.0,drive=c -drive file={iso},format=raw,if=none,id=cd,media=cdrom,readonly=on '
               '-device scsi-cd,bus=h.0,drive=cd,bootindex=1',
               {'blk': 300, 'scsi': 200}, [r'ok +eth0 +.*[Vv]irtio']),
    'usb-only': ('from a USB stick (UEFI); three xHCI, all else behind hubs: keyboard, tablet, stick, sound and network',
                 '-M q35 {uefi} -cpu {epyc} -smp 2 -m 1G -device bochs-display ' + AUDIO + '-device qemu-xhci,id=y -device qemu-xhci,id=z -device nec-usb-xhci,id=x -device usb-hub,bus=x.0,port=1 -device usb-hub,bus=x.0,port=1.1 '
                 '-device usb-kbd,bus=x.0,port=1.1.3 '
                 '-device usb-tablet,bus=x.0,port=1.2 -device usb-audio,audiodev=a,bus=x.0,port=1.3 ' + NET + 'usb-net,netdev=n,bus=x.0,port=1.4 -drive file={d}/stick.img,format=raw,if=none,id=s '
                 '-device usb-storage,bus=x.0,port=1.5,drive=s {stick},bus=y.0',
                 {'stick': 300}, [r'ok +sound +.*USB', r'ok +usb0']),
    'sd-card': ('a small laptop: SD card, OHCI, Intel I350',
                '-M q35 -cpu {haswell} -smp 2 -m 1G -vga std ' + AUDIO + '-device ich9-intel-hda -device hda-micro,audiodev=a ' + NET + 'igb,netdev=n -device pci-ohci,id=o -device usb-kbd,bus=o.0 '
                '-device usb-tablet,bus=o.0 -drive file={d}/card.img,format=raw,if=none,id=s -device sdhci-pci -device sd-card,drive=s -cdrom {iso}',
                {'card': 256}, [r'ok +sound', r'ok +eth0']),
    'bare': ('no sound, no network, no drive, 512 MB, a screen with text only',
             '-M pc -cpu qemu64 -smp 1 -m 512M -vga cirrus -nic none -cdrom {iso}', {}, [r'(-|look) +sound', r'look +network +no network card']),
}

ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
ap.add_argument('--iso', default=str(root / 'Banana_OS.iso'))
ap.add_argument('--only')
ap.add_argument('--jobs', type=int, default=3 if KVM else 2)
ap.add_argument('--accel', default='kvm' if KVM else 'tcg,thread=multi')
ap.add_argument('--list', action='store_true')
a = ap.parse_args()
if a.list: print('\n'.join(f'{n:14} {m[0]}' for n, m in M.items())); sys.exit()
names = a.only.split(',') if a.only else list(M)
if set(names) - set(M): sys.exit(f'no such computer: {", ".join(set(names) - set(M))}')
iso = os.path.abspath(a.iso)
out = root / 'build/logs/machines'
shutil.rmtree(out, ignore_errors=True)
out.mkdir(parents=True)

(out / 'www').mkdir()
blob = random.Random(5).randbytes(6 << 20)
(out / 'www/f').write_bytes(blob)


class Quiet(http.server.SimpleHTTPRequestHandler):
    def log_message(self, *x): pass


web = http.server.ThreadingHTTPServer(('127.0.0.1', 0), functools.partial(Quiet, directory=str(out / 'www')))
threading.Thread(target=web.serve_forever, daemon=True).start()
KEYS = {' ': 'spc', '>': 'shift-dot', '/': 'slash', '\n': 'ret', '-': 'minus', '.': 'dot'}


class Machine:
    def __init__(self, name):
        self.name, (self.what, args, self.disks, self.say) = name, M[name]
        self.d = out / name
        self.d.mkdir()
        self.buf, self.n, self.good, self.bad, self.log = '', 0, 0, 0, []
        self.text = codecs.getincrementaldecoder('utf-8')('replace')
        for k, mb in self.disks.items():
            with open(self.d / f'{k}.img', 'wb') as f: f.truncate(mb << 20)
        noavx = '' if KVM else ',avx2=off'                       # (the fault of QEMU 8's translator)
        uefi = ''
        if '{uefi}' in args:
            code, var = next(((c, v) for c, v in OVMF if os.path.exists(c)), (None, None))
            if not code: raise SystemExit('FAIL no UEFI firmware: install ovmf')
            shutil.copy(var, self.d / 'vars.fd')
            uefi = f'-drive if=pflash,format=raw,readonly=on,file={code} -drive if=pflash,format=raw,file={self.d}/vars.fd'
        stick = '-drive file={iso},format=raw,if=none,id=b,snapshot=on -device usb-storage,drive=b,bootindex=0'
        args = args.replace('{stick}', stick).format(d=self.d, iso=iso, uefi=uefi, max='host' if KVM else 'max,avx2=off', epyc='EPYC' + noavx, haswell='Haswell' + noavx)
        cmd = ['qemu-system-x86_64', '-accel', a.accel, '-display', 'none', '-boot', 'd', '-chardev', f'socket,id=s,path={self.d}/s,server=on,wait=off,logfile={self.d}/serial.log', '-serial', 'chardev:s',
               '-qmp', f'unix:{self.d}/q,server=on,wait=off', *args.split()]
        (self.d / 'qemu.txt').write_text(' '.join(cmd) + '\n')
        self.q = subprocess.Popen(cmd, stderr=open(self.d / 'qemu.err', 'w'))
        self.s, q = self.connect('s'), self.connect('q')
        self.f = q.makefile('rw'); self.f.readline(); self.qmp('qmp_capabilities')

    def check(self, what, ok, more=''):
        self.good += bool(ok); self.bad += not ok
        self.log.append(('PASS ' if ok else 'FAIL ') + f'{self.name}: {what}' + ('' if ok else '\n     ' + str(more)[-2200:].replace('\n', '\n     ')))
        return ok

    def connect(self, p):
        s = socket.socket(socket.AF_UNIX)
        for _ in range(200):
            try: s.connect(f'{self.d}/{p}'); return s
            except OSError: time.sleep(0.05)
        raise RuntimeError('QEMU did not start: ' + (self.d / 'qemu.err').read_text())

    def qmp(self, what, **more):
        self.f.write(json.dumps({'execute': what, 'arguments': more}) + '\n'); self.f.flush()
        while 'event' in (r := json.loads(self.f.readline())): pass
        return r

    def type(self, text):
        for c in text:
            k = KEYS.get(c, c)
            self.qmp('send-key', keys=[{'type': 'qcode', 'data': x} for x in k.split('-')])
            time.sleep(0.12 if KVM else 0.25)

    def wait(self, rx, secs):
        end = time.time() + secs
        while not (m := re.search(rx, self.buf)):
            self.s.settimeout(max(0.05, min(1, end - time.time())))
            try: x = self.s.recv(65536)
            except socket.timeout: x = b''
            if time.time() > end or self.q.poll() is not None: return None
            self.buf = re.sub(r'\x1b\[[0-9;?]*[A-Za-z]|\r', '', self.buf + self.text.decode(x))
        return m

    def sh(self, cmd, secs=60):
        self.n += 1; self.buf = ''
        self.s.sendall(f'{cmd}; echo "rc-$? E{self.n}_$((40+2))"\n'.encode())
        self.wait(rf'E{self.n}_42', secs)
        return self.buf[self.buf.find('\n') + 1:]

    def colours(self):
        self.qmp('screendump', filename=f'{self.d}/screen.ppm')
        b = (self.d / 'screen.ppm').read_bytes()
        m = re.match(rb'P6\s+(\d+)\s+(\d+)\s+255\s', b)
        px = b[m.end():]
        return f'{int(m[1])}x{int(m[2])}', len({px[i:i + 3] for i in range(0, len(px) - 2, 3 * 97)})

    def run(self):
        t0 = time.time()
        try: self.all()
        except Exception as e: self.check('the test itself', False, repr(e) + '\n' + self.buf[-800:])
        finally:
            self.q.kill(); self.q.wait()
            for f in (*self.d.glob('*.img'), *self.d.glob('*.fd')): f.unlink()
        print('\n'.join([f'== {self.name}: {self.what} ({time.time() - t0:.0f} s)', *self.log]), flush=True)
        return self.good, self.bad

    def all(self):
        if not self.check('it starts', self.wait(r'banana@banana-os.*\$ $', 600), self.buf[-900:]): return
        # the drives, each of its size: a pattern in, looked for in the file, and read back
        drive = lambda mb: next((m for m in re.finditer(r'^(\S+)\s+(\d+)\s+disk', t, re.M) if int(m[2]) == mb << 20), None)
        for _ in range(60):                                           # (one behind two hubs comes seconds after the prompt)
            t = self.sh('cat /proc/block')
            if all(map(drive, self.disks.values())): break
            time.sleep(0.5)
        for k, mb in self.disks.items():
            m = drive(mb)
            if not self.check(f'drive {k}: found', m, t): continue
            r = self.sh(f'head -c 5000000 /dev/urandom > /tmp/p; doas umount {m[1]} 2>/dev/null; doas mkfs.fat -n TRY {m[1]}; doas umount {m[1]}; doas mount {m[1]} /mnt/try && doas cp /tmp/p /mnt/try/p && sync && '
                        f'doas umount /mnt/try && doas mount {m[1]} /mnt/try && md5sum < /mnt/try/p; md5sum < /tmp/p; head -c 512 /tmp/p | md5sum; doas umount /mnt/try', 200)
            sums = re.findall(r'^([0-9a-f]{32})', r, re.M)
            b = (self.d / f'{k}.img').read_bytes()[:60 << 20]
            at = next((o for o in range(0, len(b), 512) if any(b[o:o + 16]) and hashlib.md5(b[o:o + 512]).hexdigest() == sums[-1]), None) if sums else None
            there = at is not None and hashlib.md5(b[at:at + 5000000]).hexdigest() == sums[0]
            self.check(f'drive {k} ({m[1]}): 5 MB written and read', len(sums) == 3 and sums[0] == sums[1] and there, f'{r}\nin the file: {there}, from {at}')

        if 'slot' in self.disks:                                      # (a card reader: its card out, and in again)
            self.qmp('eject', device='t', force=True)
            for _ in range(40):
                t = self.sh('cat /proc/block')
                if not drive(self.disks['slot']): break
                time.sleep(0.5)
            self.check('the card taken out is gone, the other slot stays', not drive(self.disks['slot']) and drive(self.disks['stick']), t)
            self.qmp('blockdev-change-medium', device='t', filename=f'{self.d}/slot.img', format='raw')
            for _ in range(40):
                t = self.sh('cat /proc/block')
                if drive(self.disks['slot']): break
                time.sleep(0.5)
            m = drive(self.disks['slot'])
            r = self.sh(f'doas umount {m[1]} 2>/dev/null; doas mount {m[1]} /mnt/try && md5sum < /mnt/try/p; md5sum < /tmp/p; doas umount /mnt/try', 100) if m else t
            sums = re.findall(r'^([0-9a-f]{32})', r, re.M)
            self.check('put in again, it is there with its file', len(sums) == 2 and sums[0] == sums[1], r)

        if 'netdev' in M[self.name][1]:
            self.sh('for i in $(seq 200); do ifconfig | grep -q "inet 10.0.2.15" && break; sleep 0.1; done', 90)
            r = self.sh(f'curl -s -m 90 http://10.0.2.2:{web.server_port}/f | md5sum', 120)
            self.check('6 MB over the network', hashlib.md5(blob).hexdigest() in r, r + self.sh('ifconfig; dmesg | tail -20'))

        r = self.sh('hwtest -n', 400)
        bad = [l for l in re.findall(r'^ *FAILED .*', r, re.M) if 'internet' not in l]
        self.check('hwtest: nothing wrong', 'The report:' in r and not bad, r)
        for rx in self.say: self.check(f'hwtest: {rx}', re.search(rx, r), r)
        (self.d / 'hwtest.txt').write_text(r + self.sh('cat ~/hardware-report.txt', 60))

        # the keyboard: a shell on tty2; the pointer: what its driver counted
        count = lambda s: sum(map(int, re.findall(r'(\d+) (?:packets|samples|relative reports|used)', s)))
        was = self.sh('cat /proc/pointers')
        for i in range(12):
            self.qmp('input-send-event', events=[{'type': 'abs', 'data': {'axis': x, 'value': 4000 + i * 900}} for x in ('x', 'y')])
            self.qmp('input-send-event', events=[{'type': 'rel', 'data': {'axis': x, 'value': 7}} for x in ('x', 'y')])
            time.sleep(0.1)
        time.sleep(1)
        now = self.sh('cat /proc/pointers')
        self.check('the pointer moves', count(now) > count(was), was + now)
        self.qmp('send-key', keys=[{'type': 'qcode', 'data': x} for x in ('alt', 'f2')])
        time.sleep(3 if KVM else 6)
        self.type('tty > /tmp/t2\n')
        time.sleep(1.5)
        r = self.sh('cat /tmp/t2')
        self.check('what is typed arrives', '/dev/tty2' in r, r)
        r = self.sh('startx')
        if 'cirrus' in M[self.name][1]: self.check('startx says that the screen has text only', 'text only' in r, r)
        else:
            for _ in range(90):
                size, n = self.colours()
                if n > 40: break
                time.sleep(1)
            self.check(f'the desktop: {size}, {n} colors', n > 40, r)
        r = self.sh('dmesg | grep -i "page fault\\|panic\\|overrun\\|kernel bug"')
        self.check('no fault in the kernel', re.search(r'^rc-1\b', r, re.M), r)


with ThreadPoolExecutor(a.jobs) as pool: res = list(pool.map(lambda n: Machine(n).run(), names))
good, bad = (sum(x[i] for x in res) for i in (0, 1))
print(f'{good} ok, {bad} failed; logs and pictures: {out}')
sys.exit(1 if bad else 0)

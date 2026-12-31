#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""hwtest (apps/hwtest), in QEMU:
  - `hwtest -n`: every part is tried, the computer's name comes from the firmware
    (SMBIOS), the report is written - with no MAC or IP address, serial number, user or
    computer name in it; the short form of it is offered as a QR code;
  - a broken sound card and a cut network are reported as such;
  - the boot menu's "Test this computer's hardware" runs it on the screen, with its
    questions: keys and a moved mouse are seen."""
import argparse, codecs, json, os, re, shutil, socket, subprocess, sys, tempfile, time
from pathlib import Path

root = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
ap.add_argument('--iso', default='Banana_OS.iso')
KVM = os.access('/dev/kvm', os.R_OK | os.W_OK)
ap.add_argument('--accel', default='kvm' if KVM else 'tcg,thread=multi')
a = ap.parse_args()
out = root / 'build/logs/hwtest'
shutil.rmtree(out, ignore_errors=True)
out.mkdir(parents=True)
good = bad = 0


def check(what, ok, more=''):
    global good, bad
    good += bool(ok); bad += not ok
    print(('PASS ' if ok else 'FAIL ') + what + ('' if ok else '\n     ' + str(more)[-1500:].replace('\n', '\n     ')), flush=True)


class Machine:
    def __init__(self, name, *extra):
        self.tmp = tempfile.mkdtemp(prefix='hwt', dir=out)
        self.name, self.buf, self.n = name, '', 0
        self.text = codecs.getincrementaldecoder("utf-8")("replace")     # (a character cut in two between reads)
        os.chdir(self.tmp)                                       # (short paths for the sockets)
        disk = f'{self.tmp}/d.img'
        with open(disk, 'wb') as f: f.truncate(1 << 30)
        self.q = subprocess.Popen(['qemu-system-x86_64', '-accel', a.accel, '-cpu', 'host' if KVM else 'max,avx2=off', '-smp', '2', '-m', '2G', '-display', 'none',
                                   '-chardev', f'socket,id=s,path=s,server=on,wait=off,logfile={out}/{name}.log', '-serial', 'chardev:s', '-qmp', 'unix:q,server=on,wait=off',
                                   '-smbios', 'type=0,vendor=Fruit Firmware,version=7.1,date=01/02/2020', '-smbios', 'type=1,manufacturer=Banana Works,product=Yellow 9000,version=B,serial=SECRET123',
                                   '-smbios', 'type=2,manufacturer=Peel Inc,product=Board 5,serial=SECRET456', '-device', 'usb-ehci', '-device', 'usb-tablet',
                                   '-drive', f'file={disk},format=raw,if=ide', '-cdrom', os.path.abspath(a.iso) if os.path.isabs(a.iso) else str(root / a.iso), '-boot', 'd', *extra],
                                  stderr=open(out / f'{name}.err', 'w'))
        self.s, q = self.connect('s'), self.connect('q')
        self.f = q.makefile('rw'); self.f.readline(); self.qmp('qmp_capabilities')

    def connect(self, p):
        s = socket.socket(socket.AF_UNIX)
        for _ in range(200):
            try: s.connect(p); return s
            except OSError: time.sleep(0.05)
        raise SystemExit('FAIL QEMU did not start')

    def qmp(self, what, **more):
        self.f.write(json.dumps({'execute': what, 'arguments': more}) + '\n'); self.f.flush()
        while 'event' in (r := json.loads(self.f.readline())): pass
        return r

    def key(self, *k):
        for x in k: self.qmp('send-key', keys=[{'type': 'qcode', 'data': x}]); time.sleep(0.2)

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

    def shot(self, name): self.qmp('screendump', filename=str(out / f'{name}.png'), format='png')

    def end(self):
        self.q.kill(); self.q.wait(); os.chdir(root); shutil.rmtree(self.tmp, ignore_errors=True)


m = Machine('plain', '-nic', 'user,model=e1000', '-audiodev', 'none,id=a', '-device', 'AC97,audiodev=a')
try:
    check('it starts', m.wait(r'banana@banana-os.*\$ $', 600), m.buf[-600:])
    m.sh('for i in $(seq 100); do ifconfig | grep -q "inet 10.0.2.15" && break; sleep 0.1; done')
    t = m.sh('hwtest -n', 300)
    for what, rx in (('the computer, by its firmware', r'Banana Works Yellow 9000'), ('processors', r'ok +processors +2 at work'), ('memory', r'ok +memory +\d+ MB; \d+ MB written and read back [2-5] times'),
                     ('clock', r'ok +clock +3 seconds of the clock chip are [23]\.\d+ of'), ('the drive', r'ok +\w+ +1 GB, reads \d+ MB/s'), ('graphics', r'ok +graphics .*driver \w+, \d+x\d+'),
                     ('the card', r'ok +eth0 +Intel 82540EM \(e1000\): connected'), ('sound', r'ok +sound .*it plays'), ('devices', r'(ok|look) +devices ')):
        check(what, re.search(rx, t), t)
    check('nothing is said to be sent', 'Nothing has been sent' not in t and 'The report: /home/banana/hardware-report.txt' in t, t)
    r = m.sh('doas hostname grandmas-pc > /dev/null 2>&1; dmesg | grep -c "52:54:00"; cat ~/hardware-report.txt', 60)
    check('the report has the results, the devices and their drivers', all(x in r for x in ('machine: Banana Works Yellow 9000', 'board: Peel Inc Board 5', 'firmware: Fruit Firmware 7.1 01/02/2020', '== Results ==', '== Devices ==', 'PCI\\VEN_8086&DEV_100E', '== Graphics ==')), r)
    body = r[r.find('Banana OS hardware report'):]
    check('... and nothing personal', not re.search(r'SECRET|52:54:00|10\.0\.2\.|/home/banana', body), re.findall(r'.*(?:SECRET|52:54:00|10\.0\.2\.|/home/banana).*', body))
    t = m.sh('hwtest --send < /dev/null')
    check('a QR code of it', t.count('\u2580') > 1000 and 'Scan it with a phone' in t, t[-600:])
finally: m.end()

# a card that plays nothing, no cable
m = Machine('broken', '-netdev', 'user,id=n', '-device', 'e1000,netdev=n,id=c', '-audiodev', 'none,id=a,timer-period=4000000000', '-device', 'AC97,audiodev=a')
try:
    m.qmp('set_link', name='c', up=False)
    m.wait(r'banana@banana-os.*\$ $', 600)
    t = m.sh('hwtest -n', 300)
    check('a card that plays nothing', re.search(r'FAILED +sound .*does not play', t) and 'rc-1' in t, t)
    check('no cable', re.search(r'- +eth0 .*no cable', t) and re.search(r'- +network +not connected', t), t)
finally: m.end()

# from the boot menu
m = Machine('menu', '-nic', 'user,model=e1000')
try:
    time.sleep(1.5 if KVM else 3)
    m.shot('menu')
    m.key(*['down'] * 5, 'ret')
    if not m.wait(r'banana@banana-os.*\$ $', 600): check('it starts from the menu', False, m.buf[-600:])
    t = m.sh('cat /proc/cmdline')
    check('the boot menu asks for it', ' hwtest' in t, t)
    for i in range(90):                                          # its questions: a letter, then the mouse
        m.key('y')
        m.qmp('input-send-event', events=[{'type': 'abs', 'data': {'axis': x, 'value': 3000 + i * 200}} for x in ('x', 'y')])
        if 'yes-there' in m.sh('[ -s ~/hardware-report.txt ] && echo yes-""there'): break
        time.sleep(1)
    time.sleep(1)
    m.shot('screen')
    t = m.sh('grep -A20 Results ~/hardware-report.txt')
    check('it ran on the screen: a key and the mouse were seen', re.search(r'ok +keyboard', t) and re.search(r'ok +pointer', t), t)
finally: m.end()
print(f'{good} ok, {bad} failed; logs and pictures: {out}')
sys.exit(1 if bad else 0)

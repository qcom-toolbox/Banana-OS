#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The DHCP client as a program (apps/dhcpc, a service of init's), in two
machines at once. One is on QEMU's own network: the address at boot, the
client killed and started again without losing it, static addresses and back,
the cable pulled and plugged, who may talk to /dev/dhcp. The other is on a
network this script plays: leases of a few seconds renewed in time, refused,
left to run out, and packets that are not what they say.

  tools/test_dhcp_vm.py [--iso Banana_OS.iso]"""
import argparse, os, re, shutil, socket, struct, subprocess, sys, tempfile, threading, time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser()
ap.add_argument('--iso', default='Banana_OS.iso')
a = ap.parse_args()
OUT = ROOT / 'build/logs/dhcp'
OUT.mkdir(parents=True, exist_ok=True)
KVM = os.access('/dev/kvm', os.R_OK | os.W_OK)
T = 1 if KVM else 4
RES, LOCK = [], threading.Lock()
TMP = Path(tempfile.mkdtemp(prefix='dhcp-'))      # (sockets: a short path)


class Machine:
    def __init__(self, name, net):
        self.name, self.buf, self.count, self.lines = name, b'', 0, []
        ser, mon = TMP / f'{name}.ser', TMP / f'{name}.mon'
        self.q = subprocess.Popen(['qemu-system-x86_64', '-m', '1024', '-smp', '2', '-display', 'none', '-no-reboot', '-cdrom', a.iso, '-boot', 'd', *net,
                                   '-device', 'e1000,netdev=n0,mac=52:54:00:12:34:56,id=nic0', '-monitor', f'unix:{mon},server=on,wait=off',
                                   '-chardev', f'socket,id=ser,path={ser},server=on,wait=off', '-serial', 'chardev:ser']
                                  + (['-enable-kvm', '-cpu', 'host'] if KVM else ['-cpu', 'max,avx2=off']),
                                  stdout=subprocess.DEVNULL, stderr=(OUT / f'{name}-qemu.log').open('wb'))
        self.s, self.m = self.link(ser), self.link(mon)
        self.s.settimeout(0.1)

    @staticmethod
    def link(path):
        s = socket.socket(socket.AF_UNIX)
        for _ in range(200):
            try: s.connect(str(path)); return s
            except OSError: time.sleep(0.05)
        raise SystemExit(f'QEMU did not start: {path}')

    def text(self, at): return re.sub(r'\x1b\[[0-9;?]*[A-Za-z]', '', self.buf[at:].decode(errors='replace')).replace('\r', '')

    def wait(self, rx, secs, at):
        end = time.monotonic() + secs * T
        while time.monotonic() < end:
            try: self.buf += self.s.recv(65536)
            except socket.timeout: pass
            m = re.search(rx, self.text(at))
            if m or self.q.poll() is not None: return m
        return None

    def monitor(self, line): self.m.sendall(line.encode() + b'\n')

    def cmd(self, line, secs=20):
        self.count += 1
        at = len(self.buf)
        self.s.sendall(f'{line}; echo rc-$? E{self.count}_$((40+2))\r'.encode())
        self.wait(r'E%d_42' % self.count, secs, at)
        t = self.text(at)
        return t[t.rfind('$((40+2))') + 9:]

    def check(self, what, ok, out=''):
        with LOCK: RES.append(bool(ok))
        self.lines.append(('PASS ' if ok else 'FAIL ') + self.name + ': ' + what)
        if not ok and out: self.lines.append('       ' + str(out).strip()[-1500:].replace('\n', '\n       '))

    def expect(self, line, *want, secs=20, no=()):
        out = self.cmd(line, secs)
        self.check(line if len(line) < 110 else line[:107] + '...', all(re.search(w, out) for w in want) and not any(re.search(w, out) for w in no), out)
        return out

    def end(self):
        self.q.kill()
        (OUT / f'{self.name}.log').write_bytes(self.buf)
        print('\n'.join(self.lines), flush=True)


# ── QEMU's network ──

def slirp():
    m = Machine('qemu', ['-netdev', 'user,id=n0'])
    e = m.expect
    # until ifconfig shows it: the address, or that there is none
    HAS = 'for i in $(seq 100); do ifconfig | grep -q "inet %s" && break; sleep 0.1; done; ifconfig eth0 2>/dev/null | head -3 || ifconfig | head -3'
    try:
        m.check('starts', m.wait(r'banana@[\w-]+:[^\n]*\$ ', 120, 0), m.text(0))
        m.cmd('cd')
        e(HAS % '10.0.2.15', r'inet 10\.0\.2\.15  netmask 255\.255\.255\.0  gateway 10\.0\.2\.2', r'dns 10\.0\.2\.3  \(dhcp bound, lease 86400s')
        out = e('dmesg | grep -i "dhcp: bound"; service dhcpc status', r'dhcp: bound 10\.0\.2\.15 gw 10\.0\.2\.2 dns 10\.0\.2\.3 lease 86400s', r'dhcpc +up +process \d+ \(starts at boot\)')
        e('cat /var/log/dhcpc.log', r'eth0: asks for an address\n', r'eth0: 10\.0\.2\.15, gateway 10\.0\.2\.2, DNS 10\.0\.2\.3, for 86400 s \(from 10\.0\.2\.2\)')
        e('cat /dev/dhcp', r'Permission denied', 'rc-1')
        e('doas cat /dev/dhcp', r'busy', 'rc-1')
        # its client killed: another takes the lease over, the card keeps its address all along
        m.cmd('P=$(cat /run/dhcpc.pid); (for i in $(seq 60); do ifconfig | grep -c "inet 10.0.2.15"; sleep 0.05; done) > seen.txt & true')
        e('doas kill -9 $P; for i in $(seq 100); do N=$(cat /run/dhcpc.pid 2>/dev/null); [ "$N" -gt "$P" ] 2>/dev/null && break; sleep 0.1; done; [ -n "$P" ] && [ "$N" != "$P" ] && echo another', r'\nanother\n')
        e('wait; sort seen.txt | uniq -c; tail -1 /var/log/dhcpc.log', r'\n +60 1\n', r'goes on with 10\.0\.2\.15, \d+ s old')
        e('ifconfig | head -3', r'dhcp bound, lease 86400s')
        # a static address, and back
        e('doas ifconfig eth0 10.0.2.77 netmask 255.255.255.0 gw 10.0.2.2; ifconfig | head -3', r'inet 10\.0\.2\.77', r'\(static\)')
        e('sleep 1; ifconfig | grep -c "10.0.2.77"; tail -1 /var/log/dhcpc.log', r'\n?1\n', no=['asks'])
        e('doas dhcp', 'requesting a lease', r'inet 10\.0\.2\.15', 'dhcp bound', 'rc-0', no=['static'])
        # without it
        e('doas service dhcpc stop; service dhcpc status', r'dhcpc +down', 'rc-1')
        e('ifconfig | head -3', r'inet 10\.0\.2\.15')
        t0 = time.monotonic()
        e('doas dhcp', r'service dhcpc', 'rc-1', secs=12)
        m.check('   said at once', time.monotonic() - t0 < 5 * T, time.monotonic() - t0)
        e('ifconfig | head -3', r'\(none\)  - dhcp: its client does not run \(service dhcpc\)')
        # orders that are not: another run's, no address, nonsense
        for o, why in (('bound 1 10.0.2.99 255.255.255.0 10.0.2.2 10.0.2.3 10.0.2.2 60', 'Stale|stale|error 116'), ('bound 1 127.0.0.1 255.0.0.0 0.0.0.0 0.0.0.0 10.0.2.2 60', 'Invalid'),
                       ('bound 1 10.0.2.99', 'Invalid'), ('hello', 'Invalid')):
            e(f'doas sh -c "echo {o} > /dev/dhcp"', why, 'rc-[1-9]')
        e('ifconfig | grep -c "10.0.2.99\\|127.0.0.1  netmask 255.0.0.0  gateway"', r'\n?0\n')
        e('doas service dhcpc start; ' + HAS % '10.0.2.15', r'inet 10\.0\.2\.15')
        # the cable
        m.monitor('set_link n0 off')
        e('sleep 1; ifconfig | head -1', 'NO-CARRIER')
        m.cmd('doas dhcp', 25)
        e('ifconfig | head -3', r'\(none\)  - dhcp: discovering')
        m.cmd('date +%s%N > t0')
        m.monitor('set_link n0 on')
        out = e('for i in $(seq 200); do ifconfig | grep -q "inet 10.0.2.15" && break; sleep 0.05; done; echo "ms $(( ($(date +%s%N) - $(cat t0)) / 1000000 ))"; ifconfig | head -3', r'inet 10\.0\.2\.15')
        g = re.search(r'ms (\d+)', out)
        m.check('   within 2 s of the cable', g and int(g[1]) < 2000 * T, out)
        # idle, it sleeps
        out = m.cmd('P=$(cat /run/dhcpc.pid); u() { cut -d" " -f14,15 /proc/$P/stat; }; u; sleep 3; u')
        g = re.findall(r'^(\d+) (\d+)$', out, re.M)
        m.check('   idle, it uses no processor time', len(g) == 2 and sum(map(int, g[1])) - sum(map(int, g[0])) <= 1, out)
        e('dmesg | grep -ic "page fault\\|panic"', r'\b0\b')
    finally:
        m.end()


# ── a network of our own ──

class Server(threading.Thread):
    """10.9.0.1: answers ARP, DHCP and DNS, on frames QEMU sends to a socket."""
    ME, MAC = bytes([10, 9, 0, 1]), bytes.fromhex('525400000001')

    def __init__(self):
        super().__init__(daemon=True)
        self.mine, self.theirs = TMP / 'net.srv', TMP / 'net.vm'
        self.s = socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM)
        self.s.bind(str(self.mine))
        self.s.settimeout(0.2)
        self.lease, self.mode, self.ip, self.seen, self.on = 6, 'ok', 50, [], True
        self.asked = []

    def net(self): return ['-netdev', f'dgram,id=n0,local.type=unix,local.path={self.theirs},remote.type=unix,remote.path={self.mine}']

    def frame(self, dst, kind, body):
        try: self.s.sendto((dst + self.MAC + struct.pack('>H', kind) + body).ljust(60, b'\0'), str(self.theirs))
        except OSError: pass

    def udp(self, dst, data, ip=b'\xff' * 4, port=68, sport=67, me=None):
        def csum(b):
            t = sum(struct.unpack(f'>{len(b) // 2}H', b))
            while t >> 16: t = (t & 0xFFFF) + (t >> 16)
            return ~t & 0xFFFF
        h = struct.pack('>BBHHHBBH4s4s', 0x45, 0, 28 + len(data), 1, 0, 64, 17, 0, me or self.ME, ip)
        h = h[:10] + struct.pack('>H', csum(h)) + h[12:]
        self.frame(dst, 0x800, h + struct.pack('>HHHH', sport, port, 8 + len(data), 0) + data)

    def dns(self, f):
        """nN.test: 10.9.0.N; junkN.test: after answers that are not; none.test: no such name; quiet.test: nothing"""
        q = f[42:20 + struct.unpack('>H', f[38:40])[0] + 14]
        if len(q) < 17: return
        i, labels = 12, []
        while q[i]: labels.append(q[i + 1:i + 1 + q[i]].decode()); i += 1 + q[i]
        ask, name = q[12:i + 5], '.'.join(labels)
        port = struct.unpack('>H', f[34:36])[0]
        self.asked.append(dict(t=time.monotonic(), name=name, id=q[:2], port=port))
        say = lambda b, sport=53: self.udp(f[6:12], b, f[26:30], port, sport)
        n = re.sub(r'\D', '', name)
        def good(id=q[:2], ask=ask, n=n, ptr=b'\xc0\x0c'):
            return id + b'\x81\x80\0\1\0\1\0\0\0\0' + ask + ptr + b'\0\1\0\1\0\0\x0e\x10\0\4' + bytes([10, 9, 0, int(n or 0)])
        if name == 'quiet.test': return
        if name == 'none.test': return say(q[:2] + b'\x81\x83\0\1\0\0\0\0\0\0' + ask)
        if name.startswith('junk'):
            say(good(id=bytes([q[0] ^ 1, q[1]]), n='66'))
            say(good(ask=b'\4evil\4test\0\0\1\0\1', n='66'))
            say(good(n='66'), sport=54)
            self.udp(f[6:12], good(n='66'), f[26:30], port, 53, me=bytes([10, 9, 0, 9]))
            say(good()[:11])
            say(b'')
            say(os.urandom(500))
        say(good())

    def reply(self, req, kind, tail=b'\xff', xid=None):
        b = bytearray(240)
        b[0:4] = 2, 1, 6, 0
        b[4:8] = xid or req[4:8]
        b[16:20] = bytes([10, 9, 0, self.ip]) if kind != 6 else b'\0' * 4
        b[28:44] = req[28:44]
        b[236:240] = b'\x63\x82\x53\x63'
        o = bytes([53, 1, kind, 54, 4]) + self.ME
        if kind != 6: o += b'\x01\x04\xff\xff\xff\x00\x03\x04' + self.ME + b'\x06\x04' + self.ME + b'\x33\x04' + struct.pack('>I', self.lease)
        return bytes(b) + o + tail

    def run(self):
        while self.on:
            try: f = self.s.recv(4096)
            except socket.timeout: continue
            kind = f[12:14]
            if kind == b'\x08\x06' and f[20:22] == b'\0\x01' and f[38:42] == self.ME:
                self.frame(f[6:12], 0x806, b'\0\x01\x08\0\x06\x04\0\x02' + self.MAC + self.ME + f[22:32])
            if kind == b'\x08\0' and f[23] == 17 and f[30:34] == self.ME and f[36:38] == b'\0\x35': self.dns(f)
            if kind != b'\x08\0' or f[23] != 17 or f[36:38] != b'\0\x43': continue
            d, opt, i = f[42:], {}, 240
            while i < len(d) - 1 and d[i] != 255:
                if d[i] == 0: i += 1; continue
                opt[d[i]] = d[i + 2:i + 2 + d[i + 1]]
                i += 2 + d[i + 1]
            what = opt.get(53, b'\0')[0]
            self.seen.append(dict(t=time.monotonic(), what=what, to=f[30:34], ciaddr=d[12:16], name=opt.get(12, b''), mode=self.mode, bcast=d[10] >> 7))
            if self.mode == 'silent': continue
            if self.mode == 'junk':                  # what looks like an answer and is not
                good = self.reply(d, 2 if what == 1 else 5)
                self.udp(b'\xff' * 6, good[:100])
                self.udp(b'\xff' * 6, self.reply(d, 5, xid=b'\1\2\3\4'))
                self.udp(b'\xff' * 6, good[:236] + b'\0\0\0\0' + good[240:])
                self.udp(b'\xff' * 6, good[:240] + b'\x35')                              # an option cut short
                self.udp(b'\xff' * 6, good[:240] + b'\x33\xff\x01')
                self.udp(b'\xff' * 6, good[:28] + b'\xaa' * 16 + good[44:])                # another card's
                continue
            if what == 1: self.udp(b'\xff' * 6, self.reply(d, 2))
            elif what == 3: self.udp(b'\xff' * 6, self.reply(d, 6 if self.mode == 'nak' else 5))

    def count(self, what, since=0): return sum(1 for x in self.seen if x['what'] == what and x['t'] >= since)


def ours():
    srv = Server()
    m = Machine('ours', srv.net())
    srv.start()
    e = m.expect
    WAIT = 'for i in $(seq %d); do ifconfig | %s && break; sleep 0.1; done; ifconfig | head -3'
    HAS = lambda ip, n=150: WAIT % (n * T, f'grep -q "inet {ip} "')
    try:
        m.check('starts', m.wait(r'banana@[\w-]+:[^\n]*\$ ', 120, 0), m.text(0))
        e(HAS('10.9.0.50'), r'inet 10\.9\.0\.50  netmask 255\.255\.255\.0  gateway 10\.9\.0\.1', r'dns 10\.9\.0\.1  \(dhcp (bound|renewing), lease 6s', secs=40)
        m.check('   it gave this machine\'s name', all(x['name'] == b'banana-os' for x in srv.seen) and srv.seen, srv.seen)
        m.check('   without an address, the answers are asked for as broadcasts', all(x['bcast'] and x['to'] == b'\xff' * 4 for x in srv.seen if x['ciaddr'] == b'\0' * 4), srv.seen)
        t = time.monotonic()
        m.cmd('for i in $(seq 70); do ifconfig | grep -c "inet 10.9.0.50 "; sleep 0.2; done > seen.txt', 40)
        e('sort -u seen.txt', r'(^|\n)1\nrc-0')
        r = [x for x in srv.seen if x['t'] > t and x['what'] == 3]
        m.check('   renewed twice at least, asking the server itself for the same address', len(r) >= 2 and all(x['to'] == srv.ME and x['ciaddr'] == bytes([10, 9, 0, 50]) for x in r) and not srv.count(1, t), r)
        # refused: another address, asked for afresh
        srv.ip = 51
        t = time.monotonic()
        srv.mode = 'nak'
        for _ in range(100 * T):
            if any(x['mode'] == 'nak' and x['what'] == 3 for x in srv.seen): break
            time.sleep(0.1)
        srv.mode = 'ok'
        e(HAS('10.9.0.51'), r'inet 10\.9\.0\.51 ', secs=30)
        e('grep -c "the lease is over" /var/log/dhcpc.log', r'\n?[1-9]\d*\n')
        # no answer: the address goes with the lease, not before
        srv.mode = 'silent'
        t = time.monotonic()
        out = e(WAIT % (150 * T, 'grep -q "inet (none)"'), r'\(none\)  - dhcp: discovering', secs=30)
        m.check('   it tried the server, then everyone', {x['to'] for x in srv.seen if x['t'] > t and x['what'] == 3} >= {b'\xff' * 4}, srv.seen[-8:])
        # answers that are not: none taken
        srv.mode = 'junk'
        t = time.monotonic()
        m.cmd('doas dhcp', 25)
        e('ifconfig | head -3; service dhcpc status', r'\(none\)  - dhcp: discovering', r'dhcpc +up')
        m.check('   it kept asking', srv.count(1, t) >= 2, srv.seen[-8:])
        srv.lease, srv.mode = 600, 'ok'
        e(HAS('10.9.0.51', 300), r'inet 10\.9\.0\.51 .*\n.*lease 600s', secs=40)
        # names: asked by a process without rights (apps/fetchd), kept by the kernel
        asked = lambda name: [x for x in srv.asked if x['name'] == name]
        e('nslookup n77.test; nslookup n77.test', r'10\.9\.0\.77[^$]*10\.9\.0\.77', 'rc-0')
        m.check('   asked once', len(asked('n77.test')) == 1, srv.asked)
        e('for p in /proc/[0-9]*; do tr "\\0" " " < $p/cmdline 2>/dev/null | grep -q -- "^fetchd --client" && grep Uid $p/status; done', r'Uid:\s+65534\s+65534\s+65534')
        e('nslookup junk78.test', r'10\.9\.0\.78', 'rc-0', no=[r'10\.9\.0\.66'])
        e('nslookup none.test', 'rc-1', no=['Address:'])
        e('for i in 1 2 3 4 5 6 7 8; do nslookup n$i.test > o$i & done; wait; for i in 1 2 3 4 5 6 7 8; do grep -c "Address: 10.9.0.$i$" o$i; done | sort | uniq -c', r'\b8 1\n')
        m.check('   from ports and with numbers nobody can guess', len({x['port'] for x in srv.asked}) >= 8 and len({x['id'] for x in srv.asked}) >= 8, srv.asked)
        t0 = time.monotonic()
        e('nslookup quiet.test', 'rc-1', secs=20)
        m.check('   given up after some seconds, asked again meanwhile', len(asked('quiet.test')) >= 2 and time.monotonic() - t0 < 12 * T, (time.monotonic() - t0, asked('quiet.test')))
        e('doas service fetchd stop; nslookup n77.test; nslookup n90.test', r'10\.9\.0\.77', 'rc-1', no=[r'10\.9\.0\.90'], secs=30)
        e('doas service fetchd start; for i in $(seq 100); do service fetchd status > /dev/null && break; sleep 0.1; done; nslookup n90.test', r'10\.9\.0\.90', 'rc-0')
        e('grep "started again" /var/log/init.log; dmesg | grep -ic "page fault\\|panic"', r'\b0\b', no=['started again'])
    finally:
        srv.on = False
        m.end()


def guard(f):
    try: f()
    except BaseException as x:
        with LOCK: RES.append(False)
        print(f'FAIL {f.__name__}: {type(x).__name__}: {x}', flush=True)


ts = [threading.Thread(target=guard, args=(f,)) for f in (slirp, ours)]
for t in ts: t.start()
for t in ts: t.join()
shutil.rmtree(TMP, ignore_errors=True)
print(f'{sum(RES)} passed, {len(RES) - sum(RES)} failed; logs: {OUT}')
sys.exit(not RES or not all(RES))

#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The firewall (net/firewall.c, `firewall`) from outside, in QEMU: this script is the
network - the other computers on 10.9.0.0/24, one Ethernet frame at a time - and looks at
what the system answers, and at what leaves it:
  - off: an open port answers, a closed one refuses; on: neither says anything, nor to a
    ping or a segment of no connection; what was refused is in `firewall log`;
  - rules: a port, for a network only, six tries in 30 seconds (limit), deny before allow;
  - a connection that was let in goes on when its rule is gone;
  - UDP: who was asked may answer, others not;
  - going out: an address, a program by its name, all but one program;
  - saved in /etc/firewall.conf, and read again after a change by hand."""
import argparse, os, re, shutil, socket, struct, subprocess, sys, threading, time
from pathlib import Path

root = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
ap.add_argument('--iso', default='Banana_OS.iso')
KVM = os.access('/dev/kvm', os.R_OK | os.W_OK)
ap.add_argument('--accel', default='kvm' if KVM else 'tcg,thread=multi')
a = ap.parse_args()
out = root / 'build/logs/firewall'
shutil.rmtree(out, ignore_errors=True)
out.mkdir(parents=True)
ME, MAC = '10.9.0.2', bytes.fromhex('525400123456')
SYN, ACK, RST, PSH = 2, 16, 4, 8


def csum(b):
    b += b'\0' * (len(b) & 1)
    s = sum(struct.unpack('>%dH' % (len(b) // 2), b))
    while s >> 16: s = (s & 0xFFFF) + (s >> 16)
    return ~s & 0xFFFF


class Net:
    """The wire: every address of 10.9.0.0/24 but the system's is here"""
    def __init__(self):
        self.s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); self.s.bind(('127.0.0.1', 0))
        q = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); q.bind(('127.0.0.1', 0)); self.peer = q.getsockname(); q.close()
        self.got = []; self.cv = threading.Condition()
        threading.Thread(target=self.listen, daemon=True).start()

    def args(self):
        return ['-netdev', f'dgram,id=n,local.type=inet,local.host=127.0.0.1,local.port={self.peer[1]},remote.type=inet,remote.host=127.0.0.1,remote.port={self.s.getsockname()[1]}',
                '-device', 'e1000,netdev=n,mac=52:54:00:12:34:56']

    @staticmethod
    def mac(ip): return b'\x02\0\0\0\0' + socket.inet_aton(ip)[3:]

    def listen(self):
        while True:
            f = self.s.recv(65536)
            if f[12:14] == b'\x08\x06' and f[20:22] == b'\0\x01':             # who has..?
                ip = socket.inet_ntoa(f[38:42])
                if ip != ME: self.s.sendto(f[6:12] + self.mac(ip) + f[12:20] + b'\0\x02' + self.mac(ip) + f[38:42] + f[22:32], self.peer)
            elif f[12:14] == b'\x08\0':
                p = f[14:14 + struct.unpack('>H', f[16:18])[0]]
                t = p[(p[0] & 15) * 4:]
                d = {'proto': p[9], 'src': socket.inet_ntoa(p[12:16]), 'dst': socket.inet_ntoa(p[16:20])}
                if p[9] == 6: d.update(zip(('sport', 'dport', 'seq', 'ack', 'off', 'flags'), struct.unpack('>HHIIBB', t[:14])), data=t[(t[12] >> 4) * 4:])
                elif p[9] == 17: d.update(zip(('sport', 'dport'), struct.unpack('>HH', t[:4])), data=t[8:])
                else: d.update(type=t[0], data=t)
                with self.cv: self.got.append(d); self.cv.notify_all()

    def ip(self, src, proto, body, dst=ME):
        h = struct.pack('>BBHHHBBH', 0x45, 0, 20 + len(body), 1, 0x4000, 64, proto, 0) + socket.inet_aton(src) + socket.inet_aton(dst)
        h = h[:10] + struct.pack('>H', csum(h)) + h[12:]
        self.s.sendto((MAC + self.mac(src) + b'\x08\0' + h + body).ljust(60, b'\0'), self.peer)

    def with_sum(self, src, proto, t, at):
        ph = socket.inet_aton(src) + socket.inet_aton(ME) + struct.pack('>BBH', 0, proto, len(t))
        self.ip(src, proto, t[:at] + struct.pack('>H', csum(ph + t)) + t[at + 2:])

    def tcp(self, src, sport, dport, flags, seq=1000, ack=0, data=b''):
        self.with_sum(src, 6, struct.pack('>HHIIBBHHH', sport, dport, seq, ack, 0x50, flags, 65535, 0, 0) + data, 16)

    def udp(self, src, sport, dport, data): self.with_sum(src, 17, struct.pack('>HHHH', sport, dport, 8 + len(data), 0) + data, 6)

    def ping(self, src):
        m = struct.pack('>BBHHH', 8, 0, 0, 77, 1) + b'abcdefgh'
        self.ip(src, 1, m[:2] + struct.pack('>H', csum(m)) + m[4:])

    def wait(self, secs=1.5, **want):
        """the first packet of the system that is so, or None"""
        end = time.time() + secs
        with self.cv:
            while True:
                for i, d in enumerate(self.got):
                    if all(d.get(k) == v for k, v in want.items()): return self.got.pop(i)
                if time.time() >= end: return None
                self.cv.wait(max(0.01, end - time.time()))

    port = 20000
    def knock(self, dport, src='10.9.0.9', secs=1.5):
        """what a SYN gets: 'open', 'closed' or 'nothing'"""
        Net.port += 1
        self.tcp(src, Net.port, dport, SYN)
        r = self.wait(secs, proto=6, dst=src, dport=Net.port)
        if r and r['flags'] & RST: return 'closed'
        if r: self.tcp(src, Net.port, dport, RST, seq=1001); return 'open'
        return 'nothing'


net = Net()
sp = str(out / 's')
# (avx2=off: QEMU 8's own emulation reads past the end of memory in it - OpenSSL's SHA-512)
vm = subprocess.Popen(['qemu-system-x86_64', '-accel', a.accel, '-cpu', 'max,avx2=off' if not KVM else 'host', '-smp', '2', '-m', '2G', '-display', 'none', *net.args(),
                       '-chardev', f'socket,id=s,path={sp},server=on,wait=off,logfile={out}/serial.log', '-serial', 'chardev:s', '-cdrom', a.iso, '-boot', 'd'],
                      cwd=out, stderr=open(out / 'qemu.txt', 'w'))
for _ in range(100):
    if os.path.exists(sp): break
    time.sleep(0.1)
ser = socket.socket(socket.AF_UNIX); ser.connect(sp)
buf, n, good, bad = '', 0, 0, 0


def until(rx, secs):
    global buf
    end = time.time() + secs
    while not re.search(rx, buf):
        ser.settimeout(max(0.05, end - time.time()))
        try: x = ser.recv(65536)
        except socket.timeout: x = None
        if x == b'' or time.time() > end: raise SystemExit(f'FAIL no {rx!r}; the end of what it said:\n{buf[-1500:]}')
        if x: buf = re.sub(r'\x1b\[[0-9;?]*[A-Za-z]|\r', '', buf + x.decode(errors='replace'))


def sh(cmd, secs=40):
    global buf, n
    n += 1; buf = ''
    ser.sendall(f'{cmd}; echo "rc-$? E{n}_$((40+2))"\n'.encode())
    until(rf'E{n}_42', secs)
    return buf[buf.find('\n') + 1:]


def check(what, ok, more=''):
    global good, bad
    good += bool(ok); bad += not ok
    print(('PASS ' if ok else 'FAIL ') + what + ('' if ok else f'   {more}'), flush=True)


try:
    until(r'banana@banana-os.*\$ $', 600)
    sh('ifconfig 10.9.0.2 gw 10.9.0.1 dns 10.9.0.1 > /dev/null; doas sshd start > /dev/null')
    k = [net.knock(22, secs=8), net.knock(23)]
    check('off: an open port answers, a closed one refuses', k == ['open', 'closed'], k)
    net.ping('10.9.0.9')
    check('off: a ping is answered', net.wait(proto=1, type=0))

    t = sh('firewall on')
    check('it says that it is on, and its defaults', 'Firewall: on' in t and 'new connections: in refused, out allowed' in t, t)
    k = [net.knock(22), net.knock(23)]
    check('on: neither port says anything', k == ['nothing', 'nothing'], k)
    net.ping('10.9.0.9'); net.tcp('10.9.0.9', 4000, 23, ACK, ack=5); net.tcp('10.9.0.9', 4001, 22, ACK, ack=5)
    check('nor a ping or a segment of no connection', not net.wait(proto=1, type=0) and not net.wait(0.3, proto=6))
    t = sh('firewall log')
    check('they are in the log', all(re.search(x, t) for x in (r'blocked: in tcp port 22 from 10\.9\.0\.9, 1 time, \d+ s ago', r'in tcp port 23 from', r'blocked: in ping from 10\.9\.0\.9')), t)

    sh('firewall allow tcp 22 from 10.9.0.0/25')
    k = [net.knock(22), net.knock(22, '10.9.0.200'), net.knock(23)]
    check('a port for one network: it may, another may not', k == ['open', 'nothing', 'nothing'], k)
    sh('firewall insert 1 deny in from 10.9.0.8')
    k = [net.knock(22, '10.9.0.8'), net.knock(22, '10.9.0.9')]
    check('the first rule that fits decides', k == ['nothing', 'open'], k)

    # a real connection, and its rule gone
    net.tcp('10.9.0.9', 4100, 22, SYN)
    r = net.wait(4, proto=6, dport=4100)
    s = r['seq'] + 1 if r else 0
    net.tcp('10.9.0.9', 4100, 22, ACK, 1001, s)
    b = net.wait(10, proto=6, dport=4100, flags=ACK | PSH) or {'data': b''}
    check('the server answers behind it', b['data'].startswith(b'SSH-2.0'), b)
    t = sh('firewall reset; firewall on')
    net.got.clear()
    net.tcp('10.9.0.9', 4100, 22, ACK | PSH, 1001, s + len(b['data']), b'SSH-2.0-test\r\n')
    r = net.wait(6, proto=6, dport=4100)
    check('a connection goes on when its rule is gone', r and not r['flags'] & RST and r['ack'] == 1001 + 14 and net.knock(22) == 'nothing', r)
    net.tcp('10.9.0.9', 4100, 22, RST, 1001 + 14)

    sh('firewall limit tcp 22')
    k = [net.knock(22, '10.9.0.30') for _ in range(7)]
    check('limit: six connections, not a seventh; another address still', k == ['open'] * 6 + ['nothing'] and net.knock(22, '10.9.0.31') == 'open', k)

    # UDP
    sh('exec 3<>/dev/udp/10.9.0.9/5555; echo ask >&3')
    q = net.wait(4, proto=17, dport=5555)
    if q:
        net.udp('10.9.0.7', 5555, q['sport'], b'liar\n'); net.udp('10.9.0.9', 5556, q['sport'], b'liar\n'); net.udp('10.9.0.9', 5555, q['sport'], b'answer\n')
    t = sh('echo "got-$(timeout 5 dd bs=100 count=1 <&3 2> /dev/null)"; exec 3<&-; firewall log')
    check('UDP: who was asked may answer, others not', q and 'got-answer' in t and f'in udp port {q["sport"]} from 10.9.0.7' in t and f'in udp port {q["sport"]} from 10.9.0.9' in t, t)

    # going out: the network answers no SYN, so what leaves is seen here
    def leaves(cmd):
        net.got.clear()
        t = sh(cmd + ' > /tmp/o 2>&1; cat /tmp/o')
        return bool(net.wait(0.5, proto=6, flags=SYN)), t
    get = '-s -S -m 2 http://10.9.0.9/'
    k, t = leaves('curl ' + get)
    check('going out is allowed', k, t)
    sh('firewall deny out to 10.9.0.9')
    k, t = leaves('curl ' + get)
    k2, _ = leaves('curl -s -m 2 http://10.9.0.10/')
    check('an address refused: nothing leaves, and the program is told at once', not k and k2 and 'curl: (7)' in t, t)
    sh('firewall reset; firewall on; firewall deny out app curl')
    k, t = leaves('curl ' + get)
    k2, _ = leaves('timeout 2 wget -q -O - http://10.9.0.9/')
    check('a program refused, another not', not k and k2, (k, k2, t))
    t = sh('firewall log')
    check('the log names it', re.search(r'blocked: out tcp port 80 to 10\.9\.0\.9 by curl, .*, rule 1', t), t)
    sh('firewall reset; firewall on; firewall default out deny; firewall allow out app curl; cp $(readlink -f $(command -v curl)) /tmp/curl')
    k, t = leaves('curl ' + get)
    k2, _ = leaves('timeout 2 wget -q -O - http://10.9.0.9/')
    k3, _ = leaves('/tmp/curl ' + get)
    check('all but one program refused, and not by a copy of its name', k and not k2 and not k3, (k, k2, k3, t))
    t = sh('ping -c 1 -W 1 10.9.0.9')
    check('nor does a ping leave', not net.wait(0.3, proto=1, type=8) and 'permission denied' in t.lower(), t)

    # saved
    t = sh('grep -v "^#" /etc/firewall.conf | tr "\\n" "+"')
    check('saved, an order a line', 'on+ping off+default in deny+default out deny+allow out app curl+' in t, t)
    t = sh('echo "allow in tcp 23" | doas tee -a /etc/firewall.conf > /dev/null; firewall reload')
    check('a change by hand is read again', 'rule 2: allow in tcp 23' in t and net.knock(23) == 'closed', t)
    t = sh('firewall allow tcp 99999')
    check('what is no rule is refused, with how to say it', 'usage: firewall' in t and 'rc-1' in t, t)
    t = sh('firewall delete 7')
    check('nor is there a seventh one', 'there is no such rule' in t, t)
    t = sh('firewall off')
    check('off again: everything as before', 'Firewall: off' in t and [net.knock(22), net.knock(24)] == ['open', 'closed'], t)
    t = sh('dmesg | grep -ic "page fault\\|panic"')
    check('the kernel has nothing to say', re.search(r'^0$', t, re.M), t)
finally:
    vm.kill(); vm.wait()
print(f'{good} ok, {bad} failed; log: {out}/serial.log')
sys.exit(1 if bad else 0)

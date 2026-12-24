#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""IPv6 for programs, in QEMU: AF_INET6 sockets (kernel/usock.c), names
(ports/mlibc/sysdeps/banana/generic/resolve.cpp), ping -6, bash's /dev/tcp,
sshd and httpd over IPv6; and all of it refused, IPv4 as always, with IPv6
off. QEMU's network gives the prefix 2001:db8::/64, this script an HTTP
server on ::1 (the guest's 2001:db8::2) and a name server (port 53 of
127.0.0.1: without the right to it, the checks of names are left out).

  tools/test_ipv6_vm.py [--iso Banana_OS.iso]     (an image with mlibc: its command net6test)"""
import argparse, http.server, os, re, socket, socketserver, struct, subprocess, sys, threading, time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser()
ap.add_argument('--iso', default='Banana_OS.iso')
a = ap.parse_args()
OUT = ROOT / 'build/logs/ipv6'
OUT.mkdir(parents=True, exist_ok=True)
# (avx2=off without KVM: QEMU 8.2 emulates vinserti128 reading 32 bytes, not 16. A buffer hashed
# with AVX2 that ends where its mapping does - sshd starts with one - was a page fault)
KVM = os.access('/dev/kvm', os.R_OK | os.W_OK)
T = 1 if KVM else 5
RES = []


class Web(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        body = b'served to ' + self.client_address[0].encode() + b'\n'
        self.send_response(200)
        self.send_header('Content-Length', str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, *args): pass


class Web6(http.server.ThreadingHTTPServer): address_family = socket.AF_INET6


web4 = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Web)
web6 = Web6(('::1', 0), Web)

# ── a name server ──
six = lambda s: socket.inet_pton(socket.AF_INET6, s)
wire = lambda n: b''.join(bytes([len(p)]) + p.encode() for p in n.split('.')) + b'\0'
ZONE = {('six.test', 1): [socket.inet_aton('10.0.2.2')], ('six.test', 28): [six('2001:db8::2')],
        ('four.test', 1): [socket.inet_aton('10.0.2.2')], ('four.test', 28): [],
        ('only6.test', 28): [six('2001:db8::2')], ('only6.test', 1): [],
        ('many.test', 28): [six(f'2001:db8::{k:x}') for k in range(0x10, 0x15)], ('many.test', 1): [],
        ('2.2.0.10.in-addr.arpa', 12): [wire('router.test')],
        ('.'.join(reversed('20010db8000000000000000000000002')) + '.ip6.arpa', 12): [wire('router6.test')],
        ('9.2.0.10.in-addr.arpa', 12): [b'\x05a\x1b[2J\x04test\0']}      # (escapes for a terminal: not a name)


def answer(q, tcp):
    at, labels = 12, []
    while q[at]:
        labels.append(q[at + 1:at + 1 + q[at]].decode())
        at += 1 + q[at]
    kind, = struct.unpack('>H', q[at + 1:at + 3])
    name = '.'.join(labels).lower()
    known = any(n == name for n, _ in ZONE)
    got = ZONE.get((name, kind), [])
    cut = name == 'many.test' and got and not tcp
    if cut: got = got[:1]
    return (q[:2] + struct.pack('>HHHHH', 0x8180 | (0x200 if cut else 0) | (0 if known else 3), 1, len(got), 0, 0) + q[12:at + 5] +
            b''.join(b'\xc0\x0c' + struct.pack('>HHIH', kind, 1, 60, len(d)) + d for d in got))


class Udp(socketserver.BaseRequestHandler):
    def handle(self): self.request[1].sendto(answer(self.request[0], False), self.client_address)


class Tcp(socketserver.BaseRequestHandler):
    def handle(self):
        n, = struct.unpack('>H', self.request.recv(2))
        r = answer(self.request.recv(n), True)
        self.request.sendall(struct.pack('>H', len(r)) + r)


servers = [web4, web6]
try:
    socketserver.ThreadingTCPServer.allow_reuse_address = True
    servers += [socketserver.ThreadingUDPServer(('127.0.0.1', 53), Udp), socketserver.ThreadingTCPServer(('127.0.0.1', 53), Tcp)]
    NAMES = True
except OSError as e:
    print(f'(names are not checked: port 53 of this machine: {e.strerror})')
    NAMES = False
for s in servers: threading.Thread(target=s.serve_forever, daemon=True).start()

# ── the guest ──
sock = OUT / 's.sock'
sock.unlink(missing_ok=True)
q = subprocess.Popen(['qemu-system-x86_64', *(['-accel', 'kvm', '-cpu', 'host'] if KVM else ['-cpu', 'max,avx2=off']), '-smp', '2', '-m', '1G', '-vga', 'std', '-display', 'none',
                      '-nic', 'user,model=virtio-net-pci,ipv4=on,ipv6=on,ipv6-prefix=2001:db8::,ipv6-prefixlen=64', '-cdrom', a.iso, '-boot', 'd', '-monitor', 'none',
                      '-serial', f'unix:{sock},server,nowait'])
for _ in range(100):
    if sock.exists(): break
    time.sleep(0.1)
s = socket.socket(socket.AF_UNIX)
s.connect(str(sock))
s.settimeout(0.1)
buf, count = b'', 0


def text(at): return re.sub(r'\x1b\[[0-9;?]*[A-Za-z]', '', buf[at:].decode(errors='replace')).replace('\r', '')


def wait(rx, secs, at):
    global buf
    end = time.monotonic() + secs * T
    while time.monotonic() < end:
        try: buf += s.recv(65536)
        except socket.timeout: pass
        m = re.search(rx, text(at))
        if m or q.poll() is not None: return m
    return None


def check(what, ok, out=''):
    RES.append(bool(ok))
    print(('PASS ' if ok else 'FAIL ') + what, flush=True)
    if not ok and out: print('       ' + out.strip()[-1500:].replace('\n', '\n       '))


def cmd(line, secs=20):
    global count
    count += 1
    at = len(buf)
    s.sendall(f'{line}; echo rc-$? E{count}_$((40+2))\r'.encode())
    wait(r'E%d_42' % count, secs, at)
    t = text(at)
    return t[t.rfind('$((40+2))') + 9:]


def expect(line, *want, secs=20, no=()):
    out = cmd(line, secs)
    check(line if len(line) < 110 else line[:107] + '...', all(re.search(w, out) for w in want) and not any(re.search(w, out) for w in no), out)
    return out


try:
    check('starts', wait(r'banana@[\w-]+:[^\n]*\$ ', 120, 0), text(0))
    P = 'net6test'
    cmd('for i in $(seq 100); do ifconfig | grep -q "inet 10" && break; sleep 0.1; done')
    if NAMES: expect('doas ifconfig eth0 10.0.2.15 gw 10.0.2.2 dns 10.0.2.2 > /dev/null; cat /proc/net/pnp', 'nameserver 10.0.2.2')
    expect(f'curl -sf http://10.0.2.2:{web4.server_address[1]}/x', 'served to 127', 'rc-0')
    expect(f'{P} off', r'net6test: \d+ ok, 0 failed', 'rc-0', secs=70)
    expect('ping -c 2 10.0.2.2', r'icmp_seq=2 ttl=\d+ time=', ' 0% packet loss', 'rc-0')
    expect('ping -6 -c 1 ::1', r'Address family not supported', no=['rc-0'])
    expect('doas ipv6 on; for i in $(seq 100); do grep -q ^2001 /proc/net/if_inet6 && break; sleep 0.1; done; cat /proc/net/if_inet6',
           r'0{31}1 01 80 10 80 +lo', r'fe80[0-9a-f]{28} 02 40 20 80 +eth0', r'20010db8[0-9a-f]{24} 02 40 00 80 +eth0')
    expect(P, r'net6test: \d+ ok, 0 failed', 'rc-0', secs=70)
    expect('ping -6 -c 2 ::1', r'icmp_seq=2 (ttl|hoplimit)=64 time=', ' 0% packet loss', 'rc-0')
    expect('ping6 -c 2 2001:db8::2', r'64 bytes from [^\n]*icmp_seq=2 (ttl|hoplimit)=\d+', ' 0% packet loss', 'rc-0')
    expect('ping -c 1 2001:db8::2', ' 0% packet loss', 'rc-0')
    expect('ping -c 1 -W 1 2001:db8::99', '100% packet loss', 'rc-1')
    p6 = web6.server_address[1]
    get = lambda host, port: f'''bash -c 'exec 3<>/dev/tcp/{host}/{port} && printf "GET /x HTTP/1.0\\r\\n\\r\\n" >&3 && tail -1 <&3' '''.strip()
    expect(get('2001:db8::2', p6), 'served to ::1', 'rc-0')
    expect('doas sshd start > /dev/null; doas httpd start > /dev/null; for i in $(seq 50); do netstat -ltn | grep -cE ":(22|80) " | grep -q "^[2-9]" && break; sleep 0.2; done; netstat -ltn', r'tcp6 [^\n]*:22 ', secs=60)
    expect("bash -c 'exec 3<>/dev/tcp/::1/22 && head -c 8 <&3'", r'SSH-2\.0-', 'rc-0')
    expect("bash -c 'exec 3<>/dev/tcp/127.0.0.1/22 && head -c 8 <&3'", r'SSH-2\.0-', 'rc-0')
    expect('''bash -c 'exec 3<>/dev/tcp/::1/80 && printf "GET / HTTP/1.0\\r\\n\\r\\n" >&3 && head -1 <&3' ''', r'HTTP/1\.[01] 200', 'rc-0')
    if NAMES:
        expect(f'{P} ask six.test', r'six\.test: 2001:db8::2 10\.0\.2\.2 \(', r'six\.test: 2001:db8::2 \(')
        expect(f'{P} ask four.test', r'four\.test: 10\.0\.2\.2 \(', r'four\.test: (Name or service|No address)')
        expect(f'{P} ask only6.test', r'only6\.test: 2001:db8::2 \([^\n]*\n[^\n]*only6\.test: 2001:db8::2 \(')
        expect(f'{P} ask many.test', r'many\.test:( 2001:db8::1[0-4]){5} \(')
        expect(f'{P} ask gone.test', r'gone\.test: Name or service not known \(\d{1,3} ms\)')
        expect(f'{P} name 10.0.2.2; {P} name 2001:db8::2', r'10\.0\.2\.2: router\.test', r'2001:db8::2: router6\.test')
        expect(f'{P} name 10.0.2.9 | cat -v', r'10\.0\.2\.9: 10\.0\.2\.9\n', no=[r'\^\['])
        expect('ping -c 1 only6.test', r'router6\.test|2001:db8::2', ' 0% packet loss')
        expect(get('six.test', p6), 'served to ::1')
        expect('doas sh -c "echo nameserver 192.0.2.1 > /etc/resolv.conf; echo nameserver 10.0.2.2 >> /etc/resolv.conf"; ' + f'{P} ask only6.test; doas rm /etc/resolv.conf', r'only6\.test: 2001:db8::2 \(', secs=40)
    expect(f'doas ipv6 off; {P} off', r'net6test: \d+ ok, 0 failed', secs=70)
    expect("bash -c 'exec 3<>/dev/tcp/127.0.0.1/22 && head -c 8 <&3'", r'SSH-2\.0-', 'rc-0')
    expect('dmesg | grep -ic "page fault\\|panic"', r'\b0\b')
finally:
    q.kill()
    (OUT / 'serial.log').write_bytes(buf)
print(f'{sum(RES)} passed, {len(RES) - sum(RES)} failed; log: {OUT}/serial.log')
sys.exit(not all(RES))

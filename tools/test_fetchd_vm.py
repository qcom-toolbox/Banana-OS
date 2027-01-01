#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The system's own web requests as a program (apps/fetchd, a service of init's):
the API, through tools/tests/webget.c under the names curl and wget (the
image's own have their own network code: test_curl_vm.py), against servers
this script plays (HTTP, HTTPS): whole files,
chunked, redirected, cut in the middle, silent; stopped with Ctrl+C or killed;
who reads what a server sends; the program killed and stopped.

  tools/test_fetchd_vm.py [--iso Banana_OS.iso]"""
import argparse, hashlib, http.server, os, re, shutil, socket, ssl, subprocess, sys, tempfile, threading, time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser()
ap.add_argument('--iso', default='Banana_OS.iso')
a = ap.parse_args()
OUT = ROOT / 'build/logs/fetchd'
OUT.mkdir(parents=True, exist_ok=True)
KVM = os.access('/dev/kvm', os.R_OK | os.W_OK)
T = 1 if KVM else 4
RES = []
TMP = Path(tempfile.mkdtemp(prefix='fetchd-'))      # (sockets: a short path)
BIG = os.urandom(1 << 20) * 24
SMALL = os.urandom(3 << 20)
sha = lambda b: hashlib.sha256(b).hexdigest()
(TMP / 'app').mkdir()                              # (with the SDK's own small libc: CI has no mlibc here)
shutil.copy(ROOT / 'tools/tests/webget.c', TMP / 'app')
(TMP / 'app/Makefile').write_text(f'APP = webget\nTITLE = webget\nVERSION = 1.0\nTYPE = console\nDESCRIPTION = test\nAUTHOR = test\nSRCS = webget.c\nBANANA_LIBC = sdk\ninclude {ROOT}/sdk/banana.mk\n')
subprocess.run(['make', '-s', '-C', str(TMP / 'app'), 'webget-x86_64.bpk'], check=True, stdout=subprocess.DEVNULL)
TOOL = next((TMP / 'app').rglob('app-x86_64')).read_bytes()


class Web(http.server.BaseHTTPRequestHandler):
    protocol_version = 'HTTP/1.1'
    seen, cut, conns, now, most, certs = [], [], set(), 0, 0, b''
    lock = threading.Lock()

    def log_message(self, *_): pass

    def answer(self, d, code=200, **more):
        self.send_response(code)
        for k, v in more.items(): self.send_header(k.replace('_', '-'), v)
        self.send_header('Content-Length', str(len(d)))
        self.end_headers()
        if self.command != 'HEAD': self.wfile.write(d)

    def do_POST(self):
        d = self.rfile.read(int(self.headers['Content-Length']))
        self.answer(f'{self.command} {self.headers["Content-Type"]} {len(d)} {sha(d)}\n'.encode())

    def do_GET(self):
        p = self.path
        Web.seen.append((p, dict(self.headers)))
        Web.conns.add((p, self.client_address[1]))
        if p == '/webget': self.answer(TOOL)
        elif p == '/hello': self.answer(b'hello from the test\n', X_Test='yes')
        elif p == '/big': self.answer(BIG)
        elif p == '/small': self.answer(SMALL)
        elif p.startswith('/to/'): self.answer(b'', 302, Location='/' + p[4:])
        elif p == '/loop': self.answer(b'', 302, Location='/loop')
        elif p == '/none': self.answer(b'no such page\n', 404)
        elif p == '/certs': self.answer(Web.certs)
        elif p == '/chunks':
            self.send_response(200)
            self.send_header('Transfer-Encoding', 'chunked')
            self.end_headers()
            for i in range(0, len(SMALL), 77777):
                c = SMALL[i:i + 77777]
                self.wfile.write(b'%x\r\n' % len(c) + c + b'\r\n')
            self.wfile.write(b'0\r\n\r\n')
        elif p == '/cut':                               # the connection breaks after a third, then after two
            r = re.match(r'bytes=(\d+)-', self.headers.get('Range', ''))
            at = int(r[1]) if r else 0
            d = SMALL[at:at + len(SMALL) // 3 + 1000]
            self.send_response(206 if r else 200)
            if r: self.send_header('Content-Range', f'bytes {at}-{len(SMALL) - 1}/{len(SMALL)}')
            self.send_header('Content-Length', str(len(SMALL) - at))
            self.end_headers()
            self.wfile.write(d)
            self.wfile.flush()
            self.close_connection = True
        elif p == '/silent':
            try: self.connection.recv(1)
            finally: Web.cut.append(p); self.close_connection = True
        elif p.startswith('/slow'):
            with Web.lock: Web.now += 1; Web.most = max(Web.most, Web.now)
            self.send_response(200)
            self.send_header('Content-Length', str(len(BIG)))
            self.end_headers()
            try:
                for i in range(0, len(BIG), 65536):
                    self.wfile.write(BIG[i:i + 65536])
                    time.sleep(0.02)
            except OSError: Web.cut.append(p); self.close_connection = True
            with Web.lock: Web.now -= 1
        elif p == '/cookie': self.answer(b'<html><title>one</title><script>location.href="/second"</script>first page</html>', Content_Type='text/html', Set_Cookie='taste=banana; Path=/')
        elif p == '/second': self.answer(b'<html><title>two</title>second page</html>', Content_Type='text/html')
        else: self.answer(b'?', 404)
    do_HEAD = do_GET


def serve(tls=None, name='IP:10.0.2.2'):
    s = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Web)
    s.daemon_threads = True
    if tls:
        crt, key = TMP / f'c{tls}{name[:2]}.pem', TMP / f'k{tls}{name[:2]}.pem'
        subprocess.run(['openssl', 'req', '-x509', '-newkey', 'rsa:2048', '-nodes', '-days', '2', '-subj', f'/CN={name[:2]}', '-addext', f'subjectAltName={name}', '-keyout', key, '-out', crt], check=True, capture_output=True)
        c = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        c.minimum_version = c.maximum_version = tls
        Web.certs += crt.read_bytes()
        c.load_cert_chain(crt, key)
        s.socket = c.wrap_socket(s.socket, server_side=True, do_handshake_on_connect=False)
    threading.Thread(target=s.serve_forever, daemon=True).start()
    return s.server_address[1]


class Machine:
    def __init__(self):
        self.buf, self.count = b'', 0
        ser = TMP / 'ser'
        self.q = subprocess.Popen(['qemu-system-x86_64', '-m', '1024', '-smp', '2', '-display', 'none', '-no-reboot', '-cdrom', a.iso, '-boot', 'd', '-nic', 'user,model=e1000',
                                   '-monitor', 'none', '-chardev', f'socket,id=ser,path={ser},server=on,wait=off', '-serial', 'chardev:ser']
                                  + (['-enable-kvm', '-cpu', 'host'] if KVM else ['-cpu', 'max,avx2=off']), stdout=subprocess.DEVNULL, stderr=(OUT / 'qemu.log').open('wb'))
        self.s = socket.socket(socket.AF_UNIX)
        for _ in range(200):
            try: self.s.connect(str(ser)); break
            except OSError: time.sleep(0.05)
        self.s.settimeout(0.1)

    def text(self, at): return re.sub(r'\x1b\[[0-9;?]*[A-Za-z]', '', self.buf[at:].decode(errors='replace')).replace('\r', '')

    def wait(self, rx, secs, at):
        end = time.monotonic() + secs * T
        while time.monotonic() < end:
            try: self.buf += self.s.recv(65536)
            except socket.timeout: pass
            r = re.search(rx, self.text(at))
            if r or self.q.poll() is not None: return r
        return None

    def send(self, s): self.s.sendall(s.encode())

    def cmd(self, line, secs=20):
        self.count += 1
        at = len(self.buf)
        self.send(f'{line}; echo rc-$? E{self.count}_$((40+2))\r')
        self.wait(r'E%d_42' % self.count, secs, at)
        t = self.text(at)
        return t[t.rfind('$((40+2))') + 9:]


m = Machine()
def check(what, ok, out=''):
    RES.append(bool(ok))
    print(('PASS ' if ok else 'FAIL ') + what, flush=True)
    if not ok and out: print('       ' + str(out).strip()[-1500:].replace('\n', '\n       '), flush=True)

def e(line, *want, secs=20, no=()):
    out = m.cmd(line, secs)
    miss = [w for w in want if not re.search(w, out)] + [f'not {w}' for w in no if re.search(w, out)]
    check(line if len(line) < 110 else line[:107] + '...', not miss, f'{out}\n(missing: {miss})')
    return out

def until(what, f, secs=10):
    end = time.monotonic() + secs * T
    while time.monotonic() < end and not f(): time.sleep(0.1)
    check(what, f())

CLIENTS = 'for p in /proc/[0-9]*; do tr "\\0" " " < $p/cmdline 2>/dev/null | grep -q -- "^fetchd --client" && echo client ${p#/proc/}; done'
try:
    H, S, S12 = f'http://10.0.2.2:{serve()}', f'https://10.0.2.2:{serve(ssl.TLSVersion.TLSv1_3)}', f'https://10.0.2.2:{serve(ssl.TLSVersion.TLSv1_2)}'
    OTHER = f'https://10.0.2.2:{serve(ssl.TLSVersion.TLSv1_3, "DNS:elsewhere.test")}'
    check('starts', m.wait(r'banana@[\w-]+:[^\n]*\$ ', 120, 0), m.text(0))
    m.cmd('cd')
    e('for i in $(seq 100); do ifconfig | grep -q "inet 10.0.2.15" && break; sleep 0.1; done; service fetchd status', r'fetchd +up +process \d+ \(starts at boot\)')
    e('cat /dev/fetch; cat /dev/fetch/0', 'Permission denied[^$]*Permission denied', 'rc-1')
    e('doas cat /dev/fetch; doas cat /dev/fetch/0', 'busy[^$]*No such file', 'rc-1')
    e(f'mkdir bin; curl -s -o bin/curl {H}/webget; chmod 755 bin/curl; cp bin/curl bin/wget; PATH=$HOME/bin:$PATH; hash -r; type curl wget',
      r'curl is /home/banana/bin/curl', r'wget is /home/banana/bin/wget', 'rc-0')
    e('cryptotest', 'all crypto self-tests passed', 'rc-0', no=['FAIL'])

    # an answer, its headers, what is said on the way
    e(f'curl {H}/hello', 'hello from the test', 'rc-0')
    # https: who the server is (net/x509.c). Nobody vouches for this one, until the owner does
    e(f'curl {S}/hello', r'curl: \(35\) .*signed its certificate itself', 'rc-35', no=['hello from'])
    e(f'curl -s {H}/certs | doas tee /etc/trusted-certificates.pem | grep -c BEGIN; curl {S}/hello', r'3\n', 'hello from the test', 'rc-0')
    e(f'curl {OTHER}/hello', r'curl: \(35\) .*for another name than 10\.0\.2\.2', 'rc-35', no=['hello from'])
    e(f'curl {S12}/hello', r'curl: \(35\) .*protocol_version', 'rc-35')      # (net/tls.c speaks TLS 1.3 only: said as such)
    e(f'curl -I {H}/hello', r'HTTP/1\.1 200', '(?i)x-test: yes', 'rc-0')
    e(f'curl -v {S}/hello', r'\* Connected to 10\.0\.2\.2', r'\* TLS 1\.3 connection using TLS_.*\(certificate verified\)', '> GET /hello HTTP/1.1', '< HTTP/1.1 200', 'hello from the test')
    e(f'curl -H "X-Mine: 7" -A me/1 {H}/hello', 'rc-0')
    check('   its headers arrived', any(h.get('X-Mine') == '7' and h.get('User-Agent') == 'me/1' for _, h in Web.seen), Web.seen[-2:])
    body = 'x' * 30000
    e(f"D=$(printf 'x%.0s' $(seq 30000)); curl -d \"$D\" {H}/p", f'POST application/x-www-form-urlencoded 30000 {sha(body.encode())}')
    e(f'curl -f {H}/none', r'\(22\)', 'rc-22', no=['no such page'])
    e(f'curl http://10.0.2.2:1/', r'curl: \(7\)', 'rc-7')
    e(f'curl http://no-such-name.invalid/', r'curl: \((6|7)\)', 'rc-[67]', secs=30)

    # elsewhere
    e(f'curl {H}/to/hello', '302 redirect to /hello', no=['hello from'])
    e(f'curl -L {H}/to/to/to/hello', 'hello from the test')
    e(f'curl -L {H}/loop', 'too many redirects', no=['rc-0'])

    # whole files: known length, chunks, TLS; one whose connection breaks twice
    for url, want in ((f'{H}/big', BIG), (f'{H}/chunks', SMALL), (f'{S}/small', SMALL), (f'{H}/cut', SMALL)):
        e(f'curl -s -o f {url}; sha256sum f', sha(want), secs=60)
    e(f'curl -s {H}/small | sha256sum; wget -q -O g {H}/small; sha256sum g', sha(SMALL) + '[^$]*' + sha(SMALL), 'rc-0', secs=40)
    check('   the broken one went on where it stopped', sum(p == '/cut' for p, _ in Web.seen) == 3 and [h.get('Range') for p, h in Web.seen if p == '/cut'][1:] ==
          [f'bytes={len(SMALL) // 3 + 1000}-', f'bytes={2 * (len(SMALL) // 3 + 1000)}-'], [h.get('Range') for p, h in Web.seen if p == '/cut'])
    e(f'touch f; curl -o /dev/full {H}/small', r'\(23\)', 'rc-23')

    # several at once (once the one that asked for a name above has had its idle seconds)
    m.cmd(f'for i in $(seq 25); do {CLIENTS} | grep -q client || break; sleep 1; done', secs=60)
    Web.most = 0
    e(f'for i in 1 2 3 4 5 6; do curl -s -o s$i {H}/slow$i & done; sleep 2; echo "clients-$({CLIENTS} | grep -c client)"; wait; echo "whole-$(sha256sum s? | grep -c {sha(BIG)})"; rm s?', r'clients-6\n', r'whole-6\n', secs=90)
    check('   they went on together', Web.most == 6, Web.most)
    e(f'sleep 0.5; {CLIENTS}', no=['client'])

    # who reads it
    m.cmd(f'curl -s -o s {H}/silent & sleep 1.5; P=$({CLIENTS} | cut -d" " -f2)')
    e('grep "Uid\\|Gid\\|Groups" /proc/$P/status', r'Uid:\s+65534\s+65534\s+65534', r'Gid:\s+65534\s+65534\s+65534')
    e('ls /proc/$P/fd', 'Permission denied', 'rc-2')
    e('doas ls -l /proc/$P/fd', r'0 -> ', 'rc-0', no=[r'-> /(?!dev/)'])      # (no file of the system's is open there)
    e('kill -9 $P; echo is-$?; [ -d /proc/$P ]', 'is-1', 'rc-0')
    # killed in the middle: said at once, and the next request is as before
    e('doas kill -9 $P; wait $!; echo was-$?', 'was-56', secs=10)
    e(f'curl -o s {H}/silent & sleep 1.5; doas kill -9 $({CLIENTS} | cut -d" " -f2); wait $!; echo was-$?', r'the program for web requests stopped', 'was-56')
    e(f'curl {H}/hello', 'hello from the test', 'rc-0')

    # stopped: Ctrl+C, kill; the server sees it
    for path in ('/slow', '/silent'):
        Web.cut.clear()
        at = len(m.buf)
        n = len(Web.seen)
        m.send(f'curl -s -o s {H}{path}\r')
        end = time.monotonic() + 10 * T
        while time.monotonic() < end and len(Web.seen) == n: time.sleep(0.05)
        time.sleep(0.5)
        t0 = time.monotonic()
        m.send('\x03')
        check(f'Ctrl+C in {path}', m.wait(r'\^C[^$]*\$ $', 10, at), m.text(at))
        check('   at once', time.monotonic() - t0 < 1 * T, time.monotonic() - t0)
        until('   the server sees it end', lambda: path in Web.cut)
    e(f'curl -s -o s {H}/silent & sleep 1; kill $!; wait; sleep 2; {CLIENTS} | sed s/client/still/', no=['still'])

    # the service killed: what is on its way goes on, and it is back
    e(f'curl -s -o s {H}/slow & sleep 1; P=$(cat /run/fetchd.pid); doas kill -9 $P; for i in $(seq 100); do N=$(cat /run/fetchd.pid 2>/dev/null); [ "$N" -gt "$P" ] 2>/dev/null && break; sleep 0.1; done; '
      'wait; sha256sum s', sha(BIG), secs=60)
    e(f'for i in $(seq 50); do service fetchd status > /dev/null && break; sleep 0.1; done; curl {H}/hello', 'hello from the test', 'rc-0')
    # without it: said soon
    e('doas service fetchd stop; service fetchd status', r'fetchd +down')
    m.cmd('while [ $(cut -d. -f1 /proc/uptime) -lt 61 ]; do sleep 1; done', secs=61)
    t0 = time.monotonic()
    e(f'curl {H}/hello', 'does not run', 'service fetchd', 'rc-7')
    check('   soon', time.monotonic() - t0 < 4 * T, time.monotonic() - t0)
    e(f'doas service fetchd start; for i in $(seq 50); do service fetchd status > /dev/null && break; sleep 0.1; done; curl {H}/hello', 'hello from the test', 'rc-0')

    # the browser's tabs: one process for them all, which keeps its connections, then goes
    m.cmd('startx; sleep 6')
    n = len(Web.seen)
    m.cmd(f'browser --classic {H}/cookie > /dev/null 2>&1')
    until('the browser: a page, its cookie at the next', lambda: any(p == '/second' and h.get('Cookie') == 'taste=banana' for p, h in Web.seen[n:]), 40)
    check('   over one connection', len({c for p, c in Web.conns if p in ('/cookie', '/second')}) == 1, [c for c in Web.conns if c[0] in ('/cookie', '/second')])
    e(CLIENTS, r'client \d+\n', no=[r'client \d+\n[^$]*client'])
    e(f'sleep 25; {CLIENTS}', no=['client'], secs=40)

    out = m.cmd('P=$(cat /run/fetchd.pid); u() { cut -d" " -f14,15 /proc/$P/stat; }; u; sleep 3; u')
    g = re.findall(r'^(\d+) (\d+)$', out, re.M)
    check('idle, it uses no processor time', len(g) == 2 and sum(map(int, g[1])) - sum(map(int, g[0])) <= 1, out)
    e('service fetchd status; cat /var/log/fetchd.log', 'up', no=['fork', 'rror'])
    e('dmesg | grep -ic "page fault\\|panic"', r'\b0\b')
finally:
    m.q.kill()
    (OUT / 'serial.log').write_bytes(m.buf)
    shutil.rmtree(TMP, ignore_errors=True)
print(f'{sum(RES)}/{len(RES)} passed')
sys.exit(0 if RES and all(RES) else 1)

#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""curl and wget (ports/curl, ports/wget), in QEMU, against this
machine's own web server (httpd on 127.0.0.1:8080):
  - /bin/curl and /bin/wget are those ports' programs;
  - curl: a page to the terminal, -o a file (whole, as the user), -I the
    headers, a pipe (binary is fine there), -f on a 404 (exit 22), a
    refused port (exit 7), binary to a terminal refused;
  - wget: the file by its name, then name.1 (never over another); a 404:
    exit 8 and no file left; -c goes on with a file cut short;
  - HTTPS with a server of this script that speaks TLS 1.2 and nothing newer:
    refused without its certificate (curl: exit 60, wget: 5), taken with it;
  - numbers: the time a 6 MB file takes with curl -o and with wget (run
    with --iso of an older build for the kernel's own curl and wget)."""
import argparse, http.server, re, ssl, subprocess, sys, threading, time
from pathlib import Path

root = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser(description=__doc__)
ap.add_argument('--iso', default='Banana_OS.iso')
ap.add_argument('--smp', default='2')
a = ap.parse_args()
out = root / 'build/logs/curl'
out.mkdir(parents=True, exist_ok=True)

tries = {}


class Server(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        n = tries[self.path] = tries.get(self.path, 0) + 1
        if self.path == '/late': time.sleep(20)
        ok = self.path != '/late' and n == (3 if self.path == '/busy' else 2)
        body = b'here-now' if ok else b'not today, come back later'
        try:
            self.send_response(200 if ok else 503)
            self.send_header('Content-Length', str(len(body)))
            self.end_headers()
            self.wfile.write(body)
        except OSError: pass

    def log_message(self, *a): pass


srv = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Server)
srv.daemon_threads = True
threading.Thread(target=srv.serve_forever, daemon=True).start()
HOST = f'http://10.0.2.2:{srv.server_port}'


class Old(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        body = f'tls {self.connection.version()}'.encode()
        self.send_response(200)
        self.send_header('Content-Length', str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, *a): pass


subprocess.run(['openssl', 'req', '-x509', '-newkey', 'rsa:2048', '-nodes', '-days', '30', '-subj', '/CN=10.0.2.2',
                '-addext', 'subjectAltName=IP:10.0.2.2', '-keyout', str(out / 'key.pem'), '-out', str(out / 'cert.pem')],
               check=True, stderr=subprocess.DEVNULL)
tls = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Old)
tls.daemon_threads = True
tls.handle_error = lambda *_: None               # (a client that refuses its certificate)
ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
ctx.load_cert_chain(out / 'cert.pem', out / 'key.pem')
ctx.maximum_version = ssl.TLSVersion.TLSv1_2
tls.socket = ctx.wrap_socket(tls.socket, server_side=True, do_handshake_on_connect=False)
threading.Thread(target=tls.serve_forever, daemon=True).start()
TLS = f'https://10.0.2.2:{tls.server_port}/x'
US = '${EPOCHREALTIME/./}'
U = 'http://127.0.0.1:8080'
D = '/home/banana/ng'
cmds = [
    'doas sh -c "mkdir -p /var/www; printf hello-netget > /var/www/t.txt; printf \'a\\000b\' > /var/www/nul.bin; '
    'yes 0123456789abcdef | head -c 6000000 > /var/www/big.bin"',
    'doas httpd start 8080 | tail -1',
    f'mkdir -p {D}; cd {D}',
    'ls -l /bin/curl /bin/wget | sed "s/^/bin /"',
    f'curl -s {U}/t.txt; echo',
    f's={US}; curl -s -o {D}/c.bin {U}/big.bin; echo "curl-us $(( {US} - s )) rc $?"',
    f'cmp -s /var/www/big.bin {D}/c.bin && echo c-same', f'ls -ln {D}/c.bin | cut -d" " -f3 | sed "s/^/c-uid /"',
    f'curl -I {U}/t.txt | head -1 | sed "s/^/head /"',
    f'curl -s {U}/big.bin | wc -c | sed "s/^/pipe /"',
    f'curl -sf {U}/nope; echo "f-rc $?"',
    'curl -s http://127.0.0.1:9/x; echo "refused-rc $?"',
    f'curl {U}/nul.bin 2> {D}/err.txt; grep -c "Binary output" {D}/err.txt | sed "s/^/bin-warn /"',
    f's={US}; wget -q {U}/big.bin; echo "wget-us $(( {US} - s )) rc $?"',
    f'wget -q {U}/big.bin; ls {D} | grep -c "^big.bin" | sed "s/^/w-files /"',
    f'cmp -s /var/www/big.bin {D}/big.bin.1 && echo w-same',
    f'wget -q {U}/nope; echo "w404-rc $?"; ls {D}/nope 2>/dev/null | wc -l | sed "s/^/w404-file /"',
    f'cp /var/www/big.bin {D}/cut.bin; doas cp /var/www/big.bin /var/www/cut.bin; truncate -s 1000000 {D}/cut.bin; wget -q -c {U}/cut.bin; cmp /var/www/big.bin {D}/cut.bin && echo cut-same',
    # TLS 1.2 only, with a certificate nobody signed
    f'curl -sk {TLS} | sed "s/^/no-check /"; echo; curl -s {TLS}; echo "unknown-rc $?"',
    f'echo | openssl s_client -connect {TLS[8:-2]} 2>/dev/null | openssl x509 > {D}/ca.pem; curl -s --cacert {D}/ca.pem {TLS} | sed "s/^/checked /"; echo',
    f'wget -q -O - --ca-certificate={D}/ca.pem {TLS} | sed "s/^/wget-checked /"; echo; wget -q -O - {TLS}; echo "wget-unknown-rc $?"',
    'curl --version | head -3; wget --version | head -1',
    # a server this script plays: 503 twice and then the page; no answer at all
    f'curl -fsSL --retry 4 --retry-delay 1 --retry-all-errors --connect-timeout 30 -o{D}/r.txt {HOST}/busy; echo "retry-rc $? $(cat {D}/r.txt)"',
    f'curl -s --retry 1 --retry-delay 1 -o {D}/r2.txt {HOST}/busy2; echo "retry2-rc $? $(cat {D}/r2.txt)"',
    f's=$SECONDS; curl -s --retry 2 --retry-delay 1 --retry-connrefused http://127.0.0.1:9/x; echo "refused-again-rc $? $(( SECONDS - s >= 2 ))"',
    f's=$SECONDS; curl -s -m 2 {HOST}/late; echo "late-rc $? $(( SECONDS - s <= 8 ))"',
]
qemu = ['-accel', 'tcg,thread=multi', '-smp', a.smp, '-m', '2G', '-vga', 'std', '-cdrom', a.iso, '-boot', 'd']
log = out / (Path(a.iso).stem + "-serial.log")
args = [sys.executable, 'tools/serialtest.py', '--log', str(log), '--boot-timeout', '900', '--timeout', '300']
for c in cmds: args += ['--cmd', c]
subprocess.run(args + ['--'] + qemu, cwd=root, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
text = re.sub(r'\x1b\[[0-9;?]*[A-Za-z]', '', log.read_text(errors='replace')).replace('\r', '')

def has(rx): return re.search(rx, text) is not None
checks = [
    ('/bin/curl and /bin/wget are the ports\'', has(r'bin .*/bin/curl -> /apps/curl/') and has(r'bin .*/bin/wget -> /apps/wget/')),
    ('curl: a page to the terminal', 'hello-netget' in text),
    ('curl -o: the whole file, as the user', 'c-same' in text and has(r'c-uid 1000\n')),
    ('curl -I: the headers', has(r'head HTTP/1\.[01] 200')),
    ('curl into a pipe', has(r'pipe 6000000\n')),
    ('curl -f on a 404: exit 22', has(r'f-rc 22\n')),
    ('curl on a refused port: exit 7', has(r'refused-rc 7\n')),
    ('curl: binary to a terminal refused', has(r'bin-warn 1\n')),
    ('wget: by its name, then name.1', has(r'w-files 2\n') and 'w-same' in text),
    ('wget on a 404: exit 8, no file', has(r'w404-rc 8\n') and has(r'w404-file 0\n')),
    ('wget -c: the rest of a file', 'cut-same\n' in text),
    ('TLS 1.2 only: curl -k', has(r'no-check tls TLSv1\.2')),
    ('a certificate nobody signed: curl 60, wget 5', has(r'unknown-rc 60\n') and has(r'wget-unknown-rc 5\n')),
    ('given its certificate, both take it', has(r'\nchecked tls TLSv1\.2') and has(r'wget-checked tls TLSv1\.2')),
    ('curl --retry: again until it works, one answer in the file', has(r'retry-rc 0 here-now\n') and tries.get('/busy') == 3),
    ('curl --retry without -f: the 503 page is not left in the file', has(r'retry2-rc 0 here-now\n') and tries.get('/busy2') == 2),
    ('curl --retry-connrefused: two more tries, then exit 7', has(r'refused-again-rc 7 1\n')),
    ('curl -m: exit 28 in time', has(r'late-rc 28 1\n')),
]
bad = 0
for name, ok in checks:
    bad += not ok
    print(('PASS ' if ok else 'FAIL ') + name)
for rx in [r'curl-us \d+', r'wget-us \d+', r'bin .*/bin/curl.*']:
    mm = re.search(rx, text)
    if mm: print('  ' + mm.group(0))
print(f'log: {log}')
sys.exit(1 if bad else 0)

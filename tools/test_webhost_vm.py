#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The web engine's broker as a program (apps/webhost, a service of init's):
whose process it is and what it may not do; web views and browser tabs
through it (a small app, tools/tests/webtool.c); each user's cookies and
files apart; its process killed while a page is open, while one loads and
while a script runs; the service killed and stopped.

  tools/test_webhost_vm.py [--iso Banana_OS.iso]"""
import argparse, hashlib, http.server, os, re, shutil, socket, subprocess, sys, tempfile, threading, time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser()
ap.add_argument('--iso', default='Banana_OS.iso')
a = ap.parse_args()
OUT = ROOT / 'build/logs/webhost'
OUT.mkdir(parents=True, exist_ok=True)
KVM = os.access('/dev/kvm', os.R_OK | os.W_OK)
T = 1 if KVM else 4
RES = []
TMP = Path(tempfile.mkdtemp(prefix='webhost-'))     # (sockets: a short path)

# the small app
(TMP / 'app').mkdir()
shutil.copy(ROOT / 'tools/tests/webtool.c', TMP / 'app')
(TMP / 'app/Makefile').write_text(f'APP = webtool\nTITLE = webtool\nVERSION = 1.0\nTYPE = console\nDESCRIPTION = test\nAUTHOR = test\nSRCS = webtool.c\ninclude {ROOT}/sdk/banana.mk\n')
subprocess.run(['make', '-s', '-C', str(TMP / 'app'), 'webtool-x86_64.bpk'], check=True, stdout=subprocess.DEVNULL)
TOOL = next((TMP / 'app').rglob('app-x86_64')).read_bytes()


FILE = b'BIN\0' + os.urandom(300000)


class Web(http.server.BaseHTTPRequestHandler):
    protocol_version = 'HTTP/1.1'
    seen = []

    def log_message(self, *_): pass

    def do_GET(self):
        p, cookie = self.path, self.headers.get('Cookie', '')
        Web.seen.append((p, cookie))
        d, code, more = b'?', 200, {}
        if p == '/webtool': d = TOOL
        elif p == '/set': d, more = b'<title>set</title>', {'Set-Cookie': 'who=first; Path=/; Max-Age=9999'}
        elif p == '/cookie': d = f'<title>cookie {cookie or "none"}</title>'.encode()
        elif p == '/slow':
            time.sleep(8)
            d = b'<title>slow</title>slow'
        elif p == '/pics': d = b'<title>pics</title><img src="/pic1"><img src="/pic2">text'
        elif p == '/local': d = b'''<title>local</title><script>var r = "";
            try { var x = new XMLHttpRequest(); x.open("GET", "file:///etc/hostname", false); x.send(); r = x.responseText; } catch (e) {}</script>'''
        elif p == '/form': d = b'<title>form</title><form method="post" action="/posted"><input name="a" value="b c"></form><script>setTimeout(function () { document.forms[0].submit(); }, 200)</script>'
        elif p == '/file.bin' and 'who=first' in cookie: d, more = FILE, {'Content-Type': 'application/octet-stream'}
        else: code = 404
        self.answer(d, code, more)

    def do_POST(self):
        d = self.rfile.read(int(self.headers['Content-Length'])).decode()
        self.answer(f'<title>posted {d}</title>'.encode(), 200, {})

    def answer(self, d, code, more):
        self.send_response(code)
        for k, v in more.items(): self.send_header(k, v)
        if 'Content-Type' not in more: self.send_header('Content-Type', 'text/html')
        self.send_header('Content-Length', str(len(d)))
        self.end_headers()
        try: self.wfile.write(d)
        except OSError: self.close_connection = True


web = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Web)
web.daemon_threads = True
threading.Thread(target=web.serve_forever, daemon=True).start()
H = f'http://10.0.2.2:{web.server_address[1]}'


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

    def cmd(self, line, secs=20):
        self.count += 1
        at = len(self.buf)
        self.s.sendall(f'{line}; echo rc-$? E{self.count}_$((40+2))\r'.encode())
        self.wait(r'E%d_42' % self.count, secs, at)
        t = self.text(at)
        return t[t.rfind('$((40+2))') + 9:]


def check(what, ok, out=''):
    RES.append(bool(ok))
    print(('PASS ' if ok else 'FAIL ') + what, flush=True)
    if not ok and out: print('       ' + str(out).strip()[-1500:].replace('\n', '\n       '), flush=True)

# a web engine that ends again within 10 s, three times, stays stopped
# (kernel/webdev.c): the kills of one check are not to count for the next one
KILLED = [0.0]
def e(line, *want, secs=30, no=(), what=None):
    if KILL in line: time.sleep(max(0.0, KILLED[0] + 12 - time.time()))
    out = m.cmd(line, secs)
    if KILL in line: KILLED[0] = time.time()
    miss = [w for w in want if not re.search(w, out)] + [f'not {w}' for w in no if re.search(w, out)]
    check(what or (line if len(line) < 110 else line[:107] + '...'), not miss, f'{out}\n(missing: {miss})')
    return out

# the users' processes: "user PID UID" each
USERS = ('users() { for p in /proc/[0-9]*; do tr "\\0" " " < $p/cmdline 2>/dev/null | grep -q -- "^webhost --user" && '
         'echo user ${p#/proc/} $(sed -n "s/^Uid:[^0-9]*\\([0-9]*\\).*/\\1/p" $p/status); done; }')
PID = '$(users | grep " 1000$" | cut -d" " -f2)'
KILL = f'doas kill -9 {PID}'
THEN = lambda what: f'rm -f go; (until [ -e go ]; do sleep 0.1; done; sleep 0.5; {what}) &'      # (webtool: touch go)
WIN = 'win() { for i in $(seq 100); do grep -q "^win .* $1 - Banana Browser$" /proc/sysload && echo win-is "$1" && return; sleep 0.2; done; echo no-win; grep "^win" /proc/sysload; }'
UP = 'for i in $(seq 100); do service webhost status > /dev/null && break; sleep 0.1; done'

m = Machine()
try:
    check('starts', m.wait(r'banana@[\w-]+:[^\n]*\$ ', 120, 0), m.text(0))
    m.cmd('cd /tmp')
    m.cmd(USERS)
    m.cmd(WIN)
    e(f'{UP}; service webhost status', r'webhost +up +process \d+ \(starts at boot\)')
    e('for i in $(seq 100); do ifconfig | grep -q "inet 10.0.2.15" && break; sleep 0.1; done; '
      f'curl -s -o webtool {H}/webtool; chmod 755 webtool; ls -l webtool', 'webtool', 'rc-0')

    # the devices: root's; the workers' half (webhost --selftest) anyone's; a page's requests webhost's alone
    e('cat /dev/webhost; cat /dev/webhost/1000; cat /dev/fetch/new', '(Permission denied[^$]*){3}', 'rc-1')
    e('doas cat /dev/webhost; doas cat /dev/webhost/1000; doas cat /dev/webhost/x; doas cat /dev/webhost/', 'busy([^$]*No such file){3}', 'rc-1')
    e('users', no=[r'user \d+'])

    # an app's view, a tab
    e(f'./webtool view html "<title>one</title><body>text<script>var n = 5;</script>" title one eval "n + 2" px where',
      'view open', 'html 0', r'title one \d+ ms', r'eval 0 7 ', r'px [1-9]\d+', 'where about:blank')
    e('users', r'user \d+ 1000\n', no=[r'user \d+ (?!1000)', r'user \d+ [^$]*user \d+'])
    e(f'grep "Uid\\|Gid" /proc/{PID}/status', r'Uid:\s+1000\s+1000\s+1000', r'Gid:\s+1000\s+1000\s+1000')
    e(f'./webtool tab load {H}/pics title pics state where px', 'tab open', r'title pics \d+ ms', r'state 0 0 Done', f'where {H}/pics', r'px [1-9]\d+')
    check('   the page\'s pictures were asked for', {'/pic1', '/pic2'} <= {p for p, _ in Web.seen}, Web.seen[-6:])
    e(f'./webtool view load {H}/local title local eval "r.length"', r'eval 0 0 ', what='a page of the web does not read a file here')
    e(f'./webtool tab load {H}/form title "posted a=b+c"', r'title posted a=b\+c \d+ ms', what='a form is sent')
    e('./webtool view load /no/such title "Problem loading page"', r'title Problem loading page')
    e('for i in 1 2 3 4; do ./webtool view html "<title>v$i</title>x" title v$i eval $i & done; wait', *[rf'title v{i} \d+ ms' for i in range(1, 5)], *[rf'eval 0 {i} ' for i in range(1, 5)],
      what='four apps at once')

    # each user apart
    e('doas adduser --no-password bob; id -u bob', 'rc-0')
    e('mkdir -p ~/w; echo "<title>mine</title>" > ~/w/mine.html; chmod 600 ~/w/mine.html; chmod 755 ~ ~/w; ./webtool view load ~/w/mine.html title mine', r'title mine \d+ ms')
    e(f'./webtool view load {H}/set title set load {H}/cookie title "cookie who=first"', r'title cookie who=first')
    e(f'doas su bob -c "./webtool view load {H}/cookie title \'cookie none\' load /home/banana/w/mine.html title \'Problem loading page\'"',
      r'title cookie none', r'title Problem loading page', secs=60)
    e('users', r'user \d+ 1000\n', r'user \d+ (?!1000|65534|0\n)\d+\n')
    e('doas ./webtool view html "<title>root</title>x" title root', r'title root \d+ ms')
    e('users', r'user \d+ 65534\n', no=[r'user \d+ 0\n'])
    e('sleep 2; ls -l ~/.config/browser/cookies', 'banana')

    # the user's process ends: the open page says so, and loads again
    e(f'{THEN(KILL)} ./webtool tab load {H}/pics title pics say open touch go title "Web engine stopped" state where sleep 500 px again title pics state',
      'open', r'title Web engine stopped \d+ ms', r'state 0 1 The web engine stopped', r'title pics \d+ ms', 'state 0 0 Done', r'px [1-9]\d+', what='killed while a tab is open: it says so, and its page can be loaded again')
    e(f'{THEN(KILL)} ./webtool view load {H}/pics title pics say open touch go title "Problem loading page" px eval 1+1 again title pics eval 2+2',
      'open', r'title Problem loading page', r'eval 0 2 ', r'title pics \d+ ms', r'eval 0 4 ', what='killed while an app\'s view is open')
    e(f'{THEN(KILL)} ./webtool view html "<title>x</title>x" title x touch go eval "for(;;){{}}" title "Problem loading page" eval 3+3', r'eval -1 ', r'title Problem', r'eval 0 6 ', secs=60, what='killed while a script runs: the app\'s call comes back')
    e(f'{THEN(KILL)} ./webtool tab load {H}/slow sleep 1500 state touch go title "Web engine stopped" where load {H}/pics title pics',
      r'state 1 0 Loading', r'title Web engine stopped', f'where {H}/slow', r'title pics \d+ ms', what='killed while a page loads')
    # (as long as the four deaths take: a new process is there after 1 s on a quick computer, 4 on a slow one)
    e('rm -f gone; ' + THEN(f'for i in 1 2 3 4; do {KILL}; for k in $(seq 50); do users | grep -q " 1000$" && break; sleep 0.1; done; sleep 0.3; done; touch gone') +
      f' ./webtool tab load {H}/pics title pics touch go until gone sleep 1000 state load {H}/pics title pics state', r'state 0 1 The web engine stopped', r'title pics \d+ ms[^$]*title pics \d+ ms\nstate 0 0 Done', secs=100,
      what='killed again and again: it stays stopped until a page is asked for')

    # the browser's window
    m.cmd('startx; sleep 6')
    e(f'browser --classic {H}/pics; win pics', 'win-is pics')
    e(f'{KILL}; win "Web engine stopped"', 'win-is Web engine stopped')
    e(r"guikeys '\x12'; win pics", 'win-is pics', what='the browser\'s window: Ctrl+R loads the page again')

    e(f'browser --classic {H}/file.bin; for i in $(seq 100); do [ "$(stat -c %s ~/Downloads/file.bin 2>/dev/null)" = {len(FILE)} ] && break; sleep 0.2; done; sha256sum ~/Downloads/file.bin; ls -l ~/Downloads',
      hashlib.sha256(FILE).hexdigest(), 'banana', what='a download goes with the tab\'s cookies')

    # the service killed: open pages stay, and it is back
    e(f'./webtool view html "<title>a</title>x" title a say ready sleep 6000 eval 5+5 & sleep 2; P=$(cat /run/webhost.pid); doas kill -9 $P; for i in $(seq 100); do N=$(cat /run/webhost.pid 2>/dev/null); '
      '[ "$N" -gt "$P" ] 2>/dev/null && break; sleep 0.1; done; [ "$N" -gt "$P" ] && echo it-is-back; wait', 'ready', 'it-is-back', r'eval 0 10 ', secs=40)
    # stopped: what there is goes on; without a process: said, nothing hangs
    e('doas service webhost stop; service webhost status', r'webhost +down')
    e(f'{KILL}; sleep 1; ./webtool tab load {H}/pics state say soon sleep 21000 state close', r'tab open', r'state 1 0 Loading\.\.\. \d\d? ms', r'state 0 1 The web engine does not run \(service webhost\)', secs=60)
    e('./webtool view html x eval 1', r'eval -1 ', secs=40)
    e(f'doas service webhost start; {UP}; ./webtool view html "<title>b</title>x" title b eval 6+6', r'title b \d+ ms', r'eval 0 12 ')
    m.cmd('pkill browser; stopx')

    # nobody has a view: the processes end
    e('for i in $(seq 45); do users | grep -q user || break; sleep 1; done; users', no=[r'user \d+'], secs=60)
    e('service webhost status; cat /var/log/webhost.log', 'up', no=['fork', 'rror'])
    out = m.cmd('P=$(cat /run/webhost.pid); u() { cut -d" " -f14,15 /proc/$P/stat; }; u; sleep 3; u')
    g = re.findall(r'^(\d+) (\d+)$', out, re.M)
    check('idle, it uses no processor time', len(g) == 2 and sum(map(int, g[1])) - sum(map(int, g[0])) <= 1, out)
    e('dmesg | grep -ic "page fault\\|panic"', r'\b0\b')
finally:
    m.q.kill()
    (OUT / 'serial.log').write_bytes(m.buf)
    shutil.rmtree(TMP, ignore_errors=True)
print(f'{sum(RES)}/{len(RES)} passed')
sys.exit(0 if RES and all(RES) else 1)

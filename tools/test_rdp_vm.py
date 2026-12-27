#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Remote Desktop on the 64-bit system - FreeRDP (ports/freerdp), in QEMU:
  - the server (`rdpd start`: FreeRDP's shadow server with the Banana
    subsystem, in ring 3, as root): FreeRDP's client on this machine
    (tools/rdpview.py, its own X screen) logs in as the desktop's user with
    that user's password and shows the desktop (the picture is compared with
    QEMU's screendump); keys typed in that client reach the desktop (the
    desktop's terminal runs them: a file appears); a wrong password and
    another user are turned away; `rdpd` shows the certificate's
    fingerprint; `rdpd stop` ends it, nothing left;
  - the client (rdp): against the system's own server on 127.0.0.1 (the
    password asked, not shown; a window titled after the host with the
    desktop in it; closing the window ends the session); against FreeRDP's
    shadow server on this machine (tools/rdpsrv.py: an X screen with an
    xterm, NLA) as 10.0.2.2 - the xterm shows, keys typed on the keyboard
    (QEMU's sendkey) reach it; an address nobody answers on: no window left;
  - numbers: connect times, the server's and the client's memory, and CPU.
--iso picks the build."""
import argparse, os, re, shutil, signal, socket, subprocess, sys, threading, time
from pathlib import Path

root = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser(description=__doc__)
ap.add_argument('--iso', default='Banana_OS.iso')
ap.add_argument('--smp', default='2')
ap.add_argument('--port', default='3391', help="the shadow server's port here")
ap.add_argument('--fwd', default='13389', help="the guest's rdpd, forwarded here")
a = ap.parse_args()
missing = [t for t in ('Xvfb', 'xterm', 'xwd', 'xfreerdp3', 'freerdp-shadow-cli3') if not shutil.which(t)]
if missing: sys.exit(f'not on this machine: {" ".join(missing)} (Debian: xvfb xterm x11-apps freerdp3-x11 freerdp3-shadow-x11)')
out = root / 'build/logs/rdp'
out.mkdir(parents=True, exist_ok=True)
stem = Path(a.iso).stem
log = out / (stem + '-serial.log')
sock = out / 'qmon.sock'
srvdir = out / 'srv'
for f in (sock, log):
    if f.exists(): f.unlink()
mark = srvdir / 'via-rdp'
if mark.exists(): mark.unlink()
srv = subprocess.Popen([sys.executable, str(root / 'tools/rdpsrv.py'), str(srvdir), a.port, 'tester', 'Secret123'],
                       stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True)
srv.stdout.readline()                       # "ready"

PW = 'rdptest-pw1'
H = '/home/banana'
US = '${EPOCHREALTIME/./}'
def win(rx): return f'grep "^win .*{rx}" /proc/sysload'
def until_win(rx, tag):
    return (f's=$(cat {H}/rdp.t0); until {win(rx)} >/dev/null || [ $(( {US} - s )) -gt 90000000 ]; do :; done; '
            f'echo "{tag}-ms $(( ({US} - s) / 1000 ))"; {win(rx)} | sed "s/^/{tag}win /"')
def gone(rx, tag):                         # (the client says goodbye to the server first)
    return (f's={US}; for i in $(seq 40); do {win(rx)} > /dev/null || break; sleep 0.5; done; '
            f'echo "{tag}-gone-ms $(( ({US} - s) / 1000 ))"')
PROCS = ('for d in /proc/[0-9]*; do n=$(cat $d/comm 2>/dev/null); case "$n" in *freerdp*|rdp|bfreerdp) '
         'echo "proc $n $(grep ^Uid: $d/status | cut -f2) $(grep ^VmRSS: $d/status | tr -s \"\t \" \" \")";; esac; done')
cmds = [
    'doas sh -c "echo permit nopass :wheel >> /etc/doas.conf"',
    f'(umask 077; printf "\\n{PW}\\n" > {H}/pw); sysconf passwd {H}/pw | tail -1 | sed "s/^/pw /"; rm -f {H}/pw',
    'startx', 'sleep 12',
    f'rm -f {H}/via-rdpd; s={US}; doas rdpd start | sed "s/^/rdpd: /"; echo "rdpd-start-us $(( {US} - s ))"',
    'doas rdpd | sed "s/^/rdpdst /"',
    PROCS + ' | sed "s/^/idle/"',
    # 1. FreeRDP's client here onto the guest's server
    'echo SHOT-guest; sleep 4',
    'echo VIEW-good; sleep 18',
    # (CPU while that client watches: the machine, and the server's own ticks, over 20 s)
    'p=$(for d in /proc/[0-9]*; do [ "$(cat $d/comm 2>/dev/null)" = freerdp-shadow-cli ] && echo ${d#/proc/}; done | head -1); '
    't(){ [ -n "$p" ] && awk \'{print $14+$15}\' /proc/$p/stat || echo 0; }; '
    'c(){ awk \'/^cpu /{print $2+$3+$4+$6+$7+$8, $2+$3+$4+$5+$6+$7+$8}\' /proc/stat; }; '
    'a=$(c); x=$(t); sleep 20; b=$(c); y=$(t); '
    'echo "viewcpu $a $b srv $x $y"',
    'sleep 25',
    'echo VIEW-badpw; sleep 30',
    'echo VIEW-other; sleep 30',
    f'ls {H}/via-rdpd 2>/dev/null | sed "s/^/typed /"',
    'doas tail -12 /var/log/rdpd.log | sed "s/^/slog /"',
    # 2. the client (rdp) onto the guest's own server
    f'echo ${{EPOCHREALTIME/./}} > {H}/rdp.t0',
    'rdp /cert:ignore 127.0.0.1 ##? Password', PW,
    until_win('127.0.0.1', 'lo'),
    'sleep 10', 'echo SHOT-lo', 'sleep 4',
    PROCS + ' | sed "s/^/lo/"',
    f'taskctl close $({win("127.0.0.1")} | cut -d" " -f2 | head -1); ' + gone('127.0.0.1', 'lo'),
    f'echo "loafter $({win("127.0.0.1")} | wc -l)"',
    f's={US}; doas rdpd stop; echo "rdpd-stop-us $(( {US} - s ))"',
    'sleep 1; cat /proc/[0-9]*/comm 2>/dev/null | grep -c freerdp | sed "s/^/left /"',
    # 3. FreeRDP's shadow server here, NLA
    f'echo ${{EPOCHREALTIME/./}} > {H}/rdp.t0',
    f'rdp /cert:ignore -u tester 10.0.2.2:{a.port} ##? Password', 'Secret123',
    until_win('10.0.2.2', 'sh'),
    'sleep 10', 'echo SHOT-sh', 'sleep 4',
    'sleep 10', 'grep "^task .* \\(rdp\\|bfreerdp\\)$" /proc/sysload | sed "s/^/shidle /"',
    'echo KEYS-1', 'sleep 12',
    PROCS + ' | sed "s/^/sh/"',
    f'taskctl close $({win("10.0.2.2")} | cut -d" " -f2 | head -1); ' + gone('10.0.2.2', 'sh'),
    f'echo "shafter $({win("10.0.2.2")} | wc -l)"',
    # 4. nobody there
    'rdp /cert:ignore 127.0.0.1:3390 ##? Password', '',
    'sleep 20', 'echo "bad $(grep -c "^win .*127.0.0.1" /proc/sysload)"',
]
qemu = ['-accel', 'tcg,thread=multi', '-smp', a.smp, '-m', '2G', '-vga', 'std', '-cdrom', a.iso, '-boot', 'd',
        '-monitor', f'unix:{sock},server,nowait',
        '-nic', 'none', '-netdev', f'user,id=n0,hostfwd=tcp:127.0.0.1:{a.fwd}-:3389', '-device', 'e1000,netdev=n0']

TYPE = 'touch via-rdp\n'
def keys(text):
    names = {' ': 'spc', '-': 'minus', '\n': 'ret'}
    return [names.get(c, c) for c in text]

shots, views = {}, {}
def view(name, user, pw, typ='', dclick='', wait=30):
    cmd = [sys.executable, str(root / 'tools/rdpview.py'), f'127.0.0.1:{a.fwd}', user, pw, str(out / 'view'),
           '--wait', str(wait), '--shot', name]
    if typ: cmd += ['--type', typ]
    if dclick: cmd += ['--dclick', dclick]
    r = subprocess.run(cmd, capture_output=True, text=True, timeout=120)
    views[name] = r.stdout + ''.join(f'{l}\n' for l in r.stderr.splitlines()[-1:])
def watcher(proc):
    seen = set()
    while proc.poll() is None:
        time.sleep(0.3)
        try: text = log.read_text(errors='replace')
        except OSError: continue
        for m in re.finditer(r'\nVIEW-(\w+)', text):
            n = m.group(1)
            if 'V' + n in seen: continue
            seen.add('V' + n)
            # (the mouse opens the desktop's Terminal - its icon - and the keys type in it)
            if n == 'good': view('good', 'banana', PW, f'touch {H}/via-rdpd\n', '44,172', wait=58)
            elif n == 'badpw': view('badpw', 'banana', 'wrong-pw')
            else: view('other', 'root', PW)
        for m in re.finditer(r'\nKEYS-(\w+)', text):
            if 'K' + m.group(1) in seen: continue
            seen.add('K' + m.group(1))
            try:
                s = socket.socket(socket.AF_UNIX); s.connect(str(sock))
                for k in keys(TYPE):
                    s.sendall(f'sendkey {k}\n'.encode()); time.sleep(0.15)
                time.sleep(0.5); s.close()
            except OSError as e:
                print('sendkey:', e)
        for m in re.finditer(r'\nSHOT-(\w+)', text):
            n = m.group(1)
            if n in seen: continue
            seen.add(n)
            f = out / f'{stem}-{n}.ppm'
            try:
                s = socket.socket(socket.AF_UNIX); s.connect(str(sock))
                s.sendall(f'screendump {f}\n'.encode()); time.sleep(1.5); s.close()
                shots[n] = f
            except OSError as e:
                print('screendump:', e)

args = [sys.executable, 'tools/serialtest.py', '--log', str(log), '--boot-timeout', '900', '--timeout', '150']
for c in cmds: args += ['--cmd', c]
proc = subprocess.Popen(args + ['--'] + qemu, cwd=root, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
t = threading.Thread(target=watcher, args=(proc,), daemon=True); t.start()
proc.wait(); t.join(2)
srv.send_signal(signal.SIGTERM); srv.wait(5)
text = re.sub(r'\x1b\[[0-9;?]*[A-Za-z]', '', log.read_text(errors='replace')).replace('\r', '')

def ppm(f):
    d = f.read_bytes()
    parts = d.split(b'\n', 3)
    w, h = map(int, parts[1].split())
    return w, h, parts[3]
def share(f, test):                         # of the middle of the screen: pixels test() likes
    if not f or not Path(f).exists(): return None
    w, h, b = ppm(Path(f))
    n = d = 0
    for y in range(h // 4, 3 * h // 4, 4):
        for x in range(w // 4, 3 * w // 4, 4):
            i = (y * w + x) * 3
            n += 1; d += bool(test(b[i], b[i + 1], b[i + 2]))
    return d / n
def same(f1, f2):                           # the share of points alike (f2 at f1's top left, as the client shows it)
    if not f1 or not f2 or not Path(f1).exists() or not Path(f2).exists(): return None
    w1, h1, b1 = ppm(Path(f1)); w2, h2, b2 = ppm(Path(f2))
    n = d = 0
    for y in range(8, min(h1, h2) - 40, 12):    # (not the taskbar: its clock)
        for x in range(8, min(w1, w2) - 8, 12):
            i = (y * w1 + x) * 3
            j = (y * w2 + x) * 3
            n += 1; d += all(abs(b1[i + k] - b2[j + k]) < 24 for k in range(3))
    return d / n
lo = share(shots.get('lo'), lambda r, g, b: (r, g, b) != (0x10, 0x14, 0x18))
sh = share(shots.get('sh'), lambda r, g, b: abs(r - 0x30) < 8 and abs(g - 0x60) < 8 and abs(b - 0xA0) < 8)
vshot = re.search(r'first (\S+)', views.get('good', ''))     # (as it connected: before the mouse and keys)
alike = same(vshot.group(1) if vshot else None, shots.get('guest'))

def has(rx, s=None): return re.search(rx, text if s is None else s) is not None
checks = [
    ('server: started', has(r'\nrdpd-start-us \d+')),
    ('server: the certificate shown', has(r'\nrdpdst .*certificate: SHA-256 [0-9A-F:]{95}')),
    ('server: runs as root, in ring 3', has(r'\nidleproc freerdp-shadow-cli 0\b')),
    ('server: the desktop\'s user, password: connected', has(r'connect-ms \d+', views.get('good', ''))),
    ('server: the desktop seen from here', alike is not None and alike > 0.6),
    ('server: the mouse and keys here drive the desktop (its Terminal opened, a command typed)', has(r'\ntyped ')),
    ('server: a wrong password turned away', 'good' in views and not has(r'connect-ms', views.get('badpw', 'connect-ms'))),
    ('server: another user turned away', not has(r'connect-ms', views.get('other', 'connect-ms'))),
    ('client: the password is asked, not shown', has(r'Password[^\n]*: *\n') and 'Secret123' not in text),
    ('client, own server: a window titled after the host', has(r'\nlowin win ')),
    ('client, own server: the desktop in it', lo is not None and lo > 0.5),
    ('client, own server: closing the window ends the session', has(r'\nloafter 0\n')),
    ('server: stopped, nothing left', has(r'\nrdpd-stop-us \d+') and has(r'\nleft 0\n')),
    ('client, shadow server, NLA: a window titled after the host', has(r'\nshwin win ')),
    ('client, shadow server: the xterm in it', sh is not None and sh > 0.3),
    ('client, shadow server: keys typed reach it', mark.exists()),
    ('client, shadow server: closed', has(r'\nshafter 0\n')),
    ('client, nobody there: no window left', has(r'\nbad 0\n')),
]
bad = 0
for name, ok in checks:
    bad += not ok
    print(('PASS ' if ok else 'FAIL ') + name)
for rx in [r'rdpd-start-us \d+', r'rdpd-stop-us \d+', r'lo-ms \d+', r'sh-ms \d+', r'lo-gone-ms \d+', r'sh-gone-ms \d+', r'lowin .*', r'shwin .*',
           r'idleproc .*', r'loproc .*', r'shproc .*', r'shidle .*', r'rdpdst .*', r'slog .*']:
    for mm in re.finditer(rx, text):
        print('  ' + mm.group(0).strip())
m = re.search(r'\nviewcpu (\d+) (\d+) (\d+) (\d+) srv (\d+) (\d+)', text)
if m:
    b0, t0, b1, t1 = map(int, m.groups()[:4])
    tot = max(1, t1 - t0)
    print(f'  while a client watches (20 s): machine {100 * (b1 - b0) / tot:.1f}% busy')
for k, v in views.items():
    print(f'  view {k}: ' + ' | '.join(l for l in v.splitlines() if not l.startswith('log ')))
print(f'  screens: own server {lo}, xterm {sh}, seen from here vs screendump {alike}')
print(f'log: {log}')
sys.exit(1 if bad else 0)

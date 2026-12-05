#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The Remote Desktop client (rdp), in QEMU:
  - against the system's own server (rdpd) on 127.0.0.1, no password:
    `rdp 127.0.0.1` asks for the password without showing it, opens a
    window titled after the host with the remote desktop in it (the screen,
    by QEMU's screendump); closing the window ends the session (its picture
    holds its own window, so it is never idle: each frame makes the next);
  - against FreeRDP's shadow server on this machine (tools/rdpsrv.py: an
    X screen with an xterm, NLA with a user and password), as 10.0.2.2:
    the login works, the xterm shows in the window, and keys typed on the
    keyboard (QEMU's sendkey: real scancodes) reach it - the xterm runs
    what was typed and a file appears here;
  - an address nobody answers on: no window left behind;
  - numbers: from `rdp` to its window, for both servers, the client's
    memory, and its CPU with the shadow server (which sends about 1 MB/s of
    bitmaps even while its screen is still - FreeRDP's own client gets as
    much without the graphics pipeline - so it is never idle either).
--iso picks the build (to compare with an older one)."""
import argparse, os, re, signal, socket, subprocess, sys, threading, time
from pathlib import Path

root = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser(description=__doc__)
ap.add_argument('--iso', default='Banana_OS.iso')
ap.add_argument('--smp', default='2')
ap.add_argument('--port', default='3391', help="the shadow server's port here")
a = ap.parse_args()
out = root / 'build/logs/rdp'
out.mkdir(parents=True, exist_ok=True)
stem = Path(a.iso).stem
log = out / (stem + '-serial.log')
sock = out / 'qmon.sock'
srvdir = out / 'srv'
if sock.exists(): sock.unlink()
if log.exists(): log.unlink()
mark = srvdir / 'via-rdp'
if mark.exists(): mark.unlink()
srv = subprocess.Popen([sys.executable, str(root / 'tools/rdpsrv.py'), str(srvdir), a.port, 'tester', 'Secret123'],
                       stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True)
srv.stdout.readline()                       # "ready"

def win(rx): return f'grep "^win .*{rx}" /proc/sysload'
US = '${EPOCHREALTIME/./}'
def until_win(rx, tag):
    return (f's=$(cat /home/banana/rdp.t0); until {win(rx)} >/dev/null || [ $(( {US} - s )) -gt 60000000 ]; do :; done; '
            f'echo "{tag}-ms $(( ({US} - s) / 1000 ))"; {win(rx)} | sed "s/^/{tag}win /"')
cmds = [
    'startx', 'sleep 12',
    'rdpd start', 'sleep 2',
    # 1. the system's own server, no password
    'echo ${EPOCHREALTIME/./} > /home/banana/rdp.t0',
    'rdp 127.0.0.1 ##? Password', '',
    until_win('127.0.0.1', 'lo'),
    'sleep 8', 'echo SHOT-lo', 'sleep 4',
    'grep "^app .* rdp$" /proc/sysload | sed "s/^/loapp /"',
    f'taskctl close $({win("127.0.0.1")} | cut -d" " -f2 | head -1); sleep 6',
    f'echo "loafter $({win("127.0.0.1")} | wc -l)"', 'rdpd | sed "s/^/srv /"',
    # 2. FreeRDP's shadow server here, NLA
    'echo ${EPOCHREALTIME/./} > /home/banana/rdp.t0',
    'rdp -u tester 10.0.2.2:' + a.port + ' ##? Password', 'Secret123',
    until_win('10.0.2.2', 'sh'),
    'sleep 10', 'echo SHOT-sh', 'sleep 4',
    'sleep 10', 'grep "^task .* rdp$" /proc/sysload | sed "s/^/shidle /"',
    'echo KEYS-1', 'sleep 12',
    'echo SHOT-typed', 'sleep 4',
    'grep "^app .* rdp$" /proc/sysload | sed "s/^/shapp /"',
    f'taskctl close $({win("10.0.2.2")} | cut -d" " -f2 | head -1); sleep 6',
    f'echo "shafter $({win("10.0.2.2")} | wc -l)"',
    # 3. nobody there
    'rdp 127.0.0.1:3390 ##? Password', '',
    'sleep 15', 'echo "bad $(grep -c "^win .*Remote Desktop\\|^win .*127.0.0.1" /proc/sysload)"',
]
qemu = ['-accel', 'tcg,thread=multi', '-smp', a.smp, '-m', '2G', '-vga', 'std', '-cdrom', a.iso, '-boot', 'd',
        '-monitor', f'unix:{sock},server,nowait']

# what KEYS-1 types: QEMU's sendkey, real key presses
TYPE = 'touch via-rdp\n'
def keys(text):
    names = {' ': 'spc', '-': 'minus', '\n': 'ret'}
    return [names.get(c, c) for c in text]

shots = {}
def monitor(cmd, wait):
    s = socket.socket(socket.AF_UNIX); s.connect(str(sock))
    s.sendall((cmd + '\n').encode()); time.sleep(wait); s.close()
def watcher(proc):
    seen = set()
    while proc.poll() is None:
        time.sleep(0.3)
        try: text = log.read_text(errors='replace')
        except OSError: continue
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

args = [sys.executable, 'tools/serialtest.py', '--log', str(log), '--boot-timeout', '900', '--timeout', '120']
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

def ppm(f):
    d = f.read_bytes()
    parts = d.split(b'\n', 3)
    w, h = map(int, parts[1].split())
    return w, h, parts[3]
def share(name, test):                      # of the middle of the screen: pixels test() likes
    if name not in shots or not shots[name].exists(): return None
    w, h, b = ppm(shots[name])
    n = d = 0
    for y in range(h // 4, 3 * h // 4, 4):
        for x in range(w // 4, 3 * w // 4, 4):
            i = (y * w + x) * 3
            n += 1; d += bool(test(b[i], b[i + 1], b[i + 2]))
    return d / n
lo = share('lo', lambda r, g, b: (r, g, b) != (0x10, 0x14, 0x18))
sh = share('sh', lambda r, g, b: abs(r - 0x30) < 8 and abs(g - 0x60) < 8 and abs(b - 0xA0) < 8)    # the xterm

def has(rx): return re.search(rx, text) is not None
checks = [
    ('the password is asked, not shown', has(r'Password[^\n]*: *\n') and 'Secret123' not in text),
    ('own server: a window titled after the host', has(r'\nlowin win ')),
    ('own server: the remote desktop in it (the screen)', lo is not None and lo > 0.5),
    ('own server: closing the window ends the session', has(r'\nloafter 0\n')),
    ('shadow server, NLA: a window titled after the host', has(r'\nshwin win ')),
    ('shadow server: the xterm in it (the screen)', sh is not None and sh > 0.3),
    ('shadow server: keys typed reach it', mark.exists()),
    ('shadow server: closed', has(r'\nshafter 0\n')),
    ('nobody there: no window left', has(r'\nbad 0\n')),
]
bad = 0
for name, ok in checks:
    bad += not ok
    print(('PASS ' if ok else 'FAIL ') + name)
for rx in [r'lo-ms \d+', r'sh-ms \d+', r'lowin .*', r'shwin .*', r'loapp .*', r'shapp .*', r'shidle .*', r'srv .*']:
    for mm in re.finditer(rx, text):
        print('  ' + mm.group(0).strip())
print(f'  screens: own server {lo}, xterm {sh}')
print(f'log: {log}')
sys.exit(1 if bad else 0)

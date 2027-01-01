#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The on-screen keyboard (gui/osk.c) with a touchscreen, in QEMU: its button is
on the taskbar, its keys type what the layout has (Shift, AltGr, dead accents,
Ctrl), two fingers at once are two keys, a finger that stays repeats, nothing
goes to the window under it, and it opens the lock screen."""
import argparse, functools, http.server, os, re, socket, subprocess, sys, tempfile, threading, time
from pathlib import Path

root = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(root / 'tools/tests'))
import usbtouch

ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
ap.add_argument('--iso', default=str(root / 'Banana_OS.iso'))
KVM = os.access('/dev/kvm', os.R_OK | os.W_OK)
ap.add_argument('--accel', default='kvm' if KVM else 'tcg,thread=multi')
a = ap.parse_args()
a.iso = os.path.abspath(a.iso)
out = root / 'build/logs/osk'
out.mkdir(parents=True, exist_ok=True)
good = bad = 0


def check(what, ok, more=''):
    global good, bad
    good += bool(ok); bad += not ok
    print(('PASS ' if ok else 'FAIL ') + what + ('' if ok else '\n     ' + str(more)[-1200:].replace('\n', '\n     ')), flush=True)


tmp = tempfile.mkdtemp(prefix='osk', dir=out)
subprocess.run(['gcc', '-O1', '-static-pie', '-fpie', '-nostdlib', '-ffreestanding', '-fno-stack-protector', '-fcf-protection=none', '-Wall', '-Wextra',
                '-o', f'{tmp}/touch_window', str(root / 'tools/tests/touch_window.c')], check=True)
web = http.server.ThreadingHTTPServer(('127.0.0.1', 0), functools.partial(type('Q', (http.server.SimpleHTTPRequestHandler,), {'log_message': lambda *x: None}), directory=tmp))
threading.Thread(target=web.serve_forever, daemon=True).start()
touch = usbtouch.Server()
os.chdir(tmp)
q = subprocess.Popen(['qemu-system-x86_64', '-accel', a.accel, '-cpu', 'host' if KVM else 'max,avx2=off', '-smp', '2', '-m', '1G', '-display', 'none', '-vga', 'std',
                      '-chardev', f'socket,id=s,path=s,server=on,wait=off,logfile={out}/serial.log', '-serial', 'chardev:s', '-monitor', 'unix:m,server=on,wait=off',
                      '-device', 'qemu-xhci,id=x', '-chardev', f'socket,id=ur,host=127.0.0.1,port={touch.port}', '-device', 'usb-redir,chardev=ur,bus=x.0',
                      '-nic', 'user,model=e1000', '-cdrom', a.iso, '-boot', 'd'], stderr=open(out / 'qemu.err', 'w'))


def connect(name):
    k = socket.socket(socket.AF_UNIX)
    for _ in range(200):
        try: k.connect(name); return k
        except OSError: time.sleep(0.05)
    sys.exit(f'no {name}')


s, mon = connect('s'), connect('m')
buf, n = '', 0


def wait(rx, secs):
    global buf
    end = time.time() + secs
    while not (m := re.search(rx, buf)):
        s.settimeout(max(0.05, min(1, end - time.time())))
        try: x = s.recv(65536)
        except socket.timeout: x = b''
        if time.time() > end or q.poll() is not None: return None
        buf = re.sub(r'\x1b\[[0-9;?]*[A-Za-z]|\r', '', buf + x.decode(errors='replace'))
    return m


def sh(cmd, secs=60):
    global buf, n
    n += 1; buf = ''
    s.sendall(f'{cmd}; echo "rc-$? E{n}_$((40+2))"\n'.encode())
    wait(rf'E{n}_42', secs)
    return buf[buf.find('\n') + 1:]


def until(cmd, want, secs=20):
    """asks again until the answer has it"""
    end = time.time() + secs
    while True:
        t = sh(cmd)
        if re.search(want, t) or time.time() > end: return t
        time.sleep(0.5)


def picture(name):
    """the screen's size; the picture stays in the log folder"""
    f = out / f'{name}.ppm'
    f.unlink(missing_ok=True)
    mon.sendall(f'screendump {f}\n'.encode())
    for _ in range(100):
        time.sleep(0.1)
        if f.exists() and f.stat().st_size > 1000: break
    time.sleep(0.5)
    return tuple(int(v) for v in f.read_bytes()[:40].split(b'\n')[1].split())


# ── the keyboard as gui/osk.c has it ──
ROWS = [[('esc', 5), ('name', 45), ('move', 5), ('hide', 5)],
        [(c, 4) for c in "§1234567890'^"] + [('back', 8)],
        [('tab', 6)] + [(c, 4) for c in 'qwertzuiopè¨'] + [('del', 6)],
        [('caps', 7)] + [(c, 4) for c in 'asdfghjkléà$'] + [('enter', 5)],
        [('shift', 6)] + [(c, 4) for c in '<yxcvbnm,.-'] + [('up', 4), ('shift2', 6)],
        [('ctrl', 7), ('alt', 6), (' ', 29), ('altgr', 6), ('left', 4), ('down', 4), ('right', 4)]]
SHIFTED = {'>': '<', '"': '2', '*': '3', '%': '5', '&': '6', '/': '7', '(': '8', ')': '9', '=': '0', '?': "'", '`': '^', ';': ',', ':': '.', '_': '-'}
ALTGR = {'@': '2', '#': '3', '|': '7', '[': 'è', ']': '¨', '{': 'à', '}': '$', '\\': '<'}
W = H = 0
bar, top = 28, False                         # the taskbar's height (0: the lock screen); at the top of the screen


def key(name):
    """where a key is, across and down the screen (0..1)"""
    kw, kh = min(W, 1120), max(26, min(54, H // 14))
    sh_ = 24 if kh < 34 else 28
    h = 4 + sh_ + 5 * (kh + 4) + 8
    x0, y0 = (W - kw) // 2, 0 if top else H - bar - h
    for r, row in enumerate(ROWS):
        at = 0
        for k, wide in row:
            if k == name:
                y = y0 + 4 + sh_ // 2 if not r else y0 + 8 + sh_ + (r - 1) * (kh + 4) + kh // 2
                return (x0 + 4 + (at + wide / 2) * (kw - 8) / 60) / W, y / H
            at += wide
    raise KeyError(name)


def finger(*steps):
    for st in steps:
        if isinstance(st, (int, float)): time.sleep(st)
        else:
            touch.dev.report([(i, d, *p) for i, d, p in st])
            time.sleep(0.03)


def tap(p, hold=0.05): finger([(1, 1, p)], hold, [(1, 0, p)], 0.05)


def typed(text):
    for c in text:
        if c == '\n': tap(key('enter'))
        elif c == 'ê': tap(key('^')); tap(key('e'))
        elif c in SHIFTED: tap(key('shift')); tap(key(SHIFTED[c]))
        elif c in ALTGR: tap(key('altgr')); tap(key(ALTGR[c]))
        elif c.isupper(): tap(key('shift')); tap(key(c.lower()))
        else: tap(key(c))


try:
    check('it starts', wait(r'banana@banana-os.*\$ $', 600), buf[-600:])
    t = sh('stty -echo; sysconf osk')
    check('a touchscreen: its button is there, the keyboard is not shown yet', 'ok hidden, button 1' in t, t)
    t = sh(f'sysconf keyboard fr_CH; for i in $(seq 100); do ifconfig | grep -q "inet 10.0.2.15" && break; sleep 0.1; done; '
           f'curl -s -o /tmp/tw http://10.0.2.2:{web.server_port}/touch_window; chmod 755 /tmp/tw; startx; sleep 8', 90)
    W, H = picture('desktop')
    button = ((W - 143) / W, (H - 14) / H)
    tap(button)
    t = until('sysconf osk', 'ok shown', 10)
    picture('shown')
    check('a tap on it: the keyboard', 'ok shown' in t, t)

    # what it types, in a terminal
    sh('cd; rm -f k1 k2 k3 k4 k5; deskctl terminal ~; sleep 5')
    typed('echo aZ@ê|cat>k1\n')
    t = until('cat k1', r'^a', 10)
    picture('terminal')
    check('letters, a capital, AltGr, an accent, |, >', re.search(r'^aZ@ê$', t, re.M), t)
    # bash erases what it believes it shows: a letter sent in two halves left it a place short
    typed('ê')
    time.sleep(0.5)
    tap(key('back'))
    typed('echo uéà;echo $?>k6\n')
    t = until('cat k6', r'^0', 10)
    check('accents, one erased', re.search(r'^0$', t, re.M), t)
    typed('echo ')
    finger([(1, 1, key('shift'))], [(1, 0, key('shift'))], 0.05, [(1, 1, key('shift'))], [(1, 0, key('shift'))], 0.1)
    for c in 'ab': tap(key(c))
    tap(key('shift')); typed('c>k2\n')
    t = until('cat k2', r'^AB', 10)
    check('Shift twice stays until it is pressed again', re.search(r'^ABc$', t, re.M), t)
    typed('echo ')
    d, f, g = key('d'), key('f'), key('g')
    finger([(1, 1, d)], [(1, 1, d), (2, 1, f)], [(1, 0, d), (2, 1, f)], [(2, 1, f), (3, 1, g)], [(2, 0, f), (3, 0, g)], 0.1)
    typed('>k3\n')
    t = until('cat k3', r'^d', 10)
    check('the next key before the last is up: both, in order', re.search(r'^dfg$', t, re.M), t)
    typed('echo ')
    tap(key('x'), 1.3)
    typed('>k4\n')
    t = until('cat k4', r'^x', 10)
    x = re.search(r'^(x+)$', t, re.M)
    check('a finger that stays: again and again', x and 4 <= len(x.group(1)) <= 40, t)
    typed('sleep 99\n')
    time.sleep(1)
    tap(key('ctrl')); tap(key('c'))
    time.sleep(1)
    typed('echo so>k5\n')
    t = until('cat k5', r'^so', 15)
    check('Ctrl, then C: the command ends', re.search(r'^so$', t, re.M), t)

    # the window under it
    buf = ''
    s.sendall(b'/tmp/tw\n')
    check('a window is there', wait('window open', 40), buf)
    time.sleep(3)
    buf = ''
    tap((.6, .6)); tap((.55, .62))
    finger([(1, 1, (.6, .6))], [(1, 1, (.4, .7))], [(1, 1, (.3, .8))], [(1, 0, (.3, .8))])
    wait(r'(?!)', 1.5)
    check('nothing reaches the window under the keyboard', not re.search(r'^ev (down|wheel)', buf, re.M), buf)
    tap(key('hide'))
    time.sleep(1)
    buf = ''
    tap((.6, .6))
    wait(r'ev up', 3)
    check('the keyboard is gone: the window is touched again', re.search(r'^ev down', buf, re.M), buf)
    buf = ''
    s.sendall(b'\x03')
    wait(r'\$ $', 20)
    tap(button)
    until('sysconf osk', 'ok shown', 10)
    tap(key('move'))
    top = True
    time.sleep(1)
    picture('top')
    tap(key('hide'))                         # (it stays at the top: the lock screen has it there too)
    t = until('sysconf osk', 'ok hidden', 10)
    check('at the top of the screen, and closed there', 'ok hidden' in t, t)

    # the lock screen
    buf = ''
    s.sendall(b'passwd\n')
    for rx in (r'New password.*: $', r'Retype new password: $'):
        wait(rx, 60)
        time.sleep(0.5)
        buf = ''
        s.sendall(b'pw-banana1\n')
    wait(r'\$ $', 60)
    sh('deskctl action lock; sleep 4')
    bar = 0
    tap(((W - 36) / W, (H - 31) / H))
    t = until('sysconf osk', 'ok shown', 10)
    check('locked: its button in the corner', 'ok shown' in t, t)
    typed('pw-banana')
    picture('locked')
    typed('2\n')
    time.sleep(3)
    check('a wrong password opens nothing', 'ok shown' in sh('sysconf osk'))
    typed('pw-banana1\n')
    t = until('sysconf osk', 'ok hidden', 15)
    time.sleep(3)
    picture('unlocked')
    check('the right one does, and the keyboard goes', 'ok hidden' in t, t)
    t = sh('sysconf osk button 0; sysconf osk; grep osk /etc/settings.conf 2>/dev/null')
    check('the button can be switched off', 'ok hidden, button 0' in t, t)
finally:
    q.kill(); q.wait()
    os.chdir(root)
    subprocess.run(['rm', '-r', tmp])
print(f'{good} ok, {bad} failed; log: {out}/serial.log')
sys.exit(1 if bad else 0)

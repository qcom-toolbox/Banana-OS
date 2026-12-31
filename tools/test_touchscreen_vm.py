#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""A USB touchscreen (tools/tests/usbtouch.py) on the desktop, in QEMU: a tap is
a click where the finger was, a finger that moves drags, one that rests is a
right click, two fingers scroll. tools/tests/touch_window.c says what a window
gets. (Laptops' own touchscreens, on I2C: tools/test_touchscreen.py.)"""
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
out = root / 'build/logs/touchscreen'
out.mkdir(parents=True, exist_ok=True)
good = bad = 0


def check(what, ok, more=''):
    global good, bad
    good += bool(ok); bad += not ok
    print(('PASS ' if ok else 'FAIL ') + what + ('' if ok else '\n     ' + str(more)[-1200:].replace('\n', '\n     ')), flush=True)


tmp = tempfile.mkdtemp(prefix='touch', dir=out)
subprocess.run(['gcc', '-O1', '-static-pie', '-fpie', '-nostdlib', '-ffreestanding', '-fno-stack-protector', '-fcf-protection=none', '-Wall', '-Wextra',
                '-o', f'{tmp}/touch_window', str(root / 'tools/tests/touch_window.c')], check=True)
web = http.server.ThreadingHTTPServer(('127.0.0.1', 0), functools.partial(type('Q', (http.server.SimpleHTTPRequestHandler,), {'log_message': lambda *x: None}), directory=tmp))
threading.Thread(target=web.serve_forever, daemon=True).start()
touch = usbtouch.Server()
os.chdir(tmp)
q = subprocess.Popen(['qemu-system-x86_64', '-accel', a.accel, '-cpu', 'host' if KVM else 'max,avx2=off', '-smp', '2', '-m', '1G', '-display', 'none', '-vga', 'std',
                      '-chardev', f'socket,id=s,path=s,server=on,wait=off,logfile={out}/serial.log', '-serial', 'chardev:s', '-monitor', 'none',
                      '-device', 'qemu-xhci,id=x', '-chardev', f'socket,id=ur,host=127.0.0.1,port={touch.port}', '-device', 'usb-redir,chardev=ur,bus=x.0',
                      '-nic', 'user,model=e1000', '-cdrom', a.iso, '-boot', 'd'], stderr=open(out / 'qemu.err', 'w'))
s = socket.socket(socket.AF_UNIX)
for _ in range(200):
    try: s.connect('s'); break
    except OSError: time.sleep(0.05)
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


def fingers(*steps, secs=1.5):
    """sends the steps: lists of (id, down, x, y), or a time to wait; what the window said then"""
    global buf
    buf = ''
    for st in steps:
        if isinstance(st, (int, float)): time.sleep(st)
        else:
            touch.dev.report(st) if st else touch.dev.report([], 0)
            time.sleep(0.03)
    wait(r'(?!)', secs)
    return [tuple(int(v) if v.lstrip('-').isdigit() else v for v in e.split()) for e in re.findall(r'^ev (.*)$', buf, re.M)]


def path(x0, y0, x1, y1, k=8): return [[(1, 1, x0 + (x1 - x0) * i / k, y0 + (y1 - y0) * i / k)] for i in range(k + 1)]
def near(p, q_, d=6): return abs(p[0] - q_[0]) <= d and abs(p[1] - q_[1]) <= d


try:
    check('it starts', wait(r'banana@banana-os.*\$ $', 600), buf[-600:])
    t = sh('stty -echo; for i in $(seq 100); do ifconfig | grep -q "inet 10.0.2.15" && break; sleep 0.1; done; lsusb')
    check('lsusb calls it a touchscreen', 'touchscreen, ' in t, t)
    check('it was asked for all its fingers', touch.dev and touch.dev.mode == 2 and len(touch.dev.asked) == 2, touch.dev and (touch.dev.mode, touch.dev.asked))
    t = sh(f'curl -s -o /tmp/tw http://10.0.2.2:{web.server_port}/touch_window; chmod 755 /tmp/tw; startx; sleep 8; grep -c "^win " /proc/sysload; dmesg | grep -o "[0-9]*x[0-9]*x32" | tail -1', 90)
    buf = ''
    s.sendall(b'/tmp/tw\n')
    check('the window is there', wait('window open', 40), buf)
    time.sleep(3)

    e = fingers([(1, 1, .5, .5)], [(1, 1, .5, .5)], [(1, 0, .5, .5)])
    check('a tap: one click', [x[:2] for x in e if x[0] != 'move'] == [('down', 1), ('up', 1)] and near(e[0][2:], e[-1][2:], 0), e)
    here = e[0][2:] if e else (0, 0)
    e = fingers([(4, 1, .6, .6)], [(4, 0, .6, .6)])
    size = (round((e[0][2] - here[0]) * 10), round((e[0][3] - here[1]) * 10)) if e else (0, 0)
    check('another place: that many pixels away', size[0] in range(780, 1940) and size[1] in range(580, 1220), (here, e, size))
    e = fingers(*path(.5, .5, .6, .55), [(1, 0, .6, .55)])
    want = (here[0] + size[0] * .1, here[1] + size[1] * .05)
    check('a finger that moves drags', bool(e) and e[0][:2] == ('down', 1) and near(e[0][2:], here) and e[-1][:2] == ('up', 1) and
          near(e[-1][2:], want) and any(x[0] == 'move' for x in e), (e, want))      # (a busy computer sees a few moves as one)
    e = fingers([(1, 1, .5, .5)], 1.0, [(1, 0, .5, .5)])
    check('a finger that rests: a right click', [x[:2] for x in e if x[0] != 'move'] == [('down', 2), ('up', 2)], e)
    two = lambda y, d=1: [(1, d, .45, y), (2, d, .55, y)]
    e = fingers(*(two(.7 - i * .02) for i in range(11)), two(.5, 0))
    check('two fingers up: the page goes down', bool(e) and all(x[0] == 'wheel' and x[1] > 0 for x in e) and 3 <= sum(x[1] for x in e) <= 8, e)
    e = fingers(*(two(.4 + i * .02) for i in range(11)), two(.6, 0))
    check('two fingers down: it comes back', bool(e) and all(x[0] == 'wheel' and x[1] < 0 for x in e), e)
    e = fingers(two(.5), two(.5, 0))
    check('two fingers, a tap: a right click', [x[:2] for x in e if x[0] != 'move'] == [('down', 2), ('up', 2)], e)
    e = fingers([(1, 1, .5, .5)], [(1, 0, .5, .5)], 0.08, [(1, 1, .5, .5)], [(1, 0, .5, .5)])
    check('two taps: two clicks', [x[0] for x in e if x[0] != 'move'] == ['down', 'up'] * 2, e)
    e = fingers([(i, 1, .3 + i * .03, .5) for i in range(10)], [(i, 0, .3 + i * .03, .5) for i in range(10)])
    check('ten fingers at once: no left click', not [x for x in e if x[:2] == ('down', 1)], e)
finally:
    q.kill(); q.wait()
    os.chdir(root)
    subprocess.run(['rm', '-r', tmp])
print(f'{good} ok, {bad} failed; log: {out}/serial.log')
sys.exit(1 if bad else 0)

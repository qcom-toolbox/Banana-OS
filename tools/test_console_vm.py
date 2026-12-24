#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The consoles' shells, which init starts (apps/init, kernel/vcons.c):
Alt+F2 brings one up on tty2 and what is typed there arrives; with a bash
that ends at once, the kernel's built-in shell takes over.

    tools/test_console_vm.py [--iso Banana_OS.iso]
"""
import argparse, re, socket, subprocess, sys, time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
ap = argparse.ArgumentParser()
ap.add_argument('--iso', default=str(ROOT / 'Banana_OS.iso'))
a = ap.parse_args()
out = ROOT / 'build/logs/console'
out.mkdir(parents=True, exist_ok=True)
ser, mon = out / 'serial.sock', out / 'monitor.sock'
for f in (ser, mon):
    f.unlink(missing_ok=True)
q = subprocess.Popen(['qemu-system-x86_64', '-accel', 'tcg', '-cpu', 'Nehalem', '-m', '1G', '-smp', '2', '-cdrom', a.iso, '-boot', 'd',
                      '-display', 'none', '-nic', 'none', '-serial', f'unix:{ser},server=on,wait=off',
                      '-monitor', f'unix:{mon},server=on,wait=off'])
raw = text = ''


def connect(path):
    for _ in range(100):
        s = socket.socket(socket.AF_UNIX)
        try:
            s.connect(str(path))
            return s
        except OSError:
            time.sleep(0.1)
    sys.exit('QEMU did not start')


def clean(raw):
    # (the whole of it each time: a read may end inside an escape sequence)
    return re.sub(r"\x1b\[[0-9;?]*[A-Za-z]", "", raw).replace("\r", "")


def wait(rx, sec):
    """what came until rx is there: 1, or 0 after sec"""
    global raw, text
    at, end = len(raw), time.monotonic() + sec
    while time.monotonic() < end:
        try:
            raw += s.recv(65536).decode(errors='replace')
        except TimeoutError:
            pass
        text = clean(raw)
        if re.search(rx, clean(raw[at:]), re.M):
            return True
    return False


def say(line, rx, sec=60):
    s.send(line.encode() + b'\r')
    return wait(rx, sec)


def keys(*names):
    for k in names:
        m.send(f'sendkey {k}\n'.encode())
        time.sleep(0.25)


res = []
try:
    s, m = connect(ser), connect(mon)
    s.settimeout(0.3)
    res.append(('the serial console has a prompt', wait(r'banana@.*\$ ?$', 300)))
    time.sleep(2)
    keys('alt-f2')
    time.sleep(4)
    keys('t', 't', 'y', 'spc', 'shift-dot', 'spc', 'slash', 't', 'm', 'p', 'slash', 't', '2', 'ret')
    time.sleep(3)
    res.append(('Alt+F2: a shell on tty2, typed to', say('echo "on $(cat /tmp/t2)"; cat /run/init/consoles.run', r'^on /dev/tty2$')))
    res.append(('tty1, tty2 and ttyS0 have one each', wait(r'zzz', 1) or all(re.search(rf'^{t} \d+$', text, re.M) for t in ('tty1', 'tty2', 'ttyS0'))))
    res.append(('a shell that ends at once: the built-in one', say('echo exit > ~/.bashrc; exit', r'the built-in shell takes over|this shell is part of the kernel', 90)))
    time.sleep(4)
    res.append(('which works', say('uname', r'^Banana', 30)))
finally:
    q.kill()
(out / 'serial.log').write_text(text)
for name, ok in res:
    print('PASS' if ok else 'FAIL', name)
bad = len(res) < 5 or not all(ok for _, ok in res)
if bad:
    print(text[-3000:])
sys.exit(bad)

#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The desktop as a program (apps/desktop, docs/WINDOWS.md), on the live CD in QEMU:
  - it runs in ring 3, as the user who is logged in, once; /dev/screen is for it only;
  - ended by force it is started again: the apps go on, their windows are back, keys reach them;
  - the lock screen is the system's: ending the desktop's program does not open it, keys typed there reach no app;
  - ended three times in a row: the text console, and startx brings it back;
  - what it costs at rest.

    python3 tools/test_desktop_program_vm.py --iso Banana_OS.iso"""
import argparse, os, re, socket, subprocess, sys, tempfile, time
from collections import Counter
from pathlib import Path

ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
ap.add_argument('--iso', default='Banana_OS.iso')
ap.add_argument('--qemu', default='qemu-system-x86_64')
a = ap.parse_args()
out = Path(__file__).resolve().parents[1] / 'build/logs/desktop_program'
out.mkdir(parents=True, exist_ok=True)
tmp = tempfile.mkdtemp(prefix='desktop-vm-', dir=os.environ.get('XDG_RUNTIME_DIR') or None)
ser, mon = os.path.join(tmp, 's'), os.path.join(tmp, 'm')
q = subprocess.Popen([a.qemu, '-accel', 'kvm' if os.access('/dev/kvm', os.W_OK) else 'tcg', '-cpu', 'Nehalem', '-m', '1G', '-smp', '2',
                      '-display', 'none', '-vga', 'std', '-nic', 'none', '-cdrom', a.iso, '-boot', 'd', '-no-reboot',
                      '-serial', f'unix:{ser},server=on,wait=off', '-monitor', f'unix:{mon},server=on,wait=off'])
raw, res, shots = '', [], {}


def clean(t):
    t = re.sub(r'\x1b\[[0-9;?]*[A-Za-z]', '', t).replace('\r', '')
    return re.sub(r'sched: .{1,40} ran \d+ ms without letting others in\n', '', t)      # (the kernel's, on a slow host: in the middle of a line)


def wait(rx, sec, at):
    global raw
    end = time.monotonic() + sec
    while time.monotonic() < end:
        try:
            raw += s.recv(65536).decode(errors='replace')
        except TimeoutError:
            pass
        if re.search(rx, clean(raw[at:]), re.M):
            return True
    return False


def check(what, ok):
    print(('  ok    ' if ok else '  FAIL  ') + what, flush=True)
    res.append(bool(ok))


def run(command, sec=60):
    """what a command prints (its end marked: the desktop's messages may come between)"""
    at = len(raw)
    s.sendall(f'{command}; echo "end"-$?\r'.encode())
    wait(r'^.*end-\d+$', sec, at)
    wait(r'\$ $', 5, len(raw) - 40 if len(raw) - at > 40 else at)
    return clean(raw[at:]).split('\n', 1)[-1]


def until(command, sec=60):
    return 'yes-it-is' in run(f'for i in $(seq {sec * 2}); do if {command}; then echo yes-it"-is"; break; fi; sleep 0.5; done', sec * 3 + 20)


def monitor(line, sec=0.4):
    m = socket.socket(socket.AF_UNIX)
    m.connect(mon)
    m.sendall(line.encode() + b'\n')
    time.sleep(sec)
    m.close()


def shot(name):
    f = out / f'{name}.ppm'
    f.unlink(missing_ok=True)
    monitor(f'screendump {f}', 1.5)
    d = f.read_bytes().split(b'\n', 3)
    w, h = map(int, d[1].split())
    shots[name] = (w, h, d[3])
    return shots[name]


def differ(x, y):
    """the share of the screen's pixels that differ, the taskbar (its clock) left out"""
    (w, h, p), (w2, h2, r) = shots[x], shots[y]
    if (w, h) != (w2, h2):
        return 1.0
    n = w * (h - 28) * 3
    step = 3 * 7
    return sum(p[i:i + 3] != r[i:i + 3] for i in range(0, n, step)) / len(range(0, n, step))


def main_colour(name, colour):
    w, h, p = shots[name]
    return sum(p[i:i + 3] == colour for i in range(0, w * h * 3, 21)) / (w * h / 7)


def typed(text):
    for c in text:
        monitor('sendkey ' + {'-': 'minus', '\n': 'ret'}.get(c, c), 0.15)


PID = 'pgrep -x desktop'
try:
    for _ in range(100):
        s = socket.socket(socket.AF_UNIX)
        try:
            s.connect(ser)
            break
        except OSError:
            time.sleep(0.1)
    s.settimeout(0.3)
    if not wait(r'banana@.*\$ ?$', 300, 0):
        sys.exit('no prompt:\n' + clean(raw)[-2000:])
    time.sleep(1)
    run('startx')
    check('the desktop starts its program', until(f'{PID} > /dev/null') and until('dmesg | grep -q "desktop\x27s first frame"'))
    t = run('ps -o user=,args= -C desktop; grep -c "^app .* desktop$" /proc/sysload')
    check('one, as the user who is logged in', re.search(r'^banana +', t, re.M) and re.search(r'^1$', t, re.M))
    t = run('head -c 1 /dev/screen; cp /apps/desktop/app-x86_64 ~/copy; ~/copy; /apps/desktop/app-x86_64; rm -f ~/copy')
    check('/dev/screen is for that one only', re.search(r'head: .*Permission denied', t) and t.count('desktop: the system starts this') == 2)
    check('who says who is at the desktop', until('who | grep -q "^banana *:0"', 15))

    # ended by force: started again, the windows still there
    run("echo -n > ~/w.txt; notepad ~/w.txt")
    until('grep -q "^win .*w.txt" /proc/sysload')
    time.sleep(3)
    run("guikeys 'kept'")
    time.sleep(2)
    p1 = re.findall(r'^\d+$', run(f'pgrep -x notepad; {PID}'), re.M)
    w, h, p = shot('before')
    paper = Counter(p[i:i + 3] for i in range(0, w * h * 3, 21)).most_common(1)[0][0]
    run(f'kill -9 $({PID})')
    check('ended by force: it is started again', until(f'n=$({PID}) && [ "$n" != {p1[-1] if p1 else 0} ]') and
          until('grep -q "^win .*w.txt" /proc/sysload'))
    time.sleep(4)
    p2 = re.findall(r'^\d+$', run(f'pgrep -x notepad; {PID}'), re.M)
    shot('after')
    check('the app went on (the same process)', len(p1) == 2 and len(p2) == 2 and p1[0] == p2[0] and p1[1] != p2[1])
    b, c = main_colour('before', paper), main_colour('after', paper)
    check(f'its window is on the screen again ({b:.2f} of it, {c:.2f} after)', b > 0.2 and abs(b - c) < 0.05)
    run("guikeys ' still'; sleep 2; guikeys '\\x13'; sleep 2")
    check('it has the keys', 'kept still' in run('cat ~/w.txt; echo'))

    # the lock screen is the system's own
    at = len(raw)
    s.sendall(b'passwd\r')
    for rx in (r'^New password.*: $', r'^Retype new password: $'):
        wait(rx, 60, at)
        time.sleep(0.5)
        at = len(raw)
        s.sendall(b'pw-banana1\r')
    wait(r'\$ $', 60, at)
    shot('open')
    run('deskctl action lock; sleep 4')
    shot('locked')
    t = run(f'kill -9 $({PID}); sleep 5; {PID} || echo it-is" gone"', 40)
    check('the serial console goes on while the screen is locked', 'it-is gone' in t)
    shot('still')
    check('ending the program does not open the lock screen', differ('open', 'locked') > 0.3 and differ('locked', 'still') < 0.1)
    typed('wrong-one\n')
    time.sleep(3)
    shot('wrong')
    check('a wrong password does not either', differ('open', 'wrong') > 0.3)
    typed('pw-banana1\n')
    until(f'{PID} > /dev/null')
    time.sleep(6)
    shot('unlocked')
    check('the right one does', main_colour('unlocked', paper) > 0.2)
    check('what was typed there reached no app', re.search(r'^win .* w\.txt - Notepad$', run('grep "^win " /proc/sysload'), re.M))
    run('sleep 8')
    a, b = (run('sleep 12; grep "^cpu " /proc/stat', 90) for _ in range(2))
    a, b = ([int(x) for x in re.search(r'^cpu +([\d ]+)$', x, re.M).group(1).split()] for x in (a, b))
    d = [y - x for x, y in zip(a, b)]
    busy = 100 - 100 * (d[3] + d[4]) / max(sum(d), 1)
    check(f'at rest, with a window: {busy:.0f}% of the computer (under 15, emulated)', busy < 15)

    # again and again: the text console; startx tries again
    t = run(f'for i in 1 2 3; do until p=$({PID}); do sleep 0.1; done; kill -9 $p; while kill -0 $p 2> /dev/null; do sleep 0.1; done; done; sleep 2; dmesg | tail -8', 120)
    check('three times in a row: the text console', t.count('desktop: its program ended') >= 3 and 'no-one' in run(f'{PID} || echo no-one'))
    run('startx')
    check('startx brings it back', until(f'{PID} > /dev/null'))
    run('stopx; sleep 2')
    check('stopx ends it', 'no-one' in run(f'{PID} || echo no-one'))
    check('and who no longer does', until('! who | grep -q "^banana *:0"', 15))
    run('startx; sleep 6; deskctl action lock; sleep 4')
    s.sendall(b'reboot\r')
    for _ in range(120):
        if q.poll() is not None:
            break
        time.sleep(0.5)
    check('reboot, asked for while the screen is locked, happens', q.poll() is not None)
finally:
    q.terminate()
    q.wait()
    (out / 'serial.log').write_text(clean(raw))
print(f'{res.count(True)} passed, {res.count(False)} failed; log: {out}/serial.log')
sys.exit(0 if res and all(res) else 1)

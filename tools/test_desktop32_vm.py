#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The 32-bit desktop with its built-in apps in ring 3 (docs/RING3.md,
section 3): the taskbar's popup apps (network, calendar, emoji) running,
the calendar and the emoji panel shown and hidden, Notepad opened and
typed into, nothing crashed.

  python3 tools/test_desktop32_vm.py [--iso Banana_OS.iso]

The 32-bit serial shell has no pipes: /proc/sysload is printed whole and
read here. Its sleep is ACPI S3: the pauses are systest idle. And its
input is the keyboard's: while a popup or a window has the keys, what the
serial line types goes there - those steps press keys through QEMU's
monitor instead (sendkey), and the shell's next command (a pad) is lost."""
import argparse, re, socket, subprocess, sys, threading, time
from pathlib import Path

root = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser(description=__doc__)
ap.add_argument('--iso', default='Banana_OS.iso')
a = ap.parse_args()
out = root / 'build/logs/desktop32'
out.mkdir(parents=True, exist_ok=True)
stem = Path(a.iso).stem
log = out / (stem + '-serial.log')
sock = out / 'qmon.sock'
for f in (sock, log):
    if f.exists(): f.unlink()

cmds = [
    'startx', '#wait 15',
    'echo MARK-load0', 'cat /proc/sysload', 'echo MARK-end0',
    'echo SHOT-desk', '#wait 3',
    # (an open panel has the keys, those of the serial line too: nothing is typed while the monitor has its turn)
    'deskctl action calendar', '#wait 15',
    'deskctl action emoji', '#wait 25',
    'echo MARK-load1', 'cat /proc/sysload', 'echo MARK-end1',
    'notepad /home/banana/n32.txt', '#wait 25',
]
qemu = ['-accel', 'tcg', '-cpu', 'qemu32', '-m', '1G', '-vga', 'std', '-nic', 'none', '-cdrom', a.iso, '-boot', 'd',
        '-monitor', f'unix:{sock},server,nowait']

shots = {}
def mon(*lines, wait=0.3):
    s = socket.socket(socket.AF_UNIX); s.connect(str(sock))
    for l in lines:
        s.sendall((l + '\n').encode()); time.sleep(wait)
    s.close()
def shot(n):
    f = out / f'{stem}-{n}.ppm'
    mon(f'screendump {f}', wait=1.5)
    shots[n] = f
def keys(text): mon(*[f'sendkey {"spc" if c == " " else c}' for c in text], wait=0.15)

def done(cmd, text):
    """the shell's prompt came back after cmd"""
    i = text.find(cmd + '\x1b[K\r\n')
    if i < 0: i = text.find(cmd + '\r\n')
    return i >= 0 and 'banana@banana-os' in text[i + len(cmd):]

def watcher(proc):
    seen, steps = set(), set()
    while proc.poll() is None:
        time.sleep(0.3)
        try: text = log.read_bytes().decode(errors='replace')      # (its line ends as they are: done)
        except OSError: continue
        try:
            for m in re.finditer(r'\nSHOT-(\w+)', text):
                n = m.group(1)
                if n not in seen: seen.add(n); shot(n)
            if 'cal' not in steps and done('deskctl action calendar', text):
                steps.add('cal')
                time.sleep(5); shot('cal')
                mon('sendkey esc'); time.sleep(3); shot('calesc')
            if 'emo' not in steps and done('deskctl action emoji', text):
                steps.add('emo')
                time.sleep(5); shot('emo')
                keys('cat'); time.sleep(3); shot('emosearch')
                mon('sendkey esc'); time.sleep(2); shot('emoesc1')
                mon('sendkey esc'); time.sleep(3); shot('emoesc2')
            if 'np' not in steps and done('notepad /home/banana/n32.txt', text):
                steps.add('np')
                time.sleep(12); shot('np')
                keys('ring three'); time.sleep(3); shot('nptyped')
        except OSError as e:
            print('monitor:', e)

args = [sys.executable, 'tools/serialtest.py', '--log', str(log), '--boot-timeout', '900', '--timeout', '120']
(out / 'cmds').write_text('\n'.join(cmds) + '\n')
args += ['--cmds-file', str(out / 'cmds')]
proc = subprocess.Popen(args + ['--'] + qemu, cwd=root, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
t = threading.Thread(target=watcher, args=(proc,), daemon=True); t.start()
proc.wait(); t.join(2)
text = re.sub(r'\x1b\[[0-9;?]*[A-Za-z]', '', log.read_text(encoding='utf-8', errors='replace')).replace('\r', '')

def ppm(f):
    d = f.read_bytes()
    parts = d.split(b'\n', 3)
    w, h = map(int, parts[1].split())
    return w, h, parts[3]
def differ(n1, n2, box):
    if not all(k in shots and shots[k].exists() for k in (n1, n2)): return None
    i1, i2 = ppm(shots[n1]), ppm(shots[n2])
    W, H = i1[0], i1[1]
    x0, y0, x1, y1 = box(W, H)
    n = d = 0
    for y in range(y0, y1, 2):
        for x in range(x0, x1, 2):
            n += 1
            i = (y * W + x) * 3
            d += i1[2][i:i + 3] != i2[2][i:i + 3]
    return d / max(n, 1)
CAL = lambda W, H: (W - 270, H - 28 - 6 - 310, W - 10, H - 28 - 12)
EMO = lambda W, H: (W - 340, H - 28 - 10 - 336, W - 18, H - 28 - 16)
WHOLE = lambda W, H: (0, 0, W, H - 30)

def between(a_, b_):
    m = re.search(r'\nMARK-' + a_ + r'\n(.*?)\nMARK-' + b_ + r'\n', text, re.S)
    return m.group(1) if m else ''
def apps(block): return set(re.findall(r'^app .* (\S+)$', block, re.M))
load0, load1 = apps(between('load0', 'end0')), apps(between('load1', 'end1'))
POP = {'nettray', 'calpanel', 'emojipick'}
cal_open, cal_esc = differ('desk', 'cal', CAL), differ('desk', 'calesc', CAL)
emo_open, emo_search = differ('desk', 'emo', EMO), differ('emo', 'emosearch', EMO)
emo_esc1, emo_esc2 = differ('emosearch', 'emoesc1', EMO), differ('desk', 'emoesc2', EMO)
np_open, np_typed = differ('desk', 'np', WHOLE), differ('np', 'nptyped', WHOLE)
checks = [
    ('the popup apps run with the desktop', POP <= load0),
    ('deskctl action calendar shows it (the screen)', cal_open is not None and cal_open > 0.5),
    ('Esc hides it (the screen as before)', cal_esc is not None and cal_esc < 0.02),
    ('deskctl action emoji shows the emoji panel (the screen)', emo_open is not None and emo_open > 0.5),
    ('typing searches (the screen changes)', emo_search is not None and emo_search > 0.01),
    ('Esc clears the search, Esc again hides the panel', emo_esc1 is not None and emo_esc1 > 0.01 and
        emo_esc2 is not None and emo_esc2 < 0.02),
    ('the popup apps still run', POP <= load1),
    ('Notepad opens (the screen)', np_open is not None and np_open > 0.1),
    ('typing in Notepad shows (the screen changes)', np_typed is not None and 0.0001 < np_typed < 0.2),
    ('nothing crashed', 'app crashed' not in text),
]
bad = 0
for name, ok in checks:
    bad += not ok
    print(('PASS ' if ok else 'FAIL ') + name)
print(f'  apps before: {sorted(load0)}')
print(f'  apps after: {sorted(load1)}')
print(f'  screens: calendar {cal_open} esc {cal_esc}; emoji {emo_open} search {emo_search} esc {emo_esc1} {emo_esc2}; '
      f'notepad {np_open} typed {np_typed}')
for m in re.finditer(r'.*app crashed.*', text): print('  ' + m.group(0).strip())
print(f'log: {log}')
sys.exit(1 if bad else 0)

#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The Start menu in ring 3 (apps/startmenu, a popup window), in QEMU:
  - it is running once the desktop is up, in ring 3, as the desktop's
    user; it is not a window on the taskbar;
  - Ctrl+T shows it (the screen, by QEMU's screendump: its panel above the
    Start button), Esc hides it (the screen as before);
  - typing searches, Enter opens the best match (Notepad, the Task Manager);
  - deskctl pin / menu (what the menu pins and reads);
  - ended, the desktop starts it again; a copy of its program elsewhere
    gets no Start menu window;
  - a window title too long for the taskbar's list is cut between two letters;
  - numbers: Ctrl+T, "notepad", Enter to Notepad's window; its memory and
    CPU while hidden; the screens are kept (build/logs/startmenu) to
    compare with an older build's (--iso)."""
import argparse, os, re, socket, subprocess, sys, threading, time
from pathlib import Path

root = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser(description=__doc__)
ap.add_argument('--iso', default='Banana_OS.iso')
ap.add_argument('--smp', default='2')
a = ap.parse_args()
out = root / 'build/logs/startmenu'
out.mkdir(parents=True, exist_ok=True)
stem = Path(a.iso).stem
log = out / (stem + '-serial.log')
sock = out / 'qmon.sock'
if sock.exists(): sock.unlink()
if log.exists(): log.unlink()

US = '${EPOCHREALTIME/./}'
APP = 'grep "^app .* startmenu$" /proc/sysload'
NWIN = 'grep -c "^win " /proc/sysload'
def until_win(rx): return f'until grep -qi "^win .*{rx}" /proc/sysload || [ $(( {US} - s )) -gt 60000000 ]; do :; done'
def end_app(name): return f'taskctl end $(grep "^app .* {name}$" /proc/sysload | cut -d" " -f2 | head -1); sleep 3'
cmds = [
    'startx', 'sleep 12',
    f'{APP} | sed "s/^/sm /"',
    f'echo "wins0 $({NWIN})"',
    'echo SHOT-closed', 'sleep 4',
    r"guikeys '\x14'", 'sleep 3', 'echo SHOT-open', 'sleep 4',
    f'echo "wins1 $({NWIN})"',
    r"guikeys '\e'", 'sleep 3', 'echo SHOT-esc', 'sleep 4',
] + [c for _ in range(3) for c in (     # (three times each: the numbers vary)
    f"s={US}; guikeys '\\x14'; guikeys 'notepad\\n'; {until_win('notepad')}; echo \"np-us $(( {US} - s ))\"",
    'sleep 2', end_app('notepad'),
    f"s={US}; guikeys '\\x14'; guikeys 'task\\n'; {until_win('task manager')}; echo \"tm-us $(( {US} - s ))\"",
    'sleep 2', end_app('taskmgr'))] + [
    'deskctl pin app:Notepad; deskctl menu | grep -c "^pinned app:Notepad$" | sed "s/^/pin /"',
    'deskctl unpin app:Notepad; deskctl menu | grep -c "^pinned app:Notepad$" | sed "s/^/unpin /"',
    'sleep 15', 'grep "^task .* startmenu$" /proc/sysload | sed "s/^/idle /"',
    f'id0=$({APP} | cut -d" " -f2); p0=$({APP} | cut -d" " -f3); taskctl end $id0; sleep 8; p1=$({APP} | cut -d" " -f3); echo "restart $p0 $p1"',
    'cp /apps/startmenu/app-x86_64 /home/banana/smcopy; chmod 755 /home/banana/smcopy; /home/banana/smcopy; echo "copy-rc $?"',
    'f=/tmp/$(printf "\\303\\251%.0s" $(seq 40)); echo x > $f; notepad $f & sleep 6; echo "title $(grep -a "^win .*$(printf "\\303\\251\\303")" /proc/sysload | tail -c 3 | od -An -tx1)"',
]
qemu = ['-accel', 'tcg,thread=multi', '-smp', a.smp, '-m', '2G', '-vga', 'std', '-cdrom', a.iso, '-boot', 'd',
        '-monitor', f'unix:{sock},server,nowait']

# the screens: QEMU's screendump when the log says SHOT-name
shots = {}
def watcher(proc):
    seen = set()
    while proc.poll() is None:
        time.sleep(0.3)
        try: text = log.read_text(errors='replace')
        except OSError: continue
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

args = [sys.executable, 'tools/serialtest.py', '--log', str(log), '--boot-timeout', '900', '--timeout', '300']
for c in cmds: args += ['--cmd', c]
proc = subprocess.Popen(args + ['--'] + qemu, cwd=root, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
t = threading.Thread(target=watcher, args=(proc,), daemon=True); t.start()
proc.wait(); t.join(2)
text = re.sub(r'\x1b\[[0-9;?]*[A-Za-z]', '', log.read_text(errors='replace')).replace('\r', '')

def ppm(f):
    d = f.read_bytes()
    parts = d.split(b'\n', 3)
    w, h = map(int, parts[1].split())
    return w, h, parts[3]
def px(img, x, y):
    w, h, b = img; i = (y * w + x) * 3
    return b[i], b[i + 1], b[i + 2]
def differ(i1, i2, x0, y0, x1, y1):
    n = d = 0
    for y in range(y0, y1, 2):
        for x in range(x0, x1, 2):
            n += 1; d += px(i1, x, y) != px(i2, x, y)
    return d / max(n, 1)

def has(rx): return re.search(rx, text) is not None
def us(k):                                  # the slowest of the runs
    v = [int(x) for x in re.findall(k + r'-us (\d+)\n', text)]
    return max(v) if len(v) == 3 else 1e12
w0 = re.search(r'wins0 (\d+)', text); w1 = re.search(r'wins1 (\d+)', text)
rs = re.search(r'restart (\d+) (\d+)', text)
idle = re.search(r'idle task \d+ \w+ \d+ -?\d+ (\d+) \d+ startmenu', text)    # (its CPU %)
shown = hidden = False
frac_open = frac_esc = None
if all(k in shots and shots[k].exists() for k in ('closed', 'open', 'esc')):
    c, o, e = ppm(shots['closed']), ppm(shots['open']), ppm(shots['esc'])
    W, H = c[0], c[1]
    # the menu: 434 wide, at most 500 high, over the taskbar (28): its middle
    frac_open = differ(c, o, 8, H - 28 - 480, 420, H - 40)
    frac_esc = differ(c, e, 8, H - 28 - 480, 420, H - 40)
    shown, hidden = frac_open > 0.5, frac_esc < 0.02
checks = [
    ('running with the desktop, in ring 3', has(r'sm app \d+ \d+ \d+ \d+ startmenu')),
    ('not a window on the taskbar', bool(w0 and w1) and w0.group(1) == w1.group(1)),
    ('Ctrl+T shows it (the screen)', shown),
    ('typing "notepad", Enter: Notepad', us('np') < 30e6),
    ('typing "task", Enter: the Task Manager', us('tm') < 30e6),
    ('Esc hides it (the screen as before)', shown and hidden),
    ('hidden: under 3% of a core', bool(idle) and int(idle.group(1)) < 3),
    ('deskctl pin / unpin / menu', has(r'\npin 1\n') and has(r'\nunpin 0\n')),
    # (the task numbers come round again: the end is in the log, then it is there again)
    ('ended: started again', has(r'app startmenu exited \(137\)') and bool(rs)),
    ('a copy elsewhere: no Start menu window', has(r'copy-rc 1\n')),
    ('a long title is cut between two letters', has(r'\ntitle +c3 a9 0a')),
]
bad = 0
for name, ok in checks:
    bad += not ok
    print(('PASS ' if ok else 'FAIL ') + name)
for k in ('np', 'tm'):
    print(f'  {k}-us ' + ' '.join(re.findall(k + r'-us (\d+)\n', text)))
for rx in [r'sm app .*', r'idle task .*', r'\nrestart \d.*']:
    mm = re.search(rx, text)
    if mm: print('  ' + mm.group(0).strip())
print(f'  screen changed when opened: {frac_open}, after Esc: {frac_esc}')
print(f'log: {log}')
sys.exit(1 if bad else 0)

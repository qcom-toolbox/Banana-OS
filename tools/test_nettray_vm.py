#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The taskbar's network panel in ring 3 (apps/nettray, a popup window), in
QEMU with two network cards:
  - it is running once the desktop is up, in ring 3, as the desktop's
    user; it is not a window on the taskbar; /proc/nettray lists both
    cards;
  - `deskctl action network` (what a click on the tray's icon does) shows
    it (the screen, by QEMU's screendump: the panel above the tray), Esc
    hides it (the screen as before);
  - its keys: Tab, Enter on "Use this one" puts the second card in use;
    "Network settings..." opens Settings;
  - ended, the desktop starts it again; a copy of its program elsewhere
    gets no popup window;
  - numbers: Tab + Enter to the other card in use; to Settings' window; its
    memory and CPU, hidden and open."""
import argparse, os, re, socket, subprocess, sys, threading, time
from pathlib import Path

root = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser(description=__doc__)
ap.add_argument('--iso', default='Banana_OS.iso')
ap.add_argument('--smp', default='2')
a = ap.parse_args()
out = root / 'build/logs/nettray'
out.mkdir(parents=True, exist_ok=True)
stem = Path(a.iso).stem
log = out / (stem + '-serial.log')
sock = out / 'qmon.sock'
if sock.exists(): sock.unlink()
if log.exists(): log.unlink()

US = '${EPOCHREALTIME/./}'
APP = 'grep "^app .* nettray$" /proc/sysload'
NWIN = 'grep -c "^win " /proc/sysload'
ACTIVE = 'grep "^nd " /proc/nettray | awk "\\$3==1{print \\$NF}" | head -1'
def until(cond): return f'until {cond} || [ $(( {US} - s )) -gt 60000000 ]; do :; done'
cmds = [
    'startx', 'sleep 12',
    f'{APP} | sed "s/^/nt /"',
    'grep "^nd " /proc/nettray | sed "s/^/card /"',
    f'echo "wins0 $({NWIN})"',
    'echo SHOT-closed', 'sleep 4',
    'deskctl action network', 'sleep 3', 'echo SHOT-open', 'sleep 4',
    f'echo "wins1 $({NWIN})"',
    'sleep 6', 'grep "^task .* nettray$" /proc/sysload | sed "s/^/shown /"',
    r"guikeys '\e'", 'sleep 3', 'echo SHOT-esc', 'sleep 4',
    # Tab to "Use this one" (the second card's), Enter
    f'echo "before $({ACTIVE})"',
    'deskctl action network', 'sleep 3',
    f"a0=$({ACTIVE}); s={US}; guikeys '\\t\\n'; {until(f'[ \"$({ACTIVE})\" != \"$a0\" ]')}; echo \"use-us $(( {US} - s ))\"",
    f'echo "after $({ACTIVE})"',
    # "Network settings..." (the third button, after the first card's "Use this one"
    # and Wi-Fi networks): Settings (the panel is still
    # open after "Use this one": Esc first, or the action would close it)
    r"guikeys '\e'", 'sleep 2', 'deskctl action network', 'sleep 3',
    f"s={US}; guikeys '\\t\\t\\t\\n'; {until('grep -qi \"^win .*settings\" /proc/sysload')}; echo \"set-us $(( {US} - s ))\"",
    'sleep 2', 'taskctl end $(grep "^app .* settings$" /proc/sysload | cut -d" " -f2 | head -1); sleep 3',
    'sleep 15', 'grep "^task .* nettray$" /proc/sysload | sed "s/^/idle /"',
    f'id0=$({APP} | cut -d" " -f2); taskctl end $id0; sleep 8; echo "again $({APP} | wc -l)"',
    'cp /apps/nettray/app-x86_64 /home/banana/ntcopy; chmod 755 /home/banana/ntcopy; /home/banana/ntcopy; echo "copy-rc $?"',
]
qemu = ['-accel', 'tcg,thread=multi', '-smp', a.smp, '-m', '2G', '-vga', 'std', '-cdrom', a.iso, '-boot', 'd',
        '-nic', 'user,model=e1000', '-nic', 'user,model=rtl8139',
        '-monitor', f'unix:{sock},server,nowait']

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
def us(k):
    m = re.search(k + r'-us (\d+)\n', text)
    return int(m.group(1)) if m else 10**12
w0 = re.search(r'wins0 (\d+)', text); w1 = re.search(r'wins1 (\d+)', text)
b = re.search(r'\nbefore (\S+)', text); af = re.search(r'\nafter (\S+)', text)
idle = re.search(r'idle task \d+ \w+ \d+ -?\d+ (\d+) \d+ nettray', text)
shown_cpu = re.search(r'shown task \d+ \w+ \d+ -?\d+ (\d+) \d+ nettray', text)
frac_open = frac_esc = None
shown = hidden = False
if all(k in shots and shots[k].exists() for k in ('closed', 'open', 'esc')):
    c, o, e = ppm(shots['closed']), ppm(shots['open']), ppm(shots['esc'])
    W, H = c[0], c[1]
    # the panel: 360 wide, its right edge near the tray's, above the taskbar
    frac_open = differ(c, o, W - 430, H - 300, W - 120, H - 60)
    frac_esc = differ(c, e, W - 430, H - 300, W - 120, H - 60)
    shown, hidden = frac_open > 0.5, frac_esc < 0.02
checks = [
    ('running with the desktop, in ring 3', has(r'nt app \d+ \d+ \d+ \d+ nettray')),
    ('/proc/nettray: both cards', len(re.findall(r'\ncard nd ', text)) == 2),
    ('not a window on the taskbar', bool(w0 and w1) and w0.group(1) == w1.group(1)),
    ('deskctl action network shows it (the screen)', shown),
    ('Esc hides it (the screen as before)', shown and hidden),
    ('Tab, Enter: "Use this one" puts the other card in use', bool(b and af) and b.group(1) != af.group(1) and us('use') < 60e6),
    ('"Network settings...": Settings', us('set') < 60e6),
    ('hidden: under 3% of a core', bool(idle) and int(idle.group(1)) < 3),
    ('ended: started again', has(r'app nettray exited \(137\)') and has(r'\nagain 1\n')),
    ('a copy elsewhere: no popup window', has(r'copy-rc 1\n')),
]
bad = 0
for name, ok in checks:
    bad += not ok
    print(('PASS ' if ok else 'FAIL ') + name)
for rx in [r'nt app .*', r'card .*', r'use-us \d+', r'set-us \d+', r'shown task .*', r'idle task .*', r'\nbefore .*', r'\nafter .*']:
    for mm in re.finditer(rx, text):
        print('  ' + mm.group(0).strip())
print(f'  screen changed when opened: {frac_open}, after Esc: {frac_esc}')
print(f'log: {log}')
sys.exit(1 if bad else 0)

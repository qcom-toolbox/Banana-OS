#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The clock's calendar (apps/calpanel) and the emoji panel
(apps/emojipick) in ring 3, popup windows, in QEMU:
  - both are running once the desktop is up, in ring 3, as the desktop's
    user; neither is a window on the taskbar;
  - `deskctl action calendar` (what a click on the clock does) shows the
    calendar (the screen, by QEMU's screendump), the Right arrow moves the
    day picked (the screen changes), Esc hides it (the screen as before);
  - `deskctl action emoji` (what Win+. does) shows the emoji panel; typing
    "banana" and Enter types the emoji into Notepad (saved: its UTF-8 in
    the file) and keeps it in the user's ~/.config/emoji-recent; Esc with a
    search typed clears it and the panel stays, a second Esc hides it;
  - `emojipick --search` finds by name (the self-test's check before);
  - ended, the desktop starts each again; a copy of either program
    elsewhere gets no popup window;
  - numbers: their memory and CPU, hidden and open."""
import argparse, os, re, socket, subprocess, sys, threading, time
from pathlib import Path

root = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser(description=__doc__)
ap.add_argument('--iso', default='Banana_OS.iso')
ap.add_argument('--smp', default='2')
a = ap.parse_args()
out = root / 'build/logs/popups'
out.mkdir(parents=True, exist_ok=True)
stem = Path(a.iso).stem
log = out / (stem + '-serial.log')
sock = out / 'qmon.sock'
if sock.exists(): sock.unlink()
if log.exists(): log.unlink()

def app(n): return f'grep "^app .* {n}$" /proc/sysload'
def task(n, tag): return f'grep "^task .* {n}$" /proc/sysload | sed "s/^/{tag} /"'
NWIN = 'grep -c "^win " /proc/sysload'
NP = 'grep "^win .*Notepad" /proc/sysload'
EP = '/apps/emojipick/app-x86_64'
def restart(n): return (f'id0=$({app(n)} | cut -d" " -f2); taskctl end $id0; sleep 8; '
                        f'echo "again-{n} $({app(n)} | wc -l)"')
def copy(n): return (f'cp /apps/{n}/app-x86_64 /home/banana/{n}copy; chmod 755 /home/banana/{n}copy; '
                     f'/home/banana/{n}copy; echo "copy-{n} $?"')
cmds = [
    'startx', 'sleep 12',
    f'{app("calpanel")} | sed "s/^/cal /"', f'{app("emojipick")} | sed "s/^/emo /"',
    f'echo "wins0 $({NWIN})"',
    'echo SHOT-closed', 'sleep 4',
    # the calendar
    'deskctl action calendar', 'sleep 3', 'echo SHOT-cal', 'sleep 4',
    f'echo "wins1 $({NWIN})"',
    r"guikeys '\e[C'", 'sleep 2', 'echo SHOT-calkey', 'sleep 4',
    'sleep 4', task('calpanel', 'calshown'),
    r"guikeys '\e'", 'sleep 3', 'echo SHOT-calesc', 'sleep 4',
    # the emoji panel, into Notepad
    "printf 'x\\n' > ~/em.txt",
    f'notepad ~/em.txt; until {NP} -q; do :; done; sleep 3', 'echo SHOT-np', 'sleep 4',
    'deskctl action emoji', 'sleep 3', 'echo SHOT-emo', 'sleep 4',
    task('emojipick', 'emoshown'),
    "guikeys 'banana'", 'sleep 2', 'echo SHOT-emosearch', 'sleep 4',
    r"guikeys '\n'", 'sleep 3', r"guikeys '\x13'", 'sleep 3',
    'od -An -tx1 ~/em.txt | tr -d "\\n" | sed "s/^/saved /"; echo',
    'od -An -tx1 ~/.config/emoji-recent | tr -d "\\n" | sed "s/^/recent /"; echo',
    'echo SHOT-emodone', 'sleep 4',
    # Esc: the search first, then the panel
    'deskctl action emoji', 'sleep 3', "guikeys 'cat'", 'sleep 2', r"guikeys '\e'", 'sleep 2',
    'echo SHOT-esc1', 'sleep 4', r"guikeys '\e'", 'sleep 3', 'echo SHOT-esc2', 'sleep 4',
    # the search, by name
    # (the built-in program; not on the PATH)
    # (the emoji's bytes, as od shows them: the serial line's log is not plain UTF-8)
    f'{EP} --search banana | od -An -tx1 | tr -d "\\n" | sed "s/^/s-banana /"; echo',
    f'{EP} --search heart | sed "s/^/s-heart /"',
    f'{EP} --search thumbs up | sed "s/^/s-thumbs /"', f'{EP} --search qqqq | sed "s/^/s-none /"',
    'taskctl end $(grep "^app .* notepad$" /proc/sysload | cut -d" " -f2 | head -1); sleep 3',
    'sleep 15', task('calpanel', 'calidle'), task('emojipick', 'emoidle'),
    restart('calpanel'), restart('emojipick'),
    copy('calpanel'), copy('emojipick'),
]
qemu = ['-accel', 'tcg,thread=multi', '-smp', a.smp, '-m', '2G', '-vga', 'std', '-cdrom', a.iso, '-boot', 'd',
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
text = re.sub(r'\x1b\[[0-9;?]*[A-Za-z]', '', log.read_text(encoding='utf-8', errors='replace')).replace('\r', '')

def ppm(f):
    d = f.read_bytes()
    parts = d.split(b'\n', 3)
    w, h = map(int, parts[1].split())
    return w, h, parts[3]
def px(img, x, y):
    w, h, b = img; i = (y * w + x) * 3
    return b[i], b[i + 1], b[i + 2]
def differ(n1, n2, box):
    if not all(k in shots and shots[k].exists() for k in (n1, n2)): return None
    i1, i2 = ppm(shots[n1]), ppm(shots[n2])
    W, H = i1[0], i1[1]
    x0, y0, x1, y1 = box(W, H)
    n = d = 0
    for y in range(y0, y1, 2):
        for x in range(x0, x1, 2):
            n += 1; d += px(i1, x, y) != px(i2, x, y)
    return d / max(n, 1)
# the calendar: 276 x 318, its right edge 4 in from the screen's, 6 above the
# taskbar (28); the emoji panel: 336 x 342, 12 in, 10 above
CAL = lambda W, H: (W - 270, H - 28 - 6 - 310, W - 10, H - 28 - 12)
EMO = lambda W, H: (W - 340, H - 28 - 10 - 336, W - 18, H - 28 - 16)
cal_open, cal_key, cal_esc = differ('closed', 'cal', CAL), differ('cal', 'calkey', CAL), differ('closed', 'calesc', CAL)
emo_open, emo_search = differ('closed', 'emo', EMO), differ('emo', 'emosearch', EMO)
# (Notepad is open from here on: compared with the screen with it)
emo_done = differ('np', 'emodone', EMO)
esc1, esc2 = differ('emodone', 'esc1', EMO), differ('emodone', 'esc2', EMO)

def has(rx): return re.search(rx, text) is not None
def cpu(tag, n):
    m = re.search(tag + r' task \d+ \w+ \d+ -?\d+ (\d+) \d+ ' + n, text)
    return int(m.group(1)) if m else None
def num(rx):
    m = re.search(rx, text)
    return int(m.group(1)) if m else -1
w0 = re.search(r'wins0 (\d+)', text); w1 = re.search(r'wins1 (\d+)', text)
BANANA = 'f0 9f 8d 8c'
checks = [
    ('both running with the desktop, in ring 3', has(r'\ncal app \d+ \d+ \d+ \d+ calpanel') and has(r'\nemo app \d+ \d+ \d+ \d+ emojipick')),
    ('neither is a window on the taskbar', bool(w0 and w1) and w0.group(1) == w1.group(1)),
    ('deskctl action calendar shows it (the screen)', cal_open is not None and cal_open > 0.5),
    ('the Right arrow moves the day (the screen changes)', cal_key is not None and 0.001 < cal_key < 0.3),
    ('Esc hides the calendar (the screen as before)', cal_esc is not None and cal_esc < 0.02),
    ('deskctl action emoji shows the emoji panel (the screen)', emo_open is not None and emo_open > 0.5),
    ('typing searches (the screen changes)', emo_search is not None and emo_search > 0.01),
    ('Enter types the emoji into Notepad (saved)', has(r'\nsaved +' + BANANA)),
    ("it is kept in the user's ~/.config/emoji-recent", has(r'\nrecent +' + BANANA)),
    ('picked: the panel hides', emo_done is not None and emo_done < 0.05),
    ('Esc clears the search, the panel stays; Esc again hides it', esc1 is not None and esc1 > 0.5 and esc2 is not None and esc2 < 0.02),
    ('emojipick --search finds by name', has(r'\ns-banana +31 20 ' + BANANA + ' 0a') and
        num(r'\ns-heart (\d+)') >= 10 and has(r'\ns-thumbs 1 ') and has(r'\ns-none 0 -')),
    ('hidden: under 3% of a core each', all(c is not None and c < 3 for c in (cpu('calidle', 'calpanel'), cpu('emoidle', 'emojipick')))),
    ('ended: each started again', has(r'app calpanel exited \(137\)') and has(r'\nagain-calpanel 1\n') and
        has(r'app emojipick exited \(137\)') and has(r'\nagain-emojipick 1\n')),
    ('a copy elsewhere: no popup window', has(r'copy-calpanel 1\n') and has(r'copy-emojipick 1\n')),
]
bad = 0
for name, ok in checks:
    bad += not ok
    print(('PASS ' if ok else 'FAIL ') + name)
for rx in [r'\ncal app .*', r'\nemo app .*', r'\ncalshown .*', r'\nemoshown .*', r'\ncalidle .*', r'\nemoidle .*',
           r'\nsaved .*', r'\nrecent .*', r'\ns-\w+ .*']:
    for mm in re.finditer(rx, text):
        print('  ' + mm.group(0).strip())
print(f'  screens: calendar {cal_open} key {cal_key} esc {cal_esc}; emoji {emo_open} search {emo_search} '
      f'done {emo_done} esc1 {esc1} esc2 {esc2}')
print(f'log: {log}')
sys.exit(1 if bad else 0)

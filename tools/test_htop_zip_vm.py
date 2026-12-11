#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""htop (top) and Info-ZIP's zip and unzip in ring 3 (ports/htop,
ports/infozip), in QEMU:
  - /bin/top, /bin/htop, /bin/zip, /bin/unzip are the ports' (no longer
    the kernel's kcmd);
  - htop draws its meters and the process list from /proc: both cores,
    the memory, the load average, its own line with its user;
  - zip -r of a folder (200 text files, a 2 MB random file, a name with
    accents), unzip -l lists it, unzip -t tests it, unzip -d gives back
    the same files (diff -r), -9 packs the text small;
  - unzip refuses a name that climbs out of the folder (../);
  - ps shows each process's own user (www-data for Apache's);
  - numbers: the time zip -r and unzip of that folder take (run with --iso
    of an older build for the kernel's own commands)."""
import argparse, re, subprocess, sys
from pathlib import Path

root = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser(description=__doc__)
ap.add_argument('--iso', default='Banana_OS.iso')
ap.add_argument('--smp', default='2')
a = ap.parse_args()
out = root / 'build/logs/htopzip'
out.mkdir(parents=True, exist_ok=True)

US = '${EPOCHREALTIME/./}'
# a ZIP whose one entry is ../evil.txt ("x"), stored: made here, typed in as octal escapes
import io, zipfile
buf = io.BytesIO()
with zipfile.ZipFile(buf, 'w', zipfile.ZIP_STORED) as z:
    z.writestr('../evil.txt', 'x')
evil = ''.join('\\%03o' % b for b in buf.getvalue())

cmds = [
    'ls -l /bin/top /bin/htop /bin/zip /bin/unzip | sed "s/^/bin /"',
    'cd /home/banana && rm -rf t o && mkdir -p t/d && for i in $(seq 200); do seq $i 3000 > t/d/f$i.txt; done; '
    'head -c 2000000 /dev/urandom > t/rand.bin; echo accent > "t/héllo wörld.txt"; du -sk t | sed "s/^/du /"',
    f's={US}; zip -r -q t.zip t; echo "zip-rc $? zip-us $(( {US} - s ))"; ls -l t.zip | sed "s/^/size /"',
    'unzip -l t.zip | tail -1 | sed "s/^/list /"; unzip -l t.zip | grep -c "llo w" | sed "s/^/accent /"',
    'unzip -t t.zip | tail -1 | sed "s/^/test /"',
    f'mkdir o; s={US}; unzip -q t.zip -d o; echo "unzip-rc $? unzip-us $(( {US} - s ))"; diff -r t o/t && echo "same yes"',
    'zip -q -9 -r t9.zip t/d; ls -l t9.zip | sed "s/^/size9 /"; du -sk t/d | sed "s/^/dud /"; '
    'zip -q -r t6.zip t/d; ls -l t6.zip | sed "s/^/size6 /"',
    f'mkdir -p ev && cd ev && printf "{evil}" > e.zip && unzip -o e.zip; echo "evil-rc $?"; ls /home/banana/evil.txt 2>&1 | sed "s/^/evilfile /"; cd /home/banana',
    # (htop's screen, as a terminal shows it: its output to a file, sent here in base64, played back by vt_screen)
    'TERM=xterm timeout 5 htop > h.txt 2>&1; echo "htop-rc $?"; base64 -w 76 h.txt | sed "s/^/hb /"; echo "hb-end"',
    'htop --version | head -1 | sed "s/^/hver /"; zip -v | sed -n 2p | sed "s/^/zver /"; unzip -v | head -1 | sed "s/^/uver /"',
    'doas httpd start > /dev/null; ps -eo user,comm | sort -u | sed "s/^/ps /"; '
    'for p in $(pgrep httpd); do grep -h "^Name\\|^PPid\\|^Uid" /proc/$p/status | tr "\\n\\t" "  "; echo; done | sed "s/^/hs /"; '
    'doas httpd stop > /dev/null',
    'ps aux | head -1 | sed "s/^/psh /"',
]
qemu = ['-accel', 'tcg,thread=multi', '-smp', a.smp, '-m', '2G', '-vga', 'std', '-cdrom', a.iso, '-boot', 'd']
log = out / (Path(a.iso).stem + "-serial.log")
args = [sys.executable, 'tools/serialtest.py', '--log', str(log), '--boot-timeout', '900', '--timeout', '600']
for c in cmds: args += ['--cmd', c]
subprocess.run(args + ['--'] + qemu, cwd=root, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
text = re.sub(r'\x1b\[[0-9;?]*[A-Za-z]', '', log.read_text(errors='replace')).replace('\r', '')

def vt_screen(data, rows=24, cols=80):
    """the screen a terminal (xterm) shows after data: what ncurses sends -
    cursor moves, erasing, scrolling, repeats; colours and modes ignored"""
    import base64
    scr = [[' '] * cols for _ in range(rows)]
    y = x = 0
    top, bot = 0, rows - 1
    last = ' '
    def scroll(n, t, b):
        for _ in range(n):
            del scr[t]
            scr.insert(b, [' '] * cols)
    def put(ch):
        nonlocal x, y, last
        if x >= cols:
            x = 0
            if y == bot: scroll(1, top, bot)
            else: y = min(y + 1, rows - 1)
        scr[y][x] = ch
        last = ch
        x += 1
    s = data.decode('utf-8', 'replace')
    i = 0
    while i < len(s):
        c = s[i]
        if c == '\x1b' and i + 1 < len(s):
            n = s[i + 1]
            if n == '[':
                m = re.match(r'\[([?>]?)([0-9;]*)([ -/]*)([@-~])', s[i + 1:])
                if not m: i += 1; continue
                i += 1 + m.end()
                priv, ps, fin = m.group(1), [int(v) if v else 0 for v in m.group(2).split(';')], m.group(4)
                if priv: continue
                p0 = ps[0] if ps else 0
                one = p0 or 1
                if fin == 'H' or fin == 'f':
                    y = min(max((ps[0] or 1) - 1, 0), rows - 1); x = min(max(((ps[1] if len(ps) > 1 else 1) or 1) - 1, 0), cols - 1)
                elif fin == 'A': y = max(y - one, 0)
                elif fin == 'B': y = min(y + one, rows - 1)
                elif fin == 'C': x = min(x + one, cols - 1)
                elif fin == 'D': x = max(x - one, 0)
                elif fin == 'G' or fin == '`': x = min(one - 1, cols - 1)
                elif fin == 'd': y = min(one - 1, rows - 1)
                elif fin == 'K':
                    rng = range(x, cols) if p0 == 0 else range(0, x + 1) if p0 == 1 else range(cols)
                    for k in rng: scr[y][k] = ' '
                elif fin == 'J':
                    if p0 == 0:
                        for k in range(x, cols): scr[y][k] = ' '
                        for r in range(y + 1, rows): scr[r] = [' '] * cols
                    elif p0 == 1:
                        for r in range(0, y): scr[r] = [' '] * cols
                        for k in range(0, x + 1): scr[y][k] = ' '
                    else:
                        scr = [[' '] * cols for _ in range(rows)]
                elif fin == 'X':
                    for k in range(x, min(x + one, cols)): scr[y][k] = ' '
                elif fin == 'b':
                    for _ in range(one): put(last)
                elif fin == '@':
                    for _ in range(one): scr[y].insert(x, ' '); scr[y].pop()
                elif fin == 'P':
                    for _ in range(one): del scr[y][x]; scr[y].append(' ')
                elif fin == 'L':
                    for _ in range(one): scr.insert(y, [' '] * cols); del scr[bot + 1]
                elif fin == 'M':
                    for _ in range(one): del scr[y]; scr.insert(bot, [' '] * cols)
                elif fin == 'S': scroll(one, top, bot)
                elif fin == 'r':
                    top = (ps[0] or 1) - 1
                    bot = ((ps[1] if len(ps) > 1 else rows) or rows) - 1
                    y = x = 0
                continue
            if n in '()*+': i += 3; continue           # (a character set)
            if n == 'M':                                # up, scrolling down at the top
                if y == top: scr.insert(top, [' '] * cols); del scr[bot + 1]
                else: y = max(y - 1, 0)
            elif n == 'D':
                if y == bot: scroll(1, top, bot)
                else: y += 1
            elif n == 'E': x = 0; y = min(y + 1, rows - 1)
            elif n == ']':                              # a title: to BEL or ST
                j = s.find('\x07', i)
                i = (j + 1) if j >= 0 else len(s)
                continue
            i += 2
            continue
        if c == '\r': x = 0
        elif c == '\n':
            if y == bot: scroll(1, top, bot)
            else: y = min(y + 1, rows - 1)
        elif c == '\b': x = max(x - 1, 0)
        elif c == '\t': x = min((x // 8 + 1) * 8, cols - 1)
        elif c >= ' ': put(c)
        i += 1
    return [''.join(r).rstrip() for r in scr]

b64 = ''.join(m.group(1) for m in re.finditer(r'(?m)^hb ([A-Za-z0-9+/=]+)$', text))
try:
    import base64
    raw = base64.b64decode(b64) if b64 else b''
    raw = raw.split(b'\x1b[?1049l')[0]           # (the screen as it was, before htop's exit)
    screen = vt_screen(raw) if raw else []
except Exception as e:
    screen = [f'(htop output not decoded: {e})']
shot = '\n'.join(screen)
(out / (Path(a.iso).stem + '-htop.txt')).write_text(shot + '\n')
def on_screen(rx): return re.search(rx, shot) is not None

def has(rx): return re.search(rx, text) is not None
def num(rx):
    m = re.search(rx, text)
    return int(m.group(1)) if m else None

size, size9, dud = num(r'size \S+ \S+ \S+ \S+ (\d+)'), num(r'size9 \S+ \S+ \S+ \S+ (\d+)'), num(r'dud (\d+)')
checks = [
    ('top, htop, zip, unzip are the ports\'', has(r'bin .*/bin/top -> /apps/htop/') and has(r'bin .*/bin/htop -> /apps/htop/')
        and has(r'bin .*/bin/zip -> /apps/infozip/zip') and has(r'bin .*/bin/unzip -> /apps/infozip/')),
    ('zip -r', has(r'zip-rc 0 ')),
    ('unzip -l: 202 files, the accented name', has(r'list\s+\d+\s+20[2-5] files') and has(r'accent 1\n')),
    ('unzip -t', has(r'test No errors detected in compressed data of t\.zip\.')),
    ('unzip -d: the same files', has(r'unzip-rc 0 ') and has(r'same yes\n')),
    ('zip -9 packs text', bool(size9 and dud) and size9 < dud * 1024 / 2),
    ('unzip refuses ../', not has(r'evilfile /home/banana/evil\.txt\n')),
    ('htop: meters and processes', on_screen(r'Load average: \d+\.\d\d') and on_screen(r'Mem\[') and on_screen(r'Tasks: [1-9]\d*')
        and on_screen(r'PID USER') and on_screen(r'(?m)^\s*0\[') and on_screen(r'(?m)^\s*1\[')),
    ('htop: its own line, its user', on_screen(r'(?m)^\s*\d+ banana .*htop\s*$') and on_screen(r'(?m)^\s*\d+ banana .*-?bash')),
    ('versions', has(r'hver htop 3\.5\.3') and has(r'zver This is Zip 3\.0') and has(r'uver UnZip 6\.00')),
    ('ps: users', has(r'\nps www-data\s+httpd') and has(r'\nps banana\s+-bash')),
]
bad = 0
for name, ok in checks:
    bad += not ok
    print(('PASS ' if ok else 'FAIL ') + name)
for rx in [r'zip-rc \S+ zip-us \d+', r'unzip-rc \S+ unzip-us \d+', r'size .*', r'size9 .*', r'size6 .*',r'du .*', r'dud .*',
           r'list .*', r'test .*', r'evil-rc .*', r'evilfile .*', r'htop-rc .*', r'h[uvz]er .*', r'[uz]ver .*', r'psh .*', r'\nps .*', r'hs .*']:
    for mm in re.finditer(rx, text):
        print('  ' + mm.group(0).strip())
print('  htop\'s screen:')
for line in screen: print('  | ' + line)
print(f'log: {log}')
sys.exit(1 if bad else 0)

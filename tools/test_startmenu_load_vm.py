#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The Start menu after heavy apps (issue 56), in QEMU (4 cores, the VMware
SVGA adapter QEMU emulates, user networking):
  - Ctrl+T, "notepad", Enter to Notepad's window, three times on a fresh
    desktop;
  - the browser on a large page (1,000 styled rows, 50,000 script objects)
    and Files, Photos, Code, Settings, Terminal and Music opened from the
    Start menu, then all of them ended;
  - the same three times again: no slower than twice the first (+0.5 s),
    and the apps gone (only the desktop's own: Start menu, tray, calendar,
    emoji panel).
The numbers are printed to compare builds (--iso). QEMU's clock reads are
cheap: the slowness of issue 56 most likely came from them under VMware on a Hyper-V
host (docs/SMP.md, "timer_ms from the tick")."""
import argparse, functools, http.server, re, subprocess, sys, threading
from pathlib import Path

root = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser(description=__doc__)
ap.add_argument('--iso', default='Banana_OS.iso')
ap.add_argument('--smp', default='4')
a = ap.parse_args()
out = root / 'build/logs/startmenu-load'
serve = out / 'www'
serve.mkdir(parents=True, exist_ok=True)
(serve / 'p.html').write_text(
    '<html><head><title>Heavy</title><script>let a=[];for(let i=0;i<50000;i++)a.push({i,s:"x"+i});</script></head><body>'
    + ''.join(f'<div style="padding:4px;border:1px solid #{i%9}{i%7}{i%5}">row {i} <b>bold</b> <i>it</i></div>' for i in range(1000))
    + '</body></html>')


class Quiet(http.server.SimpleHTTPRequestHandler):
    def log_message(self, *args): pass


httpd = http.server.ThreadingHTTPServer(('127.0.0.1', 0), functools.partial(Quiet, directory=str(serve)))
threading.Thread(target=httpd.serve_forever, daemon=True).start()
url = f'http://10.0.2.2:{httpd.server_address[1]}/p.html'
US = '${EPOCHREALTIME/./}'
APPS = ('files', 'photos', 'code', 'settings', 'terminal', 'music')


def until_win(rx, t=90):
    return f'until grep -qi "^win .*{rx}" /proc/sysload || [ $(( {US} - s )) -gt {t}000000 ]; do sleep 0.1; done'


def end_app(name):
    return f'taskctl end $(grep "^app .* {name}$" /proc/sysload | cut -d" " -f2 | head -1); sleep 3'


def menu(tag):
    return [c for _ in range(3) for c in (
        f"s={US}; guikeys '\\x14'; guikeys 'notepad\\n'; {until_win('notepad')}; echo \"{tag}-us $(( {US} - s ))\"",
        'sleep 2', end_app('notepad'))]


cmds = ['startx', 'sleep 25'] + menu('before') + [
    f's={US}; browser {url}; ' + until_win('Heavy', 300) + f'; echo "browser-us $(( {US} - s ))"', 'sleep 20',
] + [f"guikeys '\\x14'; guikeys '{n}\\n'; sleep 12" for n in APPS] + [
    'sleep 10', 'echo "open $(grep -c "^win " /proc/sysload)"',
    # (the browser: Ladybird where the image has it)
    'for n in files photos code settings terminal amethyst browser ladybird; do '
    'for i in $(grep "^app .* $n$" /proc/sysload | cut -d" " -f2 | head -1); do taskctl end $i; sleep 3; done; done',
    'sleep 20', 'grep "^app " /proc/sysload | sed "s/^/left /"'] + menu('after')
log = out / (Path(a.iso).stem + '-serial.log')
args = [sys.executable, 'tools/serialtest.py', '--log', str(log), '--boot-timeout', '900', '--timeout', '300']
for c in cmds:
    args += ['--cmd', c]
qemu = ['-accel', 'tcg,thread=multi', '-cpu', 'Nehalem', '-smp', a.smp, '-m', '3G', '-vga', 'vmware',
        '-nic', 'user,model=e1000', '-cdrom', a.iso, '-boot', 'd']
subprocess.run(args + ['--'] + qemu, cwd=root, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
httpd.shutdown()
text = re.sub(r'\x1b\[[0-9;?]*[A-Za-z]', '', log.read_text(errors='replace')).replace('\r', '')
before = [int(x) for x in re.findall(r'\nbefore-us (\d+)', text)]
after = [int(x) for x in re.findall(r'\nafter-us (\d+)', text)]
opened = re.search(r'\nopen (\d+)', text)
left = re.findall(r'\nleft app \d+ \d+ \d+ \d+ (\S+)', text)
extra = [n for n in left if n not in ('init', 'dhcpc', 'repod', 'fetchd', 'webhost', 'desktop', 'startmenu', 'nettray', 'calpanel', 'emojipick', '-bash', 'bash', 'grep', 'sed')]
checks = [
    ('fresh desktop: Start menu to Notepad, three times', len(before) == 3 and max(before) < 30e6),
    ('the browser and six apps opened (7 windows)', bool(opened) and int(opened.group(1)) >= 7),
    ('all of them ended: only the desktop\'s own apps left', bool(left) and not extra),
    ('after them: three times again', len(after) == 3 and max(after) < 30e6),
    ('after them: no slower than twice the first (+0.5 s)',
     len(before) == 3 and len(after) == 3 and sum(after) / 3 < 2 * sum(before) / 3 + 500000),
]
bad = 0
for name, ok in checks:
    bad += not ok
    print(('PASS ' if ok else 'FAIL ') + name)
print('  before (us): ' + ' '.join(map(str, before)))
print('  after (us):  ' + ' '.join(map(str, after)))
if extra: print('  left: ' + ' '.join(extra))
print(f'log: {log}')
sys.exit(1 if bad else 0)

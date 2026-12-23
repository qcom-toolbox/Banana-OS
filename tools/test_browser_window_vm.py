#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The Browser's window in ring 3 (apps/browser), in QEMU:
  - `browser FILE` opens its window (an app, in ring 3) at a page; the
    window's title follows the page's <title> (/proc/sysload's win line);
  - `browser OTHER` while it is open: the same window, a new tab;
  - keys (guikeys): Ctrl+L, an address, Enter go there; Backspace back;
  - scripts run (a title made by JavaScript);
  - an http(s) download is the window's (apps/browser: http_save on its
    own thread, from this machine's httpd): the whole file, as the user,
    in its list; no kernel download task; about:downloads is its page;
  - a file that is no page (binary) is downloaded to ~/Downloads, as the
    user (its owner); a file the user may not read is not shown;
  - Ctrl+W closes the tabs, the last one the window;
  - an SDK app's web view (the webview example; Banana Code's is the same
    web/webview.c) still opens;
  - numbers: the time from `browser` to its window, its memory, its CPU
    while open."""
import argparse, re, subprocess, sys
from pathlib import Path

root = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser(description=__doc__)
ap.add_argument('--iso', default='Banana_OS.iso')
ap.add_argument('--smp', default='2')
a = ap.parse_args()
out = root / 'build/logs/browserwin'
out.mkdir(parents=True, exist_ok=True)

US = '${EPOCHREALTIME/./}'
D = '/home/banana/bt'
T = 'grep "^win .* - Banana Browser$" /proc/sysload | sed "s/^win [0-9]* [0-9]* [0-9]* /title /"'
A = 'grep -c "^app .* browser$" /proc/sysload'


def until(title):
    """waits (60 s at most) for the window's title; says how long it took"""
    return (f's={US}; until grep -q "^win .* {title} - Banana Browser$" /proc/sysload || [ $(( {US} - s )) -gt 60000000 ]; '
            f'do sleep 0.3; done; echo "title-us $(( {US} - s ))"')


def page(name, title, body=''):
    return f"printf '%s' '<html><head><title>{title}</title></head><body><h1>{title}</h1>{body}</body></html>' > {D}/{name}"


cmds = [
    'startx', 'sleep 6',
    f'mkdir -p {D}',
    page('a.html', 'Page A'), page('b.html', 'Page B'), page('c.html', 'Page C'),
    page('js.html', 'waiting', '<script>document.title = "JS " + (2 + 3)</script>'),
    f"printf 'BIN\\000\\001\\002data' > {D}/x.bin",
    'doas sh -c "printf secret > /root/only-root.html; chmod 600 /root/only-root.html"',
    f's={US}; browser file://{D}/a.html; until grep -q "^win .* Banana Browser$" /proc/sysload || [ $(( {US} - s )) -gt 90000000 ]; do :; done; echo "bw-start-us $(( {US} - s ))"',
    'sleep 4', T, 'grep "^app .* browser$" /proc/sysload',
    'sleep 15', 'grep "^task .* browser$" /proc/sysload | sed "s/^/idle /"',
    f'browser file://{D}/b.html', 'sleep 4', f'echo "apps $({A})"', T,
    r"guikeys '\x0c'", 'sleep 1', f"guikeys 'file://{D}/c.html'", 'sleep 1', r"guikeys '\n'", 'sleep 4', T,
    r"guikeys '\b'", 'sleep 4', f'{T} | sed "s/^/back /"',
    f'browser file://{D}/js.html', 'sleep 6', T,
    f'browser file://{D}/x.bin', 'sleep 5', f'ls -ln /home/banana/Downloads/x.bin | cut -d" " -f3 | sed "s/^/dl-uid /"',
    f'cmp -s {D}/x.bin /home/banana/Downloads/x.bin && echo dl-same',
    'browser file:///root/only-root.html', until('Problem loading page'), f'{T} | sed "s/^/root /"',
    'id -u | sed "s/^/me /"',
    # an http download: the window's own (http_save on its thread), from this
    # machine's web server; no kernel download tasks
    'doas sh -c "mkdir -p /var/www; yes 0123456789abcdef | head -c 6000000 > /var/www/big.bin"', 'doas httpd start 8080 | tail -1',
    f's={US}; browser http://127.0.0.1:8080/big.bin; until cmp -s /var/www/big.bin /home/banana/Downloads/big.bin || [ $(( {US} - s )) -gt 180000000 ]; do sleep 1; done; echo "hd-us $(( {US} - s ))"',
    'cmp -s /var/www/big.bin /home/banana/Downloads/big.bin && echo hd-same',
    'ls -ln /home/banana/Downloads/big.bin | cut -d" " -f3 | sed "s/^/hd-uid /"',
    'sleep 2', 'grep -c "big.bin" /home/banana/.config/downloads | sed "s/^/hd-list /"',
    'grep -c "^task .* download$" /proc/sysload | sed "s/^/ktasks /"',
    'browser about:downloads', until('Downloads'), f'{T} | sed "s/^/dlpage /"',
] + [r"guikeys '\x17'", 'sleep 2'] * 9 + ['sleep 2', f'echo "after-close $({A})"',
    # an SDK app's web view (web/webview.c, as Banana Code's): still there
    'doas apt install -y webview 2>&1 | tail -2 | sed "s/^/wv-inst /"',
    'pkg run webview < /dev/null > /dev/null 2>&1 &', 'sleep 10', 'grep "^win .* Web view" /proc/sysload | sed "s/^/wv /"',
    'grep -c "^app .* webview$" /proc/sysload | sed "s/^/wv-apps /"']
qemu = ['-accel', 'tcg,thread=multi', '-smp', a.smp, '-m', '2G', '-vga', 'std',
        '-cdrom', a.iso, '-boot', 'd']
log = out / 'serial.log'
args = [sys.executable, 'tools/serialtest.py', '--log', str(log), '--boot-timeout', '900', '--timeout', '300']
for c in cmds: args += ['--cmd', c]
subprocess.run(args + ['--'] + qemu, cwd=root, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
text = re.sub(r'\x1b\[[0-9;?]*[A-Za-z]', '', log.read_text(errors='replace')).replace('\r', '')

def has(rx): return re.search(rx, text) is not None
checks = [
    ('its window, at the page', has(r'\ntitle Page A - Banana Browser\n')),
    ('an app in ring 3', has(r'app \d+ \d+ \d+ \d+ browser')),
    ('`browser B` while open: the same window, a new tab', has(r'apps 1\n') and has(r'\ntitle Page B - Banana Browser\n')),
    ('keys: Ctrl+L, an address, Enter', has(r'\ntitle Page C - Banana Browser\n')),
    ('keys: Backspace goes back', has(r'back title Page B - Banana Browser\n')),
    ('scripts run', has(r'\ntitle JS 5 - Banana Browser\n')),
    ('a binary file: downloaded, as the user', has(r'dl-uid 1000\n') and 'dl-same' in text),
    ('a file the user may not read: not shown', has(r'root title Problem loading page - Banana Browser\n')),
    ('an http download: the window\'s, whole, as the user', 'hd-same' in text and has(r'hd-uid 1000\n')),
    ('the download list (~/.config/downloads) has it', has(r'hd-list 1\n')),
    ('no kernel download tasks', has(r'ktasks 0\n')),
    ('about:downloads: the window\'s page', has(r'dlpage title Downloads - Banana Browser\n')),
    ('Ctrl+W closes the tabs and the window', 'after-close 0' in text),
    ('an SDK app\'s web view still opens (webview example)', has(r'\nwv win \d+ \d+ \d+ Web view') and has(r'wv-apps 1\n')),
]
bad = 0
for name, ok in checks:
    bad += not ok
    print(('PASS ' if ok else 'FAIL ') + name)
for rx in [r'bw-start-us \d+', r'hd-us \d+', r'title-us \d+', r'app \d+ \d+ \d+ \d+ browser', r'idle task .*', r'me \d+']:
    mm = re.search(rx, text)
    if mm: print('  ' + mm.group(0))
print(f'log: {log}')
sys.exit(1 if bad else 0)

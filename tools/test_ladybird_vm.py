#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""test_ladybird_vm.py - Ladybird (ports/ladybird) in Banana OS, in QEMU, every
process of it in ring 3 - the image's app (/apps/ladybird, a link to the
image's /system), or with --ladybird a build of it fetched into the VM:

 - `ladybird --headless=text`: the network process fetches a page over HTTP,
   the render process lays it out and runs its JavaScript; the page's text
   comes back (with the script's result in it);
 - `ladybird --headless=screenshot`: the page painted, as a PNG (its colors
   checked);
 - the window (`browser URL` on the desktop: the system's browser is
   Ladybird on this machine): the page in a Banana OS window;
   Ctrl+L, an address typed and Enter go to a second page; Page Down scrolls
   it (the screen, by QEMU's screendump, checked at each step);
 - about:history in the window: the browser process answers the page, which
   lists the two pages visited (it no longer stays at "Loading history...");
 - a second `ladybird URL` hands its address to the browser that runs: a tab
   there, exit code 0, no second set of processes. What a browser that was
   killed left behind (its number, its socket) does not keep the next from
   starting, nor does a Ladybird.pid that names another program by now, which
   goes on;
 - numbers: the time to the page's text; the time from the command to the
   window showing the page's title, against the kernel's browser (the same
   page, the same machine); the memory the browser takes.

    tools/test_ladybird_vm.py --iso Banana_OS.iso      (made with LADYBIRD_DIR)
    tools/test_ladybird_vm.py --iso Banana_OS.iso --ladybird ports/ladybird/build/ladybird

Ladybird needs an x86-64-v2 processor (SSE4.2): QEMU runs as a Nehalem.
"""
import argparse, base64, functools, http.server, io, re, shutil, socket, socketserver, subprocess, sys, threading, time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
PROGRAMS = ['ladybird', 'ladybird-render', 'ladybird-net', 'ladybird-image', 'ladybird-gpu', 'ladybird-hub',
            'ladybird-probe', 'ladybird-audio', 'ladybird-media', 'ladybird-video']

PAGE1 = '''<!DOCTYPE html>
<html><head><title>Banana test</title>
<style>
body { font-family: sans-serif; background: #fff8d0; margin: 20px; }
h1 { color: #8a6d00; }
.box { width: 200px; height: 80px; background: linear-gradient(90deg, #f5c400, #e07000); border-radius: 12px; }
</style></head>
<body>
<h1>Hello from Ladybird on Banana OS</h1>
<p>This page was laid out and painted by the Ladybird render process in ring 3.</p>
<div class="box"></div>
<p id="js">JavaScript did not run.</p>
<script>document.getElementById("js").textContent = "JavaScript ran: 6 * 7 = " + (6 * 7);</script>
</body></html>
'''
PAGE2 = '''<!DOCTYPE html>
<html><head><title>Second page</title>
<style>
body { font-family: sans-serif; margin: 24px; background: #eef6ff; }
.tall { height: 1400px; background: linear-gradient(#eef6ff, #3a7bd5); }
</style></head>
<body>
<h1>Typed into the address bar</h1>
<p id="w">?</p>
<script>document.getElementById("w").textContent = "Width from JavaScript: " + window.innerWidth + " px";</script>
<div class="tall"></div>
</body></html>
'''

# AltGr: a character a layout types with AltGr (@ on the French keyboard) goes into the page's text field
PAGE3 = '''<!DOCTYPE html>
<html><head><title>AltGr test</title></head>
<body style="font-family: sans-serif; margin: 24px">
<input id="i" style="font-size: 24px; width: 300px">
<script>
const i = document.getElementById("i");
i.focus();
i.addEventListener("input", () => { document.title = "typed:" + i.value; });
</script>
</body></html>
'''
# a video with sound (tools/tests/media/red-440.webm: 3 s, red, a 440 Hz tone): it plays when a key is pressed
# (a page plays sound after the user did something)
PAGE4 = '''<!DOCTYPE html>
<html><head><title>Media test</title></head>
<body style="margin: 0; background: #ffffff">
<video id="v" src="red-440.webm" width="320" height="240" style="display: block"></video>
<script>
const v = document.getElementById("v");
v.addEventListener("error", () => { document.title = "media error " + (v.error ? v.error.code : "?"); });
v.addEventListener("timeupdate", () => { if (v.currentTime >= 1) document.title = "played " + v.videoWidth + "x" + v.videoHeight; });
document.addEventListener("keydown", () => { v.play().catch(e => { document.title = "play refused " + e.name; }); });
</script>
</body></html>
'''

GET = '''cd /tmp
curl -s -o list.txt http://10.0.2.2:$1/list.txt
while read p; do mkdir -p $(dirname $p); curl -s -o $p http://10.0.2.2:$1/$p; done < list.txt
chmod +x lb/bin/*
echo fetched $(wc -l < list.txt) files
'''


class Quiet(http.server.SimpleHTTPRequestHandler):
    def log_message(self, *a):
        pass


class Server(socketserver.ThreadingMixIn, socketserver.TCPServer):
    daemon_threads = True


def stage(build, out):
    """bin/ (stripped) and share/Lagom (without pdf.js) of the build, and the pages"""
    if out.exists():
        shutil.rmtree(out)
    (out / 'lb/bin').mkdir(parents=True)
    for p in PROGRAMS:
        subprocess.run(['strip', '-o', str(out / 'lb/bin' / p), str(build / 'bin' / p)], check=True)
    shutil.copytree(build / 'share/Lagom', out / 'lb/share/Lagom', ignore=shutil.ignore_patterns('pdfjs'))
    (out / 'page1.html').write_text(PAGE1)
    (out / 'page2.html').write_text(PAGE2)
    (out / 'get.sh').write_text(GET)
    files = sorted(str(f.relative_to(out)) for f in (out / 'lb').rglob('*') if f.is_file())
    (out / 'list.txt').write_text('\n'.join(files + ['page1.html', 'page2.html']) + '\n')
    return sum(f.stat().st_size for f in (out / 'lb/bin').iterdir())


def pixel(image, x, y):
    return image.getpixel((x, y))[:3]


def near(a, b, slack=6):
    return all(abs(p - q) <= slack for p, q in zip(a, b))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--iso', default=str(ROOT / 'Banana_OS.iso'))
    ap.add_argument('--ladybird', help='a build (bin/, share/) to fetch into the VM instead of the image\'s')
    ap.add_argument('--out', default=str(ROOT / 'build/logs/ladybird'))
    a = ap.parse_args()
    from PIL import Image

    out = Path(a.out)
    out.mkdir(parents=True, exist_ok=True)
    serve = out / 'serve'
    if a.ladybird:
        program_bytes = stage(Path(a.ladybird), serve)
    else:
        if serve.exists():
            shutil.rmtree(serve)
        serve.mkdir()
        program_bytes = None
    (serve / 'page1.html').write_text(PAGE1)
    (serve / 'page2.html').write_text(PAGE2)
    (serve / 'file.bin').write_bytes(bytes(range(256)) * 11718 + bytes(192))
    (serve / 'page3.html').write_text(PAGE3)
    (serve / 'page4.html').write_text(PAGE4)
    (serve / 'private.html').write_text('<!DOCTYPE html><title>Private page</title><body style="background:#e0ffe0"><h1>Private</h1>')
    shutil.copy(ROOT / 'tools/tests/media/red-440.webm', serve / 'red-440.webm')
    log = out / 'serial.log'
    sock = out / 'qmon.sock'
    for f in (log, sock):
        if f.exists():
            f.unlink()

    httpd = Server(('127.0.0.1', 0), functools.partial(Quiet, directory=str(serve)))
    port = httpd.server_address[1]
    threading.Thread(target=httpd.serve_forever, daemon=True).start()
    url = f'http://10.0.2.2:{port}'
    lb = ('/tmp/lb/bin/ladybird' if a.ladybird else '/apps/ladybird/bin/ladybird')
    US = '${EPOCHREALTIME/./}'
    fetch = [f'curl -s -o /tmp/get.sh {url}/get.sh', f'bash /tmp/get.sh {port}'] if a.ladybird else [
        'echo "ladybird-is $(readlink /apps/ladybird)"', 'echo "ladybird-command $(command -v ladybird)"', 'pkg list | grep -ci ladybird | sed "s/^/pkg-listed /"',
        'echo "image-bytes $(cat /apps/ladybird/bin/* | wc -c)"']
    # (`browser` - the shell's command - starts the app and returns; the build's ladybird runs in the background)
    launch = (f's={US}; browser {url}/page1.html; ' if not a.ladybird else
              f's={US}; ({lb} {url}/page1.html > /tmp/lb.log 2>&1; echo "window-rc $?" >> /tmp/lb.log) & ')
    # page TITLE: waits (4 minutes at most) for a window with it; us: since $s
    def until(name):
        return (f'{name}() {{ until grep -q "^win .* $1 - Ladybird$" /proc/sysload || [ $(( {US} - s )) -gt 240000000 ]; '
                f'do sleep 0.5; done; us=$(( {US} - s )); }}; ')

    cmds = fetch + [
        'echo "mem0 $(free -m | sed -n 2p)"',
        # headless: text, then the page painted
        f'TIMEFORMAT="text-time %R"; time ({lb} --headless=text {url}/page1.html > /tmp/text.txt 2>/tmp/text.err; '
        'echo "text-rc $?"); sed "s/^/text: /" /tmp/text.txt; tail -n 15 /tmp/text.err | sed "s/^/texterr: /"',
        # (again: the files are in the cache now)
        f'TIMEFORMAT="text-time2 %R"; time {lb} --headless=text {url}/page1.html > /dev/null 2>&1',
        f'{lb} --headless=screenshot --screenshot-delay=40 --screenshot-path=/tmp/shot.png {url}/page1.html > /dev/null 2>&1; '
        'echo "shot-rc $?"',
        'echo B64BEGIN; base64 /tmp/shot.png; echo B64END',
        # the window
        'startx', 'sleep 15',
        # the kernel's browser on the same page, for the numbers
        f's={US}; browser --classic {url}/page1.html; until grep -q "^win .* Banana test - Banana Browser$" /proc/sysload '
        f'|| [ $(( {US} - s )) -gt 120000000 ]; do sleep 0.1; done; echo "kernel-us $(( {US} - s ))"',
        'sleep 3', r"guikeys '\x17'", 'sleep 5',
        launch +
        f'until grep -q "^win .* Banana test - Ladybird$" /proc/sysload || [ $(( {US} - s )) -gt 300000000 ]; '
        f'do sleep 0.5; done; echo "ladybird-us $(( {US} - s ))"',
        'sleep 20', 'echo "mem1 $(free -m | sed -n 2p)"', 'echo "procs $(ps -e | grep -c ladybird)"',
        'echo SHOT-page1', 'sleep 3',
        r"guikeys '\x0c'", 'sleep 3', f"guikeys '{url}/page2.html'", 'sleep 2', 'echo SHOT-typed', 'sleep 3',
        r"guikeys '\n'", 'sleep 80', 'echo SHOT-page2', 'sleep 3',
        r"guikeys '\e[6~'", 'sleep 30', 'echo SHOT-scrolled', 'sleep 3',
        # the address edited in its middle (issue 58): End, five Left (before ".html"), Backspace takes the 2, a 1
        # typed there: page1 again
        r"guikeys '\x0c'", 'sleep 3', r"guikeys '\e[F\e[D\e[D\e[D\e[D\e[D'", 'sleep 1', r"guikeys '\x08'", 'sleep 1', "guikeys 1", 'sleep 2',
        'echo SHOT-edited', 'sleep 3', r"guikeys '\n'",
        f's={US}; until grep -q "^win .* Banana test - Ladybird$" /proc/sysload || [ $(( {US} - s )) -gt 120000000 ]; '
        f'do sleep 0.5; done; echo "edit-us $(( {US} - s ))"', 'sleep 10',
        # Ladybird's own history page, answered by the browser process (ports/ladybird/ui/WebUIPages.cpp)
        r"guikeys '\x0c'", 'sleep 3', "guikeys 'about:history'", 'sleep 2', r"guikeys '\n'",
        f's={US}; until grep -q "^win .* History - Ladybird$" /proc/sysload || [ $(( {US} - s )) -gt 120000000 ]; '
        f'do sleep 0.5; done; echo "history-us $(( {US} - s ))"',
        'sleep 25', 'echo SHOT-history', 'sleep 3',
        # tabs: Ctrl+Shift+T (Ctrl+T is the desktop's Start menu) opens one, the address typed there; Ctrl+W closes it
        'echo KEY-ctrl-shift-t', 'sleep 8', f"guikeys '{url}/page1.html'", 'sleep 2', r"guikeys '\n'",
        f's={US}; until grep -q "^win .* Banana test - Ladybird$" /proc/sysload || [ $(( {US} - s )) -gt 180000000 ]; do sleep 0.5; done; echo "newtab-us $(( {US} - s ))"',
        'sleep 10', 'echo SHOT-twotabs', 'sleep 3', 'echo "procs2 $(ps -e | grep -c ladybird-render)"',
        r"guikeys '\x17'",
        f's={US}; until grep -q "^win .* History - Ladybird$" /proc/sysload || [ $(( {US} - s )) -gt 60000000 ]; do sleep 0.5; done; echo "closetab-us $(( {US} - s ))"',
        'sleep 5', 'echo SHOT-onetab', 'sleep 3',
        # AltGr: the French layout's AltGr+0 is @, typed into the page's field
        r"guikeys '\x0c'", 'sleep 3', f"guikeys '{url}/page3.html'", 'sleep 2', r"guikeys '\n'",
        f's={US}; until grep -q "^win .* AltGr test - Ladybird$" /proc/sysload || [ $(( {US} - s )) -gt 120000000 ]; do sleep 0.5; done; echo "altgr-page-us $(( {US} - s ))"',
        # (QEMU's name for the right Alt key, AltGr, is alt_r); then AltGr+E: the euro sign, three UTF-8 bytes
        'sleep 10', 'keyboardctl FR', 'sleep 2', 'echo KEY-alt_r-0',
        f's={US}; until grep -q "^win .* typed:@ - Ladybird$" /proc/sysload || [ $(( {US} - s )) -gt 60000000 ]; do sleep 0.5; done; echo "altgr-us $(( {US} - s ))"',
        'echo KEY-alt_r-e',
        f's={US}; until grep -q "^win .* typed:@..* - Ladybird$" /proc/sysload || [ $(( {US} - s )) -gt 60000000 ]; do sleep 0.5; done; '
        'grep "^win .* typed:" /proc/sysload | sed "s/^/altgr-title: /"',
        'keyboardctl US', 'sleep 2',
        # the clipboard is the system's: text from `clip` pasted into the page's field (Ctrl+V), the field's text
        # copied (Ctrl+A, Ctrl+C) and the address (Ctrl+L, Ctrl+C) read back with `clip -p`
        "clip 'pasted'", r"guikeys '\x16'",
        f's={US}; until grep -q "^win .* typed:@.*pasted - Ladybird$" /proc/sysload || [ $(( {US} - s )) -gt 60000000 ]; do sleep 0.5; done; echo "paste-us $(( {US} - s ))"',
        r"guikeys '\x01'", 'sleep 1', r"guikeys '\x03'", 'sleep 2', 'echo "clip-page $(clip -p)"',
        r"guikeys '\x0c'", 'sleep 2', r"guikeys '\x03'", 'sleep 2', 'echo "clip-address $(clip -p)"', r"guikeys '\e'", 'sleep 1', r"guikeys '\e'", 'sleep 1',
        # a download: a file the page cannot show goes to ~/Downloads, and about:downloads lists it
        r"guikeys '\x0c'", 'sleep 3', f"guikeys '{url}/file.bin'", 'sleep 2', r"guikeys '\n'",
        f's={US}; until [ "$(stat -c %s /home/banana/Downloads/file.bin 2>/dev/null)" = 3000000 ] || [ $(( {US} - s )) -gt 120000000 ]; do sleep 0.5; done; '
        'echo "download-us $(( ${EPOCHREALTIME/./} - s )) $(ls -la /home/banana/Downloads/ | tail -n +2 | tr -s " " | cut -d" " -f5,9 | tr "\\n" " ")"',
        r"guikeys '\x0c'", 'sleep 3', "guikeys 'about:downloads'", 'sleep 2', r"guikeys '\n'", 'sleep 20', 'echo SHOT-downloads', 'sleep 3',
        # video and sound: the page plays its video when a key is pressed
        r"guikeys '\x0c'", 'sleep 3', f"guikeys '{url}/page4.html'", 'sleep 2', r"guikeys '\n'",
        f's={US}; until grep -q "^win .* Media test - Ladybird$" /proc/sysload || [ $(( {US} - s )) -gt 120000000 ]; do sleep 0.5; done; echo "media-page-us $(( {US} - s ))"',
        'sleep 15', "guikeys ' '",
        f's={US}; until grep -q "^win .* \\(played\\|media error\\|play refused\\)" /proc/sysload || [ $(( {US} - s )) -gt 180000000 ]; '
        f'do sleep 0.5; done; echo "media-us $(( {US} - s ))"; grep "^win .* Ladybird$" /proc/sysload | sed "s/^/media-title: /"',
        # which of its processes gave up their rights (confine(): docs/SECURITY.md)
        'echo "confined $(for p in /proc/[0-9]*; do read -r n < $p/comm 2>/dev/null || continue; case $n in ladybird-*) '
        'echo $n=$(sed -n "s/^Confined:[^0-9]*//p" $p/status);; esac; done | sort -u | tr "\\n" " ")"',
        'echo SHOT-video', 'sleep 3', 'echo "media-procs $(ps -e | grep -c "ladybird-\\(audio\\|media\\|video\\)")"',
        'cat /tmp/lb.log',
        # a second start: a tab in the browser that runs. (lbs: the browser processes, without their helpers)
        'RUN=$(ls -d /tmp/ladybird-$(id -u)/Ladybird/Profiles/* | head -n 1); '
        'lbs() { for p in /proc/[0-9]*; do read -r n < $p/comm 2>/dev/null && [ "$n" = ladybird ] && echo ${p#/proc/}; done; }',
        'state() { echo "$(lbs | wc -l) browsers $(grep -c "^win .* - Ladybird$" /proc/sysload) windows, its number $([ "$(cat $RUN/Ladybird.pid)" = "$(lbs)" ] && echo right || echo wrong)"; }',
        until('page') + f's={US}; timeout 200 {lb} {url}/page2.html; echo "second-rc $?"; '
        'page "Second page"; echo "second-us $us, $(state)"',
        # killed, and started again at once
        f'kill -9 $(lbs); s={US}; ({lb} {url}/page1.html > /tmp/lb2.log 2>&1 &) ; page "Banana test"; echo "killed-us $us, $(state)"',
        # killed, and its number another program's
        'kill -9 $(lbs); sleep 3; sleep 5000 & O=$!; echo -n $O > $RUN/Ladybird.pid; ls -l $RUN; '
        f's={US}; ({lb} {url}/page2.html >> /tmp/lb2.log 2>&1 &) ; page "Second page"; echo "reused-us $us, $(state)"; '
        'kill -0 $O && echo "reused: it goes on"; kill $O',
        f's={US}; timeout 200 {lb} {url}/page1.html; echo "third-rc $?"; page "Banana test"; echo "third-us $us, $(state)"',
        # a private window: one of its own, its visits not in the history
        f's={US}; timeout 200 {lb} --new-window --private {url}/private.html; echo "private-rc $?"; '
        f'until grep -q "^win .* Private page - Ladybird (private)$" /proc/sysload || [ $(( {US} - s )) -gt 240000000 ]; do sleep 0.5; done; '
        f'echo "private-us $(( {US} - s )) $(lbs | wc -l) browsers"',
        'sleep 5', 'echo SHOT-private', 'sleep 3',
        # ended by a signal, as Ctrl+C in a terminal does: with its windows open
        'c0=$(dmesg | grep -c "app crashed"); kill -INT $(lbs); n=0; until [ -z "$(lbs)" ] || [ $n = 120 ]; do sleep 0.5; n=$((n + 1)); done; '
        'sleep 2; echo "signal-left $(lbs | wc -l) listed $(ps -e | grep -c "[l]adybird") crashes $(( $(dmesg | grep -c "app crashed") - c0 ))"',
        'H=$(find /home /root /tmp -name "History.db*" 2>/dev/null); echo "history files: "$H; '
        'echo "history-private $(cat $H | grep -ac private.html) of $(cat $H | grep -ac page2.html)"',
        'sed "s/^/lb2: /" /tmp/lb2.log',
    ]
    args = [sys.executable, str(ROOT / 'tools/serialtest.py'), '--log', str(log), '--boot-timeout', '900',
            '--timeout', '400']
    for c in cmds:
        args += ['--cmd', c]
    args += ['--', '-accel', 'tcg,thread=multi', '-cpu', 'Nehalem', '-smp', '2', '-m', '3G', '-vga', 'std',
             '-nic', 'user,model=e1000', '-audiodev', 'none,id=snd0', '-device', 'AC97,audiodev=snd0', '-cdrom', a.iso, '-boot', 'd', '-monitor', f'unix:{sock},server,nowait']
    console = open(out / 'commands.txt', 'w')
    proc = subprocess.Popen(args, cwd=ROOT, stdout=console, stderr=subprocess.STDOUT)

    shots = {}
    seen = set()
    while proc.poll() is None:
        time.sleep(0.3)
        try:
            text = log.read_text(errors='replace')
        except OSError:
            continue
        for m in re.finditer(r'\nKEY-([\w-]+)', text):
            name = 'key ' + m.group(1)
            if name in seen:
                continue
            seen.add(name)
            try:
                s = socket.socket(socket.AF_UNIX)
                s.connect(str(sock))
                s.sendall(f'sendkey {m.group(1)}\n'.encode())
                time.sleep(0.5)
                s.close()
            except Exception as e:
                print('sendkey', m.group(1), e)
        for m in re.finditer(r'\nSHOT-(\w+)', text):
            name = m.group(1)
            if name in seen:
                continue
            seen.add(name)
            ppm = out / (name + '.ppm')
            try:
                s = socket.socket(socket.AF_UNIX)
                s.connect(str(sock))
                s.sendall(f'screendump {ppm}\n'.encode())
                time.sleep(1.5)
                s.close()
                shots[name] = Image.open(ppm).convert('RGB')
                shots[name].save(out / (name + '.png'))
                ppm.unlink()
            except Exception as e:
                print('screendump', name, e)
    httpd.shutdown()
    console.close()
    hang = re.search(r'\n\s*(processors at .*)', (out / 'commands.txt').read_text(errors='replace'))
    if hang:
        print('the system stopped answering:', hang.group(1)[:400], flush=True)
    text = re.sub(r'\x1b\[[0-9;?]*[A-Za-z]', '', log.read_text(encoding='utf-8', errors='replace')).replace('\r', '')

    fails = []

    def check(what, ok):
        print(('PASS ' if ok else 'FAIL ') + what)
        if not ok:
            fails.append(what)

    def num(rx):
        m = re.search(rx, text)
        return int(m.group(1)) if m else None

    if not a.ladybird:
        check('Ladybird an app of the image (/apps/ladybird, in pkg list)', 'ladybird-is /system/apps/ladybird' in text
              and (num(r'pkg-listed (\d+)') or 0) >= 1
              and num(r'image-bytes (\d+)') is not None and num(r'image-bytes (\d+)') > 100_000_000)
        program_bytes = num(r'image-bytes (\d+)') or 0
        check('`ladybird` a command in /bin', re.search(r'\nladybird-command (/usr)?/bin/ladybird\n', text) is not None)
    check('headless text: the page\'s text, its script run', num(r'text-rc (\d+)') == 0
          and 'text: Hello from Ladybird on Banana OS' in text and 'text: JavaScript ran: 6 * 7 = 42' in text)

    shot = None
    m = re.search(r'\nB64BEGIN\n(.*?)\nB64END', text, re.S)
    if m:
        try:
            # (its lines only: the kernel's messages are on the same console)
            lines = re.findall(r'^[A-Za-z0-9+/]+=*$', m.group(1), re.M)
            shot = Image.open(io.BytesIO(base64.b64decode(''.join(lines)))).convert('RGB')
            shot.save(out / 'headless.png')
        except Exception as e:
            print('headless screenshot:', e)
    check('headless screenshot: background, gradient, heading',
          shot is not None and near(pixel(shot, 600, 400), (0xff, 0xf8, 0xd0))
          and near(pixel(shot, 30, 150), (0xf5, 0xc4, 0x00), 20) and near(pixel(shot, 210, 150), (0xe0, 0x70, 0x00), 20)
          and any(near(pixel(shot, x, 40), (0x8a, 0x6d, 0x00), 30) for x in range(20, 300)))

    # the window: client area from (4, 24) on QEMU's 800x600 screen, the toolbar 34 pixels, the page below it
    def page_color(name, x=400, y=300):
        image = shots.get(name)
        return pixel(image, x, y) if image else None

    check('window: the page in it', page_color('page1') is not None and near(page_color('page1'), (0xff, 0xf8, 0xd0)))
    typed = shots.get('typed')
    check('window: the address typed (Ctrl+L, then the text)', typed is not None and typed != shots.get('page1'))
    check('window: Enter went to the second page', page_color('page2', 600, 160) is not None
          and near(page_color('page2', 600, 160), (0xee, 0xf6, 0xff), 10))
    scrolled = page_color('scrolled', 400, 300)
    check('window: Page Down scrolled it', scrolled is not None and page_color('page2', 400, 300) is not None
          and sum(scrolled) < sum(page_color('page2', 400, 300)) - 30)
    # about:history: its entries (a time, the favicon, the title) start at the left, under the search box; the
    # "Loading history..." it showed while nothing answered it (and its empty state) are centered text
    history = shots.get('history')
    ink = sum(1 for x in range(20, 220) for y in range(140, 330) if sum(pixel(history, x, y)) < 3 * 170) if history else 0
    check(f'window: about:history lists the pages visited, not "Loading history..." ({ink} dark pixels at the left)',
          num(r'history-us (\d+)') is not None and num(r'history-us (\d+)') < 120000000 and ink > 60)
    # (comm has 15 characters; the hub and the probe keep the browser's rights: they read nothing a page sent.
    # ladybird-image is there only while there is a picture: its =0 would show when it is)
    confined = re.search(r'\nconfined (.*)', text)
    confined = confined.group(1).split() if confined else []
    check(f'each process that reads what a page sent is confined ({" ".join(confined)})',
          all(f'ladybird-{n}=1'[:17] in confined for n in ('render', 'net', 'gpu', 'audio', 'media', 'video'))
          and not any(c.endswith('=0') and not c.startswith(('ladybird-hub', 'ladybird-probe')) for c in confined))
    check('window: no script errors', 'Unhandled JavaScript exception' not in text)
    # tabs: the tab strip (the 28 pixels above the toolbar: from y 24 on the screen) has the two tabs' titles in it
    def strip_ink(name):
        image = shots.get(name)
        return sum(1 for x in range(8, 420) for y in range(32, 48) if sum(pixel(image, x, y)) < 3 * 150) if image else 0
    edit_us = num(r'edit-us (\d+)')
    check(f'address: edited in its middle (End, Left, Backspace, a 1): page1 again ({edit_us} us)',
          edit_us is not None and edit_us < 120000000)
    paste_us = num(r'paste-us (\d+)')
    check(f'clipboard: text from `clip` pasted into the page ({paste_us} us)', paste_us is not None and paste_us < 60000000)
    check('clipboard: the field copied (Ctrl+A, Ctrl+C) is the system clipboard', re.search(r'clip-page @.*pasted', text) is not None)
    check('clipboard: the address copied (Ctrl+L, Ctrl+C)', re.search(r'clip-address http://10\.0\.2\.2:\d+/page3\.html', text) is not None)
    dl = re.search(r'download-us (\d+) (.*)', text)
    check(f'download: file.bin in ~/Downloads ({dl.group(1) if dl else None} us: {dl.group(2).strip() if dl else ""})',
          dl is not None and int(dl.group(1)) < 120000000 and '3000000 file.bin' in dl.group(2))
    check(f'tabs: Ctrl+Shift+T opened a tab, the address typed went there ({num(r"newtab-us (\d+)")} us)',
          num(r'newtab-us (\d+)') is not None and num(r'newtab-us (\d+)') < 180000000 and (num(r'procs2 (\d+)') or 0) >= 2)
    check(f'tabs: two titles in the tab strip, then one ({strip_ink("twotabs")} vs {strip_ink("onetab")} dark pixels)',
          strip_ink('twotabs') > strip_ink('onetab') + 20 and strip_ink('onetab') > 20)
    check('tabs: Ctrl+W closed it, the first tab shown again', num(r'closetab-us (\d+)') is not None and num(r'closetab-us (\d+)') < 60000000)
    check('AltGr: @ (AltGr+0 on the French keyboard) typed into the page', num(r'altgr-us (\d+)') is not None
          and num(r'altgr-us (\d+)') < 60000000)
    euro = re.search(r'altgr-title: win \d+ \d+ \d+ typed:(.*) - Ladybird', text)
    # (the serial console sends each byte of the title as a Latin-1 character, in UTF-8: undone here)
    typed = euro.group(1) if euro else ''
    try:
        typed = typed.encode('latin-1').decode('utf-8')
    except UnicodeError:
        pass
    check(f'AltGr: the euro sign (AltGr+E, UTF-8 from the keyboard) one character in the page ({typed!r})',
          typed == '@\u20ac')
    titles = re.findall(r'media-title: win \d+ \d+ \d+ (.*) - Ladybird', text)
    video = shots.get('video')
    red = video is not None and any(near(pixel(video, x, y), (0xff, 0x00, 0x00), 40) for x in range(40, 300, 20) for y in range(120, 280, 20))
    check(f'media: the video played (its title: {titles[-1] if titles else "?"}), its picture red on the screen',
          bool(titles) and titles[-1].startswith('played 160x120') and red)

    # a second start, and what a browser that is gone left behind
    def handed(name, what):
        m = re.search(name + r'-us (\d+), (\d+) browsers (\d+) windows, its number (\w+)', text)
        ok = m is not None and int(m.group(1)) < 240000000 and m.groups()[1:] == ('1', '1', 'right')
        check(f'{what} ({m.group(0) if m else "?"})', ok and (name == 'killed' or name == 'reused' or num(name + r'-rc (\d+)') == 0))
    handed('second', 'second start: its page a tab of the browser that runs, exit code 0')
    handed('killed', 'started again after kill -9')
    handed('reused', 'started again, Ladybird.pid naming another program')
    check('... which was not touched', '\nreused: it goes on' in text)
    handed('third', 'second start after that')
    m = re.search(r'private-us (\d+) (\d+) browsers', text)
    check(f'private window: opened by the browser that runs, its title says so ({m.group(0) if m else "?"})',
          m is not None and int(m.group(1)) < 240000000 and m.group(2) == '1' and num(r'private-rc (\d+)') == 0)
    # (its tab strip is dark: the right end of it, on the screen from y 24)
    private = shots.get('private')
    dark = private is not None and any(near(pixel(private, x, 28), (0x4a, 0x3b, 0x6b), 12) for x in range(300, 800, 20))
    check('private window: its dark tab strip', dark)
    m = re.search(r'signal-left (\d+) listed (\d+) crashes (-?\d+)', text)
    check(f'ended by SIGINT with its windows open: gone, nothing crashed ({m.group(0) if m else "?"})', m is not None and m.groups() == ('0', '0', '0'))
    m = re.search(r'history-private (\d+) of (\d+)', text)
    check(f'private window: not in the history kept ({m.group(0) if m else "?"})', m is not None and m.group(1) == '0' and int(m.group(2)) > 0)
    check('... each time the profile\'s browser, not one on its own', '\nlb2: ladybird: ' not in text and '\nlb2: ' in text)

    mem0 = re.search(r'mem0 Mem:\s+\d+\s+(\d+)', text)
    mem1 = re.search(r'mem1 Mem:\s+\d+\s+(\d+)', text)
    seconds = re.search(r'text-time ([0-9.]+)', text)
    seconds2 = re.search(r'text-time2 ([0-9.]+)', text)
    kernel_us, ladybird_us = num(r'kernel-us (\d+)'), num(r'ladybird-us (\d+)')
    check('window: `browser` started Ladybird, titled with the page', ladybird_us is not None and ladybird_us < 300000000)
    print(f'numbers: to the window titled with the page: kernel browser '
          f'{kernel_us / 1e6 if kernel_us else "?"} s, Ladybird {ladybird_us / 1e6 if ladybird_us else "?"} s')
    print(f'numbers: programs {program_bytes / 1e6:.1f} MB stripped; page text in {seconds.group(1) if seconds else "?"} s, '
          f'again {seconds2.group(1) if seconds2 else "?"} s '
          f'(QEMU TCG); {num(r"procs (\d+)")} ladybird processes; memory used '
          f'{mem0.group(1) if mem0 else "?"} MB before, {mem1.group(1) if mem1 else "?"} MB with the window '
          f'(desktop included)')
    print(f'screens: {out}')
    for line in re.findall(r'\ntexterr: [^\n]*', text):   # (what the headless text run said on stderr)
        print(line.strip())
    if fails:
        sys.exit('FAILED: ' + ', '.join(fails))
    print('ladybird: all passed')


if __name__ == '__main__':
    main()

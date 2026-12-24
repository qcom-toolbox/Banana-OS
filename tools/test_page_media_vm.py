#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Sound and video of web pages in the system's own browser (browser
--classic), in QEMU: a page plays a video with a 440 Hz tone. Its decoder is
apps/webmedia, a process with hardly any system calls.
  - the page's script sees it play (its title);
  - the tone comes out of the sound card (QEMU records it), at its pitch
    (how much of it: without KVM the decoder is late, and what is past is
    not played);
  - the kernel has nothing to say of it (dmesg: "media: ...").
The page engine is the one of processors without SSE4.2: LibJS, the others',
has no <audio> and <video> yet (Ladybird, their usual browser, has its own)."""
import argparse, functools, http.server, re, statistics, struct, subprocess, sys, threading
from pathlib import Path

root = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser(description=__doc__)
ap.add_argument('--iso', default='Banana_OS.iso')
ap.add_argument('--cpu', default='qemu64', help='the QEMU processor (default: qemu64, without SSE4.2)')
ap.add_argument('--accel', default='tcg,thread=multi')
a = ap.parse_args()
out = root / 'build/logs/page_media'
out.mkdir(parents=True, exist_ok=True)

PAGE = '''<!DOCTYPE html>
<html><head><title>Media test</title></head><body>
<video id="v" src="red-440.webm" width="320" height="240"></video>
<script>
var v = document.getElementById("v"), done = 0;
v.addEventListener("error", function () { document.title = "media error"; done = 1; });
v.addEventListener("timeupdate", function () {
  if (!done && v.currentTime >= 1) { done = 1; document.title = "played " + Math.round(v.duration) + " s"; }
});
setTimeout(function () { v.play(); }, 1000);
</script></body></html>
'''


class Files(http.server.SimpleHTTPRequestHandler):
    def do_GET(self):
        if self.path != '/page.html': return super().do_GET()
        body = PAGE.encode()
        self.send_response(200)
        self.send_header('Content-Type', 'text/html')
        self.send_header('Content-Length', str(len(body)))
        self.end_headers()
        self.wfile.write(body)
    def log_message(self, *args): pass


def tone(path):
    """what was recorded: its pitch, its peak, how many ms of it"""
    b = path.read_bytes() if path.exists() else b''
    if len(b) < 48: return 0, 0, 0
    ch, rate = struct.unpack_from('<HI', b, 22)
    s = memoryview(b[44:44 + (len(b) - 44) // (2 * ch) * 2 * ch]).cast('h')[::ch]     # (the header has no length: QEMU was stopped)
    runs, start, last = [], None, 0
    for i, v in enumerate(s):
        if not v: continue
        if start is None: start = i
        elif i - last > rate // 200: runs.append((start, last)); start = i
        last = i
    if start is not None: runs.append((start, last))
    if not runs: return 0, 0, 0
    # the usual length of a wave (the median, to a part of a sample: the pieces are short on a busy machine,
    # and a jump between two makes a few waves too long or too short)
    waves = []
    for x, y in runs:
        ups = [i - s[i] / (s[i] - s[i - 1]) for i in range(x + 1, y) if s[i - 1] < 0 <= s[i]]
        waves += [q - p for p, q in zip(ups, ups[1:])]
    hz = rate / statistics.median(waves) if waves else 0
    return hz, max(abs(v) for x, y in runs for v in s[x:y + 1]), sum(y - x for x, y in runs) * 1000 // rate


srv = http.server.ThreadingHTTPServer(('127.0.0.1', 0), functools.partial(Files, directory=str(root / 'tools/tests/media')))
threading.Thread(target=srv.serve_forever, daemon=True).start()
US = '${EPOCHREALTIME/./}'
cmds = ['startx', 'sleep 6', f'browser --classic http://10.0.2.2:{srv.server_port}/page.html',
        f's={US}; until grep -q "^win .* \\(played\\|media error\\)" /proc/sysload || [ $(( {US} - s )) -gt 120000000 ]; do sleep 0.5; done; echo "media-us $(( {US} - s ))"',
        'grep "^win .* Banana Browser$" /proc/sysload | sed "s/^/title: /"', 'sleep 3', 'dmesg | grep "media:" | sed "s/^/said: /"', 'echo all-done']
log, wav = out / 'serial.log', out / 'sound.wav'
wav.unlink(missing_ok=True)
args = [sys.executable, 'tools/serialtest.py', '--log', str(log), '--boot-timeout', '900', '--timeout', '200']
for c in cmds: args += ['--cmd', c]
subprocess.run(args + ['--', '-accel', a.accel, '-cpu', a.cpu, '-smp', '2', '-m', '2G', '-vga', 'std', '-nic', 'user,model=e1000',
                       '-audiodev', f'wav,id=snd0,path={wav}', '-device', 'AC97,audiodev=snd0', '-cdrom', a.iso, '-boot', 'd'],
               cwd=root, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
text = re.sub(r'\x1b\[[0-9;?]*[A-Za-z]', '', log.read_text(errors='replace') if log.exists() else '').replace('\r', '')
title = (re.findall(r'\ntitle: win \d+ \d+ \d+ (.*)\n', text) or ['?'])[-1]
said = re.findall(r'\nsaid: (.*)\n', text)
hz, loud, ms = tone(wav)
bad = 0
for name, ok in [(f'the page played it (its title: {title})', title.startswith('played 3 s')),
                 (f'the sound card played the tone ({hz:.0f} Hz, peak {loud}, {ms} ms of its 3000)', 430 < hz < 450 and loud > 500),
                 (f'nothing in dmesg {said}', 'all-done' in text and not said)]:
    bad += not ok
    print(('PASS ' if ok else 'FAIL ') + name)
print(f'logs: {out}')
sys.exit(1 if bad else 0)

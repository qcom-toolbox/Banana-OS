#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The sound of several programs at once (drivers/audiomix.c), in QEMU, which
records what the sound card plays:
  - a program plays 440 Hz, then a second one 1000 Hz: both are heard, at the
    level each has alone;
  - the second is ended: its sound stops, the first one's goes on, without a
    gap in all that time;
  - `play -s` stops everything; a beep is heard after it."""
import argparse, functools, http.server, math, re, struct, subprocess, sys, threading, wave
from pathlib import Path

root = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser(description=__doc__)
ap.add_argument('--iso', default='Banana_OS.iso')
ap.add_argument('--accel', default='tcg,thread=multi')
ap.add_argument('--card', default='AC97', help='AC97 (the default) or intel-hda')
a = ap.parse_args()
out = root / 'build/logs/sound'
out.mkdir(parents=True, exist_ok=True)
LEVEL, TONES = 8000, (440, 1000, 2000)


def sound(name, hz, rate, channels):
    with wave.open(str(out / name), 'wb') as w:
        w.setparams((channels, 2, rate, 0, 'NONE', ''))
        w.writeframes(b''.join(struct.pack('<h', round(LEVEL * math.sin(2 * math.pi * hz * i / rate))) * channels for i in range(rate * 20)))


def heard(path, ms=50):
    """what was recorded, in pieces of ms: how loud each tone is"""
    b = path.read_bytes() if path.exists() else b''
    if len(b) < 48: return []
    ch, rate = struct.unpack_from('<HI', b, 22)
    s = memoryview(b[44:44 + (len(b) - 44) // (2 * ch) * 2 * ch]).cast('h')[::ch]     # (the header has no length: QEMU was stopped)
    n, res = rate * ms // 1000, []
    table = {hz: [(math.cos(2 * math.pi * hz * i / rate), math.sin(2 * math.pi * hz * i / rate)) for i in range(n)] for hz in TONES}
    for at in range(0, len(s) - n, n):
        p = s[at:at + n]
        if not any(p): res.append({}); continue
        res.append({hz: 2 / n * math.hypot(sum(v * c for v, (c, _) in zip(p, t)), sum(v * q for v, (_, q) in zip(p, t))) for hz, t in table.items()})
    return res


class Quiet(http.server.SimpleHTTPRequestHandler):
    def log_message(self, *args): pass


sound('one.wav', 440, 22050, 1)
sound('two.wav', 1000, 48000, 2)
srv = http.server.ThreadingHTTPServer(('127.0.0.1', 0), functools.partial(Quiet, directory=str(out)))
threading.Thread(target=srv.serve_forever, daemon=True).start()
url = f'http://10.0.2.2:{srv.server_port}'
cmds = [f'curl -sO {url}/one.wav; curl -sO {url}/two.wav; ls -l one.wav two.wav; volume 100',
        'play one.wav; sleep 1.5; play two.wav; sleep 2; grep plays: /proc/sound; kill $(pgrep -n play); sleep 2; echo "then:"; grep plays: /proc/sound; '
        'play -s; sleep 1.5; echo "left: $(grep -c plays: /proc/sound)"; beep 2000 500; echo all-done']
log, wav = out / 'serial.log', out / 'sound.wav'
wav.unlink(missing_ok=True)
args = [sys.executable, 'tools/serialtest.py', '--log', str(log), '--boot-timeout', '300', '--timeout', '120']
for c in cmds: args += ['--cmd', c]
card = ['-device', 'AC97,audiodev=snd0'] if a.card == 'AC97' else ['-device', a.card, '-device', 'hda-output,audiodev=snd0']
subprocess.run(args + ['--', '-accel', a.accel, '-smp', '2', '-m', '1G', '-display', 'none', '-nic', 'user,model=e1000',
                       '-audiodev', f'wav,id=snd0,path={wav}', *card, '-cdrom', a.iso, '-boot', 'd'],
               cwd=root, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
text = re.sub(r'\x1b\[[0-9;?]*[A-Za-z]', '', log.read_text(errors='replace') if log.exists() else '').replace('\r', '')
says = [m for m in re.findall(r'\n(plays: .*|then:|left: \d+)', text)]

# which tones there are, piece by piece; the same ones in a row as one: (tones, pieces, their levels)
runs = []
for h in heard(wav):
    t = tuple(hz for hz in TONES if h.get(hz, 0) > LEVEL / 4)
    if not runs or runs[-1][0] != t: runs.append([t, 0, []])
    runs[-1][1] += 1
    runs[-1][2].append(h)
line = ' '.join(f'{"+".join(map(str, t)) or "-"}:{n * 50}' for t, n, _ in runs)
# (a piece where one begins or ends is neither)
long = [(t, n, h) for t, n, h in runs if n >= 4]
order = [t for t, _, _ in long if t]
both = max((r for r in long if r[0] == (440, 1000)), key=lambda r: r[1], default=(None, 0, []))
def level(run, hz): return sorted(h[hz] for h in run[2])[len(run[2]) // 2] if run[2] else 0
# (the card has a volume of its own: the first tone, before the second, is what "alone" is)
alone = level(next((r for r in long if r[0] == (440,)), (None, 0, [])), 440)
first = next((i for i, r in enumerate(runs) if 440 in r[0]), 0)
last = max((i for i, r in enumerate(runs) if 440 in r[0]), default=0)
bad = 0
for name, ok in [(f'what was heard, in ms: {line}', len(runs) > 3),
                 ('one, then both, then one, then the beep', order == [(440,), (440, 1000), (440,), (2000,)]),
                 (f'both are as loud as one alone: {level(both, 440):.0f} and {level(both, 1000):.0f}, {alone:.0f} alone',
                  alone > LEVEL / 2 and all(abs(level(both, hz) - alone) < alone / 20 for hz in (440, 1000))),
                 (f'for {both[1] * 50} ms', both[1] * 50 >= 1500),
                 ('the first without a gap', runs and all(440 in r[0] for r in runs[first:last + 1])),
                 (f'what the system says of it: {says}', len(says) == 5 and all('play' in s for s in says[:2]) and says[2] == 'then:' and says[4] == 'left: 0'),
                 ('to the end', 'all-done' in text)]:
    bad += not ok
    print(('PASS ' if ok else 'FAIL ') + name)
print(f'logs: {out}')
sys.exit(1 if bad else 0)

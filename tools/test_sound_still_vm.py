#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""A sound card that never plays what it is given (issue 61: UTM without sound), in QEMU:
  - a beep comes back, and `play` ends, after about as long as their sound lasts;
  - a player can be ended before that;
  - the kernel's log says that the card stands still, once."""
import argparse, re, subprocess, sys
from pathlib import Path

root = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser(description=__doc__)
ap.add_argument('--iso', default='Banana_OS.iso')
ap.add_argument('--accel', default='tcg,thread=multi')
a = ap.parse_args()
bad = 0
US = '${EPOCHREALTIME/./}'
WAV = 'head -c 44100 /dev/zero > z; { printf "RIFF\\x68\\xac\\0\\0WAVEfmt \\x10\\0\\0\\0\\x01\\0\\x01\\0\\x22\\x56\\0\\0\\x44\\xac\\0\\0\\x02\\0\\x10\\0data\\x44\\xac\\0\\0"; cat z; } > z.wav'
CMDS = [f's={US}; beep 2000 500; echo "beep-us $(( {US} - s ))"', WAV,
        f's={US}; play z.wav; sleep 0.5; echo "plays $(grep -c plays: /proc/sound)"; until ! grep -q plays: /proc/sound || [ $(( {US} - s )) -gt 20000000 ]; do sleep 0.1; done; echo "play-us $(( {US} - s ))"',
        'cat z.wav z z z z z z z z > y; { head -c 40 z.wav; printf "\\x50\\x99\\x07\\0"; tail -c +45 y; } > y.wav; play y.wav; sleep 1; echo "long $(grep -c plays: /proc/sound)"; '
        'kill $(pgrep -n play); sleep 1; echo "left $(grep -c plays: /proc/sound)"',
        'echo "said $(dmesg | grep -c "the card stands still")"; echo all-done']
for card in (['-device', 'AC97,audiodev=a'], ['-device', 'intel-hda', '-device', 'hda-output,audiodev=a']):
    log = root / f'build/logs/sound-still-{card[1].split(",")[0]}.log'
    log.parent.mkdir(parents=True, exist_ok=True)
    args = [sys.executable, 'tools/serialtest.py', '--log', str(log), '--boot-timeout', '300', '--timeout', '40']
    for c in CMDS: args += ['--cmd', c]
    # (QEMU's side takes sound from the card once an hour)
    subprocess.run(args + ['--', '-accel', a.accel, '-smp', '2', '-m', '1G', '-display', 'none', '-nic', 'none',
                           '-audiodev', 'none,id=a,timer-period=4000000000', *card, '-cdrom', a.iso, '-boot', 'd'],
                   cwd=root, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    text = re.sub(r'\x1b\[[0-9;?]*[A-Za-z]', '', log.read_text(errors='replace') if log.exists() else '').replace('\r', '')
    n = {k: int(v) for k, v in re.findall(r'\n(beep-us|plays|play-us|long|left|said) (\d+)', text)}
    for what, ok in ((f'a beep of 500 ms: {n.get("beep-us", -1) // 1000} ms', 400000 < n.get('beep-us', 0) < 4000000),
                     (f'one second played: {n.get("play-us", -1) // 1000} ms', n.get('plays') == 1 and 900000 < n.get('play-us', 0) < 8000000),
                     ('a player ends when told to', n.get('long') == 1 and n.get('left') == 0),
                     ('the log says it, once', n.get('said') == 1)):
        bad += not ok
        print(('PASS ' if ok else 'FAIL ') + card[1].split(',')[0] + ': ' + what)
    print(f'log: {log}')
sys.exit(1 if bad else 0)

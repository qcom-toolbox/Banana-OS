#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""A CD drive that answers slowly (1 request a second, set by QEMU once the
system is up): programs not read yet must still start, with no I/O error.
Then one that does not answer at all for 45 s: the system resets it after 30
and reads again, and the program starts.

    tools/test_slow_disk_vm.py [--iso Banana_OS.iso]
"""
import argparse, json, socket, subprocess, sys, threading, time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
ap = argparse.ArgumentParser()
ap.add_argument('--iso', default=str(ROOT / 'Banana_OS.iso'))
a = ap.parse_args()
out = ROOT / 'build/logs/slowdisk'
out.mkdir(parents=True, exist_ok=True)
log, qmp = out / 'serial.log', out / 'qmp.sock'
for f in (log, qmp):
    f.unlink(missing_ok=True)
slowed = []


def slow():
    """once the prompt is there: one request a second for the CD; later none for 45 s"""
    def said(what):
        while not (log.exists() and what in log.read_bytes()):
            time.sleep(0.3)
    said(b'THROTTLE-NOW')
    s = socket.socket(socket.AF_UNIX)
    s.connect(str(qmp))
    f = s.makefile('rw')
    f.readline()
    def limit(bps, iops):
        return {'execute': 'block_set_io_throttle', 'arguments': {
            'id': 'slowcd', 'bps': bps, 'bps_rd': 0, 'bps_wr': 0, 'iops': iops, 'iops_rd': 0, 'iops_wr': 0}}
    for c in ({'execute': 'qmp_capabilities'}, limit(0, 1), limit(1, 0), limit(0, 0)):
        if len(slowed) == 2: said(b'STOP-NOW')
        if len(slowed) == 3: time.sleep(45)
        f.write(json.dumps(c) + '\n')
        f.flush()
        while True:
            r = json.loads(f.readline())
            if 'return' in r or 'error' in r:
                break
        slowed.append('return' in r)


threading.Thread(target=slow, daemon=True).start()
rc = subprocess.call(
    [sys.executable, str(ROOT / 'tools/serialtest.py'), '--log', str(log), '--boot-timeout', '300', '--timeout', '300',
     '--cmd', 'echo THROTTLE-NOW; sleep 3',
     '--cmd', 'gawk "BEGIN { print 6*7 }" && echo slow-gawk""-ok ## slow-gawk-ok',
     '--cmd', 'echo abc | sed s/b/X/ ## aXc',
     '--cmd', 'echo STOP-NOW; sleep 3',
     '--cmd', 'find --version ## findutils',
     '--cmd', 'dmesg | grep "^cd:\\|] cd:\\|cd: no" ## drive reset, read again',
     '--', '-accel', 'tcg', '-cpu', 'Nehalem', '-m', '1G', '-smp', '2', '-nic', 'none',
     '-drive', f'id=cd,file={a.iso},format=raw,if=none,media=cdrom,readonly=on',
     '-device', 'ide-cd,bus=ide.1,drive=cd,id=slowcd,bootindex=0',
     '-qmp', f'unix:{qmp},server=on,wait=off'])
if slowed != [True] * 4:
    print('FAIL  the drive was not slowed down', slowed)
    rc = 1
sys.exit(rc)

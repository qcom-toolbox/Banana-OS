#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""A CD drive that answers slowly (1 request a second, set by QEMU once the
system is up): programs not read yet must still start, with no I/O error.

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
    """once the prompt is there: one request a second for the CD"""
    while not (log.exists() and b'THROTTLE-NOW' in log.read_bytes()):
        time.sleep(0.3)
    s = socket.socket(socket.AF_UNIX)
    s.connect(str(qmp))
    f = s.makefile('rw')
    f.readline()
    for c in ({'execute': 'qmp_capabilities'},
              {'execute': 'block_set_io_throttle', 'arguments': {
                  'id': 'slowcd', 'bps': 0, 'bps_rd': 0, 'bps_wr': 0, 'iops': 1, 'iops_rd': 0, 'iops_wr': 0}}):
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
     '--', '-accel', 'tcg', '-cpu', 'Nehalem', '-m', '1G', '-smp', '2', '-nic', 'none',
     '-drive', f'id=cd,file={a.iso},format=raw,if=none,media=cdrom,readonly=on',
     '-device', 'ide-cd,bus=ide.1,drive=cd,id=slowcd,bootindex=0',
     '-qmp', f'unix:{qmp},server=on,wait=off'])
if slowed != [True, True]:
    print('FAIL  the drive was not slowed down', slowed)
    rc = 1
sys.exit(rc)

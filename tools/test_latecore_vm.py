#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""A second processor that starts late (kernel/smp.c: ap_start), in QEMU: its
thread is stopped while the kernel starts it, as one the host has no time for,
then goes on. The kernel used to give it up after 200 ms and put the page it
starts from back; it came afterwards, ran what was there (the boot loader),
and the machine reset now and then.

late: it comes after two seconds, and is used. gone: it comes after the
kernel has given it up - and must stop for good, in the kernel's start code.
Either way the machine reaches its shell without a reset and works.

  tools/test_latecore_vm.py [--iso Banana_OS.iso] [--part late|gone]"""
import argparse, ctypes, os, re, socket, subprocess, sys, time
from pathlib import Path

ap = argparse.ArgumentParser()
ap.add_argument('--iso', default='Banana_OS.iso')
ap.add_argument('--part', choices=['late', 'gone'])
a = ap.parse_args()
OUT = Path(__file__).resolve().parents[1] / 'build/logs/latecore'
OUT.mkdir(parents=True, exist_ok=True)
res = []
libc = ctypes.CDLL(None, use_errno=True)
libc.ptrace.argtypes = [ctypes.c_long, ctypes.c_long, ctypes.c_void_p, ctypes.c_void_p]
libc.ptrace.restype = ctypes.c_long


def trace(what, tid):
    if libc.ptrace(what, tid, None, None): raise OSError(ctypes.get_errno(), 'ptrace')


def stop(tid):                                                   # (this thread alone)
    trace(16, tid)
    os.waitpid(tid, 0x40000000)


def run(name, gone):
    ser, mon, rst = OUT / f'{name}.sock', OUT / f'{name}.mon', OUT / f'{name}-resets.txt'
    for f in (ser, mon, rst): f.unlink(missing_ok=True)
    # (always the emulator: how long the start takes then depends on the host's
    #  share alone)
    q = subprocess.Popen(['qemu-system-x86_64', '-name', 'latecore,debug-threads=on', '-accel', 'tcg,thread=multi', '-cpu', 'max', '-smp', '2', '-m', '1G', '-vga', 'std',
                          '-cdrom', a.iso, '-boot', 'd', '-display', 'none', '-nic', 'none', '-no-reboot', '-d', 'cpu_reset', '-D', str(rst),
                          '-monitor', f'unix:{mon},server,nowait', '-serial', f'unix:{ser},server,nowait'])
    buf = b''

    def check(what, ok, out=''):
        res.append(bool(ok))
        print(f'{"PASS" if ok else "FAIL"} {name}: {what}' + ('' if ok else '\n       ' + '\n       '.join(str(out).strip().split('\n')[-14:])), flush=True)

    def second():
        for t in Path(f'/proc/{q.pid}/task').iterdir():
            try:
                if (t / 'comm').read_text().startswith('CPU 1'): return int(t.name)
            except OSError: pass

    def wait(rx, secs, at=0):
        nonlocal buf
        end = time.monotonic() + secs
        while time.monotonic() < end:
            try: buf += s.recv(65536)
            except socket.timeout: pass
            except OSError: time.sleep(0.1)
            m = re.search(rx, buf[at:])
            if m or q.poll() is not None: return m

    def registers():
        m = socket.socket(socket.AF_UNIX)
        m.settimeout(0.5)
        m.connect(str(mon))
        m.sendall(b'info registers -a\n')
        t, end = '', time.monotonic() + 3
        while time.monotonic() < end:
            try: t += m.recv(65536).decode(errors='replace')
            except socket.timeout: pass
        return t.replace('\r', '')

    try:
        while not (ser.exists() and mon.exists() and second()): time.sleep(0.02)
        tid = second()
        s = socket.socket(socket.AF_UNIX)
        s.connect(str(ser))
        s.settimeout(0.1)
        check('the kernel gets to its processors', wait(rb'boot: tasks', 240), buf.decode(errors='replace'))
        stop(tid)
        try:
            if gone: m = wait(rb'smp: core \(APIC id 1\) did not start', 120)
            else:
                m = wait(rb'smp: the [^\n]*timer\r?\n', 60)
                wait(rb'smp: core', 2)
        finally: trace(17, tid)
        if not gone: m = m and wait(rb'smp: 2 of 2 logical processors', 60)
        check('its second processor ' + ('is given up' if gone else 'starts'), m, buf.decode(errors='replace'))
        check('the machine reaches its shell', wait(rb'banana@banana-os[^\n]*\$ ', 300), buf.decode(errors='replace'))
        time.sleep(3)
        at, n = len(buf), 1 if gone else 2
        s.sendall(b'grep -c ^processor /proc/cpuinfo; echo works-$((40+2))\r')
        m = wait(rb'[\r\n](\d)\r*\n(?s:.*?)works-42', 60, at)
        check(f'it works, with {n} processor{"s"[:n - 1]}', m and int(m[1]) == n, buf[at:].decode(errors='replace'))
        t = registers()
        cpu = t[t.find('CPU#1'):]
        ip = re.search(r'[RE]IP=([0-9a-f]+)', cpu)
        at = int(ip[1], 16) if ip else 0
        halted = 'HLT=1' in cpu[:1500]
        (OUT / f'{name}-registers.txt').write_text(t)
        check('its second processor is ' + ('stopped' if gone else "the kernel's"), halted and 'CS64' in cpu[:1500] and 0x8000 <= at < 0x9000 if gone else at >= 0x100000, cpu[:1100])
        check('no reset', q.poll() is None, f'QEMU ended: {q.poll()}\n' + buf.decode(errors='replace'))
    finally:
        q.kill()
        (OUT / f'{name}.log').write_bytes(buf)


for name, gone in (('late', False), ('gone', True)):
    if a.part in (None, name): run(name, gone)
print(f'{sum(res)} passed, {len(res) - sum(res)} failed; logs: {OUT}')
sys.exit(0 if res and all(res) else 1)

#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The live CD, in a drive on the IDE controller, stays readable:
  - taken out and put back (the drive then refuses the first read)
  - after the machine slept (ACPI S3) and woke
Files are compared with the image's, and are not read before (nothing of
them is in memory then).

  tools/test_livecd_vm.py [--iso Banana_OS.iso]"""
import argparse, hashlib, os, re, socket, subprocess, sys, tempfile, time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser()
ap.add_argument('--iso', default='Banana_OS.iso')
a = ap.parse_args()
ISO = Path(a.iso).resolve()
OUT = ROOT / 'build/logs/livecd'
OUT.mkdir(parents=True, exist_ok=True)
KVM = os.access('/dev/kvm', os.R_OK | os.W_OK)
T = 1 if KVM else 4
TMP = Path(tempfile.mkdtemp(prefix='livecd-'))      # (sockets: a short path)
res = []


def check(name, ok, detail=''):
    res.append(bool(ok))
    print(('PASS ' if ok else 'FAIL ') + name + ('' if ok else f'\n{detail}'[-1500:]), flush=True)


def image_sum(path):
    out = TMP / 'file'
    out.unlink(missing_ok=True)
    subprocess.run(['xorriso', '-osirrox', 'on', '-indev', ISO, '-extract', path, out], check=True, capture_output=True)
    return hashlib.md5(out.read_bytes()).hexdigest()


def link(path):
    s = socket.socket(socket.AF_UNIX)
    for _ in range(200):
        try: s.connect(str(path)); s.settimeout(0.1); return s
        except OSError: time.sleep(0.05)
    raise SystemExit(f'QEMU did not start: {path}')


q = subprocess.Popen(['qemu-system-x86_64', '-machine', 'pc', '-m', '1024', '-smp', '2', '-display', 'none', '-vga', 'std', '-no-reboot', '-nic', 'user,model=e1000',
                      '-drive', f'file={ISO},media=cdrom,format=raw,if=ide,index=2,id=cd', '-boot', 'd', '-monitor', f'unix:{TMP}/mon,server=on,wait=off',
                      '-chardev', f'socket,id=ser,path={TMP}/ser,server=on,wait=off', '-serial', 'chardev:ser']
                     + (['-enable-kvm', '-cpu', 'host'] if KVM else ['-cpu', 'max,avx2=off']), stdout=subprocess.DEVNULL, stderr=(OUT / 'qemu.log').open('wb'))
buf, count = b'', 0


def text(at): return re.sub(r'\x1b\[[0-9;?]*[A-Za-z]', '', buf[at:].decode(errors='replace')).replace('\r', '')


def wait(rx, secs, at):
    global buf
    end = time.monotonic() + secs * T
    while time.monotonic() < end and q.poll() is None:
        try: buf += s.recv(65536)
        except socket.timeout: pass
        if re.search(rx, text(at)): return True
    return False


def cmd(line, secs=60):
    global count
    count += 1
    at = len(buf)
    s.sendall(f'{line}; echo rc-$? E{count}_$((40+2))\r'.encode())
    wait(rf'E{count}_42', secs, at)
    t = text(at)
    return t[t.rfind('$((40+2))') + 9:].strip()


try:
    s, m = link(TMP / 'ser'), link(TMP / 'mon')
    up = wait(r'banana@[\w-]+:[^\n]*\$ ', 120, 0)
    check('starts from the CD', up, text(0))
    if up:
        cmd('ls /bin/md5sum /bin/dmesg; md5sum /etc/passwd')
        for line in (b'eject -f cd\n', f'change cd {ISO} raw\n'.encode()):
            m.sendall(line)
            time.sleep(2)
        out = cmd('md5sum /apps/vim/app-x86_64')
        check('taken out and put back: a file is read, and right', image_sum('/system/apps/vim/app-x86_64') in out, out + '\n' + cmd('dmesg | tail -n 5'))
        out = cmd('selftest sleep cycle', 90)
        if 'S3 sleep/resume cycle' not in out:
            print('skip a sleep: this machine cannot (' + (re.search(r'ACPI S3 capability - (.*)', out) or ['', 'no answer'])[1] + ')')
        else:
            check('sleeps and wakes', re.search(r'ok +S3 sleep/resume cycle', out), out)
            out = cmd('md5sum /apps/nano/app-x86_64')
            check('awake again: a file is read, and right', image_sum('/system/apps/nano/app-x86_64') in out, out + '\n' + cmd('dmesg | tail -n 5'))
finally:
    q.kill()
    (OUT / 'serial.log').write_bytes(buf)
    subprocess.run(['rm', '-rf', str(TMP)])
print(f'{sum(res)} of {len(res)} checks passed')
sys.exit(0 if res and all(res) else 1)

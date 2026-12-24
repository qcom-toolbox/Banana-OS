#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""adb and fastboot (apps/phonetools) with a phone that is not there: tools/
fakephone.py, plugged into QEMU's USB controller over usbredir. The key made
and allowed once, files both ways, the phone's shell typed into and fed a
script, an app installed, the cable pulled in the middle of a command, a
second adb while one runs, the bootloader and back.

  tools/test_phone_vm.py [--iso Banana_OS.iso]"""
import argparse, os, re, socket, subprocess, sys, time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser()
ap.add_argument('--iso', default='Banana_OS.iso')
a = ap.parse_args()
OUT = ROOT / 'build/logs/phone'
OUT.mkdir(parents=True, exist_ok=True)
KVM = os.access('/dev/kvm', os.R_OK | os.W_OK)
T = 1 if KVM else 5
RES = []

if 'usb-redir' not in subprocess.run(['qemu-system-x86_64', '-device', 'help'], capture_output=True, text=True).stdout:
    print('SKIP: this QEMU has no usb-redir device')
    sys.exit(0)

with socket.socket() as p:
    p.bind(('127.0.0.1', 0))
    port = p.getsockname()[1]
phone_log = OUT / 'phone.log'
phone = subprocess.Popen([sys.executable, str(ROOT / 'tools/fakephone.py'), str(port)], stdout=phone_log.open('wb'), stderr=subprocess.STDOUT)
for _ in range(100):                        # (it takes one connection only: QEMU's - so look, do not connect)
    if f':{port:04X} ' in Path('/proc/net/tcp').read_text(): break
    time.sleep(0.05)
sock = OUT / 'serial.sock'
sock.unlink(missing_ok=True)
q = subprocess.Popen(['qemu-system-x86_64', '-m', '1024', '-smp', '2', '-display', 'none', '-no-reboot', '-cdrom', a.iso, '-boot', 'd', '-nic', 'none',
                      '-chardev', f'socket,id=ur,host=127.0.0.1,port={port}', '-device', 'qemu-xhci,id=xh', '-device', 'usb-redir,chardev=ur,bus=xh.0',
                      '-chardev', f'socket,id=ser,path={sock},server=on,wait=off', '-serial', 'chardev:ser']
                     + (['-enable-kvm', '-cpu', 'host'] if KVM else ['-cpu', 'max,avx2=off']), stdout=subprocess.DEVNULL, stderr=(OUT / 'qemu.log').open('wb'))
s = socket.socket(socket.AF_UNIX)
for _ in range(200):
    try: s.connect(str(sock)); break
    except OSError: time.sleep(0.05)
s.settimeout(0.1)
buf, count = b'', 0


def text(at): return re.sub(r'\x1b\[[0-9;?]*[A-Za-z]', '', buf[at:].decode(errors='replace')).replace('\r', '')


def wait(rx, secs, at):
    global buf
    end = time.monotonic() + secs * T
    while time.monotonic() < end:
        try: buf += s.recv(65536)
        except socket.timeout: pass
        m = re.search(rx, text(at))
        if m or q.poll() is not None: return m
    return None


def check(what, ok, out=''):
    RES.append(bool(ok))
    print(('PASS ' if ok else 'FAIL ') + what, flush=True)
    if not ok and out: print('       ' + out.strip()[-1500:].replace('\n', '\n       '))


def cmd(line, secs=20):
    global count
    count += 1
    at = len(buf)
    s.sendall(f'{line}; echo rc-$? E{count}_$((40+2))\r'.encode())
    wait(r'E%d_42' % count, secs, at)
    t = text(at)
    return t[t.rfind('$((40+2))') + 9:]


def expect(line, *want, secs=20, no=()):
    out = cmd(line, secs)
    check(line if len(line) < 110 else line[:107] + '...', all(re.search(w, out) for w in want) and not any(re.search(w, out) for w in no), out)
    return out


def said(rx): return re.search(rx, phone_log.read_text(errors='replace'))


try:
    check('starts', wait(r'banana@[\w-]+:[^\n]*\$ ', 120, 0), text(0))
    cmd('cd; for i in $(seq 100); do adb devices | grep -q FAKE && break; sleep 0.1; done')
    expect('adb devices', r'List of devices attached\nFAKE0001\tdevice\n|FAKE0001 +device', 'rc-0')
    expect('cat /proc/hw/phones; ls -d /dev/usb 2>/dev/null; adb get-state; adb get-serialno', r'android0\s+adb\s+18d1:4ee7\s+FAKE0001', r'\ndevice\nFAKE0001\n')
    expect('adb shell echo hello', 'making this computer', 'allow USB debugging', r'\nhello\n', 'rc-0', secs=60)
    expect('stat -c %a-%s .android/adbkey; cat .android/adbkey.pub', '600-512', r'^\n?[\s\S]*[A-Za-z0-9+/=]{600,} banana@')
    expect('adb shell echo again', r'^\n?again\n', 'rc-0', no=['allow', 'making'])
    expect('adb devices -l', r'FAKE0001\s+device usb:18d1:4ee7 product:fakephone model:Pixel_Fake device:fake')
    expect('adb -s NOPE shell ls', "device 'NOPE' not found", 'rc-1')
    expect('adb shell nothere', 'inaccessible or not found')

    # ── files ──
    expect('head -c 3000001 /dev/urandom > big; time adb push big /sdcard/', r'big: 1 file pushed\. 3000001 bytes', 'rc-0', secs=60)
    expect('adb pull /sdcard/big back && cmp big back && echo sa""me', r'1 file pulled\. 3000001 bytes', 'same', secs=60)
    expect(': > none; adb push none big /data/; adb pull /data/none none2; stat -c %s none2', r'none: 1 file pushed\. 0 bytes', r'big: 1 file pushed', r'\n0\nrc-0', secs=60)
    expect('mkdir -p dir; adb pull /sdcard/hello.txt dir; cat dir/hello.txt', 'hello from the phone')
    expect('adb pull /sdcard/gone lost', 'remote No such file or directory', 'rc-1')
    expect('ls lost', 'No such file')
    expect('adb push big /system/big', 'Read-only file system', 'rc-1', secs=60)
    expect('adb push nothing /sdcard/', "cannot stat 'nothing': No such file", 'rc-1')
    expect('adb push dir /sdcard/', 'only files are copied', 'rc-1')
    expect('adb exec-out bytes | md5sum', '%s' % __import__('hashlib').md5(bytes(range(256)) * 40).hexdigest())

    # ── the shell ──
    expect("printf 'echo from-a-script\\nexit\\n' | adb shell | cat -v", r'from-a-script\^M\n', 'rc-0')
    expect('adb shell < /dev/null', r'fake:/ \$ ', 'rc-0')
    at = len(buf)
    s.sendall(b'adb shell; echo ended-$?\r')
    ok = wait(r'fake:/ \$ ', 10, at)
    s.sendall(b'echo typxd\x7f\x7f\x7fped\r')
    ok = ok and wait(r'\ntypped\n|\ntyped\n', 10, at)
    s.sendall(b'exit\r')
    check('adb shell, typed into', ok and wait(r'ended-0', 10, at), text(at))
    expect('stty -a | grep -o " icanon\\| echo "', 'icanon', 'echo')

    # ── apps ──
    expect('echo x > app.apk; adb install -r app.apk', 'Performing Push Install', r'\nSuccess\n', 'rc-0')
    check('   the phone installed it', said(r"installed pm install -r '/data/local/tmp/app\.apk'"))
    expect('cp app.apk bad.apk; adb install bad.apk', 'INSTALL_PARSE_FAILED', 'failed to install', 'rc-1')
    expect('adb uninstall org.example', 'Success', 'rc-0')

    # ── stopped, in use, unplugged ──
    expect('timeout 2 adb shell hang', 'hanging', 'rc-124')
    expect('adb shell echo after', r'after\n', 'rc-0')
    expect('adb shell hang > /dev/null & sleep 1; adb shell echo two', 'in use by another adb', 'rc-1')
    expect('kill %1; wait; adb shell echo three', r'three\n', 'rc-0')
    at = len(buf)
    s.sendall(b'adb shell hang; echo ended-$?\r')
    ok = wait(r'hanging', 10, at)
    s.sendall(b'\x03')
    check('Ctrl+C', ok and wait(r'ended-1|\$ $', 10, at), text(at))
    expect('adb shell unplug', 'the device went away', 'rc-1')
    expect('adb wait-for-device && adb shell echo back', r'back\n', 'rc-0', secs=30)
    at = len(buf)
    s.sendall(b'doas adduser guest2; echo made-$?\r')
    if wait(r'New password[^\n]*: *$', 10, at): s.sendall(b'\r')
    wait(r'made-\d', 10, at)
    expect('doas su guest2 -c "adb shell echo no"', 'only for who is logged in', 'rc-1')

    # ── the bootloader ──
    expect('fastboot devices', r'^\n?rc-0')
    expect('adb reboot bootloader; for i in $(seq 100); do fastboot devices | grep -q FAKE && break; sleep 0.1; done; fastboot devices', r'FAKE0001\s+fastboot', secs=40)
    expect('adb shell ls', 'in its bootloader - use fastboot', 'rc-1')
    expect('fastboot getvar product', 'product: fakephone', 'rc-0')
    expect('fastboot getvar all', r'\(bootloader\) unlocked:yes', 'rc-0')
    expect('fastboot getvar nonsense', r"FAILED \(remote: 'Variable not found'\)", 'rc-1')
    expect('fastboot flash boot big', r"Sending 'boot' \(2930 KB\) +OKAY", r"Writing 'boot' +OKAY", 'Finished', 'rc-0', secs=60)
    check('   the phone wrote it', said(r'downloaded 3000001 bytes[\s\S]*flashed boot 3000001 bytes'))
    expect('head -c 17000000 /dev/zero > huge; fastboot flash system huge', 'more than the device takes', 'rc-1', secs=60)
    expect('fastboot erase cache; fastboot oem device-info', 'Erasing', r'\(bootloader\) oem device-info')
    expect('fastboot frobnicate', 'unknown command', 'rc-2')
    expect('fastboot reboot && adb wait-for-device && adb shell echo home', r'home\n', 'rc-0', secs=40)
    expect('dmesg | grep -ic "page fault\\|panic"', r'\b0\b')
finally:
    q.kill()
    phone.kill()
    (OUT / 'serial.log').write_bytes(buf)
print(f'{sum(RES)} passed, {len(RES) - sum(RES)} failed; log: {OUT}/serial.log')
sys.exit(not all(RES))

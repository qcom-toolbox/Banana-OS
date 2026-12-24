#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Passwords typed at a terminal, on the live CD in QEMU: adduser's question, passwd (the current one asked, a wrong
one, two that differ, one too short), nothing shown while typing, doas asking an administrator who has one.

    python3 tools/test_passwd_vm.py --iso Banana_OS.iso"""
import argparse, os, re, socket, subprocess, sys, tempfile, time

ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
ap.add_argument('--iso', default='Banana_OS.iso')
ap.add_argument('--qemu', default='qemu-system-x86_64')
a = ap.parse_args()

tmp = tempfile.mkdtemp(prefix='passwd-vm-', dir=os.environ.get('XDG_RUNTIME_DIR') or None)
ser = os.path.join(tmp, 's')
q = subprocess.Popen([a.qemu, '-accel', 'kvm' if os.access('/dev/kvm', os.W_OK) else 'tcg', '-cpu', 'Nehalem', '-m', '1G', '-smp', '2',
                      '-display', 'none', '-nic', 'none', '-cdrom', a.iso, '-boot', 'd', '-no-reboot',
                      '-serial', f'unix:{ser},server=on,wait=off'])
raw = ''


def clean(t):
    t = re.sub(r'\x1b\[[0-9;?]*[A-Za-z]', '', t).replace('\r', '')
    return re.sub(r'sched: .{1,40} ran \d+ ms without letting others in\n', '', t)      # (the kernel's, on a slow host: in the middle of a line)


def wait(rx, sec, at):
    global raw
    end = time.monotonic() + sec
    while time.monotonic() < end:
        try:
            raw += s.recv(65536).decode(errors='replace')
        except TimeoutError:
            pass
        if re.search(rx, clean(raw[at:]), re.M):
            return True
    return False


def talk(what, command, *steps, sec=60):
    """command typed, then for each (text to wait for, what to type then or None)"""
    at = len(raw)
    s.sendall(command.encode() + b'\r')
    ok = True
    for rx, reply in steps:
        ok = wait(rx, sec, at)
        if not ok:
            break
        if reply is not None:
            time.sleep(0.5)                     # (the terminal's echo is off by then)
            at = len(raw)
            s.sendall(reply.encode() + b'\r')
    if ok:
        ok = wait(r'\$ $', sec, at)             # (back at the prompt)
    else:
        s.sendall(b'\x03')
        wait(r'\$ $', 10, len(raw))
    print(('  ok    ' if ok else '  FAIL  ') + what, flush=True)
    res.append(ok)


res = []
try:
    for _ in range(100):
        s = socket.socket(socket.AF_UNIX)
        try:
            s.connect(ser)
            break
        except OSError:
            time.sleep(0.1)
    s.settimeout(0.3)
    if not wait(r'banana@.*\$ ?$', 300, 0):
        sys.exit('no prompt:\n' + clean(raw)[-2000:])
    time.sleep(2)
    NEW, RE, CUR = r'^New password.*: $', r'^Retype new password: $', r'^Current password: $'
    talk('adduser asks for a password', 'adduser alice', (NEW, 'alice-pw1'), (RE, 'alice-pw1'), ('adduser: password set', None))
    talk('lsusers says she has one', 'lsusers', (r'^alice .* standard +password ', None))
    talk('passwd: a first password', 'passwd', (NEW, 'first-pw'), (RE, 'first-pw'), ('passwd: password updated', None))
    talk('passwd: a wrong current password is refused', 'passwd; echo rc-$?', (CUR, 'wrong-pw'), ('not the current password', None), ('rc-1', None))
    talk('passwd: two that differ are refused', 'passwd', (CUR, 'first-pw'), (NEW, 'one-pw'), (RE, 'two-pw'), ('do not match', None))
    talk('passwd: too short is refused', 'passwd', (CUR, 'first-pw'), (NEW, 'abc'), ('too short', None))
    talk('passwd: changed', 'passwd', (CUR, 'first-pw'), (NEW, 'second-pw'), (RE, 'second-pw'), ('passwd: password updated', None))
    talk('a change asks an administrator with a password', 'doas -L; usermod --admin alice', (r'password: $', 'first-pw'), ('authentication failed', None),
         (r'password: $', 'second-pw'), ('an administrator now', None))
    talk('passwd of another user: root, no current password', 'passwd alice', (NEW, 'alice-pw2'), (RE, 'alice-pw2'), ('passwd: password updated', None))
    talk('su with it', 'su alice -c "id -un; exit 7"; echo rc-$?', ('^Password: $', 'alice-pw2'), ('^alice$', None), ('rc-7', None))
    talk('passwd -d', 'passwd -d', (CUR, 'second-pw'), ('no password now', None))
    leaked = [p for p in ('alice-pw1', 'alice-pw2', 'first-pw', 'second-pw', 'wrong-pw') if p in raw]
    print(('  FAIL  shown on the screen: ' + ', '.join(leaked)) if leaked else '  ok    no password was shown', flush=True)
    res.append(not leaked)
finally:
    q.kill()
    q.wait()
if not all(res):
    print(clean(raw)[-6000:])
print(f'{sum(res)} of {len(res)} passed')
sys.exit(0 if all(res) else 1)

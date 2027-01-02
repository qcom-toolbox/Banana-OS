#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The system calls with arguments nobody meant (tools/tests/sysfuzz.c), as a user
without rights, in QEMU (64-bit). Whatever a program asks, the system goes on:
  - no fault in the kernel, its heap sound (`selftest heap`);
  - every process can be ended, and what they had is given back;
  - init runs, programs start, files are as they were.
--seed N --rounds 1 --at-once 1 does one round again, the one that a failure names."""
import argparse, functools, http.server, os, re, shutil, socket, subprocess, sys, threading, time
from pathlib import Path

root = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
ap.add_argument('--iso', default=str(root / 'Banana_OS.iso'))
KVM = os.access('/dev/kvm', os.R_OK | os.W_OK)
ap.add_argument('--accel', default='kvm' if KVM else 'tcg,thread=multi')
ap.add_argument('--seed', type=int, default=1)
ap.add_argument('--rounds', type=int, default=3000)
ap.add_argument('--calls', type=int, default=400, help='the most of a round')
ap.add_argument('--at-once', type=int, default=4)
ap.add_argument('--secs', type=int, default=900, help='for the rounds')
ap.add_argument('--keep', action='store_true', help='leave the machine on after a failure')
a = ap.parse_args()
a.iso = os.path.abspath(a.iso)
out = root / 'build/logs/sysfuzz'
out.mkdir(parents=True, exist_ok=True)
good = bad = 0


def check(what, ok, more=''):
    global good, bad
    good += bool(ok); bad += not ok
    print(('PASS ' if ok else 'FAIL ') + what + ('' if ok else '\n     ' + str(more)[-1500:].replace('\n', '\n     ')), flush=True)


# the calls: each one's arguments as kernel/app.c checks them, its number as abi/syscalls.list froze it
number = {n: int(k) for k, n in re.findall(r'^(\d+) (\w+)$', (root / 'abi/syscalls.list').read_text(), re.M)}
spec = re.findall(r'^\s*SPEC\((\w+), "(\w*)"', (root / 'kernel/app.c').read_text(), re.M)
assert len(spec) > 150 and all(n in number for n, _ in spec), 'kernel/app.c: its SPEC lines'
(out / 'sysfuzz_spec.h').write_text('static const struct { short n; const char* args; const char* name; } SPEC[] = {\n' + ''.join(f'    {{ {number[n]}, "{args}", "{n}" }},\n' for n, args in spec) + '};\n')
subprocess.run(['gcc', '-O1', '-static-pie', '-fpie', '-nostdlib', '-ffreestanding', '-fno-stack-protector', '-fcf-protection=none', '-fno-tree-loop-distribute-patterns', '-Wall', '-Wextra',
                '-I', str(out), '-o', str(out / 'sysfuzz'), str(root / 'tools/tests/sysfuzz.c')], check=True)
app = out / 'forkkill-app'                          # (with the SDK's own small libc: CI has no mlibc here)
shutil.rmtree(app, ignore_errors=True)
app.mkdir()
shutil.copy(root / 'tools/tests/forkkill.c', app)
(app / 'Makefile').write_text(f'APP = forkkill\nTITLE = forkkill\nVERSION = 1.0\nTYPE = console\nDESCRIPTION = test\nAUTHOR = test\nSRCS = forkkill.c\nBANANA_LIBC = sdk\ninclude {root}/sdk/banana.mk\n')
subprocess.run(['make', '-s', '-C', str(app), 'forkkill-x86_64.bpk'], check=True, stdout=subprocess.DEVNULL)
shutil.copy(next(app.rglob('app-x86_64')), out / 'forkkill')
web = http.server.ThreadingHTTPServer(('127.0.0.1', 0), functools.partial(type('Q', (http.server.SimpleHTTPRequestHandler,), {'log_message': lambda *x: None}), directory=str(out)))
threading.Thread(target=web.serve_forever, daemon=True).start()
os.chdir(out)
Path('s').unlink(missing_ok=True)
q = subprocess.Popen(['qemu-system-x86_64', '-accel', a.accel, '-cpu', 'host' if KVM else 'max,avx2=off', '-smp', '2', '-m', '1G', '-display', 'none',
                      '-chardev', 'socket,id=s,path=s,server=on,wait=off,logfile=serial.log', '-serial', 'chardev:s', '-monitor', 'none',
                      '-nic', 'user,model=e1000', '-cdrom', a.iso, '-boot', 'd'], stderr=open('qemu.err', 'w'))
s = socket.socket(socket.AF_UNIX)
for _ in range(200):
    try: s.connect('s'); break
    except OSError: time.sleep(0.05)
buf, n = '', 0
DEAD = r'\*\*\* PANIC|PANIC:'


def wait(rx, secs):
    global buf
    end = time.time() + secs
    while not (m := re.search(rx, buf)):
        s.settimeout(max(0.05, min(1, end - time.time())))
        try: x = s.recv(65536)
        except socket.timeout: x = b''
        if time.time() > end or q.poll() is not None: return None
        buf = re.sub(r'\x1b\[[0-9;?]*[A-Za-z]|\r', '', buf + x.decode(errors='replace'))
    return m


def sh(cmd, secs=60):
    global buf, n
    n += 1; buf = ''
    s.sendall(f'{cmd}; echo "rc-$? E{n}_$((40+2))"\n'.encode())
    wait(rf'E{n}_42|{DEAD}', secs)
    return buf[buf.find('\n') + 1:]


def free_mb():
    m = re.search(r'MemAvailable:\s+(\d+)', sh('sync; echo 3 | doas tee /proc/sys/vm/drop_caches > /dev/null 2>&1; sleep 1; cat /proc/meminfo'))
    return int(m[1]) >> 10 if m else -1


try:
    check('it starts', wait(r'banana@banana-os.*\$ $', 600), buf[-600:])
    sh('stty -echo; for i in $(seq 100); do ifconfig | grep -q "inet 10.0.2.15" && break; sleep 0.1; done')
    sh('doas adduser --no-password fuzz > /dev/null 2>&1; mkdir -p /tmp/w; curl -s -o /tmp/w/sysfuzz http://10.0.2.2:%d/sysfuzz; chmod 755 /tmp/w /tmp/w/sysfuzz' % web.server_port, 90)
    def files(to): sh(f'doas sh -c "sha256sum /etc/passwd /etc/shadow /etc/group /etc/doas.conf; ls -lR --full-time /etc /bin" > /tmp/w/{to} 2>&1')
    files('before')
    sh('cat > /tmp/w/go.sh <<"EOF"\ncd; mkdir -p dir; echo a > a; echo b > dir/x; ln -sf a link; mkfifo fifo\nexec /tmp/w/sysfuzz "$@" 2>&1\nEOF\n:')
    t = sh('/tmp/w/sysfuzz stacks', 120)
    m = re.search(r'stacks: (\d+) stopped, (\d+) not', t)
    check('a thread on a stack that is not there: only its program stops', m and int(m[1]) >= 10, t)
    if re.search(DEAD, t): wait(r'halted|Rebooting|\Z(?!)', 15); print(buf[:2500]); sys.exit(1)
    t = sh('curl -s -o /tmp/w/forkkill http://10.0.2.2:%d/forkkill; chmod 755 /tmp/w/forkkill; /tmp/w/forkkill 100' % web.server_port, 120)
    check('programs killed while their threads make children: none of those is left', re.search(r'forkkill: 100 rounds, 0 left', t), t)
    before = free_mb()
    t0 = time.time()
    t = sh(f'doas su - fuzz -c "bash /tmp/w/go.sh {a.seed} {a.rounds} {a.calls} {a.at_once}"', a.secs)
    last = (re.findall(r'from seed (\d+)', t) or [str(a.seed)])[-1]
    done = re.search(r'sysfuzz: done: .*', t)
    died = re.search(DEAD, t)
    if died: wait(r'halted|Rebooting|\Z(?!)', 15)
    check(f'{a.rounds} rounds: the system goes on', done and not died, f'after seed {last}, {time.time() - t0:.0f} s:\n' + (buf[max(0, died.start() - 300):][:2500] if died else t))
    if done: print('  ' + done[0][9:] + f', {time.time() - t0:.0f} s', flush=True)
    if not died:
        check('every process was ended by SIGKILL', 'NOT ENDED' not in t, '\n'.join(re.findall(r'.*NOT ENDED.*', t)))
        t = sh('for i in $(seq 50); do p=$(ps -u fuzz -o pid=); [ -z "$p" ] && break; doas kill -9 $p 2>/dev/null; sleep 0.2; done; ps -u fuzz -o pid=,user=,stat=,wchan=,args=', 60)
        check('and none is left', not re.search(r'^\s*\d+ +fuzz ', t, re.M), t)
        files('after')
        t = sh('cd /tmp/w; wc -l < after; diff before after; cd')
        check('the system\'s files are as they were', re.search(r'^\s*\d{3,}\s+rc-0', t, re.M), t)      # (a prompt may come first)
        t = sh('doas selftest heap', 120)
        check('the kernel\'s heap is sound', re.search(r'ok\b.*heap is sound', t) and not re.search('FAIL', t), t)
        t = sh('dmesg | grep -i "page fault\\|panic\\|overrun\\|kernel bug\\|corrupt"')
        check('the kernel has nothing to say', re.search(r'^rc-1\b', t, re.M), t)
        t = sh('for i in 1 2 3 4 5 6 7 8 9 10; do bash -c "ls / | wc -l"; done | sort -u | wc -l; echo hello > /tmp/hello; cat /tmp/hello; ps -p 1 -o args=')
        check('programs run as they did, and init', re.search(r'^1$', t, re.M) and 'hello' in t and 'init' in t, t)
        sh('doas rm -rf /home/fuzz/* /tmp/a /dev/shm/a', 90)
        after = free_mb()
        check(f'what it had was given back ({before} MB available before, {after} after)', before - after < 24, sh('cat /proc/meminfo; doas cat /proc/kheap 2>/dev/null | head -40'))
        (out / 'syscalls.txt').write_text(sh('cat /proc/syscalls'))
    if bad and a.keep: print(f'left on: {out}/s'); q.wait()
finally:
    q.kill()
print(f'{good} ok, {bad} failed; log: {out}/serial.log')
sys.exit(1 if bad else 0)

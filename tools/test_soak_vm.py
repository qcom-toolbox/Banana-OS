#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The whole system at work for a long time, in QEMU: with the desktop on and
windows opened and closed, programs at once copy, pack and compare files,
download and check what came, start others by the hundred, and are killed in
the middle of it all. Then everything stops, and the same again:
  - nothing read back wrong, no program stopped by a fault, nothing in the
    kernel's log;
  - a question is answered in time all along (the longest wait is printed);
  - the kernel's heap is sound, and the second half has not taken more memory
    than the first: what grows with the work would be a leak.

  tools/test_soak_vm.py [--iso Banana_OS.iso] [--minutes 8] [--smp 4] [--mem 1536]
                        [--cpu MODEL] [--disk FILE: an installed system] [--only files,web,...]"""
import argparse, hashlib, http.server, os, random, re, shutil, socket, subprocess, sys, tempfile, threading, time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
ap.add_argument('--iso', default=str(ROOT / 'Banana_OS.iso'))
ap.add_argument('--minutes', type=float, default=8)
ap.add_argument('--smp', default='4')
ap.add_argument('--mem', default='1536')
KVM = os.access('/dev/kvm', os.R_OK | os.W_OK)
ap.add_argument('--cpu', default='host' if KVM else 'max,avx2=off')
ap.add_argument('--disk')
ap.add_argument('--only', default='files,pack,web,small,start,kill,windows')
ap.add_argument('--out', default=str(ROOT / 'build/logs/soak'))
a = ap.parse_args()
OUT = Path(a.out); OUT.mkdir(parents=True, exist_ok=True)
T = 1 if KVM else 6
bad = 0


def check(what, ok, more=''):
    global bad
    bad += not ok
    print(('PASS ' if ok else 'FAIL ') + what + ('' if ok else '\n     ' + str(more)[-1800:].replace('\n', '\n     ')), flush=True)


rnd = random.Random(7)
BIG = rnd.randbytes(12 << 20)
SMALL = [rnd.randbytes(rnd.randrange(1, 60000)) for _ in range(40)]


class Web(http.server.BaseHTTPRequestHandler):
    protocol_version = 'HTTP/1.1'

    def log_message(self, *x): pass

    def do_GET(self):
        p = self.path.strip('/')
        if p == 'big': d = BIG
        elif p == 'sums': d = ''.join(f'{hashlib.sha256(x).hexdigest()}  {i}\n' for i, x in enumerate(SMALL)).encode()
        elif p == 'go.sh': d = GO.encode()
        elif p.isdigit() and int(p) < len(SMALL): d = SMALL[int(p)]
        else: return self.send_error(404)
        self.send_response(200); self.send_header('Content-Length', str(len(d))); self.end_headers()
        try: self.wfile.write(d)
        except OSError: pass


web = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Web)
web.daemon_threads = True
threading.Thread(target=web.serve_forever, daemon=True).start()
URL = f'http://10.0.2.2:{web.server_port}'
BIGSUM = hashlib.sha256(BIG).hexdigest()

# the programs: go.sh NAME, each until /tmp/soak/stop is there
GO = r'''
cd /tmp/soak; me=$1; n=0; W=${WORK:-/tmp/soak}/$me; mkdir -p $W; cd $W
bad() { echo "$me, round $n: $*" >> /tmp/soak/errors; }
files() { rm -rf a b; mkdir a; cp -r /etc/. a 2>/dev/null; seq $((n * 7 + 5000)) > a/list; cp -r a b || bad "cp $?"
    diff -r a b > d 2>&1 || bad "a copy differs: $(head -c 300 d)"; mv b c$n && rm -rf c$n || bad "mv or rm"
    sort -rn a/list | sort -n | cmp - a/list || bad "sort"; }
pack() { rm -rf p q; mkdir p q; for i in 1 2 3 4 5 6; do head -c $((i * 90000)) /dev/urandom > p/$i; done; (cd p; sha256sum *) > sum
    tar cf - p | gzip -1 | gzip -d | tar xf - -C q || bad "tar: ${PIPESTATUS[*]}"; (cd q/p; sha256sum -c ../../sum > ../../d 2>&1) || bad "$(grep -v OK d | head -3)"; }
web() { curl -sS -o big URL/big 2> d; r=$?; s=$(sha256sum < big); [ "$s" = "BIGSUM  -" ] || bad "download: curl $r, $(stat -c %s big) bytes, $(head -c 200 d)"; rm -f big; }
small() { curl -sS -o sums URL/sums || bad "sums: curl $?"; for i in $(seq 0 39); do curl -sS -o $i URL/$i 2>> d & [ $((i % 8)) = 7 ] && wait; done; wait
    sha256sum -c sums > e 2>&1 || bad "$(grep -v OK e | head -3) $(tail -c 200 d)"; rm -f [0-9]* d; }
start() { for i in $(seq 60); do x=$(echo $i | sed 's/$/0/' | tr 0 1); [ "$x" = "$(printf %s $i | tr 0 1)1" ] || bad "a pipe of three: $x"; done
    for i in $(seq 30); do /bin/true & done; wait; (exit 7); [ $? = 7 ] || bad "exit code"; }
kill_() { for c in "sort -R /bin/bash" "curl -s -o x URL/big" "tar cf x /bin" "sha256sum /dev/zero" "sleep 100" "cp -r /etc x$n" "find / -name nothing"; do
        $c > /dev/null 2>&1 & p=$!; sleep 0.$((RANDOM % 9))$((RANDOM % 9)); s=$((RANDOM % 2 ? 9 : 15)); builtin kill -$s $p 2>/dev/null
        wait $p 2>/dev/null; r=$?; case $r in 0|1|9|23|137|143) ;; *) bad "$c: ended with $r after signal $s";; esac; done; rm -rf x*; }
windows() { for w in notepad files settings taskmgr calc; do p=$(type -P $w) && $p > /dev/null 2>&1 & done; sleep 8      # (-P: the program, not files() above)
    l=$(grep -E "^app [0-9]+ [0-9]+ [0-9]+ [0-9]{7,} (notepad|files|settings|taskmgr|calc)$" /proc/sysload | cut -d" " -f2,3 | tr " " _)    # (1 MB and more: not the command that asks for it)
    for i in $l; do taskctl end ${i%_*} > /dev/null 2>&1; done
    for k in $(seq 30); do sleep 1; o=; for i in $l; do o="$o$(grep -E "^app ${i/_/ } [0-9]+ [0-9]{7,} " /proc/sysload)"; done; [ -z "$o" ] && return; done; bad "still there 30 s after its end: $o"; }
f=$me; [ $me = kill ] && f=kill_
until [ -e /tmp/soak/stop ]; do n=$((n + 1)); $f; echo $n > /tmp/soak/$me.n; done
[ $me = windows ] && { sleep 5; for i in $(grep -E "^app .* (notepad|files|settings|taskmgr|calc)$" /proc/sysload | cut -d" " -f2); do taskctl end $i > /dev/null 2>&1; done; wait; }
cd /; rm -rf $W; echo "$me $n" >> /tmp/soak/done
'''.replace('BIGSUM', BIGSUM).replace('URL', URL)

TMP = Path(tempfile.mkdtemp(prefix='soak-'))
ser = TMP / 's'
cmd = ['qemu-system-x86_64', '-accel', 'kvm' if KVM else 'tcg,thread=multi', '-cpu', a.cpu, '-smp', a.smp, '-m', a.mem, '-vga', 'std', '-display', 'none',
       '-chardev', f'socket,id=s,path={ser},server=on,wait=off,logfile={OUT}/serial.log', '-serial', 'chardev:s', '-monitor', f'unix:{OUT}/mon,server,nowait',
       '-nic', 'user,model=e1000']
if a.disk:
    cmd += ['-drive', f'file={a.disk},if=none,id=d,snapshot=on', '-device', 'ahci,id=ah', '-device', 'ide-hd,drive=d,bus=ah.0', '-boot', 'c']
else: cmd += ['-cdrom', os.path.abspath(a.iso), '-boot', 'd']
q = subprocess.Popen(cmd, stderr=open(OUT / 'qemu.err', 'w'))
s = socket.socket(socket.AF_UNIX)
for _ in range(200):
    try: s.connect(str(ser)); break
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
    wait(rf'E{n}_42|{DEAD}', secs * T)
    return buf[buf.find('\n') + 1:]


def memory():
    t = sh('sync; echo 3 | doas tee /proc/sys/vm/drop_caches > /dev/null 2>&1; sleep 3; echo 3 | doas tee /proc/sys/vm/drop_caches > /dev/null 2>&1; cat /proc/meminfo; echo "tasks $(ls -d /proc/[0-9]* | wc -l)"; ps -eo rss,args | sort -rn | head -12')
    m = re.search(r'MemAvailable:\s+(\d+)', t)
    (OUT / f'memory-{len(seen)}.txt').write_text(t)
    return int(m[1]) >> 10 if m else -1


seen, slow = [], 0.0
JOBS = a.only.split(',')


def half(minutes, name):
    """everything at work for so long, then all of it ended; what memory is left"""
    global slow
    sh('rm -f /tmp/soak/stop /tmp/soak/done; for j in %s; do WORK=%s bash /tmp/soak/go.sh $j > /tmp/soak/$j.out 2>&1 & done' % (' '.join(JOBS), '/tmp/soak' if not a.disk else '/var/tmp/soak'))
    end = time.time() + minutes * 60
    while time.time() < end:
        time.sleep(5)
        t0 = time.time(); t = sh('cat /proc/uptime; cat /tmp/soak/errors 2>/dev/null | wc -l', 60)
        if not re.search(rf'E{n}_42', t) or re.search(DEAD, t):
            wait(r'halted|Rebooting|\Z(?!)', 10)
            check(f'{name}: the system answers', False, f'after {minutes * 60 - (end - t0):.0f} s:\n' + buf[-1500:]); return False
        slow = max(slow, time.time() - t0)
    t = sh('touch /tmp/soak/stop; for i in $(seq 600); do [ "$(wc -l < /tmp/soak/done 2>/dev/null)" = %d ] && break; sleep 0.5; done; wait; cat /tmp/soak/done; ls /tmp/soak' % len(JOBS), 300)
    left = [j for j in JOBS if not re.search(rf'^{j} \d+$', t, re.M)]
    check(f'{name}: all of them ended ({", ".join(" ".join(x) for x in re.findall(r"^(" + "|".join(JOBS) + r") (\d+)$", t, re.M))} rounds)', not left, t + sh('ps -eo pid,stat,wchan,args | tail -40'))
    return not left


try:
    check('it starts', wait(r'(banana|root)@banana-os.*[$#] $', 200 * T), buf[-600:])
    sh('stty -echo; for i in $(seq 100); do ifconfig | grep -q "inet 10.0.2.15" && break; sleep 0.1; done; mkdir -p /tmp/soak /var/tmp/soak; curl -sS -o /tmp/soak/go.sh %s/go.sh' % URL, 90)
    if 'windows' in JOBS: sh('startx; sleep 10', 60)
    t = sh('dmesg | tail -1 | cut -c1-16')
    ok = half(a.minutes / 2, 'first half')
    if ok: seen.append(memory())
    ok = ok and half(a.minutes / 2, 'second half')
    if ok:
        seen.append(memory())
        t = sh('cat /tmp/soak/errors 2>/dev/null | head -40')
        check('nothing went wrong in the programs', ', round' not in t, t)
        t = sh('dmesg | grep -iE "fault|panic|overrun|kernel bug|corrupt|BUG|stuck|lockup|timed out" > /tmp/said; echo "lines $(wc -l < /tmp/said)"; head -20 /tmp/said')
        check('the kernel has nothing to say', re.search(r'^lines 0$', t, re.M), t)
        t = sh('doas selftest heap', 120)
        check('the kernel\'s heap is sound', re.search(r'ok\b.*heap is sound', t), t)       # (its speeds are another test's)
        check(f'no memory is lost ({seen[0]} MB available after the first half, {seen[1]} after the second)', seen[0] - seen[1] < 12, (OUT / 'memory-0.txt').read_text() + (OUT / 'memory-1.txt').read_text())
        print(f'     the longest wait for an answer: {slow:.1f} s', flush=True)
finally:
    q.kill(); q.wait(); shutil.rmtree(TMP, ignore_errors=True)
print(f'soak: {bad} failed; log: {OUT}/serial.log')
sys.exit(1 if bad else 0)

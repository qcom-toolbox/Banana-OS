#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""ping in ring 3 (iputils', ports/iputils), in QEMU (2 cores, user
networking: 10.0.2.2 answers echo requests), as the user banana - no rights:
  - /bin/ping is iputils'; it takes an ICMP echo socket (kernel/usock.c);
  - ping -c 3 10.0.2.2: 3 replies with their TTL and time, 0% loss, exit 0;
  - -s 1000: 1008-byte replies; -q: the summary only;
  - two at once (two identifiers): each gets its own 3 replies;
  - 127.0.0.1: the machine answers itself;
  - an address nobody has (10.0.2.99, -W 1): 100% loss, exit 1;
  - ping -6: no IPv6 socket for apps ("Address family not supported"), exit 2;
  - the round trip to 10.0.2.2, 10 requests (-i 0.2).
--before: an older build (the kernel's ping, through kcmd): -c 3 and the
round trip."""
import argparse, re, subprocess, sys
from pathlib import Path

root = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser(description=__doc__)
ap.add_argument('--iso', default='Banana_OS.iso')
ap.add_argument('--before', action='store_true')
a = ap.parse_args()
out = root / 'build/logs/ping'
out.mkdir(parents=True, exist_ok=True)
tag = Path(a.iso).stem + ('-before' if a.before else '')


def clean(p): return re.sub(r'\x1b\[[0-9;?]*[A-Za-z]', '', p.read_text(errors='replace')).replace('\r', '')


qemu = ['-accel', 'tcg,thread=multi', '-smp', '2', '-m', '2G', '-vga', 'std', '-cdrom', a.iso, '-boot', 'd']
if a.before:
    cmds = [
        'dhcp ## 10.0.2.15',
        'ping -c 3 10.0.2.2 2>&1 | sed "s/^/p3 /"; echo "rc-p3 ${PIPESTATUS[0]}"',
        'ping -c 10 10.0.2.2 2>&1 | sed "s/^/p10 /"',
    ]
else:
    cmds = [
        'dhcp ## 10.0.2.15',
        'ls -l /bin/ping | sed "s/^/bin /"; id -un | sed "s/^/user /"',
        'ping -c 3 10.0.2.2 2>&1 | sed "s/^/p3 /"; echo "rc-p3 ${PIPESTATUS[0]}"',
        'ping -c 2 -s 1000 10.0.2.2 2>&1 | sed "s/^/big /"',
        'ping -q -c 2 10.0.2.2 2>&1 | sed "s/^/q /"',
        '(ping -c 3 10.0.2.2 > /tmp/pa.txt 2>&1 &); ping -c 3 10.0.2.2 > /tmp/pb.txt 2>&1; sleep 2; '
        'echo "two $(grep -c "bytes from" /tmp/pa.txt) $(grep -c "bytes from" /tmp/pb.txt)"',
        'ping -c 2 127.0.0.1 2>&1 | sed "s/^/lo /"; echo "rc-lo ${PIPESTATUS[0]}"',
        'ping -c 2 -W 1 10.0.2.99 2>&1 | sed "s/^/none /"; echo "rc-none ${PIPESTATUS[0]}"',
        'ping -6 -c 1 ::1 2>&1 | sed "s/^/six /"; echo "rc-six ${PIPESTATUS[0]}"',
        'ping -c 10 -i 0.2 10.0.2.2 2>&1 | sed "s/^/p10 /"',
    ]
log = out / f'{tag}.log'
args = [sys.executable, 'tools/serialtest.py', '--log', str(log), '--boot-timeout', '900', '--timeout', '180']
for c in cmds: args += ['--cmd', c]
subprocess.run(args + ['--'] + qemu, cwd=root, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
t = clean(log)


def has(rx): return re.search(rx, t) is not None


if a.before:
    checks = [('the kernel\'s ping: 3 replies', len(re.findall(r'\np3 .*10\.0\.2\.2', t)) >= 3)]
else:
    checks = [
        ("/bin/ping is iputils', run by a user", has(r'\nbin .*/bin/ping -> /apps/iputils/') and has(r'\nuser banana\n')),
        ('ping -c 3: 3 replies with TTL and time, 0% loss, exit 0',
         len(re.findall(r'\np3 64 bytes from 10\.0\.2\.2: icmp_seq=\d ttl=\d+ time=[0-9.]+ ms', t)) == 3
         and has(r'\np3 3 packets transmitted, 3 received, 0% packet loss') and has(r'\nrc-p3 0\n')),
        ('-s 1000: 1008-byte replies', len(re.findall(r'\nbig 1008 bytes from 10\.0\.2\.2', t)) == 2),
        ('-q: the summary only', has(r'\nq 2 packets transmitted, 2 received') and not has(r'\nq \d+ bytes from')),
        ('two at once: each its own replies', has(r'\ntwo 3 3\n')),
        ('127.0.0.1 answers', len(re.findall(r'\nlo 64 bytes from 127\.0\.0\.1', t)) == 2 and has(r'\nrc-lo 0\n')),
        ('nobody there: 100% loss, exit 1', has(r'\nnone 2 packets transmitted, 0 received.*100% packet loss') and has(r'\nrc-none 1\n')),
        ('-6: no IPv6 for apps, exit 2', has(r'\nsix .*(IPv6|Address family not supported)') and has(r'\nrc-six 2\n')),
    ]
bad = 0
for name, ok in checks:
    bad += not ok
    print(('PASS ' if ok else 'FAIL ') + name)
for rx in [r'\np10 rtt .*', r'\np10 .*packets transmitted.*', r'\np3 rtt .*', r'\np3 .*packets transmitted.*']:
    for m in re.finditer(rx, t):
        print('  ' + m.group(0).strip())
print(f'log: {log}')
sys.exit(1 if bad else 0)

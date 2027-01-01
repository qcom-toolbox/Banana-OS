#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The network stack (net/net.c, arp.c, ip.c, ipv6.c, icmp.c, udp.c, tcp.c, dhcp.c, dns.c, firewall.c)
against frames that lie: tools/tests/net_fuzz.c, on this PC, with AddressSanitizer and UBSan.

usage: tools/test_net_fuzz.py [--seed N] [--runs N] [--frames N]
  --runs     so many runs at once, each with its own seed (4)
  --frames   in each (300000)"""
import argparse, os, shlex, subprocess, sys
from pathlib import Path

root = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
ap.add_argument('--seed', type=int, default=1)
ap.add_argument('--runs', type=int, default=4)
ap.add_argument('--frames', type=int, default=300000)
a = ap.parse_args()

out = root / 'build/test/net_fuzz'
out.mkdir(parents=True, exist_ok=True)
flags = ['-std=gnu11', '-O1', '-g', '-Wall', '-Wextra', '-ffunction-sections', '-fdata-sections', *(f'-I{d}' for d in 'kernel drivers gpu fs gui web net'.split()),
         '-include', 'web/test/shim/types.h', '-fsanitize=address,undefined', '-fno-sanitize-recover=all', '-fno-omit-frame-pointer', '-fno-pie', '-no-pie']
cc = shlex.split(os.environ.get('CC', 'cc'))
objs, jobs = [], []
# (dhcp.c: a program's on 64 bits; dns.c whole: the kernel asks a program there)
for src, more in (*((f'net/{n}.c', []) for n in 'net arp ip ipv6 icmp udp tcp firewall netpolicy'.split()), ('net/dhcp.c', ['-DBANANA_USER_WORKER']),
                  ('net/dns.c', ['-DDNS_WHOLE']), ('tools/tests/host_locks.c', []), ('tools/tests/net_fuzz.c', ['-Werror'])):
    objs.append(str(out / (Path(src).stem + '.o')))
    jobs.append(subprocess.Popen([*cc, *flags, *more, '-c', src, '-o', objs[-1]], cwd=root))
if any([j.wait() for j in jobs]): sys.exit('net_fuzz: does not compile')
exe = out / 'net_fuzz'
subprocess.run([*cc, *flags, *objs, '-Wl,--gc-sections', '-o', str(exe)], cwd=root, check=True)

runs = [(s, subprocess.Popen([str(exe), str(s), str(a.frames)], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)) for s in range(a.seed, a.seed + a.runs)]
bad = 0
for s, p in runs:
    t = p.communicate()[0]
    print('\n'.join(t.splitlines()[:60]))
    if p.returncode:
        bad += 1
        print(f'FAILED ({p.returncode}{", it never ended" if p.returncode == -14 else ""}); again: {exe} {s} {a.frames}')
sys.exit(1 if bad else 0)

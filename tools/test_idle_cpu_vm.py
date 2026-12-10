#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""What idle servers cost (64-bit, in QEMU): the processor time all cores
were busy during 20 s with nothing started, then during 20 s with OpenSSH,
Apache and the RDP server started and no one connected, from /proc/stat;
and each process's own time (/proc/PID/stat) in the second window.
  --max-pct N: fail if the servers add more than N % of one core."""
import argparse, re, subprocess, sys
from pathlib import Path

root = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser(description=__doc__)
ap.add_argument('--iso', default='Banana_OS.iso')
ap.add_argument('--smp', default='2')
ap.add_argument('--secs', type=int, default=20)
ap.add_argument('--max-pct', type=float, default=None)
ap.add_argument('--servers', default='sshd httpd rdpd')
a = ap.parse_args()
out = root / 'build/logs/idlecpu'
out.mkdir(parents=True, exist_ok=True)
S = a.secs
PST = 'for d in /proc/[0-9]*; do echo "pst-$1 $(cat $d/stat 2>/dev/null)"; done'
US = '${EPOCHREALTIME/./}'
ST = 'grep -E "^(cpu|ctxt) " /proc/stat | tr "\\n" " " | sed "s/^/st-$1 /"; echo'
win = lambda tag: (f'{ST.replace("$1", tag + "a")}; {PST.replace("$1", tag + "a")}; '
                   f'sleep {S}; {ST.replace("$1", tag + "b")}; {PST.replace("$1", tag + "b")}; '
                   f'for i in 1 2 3 4 5; do s={US}; sha256sum big.bin > /dev/null; echo "sha-{tag} $(( {US} - s ))"; done')
cmds = ['head -c 1000000 /dev/urandom > big.bin; sleep 10', win('base')]
cmds += [f'doas {s} start 2>&1 | tail -1 | sed "s/^/start-{s}: /"' for s in a.servers.split()]
cmds += ['sleep 5', win('srv')]
cmds += [f'doas {s} stop > /dev/null 2>&1' for s in a.servers.split()]
qemu = ['-accel', 'tcg,thread=multi', '-smp', a.smp, '-m', '2G', '-vga', 'std', '-cdrom', a.iso, '-boot', 'd',
        '-nic', 'user,model=e1000']
log = out / (Path(a.iso).stem + '-serial.log')
args = [sys.executable, 'tools/serialtest.py', '--log', str(log), '--boot-timeout', '900', '--timeout', str(4 * S + 200)]
for c in cmds: args += ['--cmd', c]
subprocess.run(args + ['--'] + qemu, cwd=root, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
text = re.sub(r'\x1b\[[0-9;?]*[A-Za-z]', '', log.read_text(errors='replace')).replace('\r', '')

def cpu(tag):
    m = re.search(rf'^st-{tag} cpu +(\d+) \d+ \d+ (\d+).*?ctxt (\d+)', text, re.M)
    return (int(m[1]), int(m[2]), int(m[3])) if m else None
def procs(tag):
    d = {}
    for m in re.finditer(rf'^pst-{tag} (\d+) \((.*?)\) \S+ (.*)$', text, re.M):
        f = m[3].split()
        d[int(m[1])] = (m[2], int(f[10]) + int(f[11]))           # utime + stime (ticks)
    return d
res, ok = {}, True
for t in ('base', 'srv'):
    x, y = cpu(t + 'a'), cpu(t + 'b')
    if not x or not y: print(f'FAIL no /proc/stat for {t}'); ok = False; continue
    busy, idle = y[0] - x[0], y[1] - x[1]
    res[t] = 100.0 * busy / (busy + idle) * int(a.smp)          # % of one core
    sw = (y[2] - x[2]) / S
    sha = sorted(int(v) for v in re.findall(rf'^sha-{t} (\d+)', text, re.M))
    shams = sha[len(sha) // 2] / 1000 if sha else 0
    res[t + 'sw'], res[t + 'sha'] = sw, shams
    print(f'{t}: busy {busy} of {busy + idle} ticks = {res[t]:.1f} % of one core; {sw:.0f} task switches/s; '
          f'sha256sum of 1 MB {shams:.0f} ms (median of {len(sha)})')
for m in re.finditer(r'^start-(\S+): (.*)$', text, re.M): print(f'  {m[1]} start: {m[2]}')
pa, pb = procs('srva'), procs('srvb')
top = sorted(((pb[p][1] - pa[p][1], pb[p][0], p) for p in pb if p in pa), reverse=True)
for dt, n, p in top[:8]: print(f'  pid {p} {n}: {dt} ticks ({100.0 * dt / (S * 100):.1f} %)')
if 'base' in res and 'srv' in res:
    add = res['srv'] - res['base']
    print(f'servers add {add:.1f} % of one core, {res["srvsw"] - res["basesw"]:.0f} switches/s, '
          f'sha256sum {100.0 * (res["srvsha"] / res["basesha"] - 1) if res["basesha"] else 0:+.0f} %')
    if a.max_pct is not None and add > a.max_pct: print(f'FAIL over {a.max_pct} %'); ok = False
print('PASS' if ok else 'FAIL')
sys.exit(0 if ok else 1)

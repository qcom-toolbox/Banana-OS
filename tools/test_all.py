#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The whole OS tested in one go: the host tests (Linux, no VM), the ext4
suite, then every VM test (tools/test_all_vm.py) on the image, with one report.

  tools/test_all.py                         all of it, on Banana_OS.iso
  tools/test_all.py --host                  only the host tests (a few minutes, no QEMU)
  tools/test_all.py --vm --jobs 2           only the VM tests, two QEMUs at once
  tools/test_all.py --only tcp,ext4,ping    by name (host tests: the part after test_)
  tools/test_all.py --skip kheap,ladybird   leave some out
  tools/test_all.py --list                  what would run

Host tests: each tools/test_NAME.py that is not a VM test (*_vm.py) and runs
without arguments; a new one is picked up without being listed here. The ext4
suite: tools/ext4test/run.sh (needs e2fsprogs). VM tests: as tools/test_all_vm.py
runs them (its options --iso, --jobs, --with, --timeout go to it).
Logs: build/logs/all/; the report: build/logs/all/report.md.
Exit code 0 when everything passed."""
import argparse, concurrent.futures, os, re, subprocess, sys, time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / 'build/logs/all'

# host tests not run by name alone: name -> why (they run elsewhere)
NOT_ALONE = {
    'bash_exec': 'run by the Makefile with the bash port it checks',
    'all_vm': 'the VM stage below',
}
# host tests that take long: their own time limit (seconds)
SLOW = {'kheap': 1800, 'browser': 900, 'malloc': 900, 'tcp': 900}


def host_tests():
    tests = []
    for f in sorted((ROOT / 'tools').glob('test_*.py')):
        name = f.stem[len('test_'):]
        if name.endswith('_vm') or name == 'all' or name in NOT_ALONE: continue
        tests.append((name, [sys.executable, str(f)], SLOW.get(name, 600)))
    tests.append(('ext4', ['sh', str(ROOT / 'tools/ext4test/run.sh')], 1800))
    return tests


def picked(name, want, skip):
    return (not want or any(w in name for w in want)) and not any(s in name for s in skip)


def run_host(name, cmd, limit):
    log = OUT / f'host-{name}.log'
    t0 = time.monotonic()
    with open(log, 'w') as lf:
        lf.write('$ ' + ' '.join(cmd) + '\n')
        lf.flush()
        try:
            rc = subprocess.run(cmd, cwd=ROOT, stdout=lf, stderr=subprocess.STDOUT, timeout=limit).returncode
        except subprocess.TimeoutExpired:
            rc = 'timeout'
    text = log.read_text(errors='replace')
    fails = re.findall(r'^\s*(?:FAIL|FAILED)[: ]\s*(.*)$', text, re.M)
    return name, rc, time.monotonic() - t0, fails, log


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--host', action='store_true', help='only the host tests')
    ap.add_argument('--vm', action='store_true', help='only the VM tests')
    ap.add_argument('--iso', default=str(ROOT / 'Banana_OS.iso'))
    ap.add_argument('--jobs', type=int, default=1, help='VM tests at once')
    ap.add_argument('--host-jobs', type=int, default=max(1, (os.cpu_count() or 2) // 2), help='host tests at once')
    ap.add_argument('--only', default='')
    ap.add_argument('--skip', default='')
    ap.add_argument('--with', dest='extra', default='')
    ap.add_argument('--timeout', type=int, default=5400, help='seconds for each VM test')
    ap.add_argument('--list', action='store_true')
    a = ap.parse_args()
    want = [w for w in a.only.split(',') if w]
    skip = [w for w in a.skip.split(',') if w]
    do_host, do_vm = not a.vm or a.host, not a.host or a.vm
    hosts = [t for t in host_tests() if picked(t[0], want, skip)] if do_host else []
    vm_args = ['--iso', a.iso, '--jobs', str(a.jobs), '--timeout', str(a.timeout)]
    for k, v in (('--only', a.only), ('--skip', a.skip), ('--with', a.extra)):
        if v: vm_args += [k, v]
    vm_cmd = [sys.executable, str(ROOT / 'tools/test_all_vm.py')] + vm_args
    if a.list:
        if do_host:
            print(f'host tests ({len(hosts)}):')
            for name, cmd, limit in hosts: print(f'  {name:22} {" ".join(Path(c).name if "/" in c else c for c in cmd[1:])}')
            for name, why in NOT_ALONE.items(): print(f'  ({name}: {why})')
        if do_vm:
            print('VM tests:', flush=True)
            subprocess.run(vm_cmd + ['--list'], cwd=ROOT)
        return 0
    OUT.mkdir(parents=True, exist_ok=True)
    t_start = time.monotonic()
    host_res = []
    if hosts:
        print(f'== host tests: {len(hosts)}, {a.host_jobs} at a time', flush=True)
        with concurrent.futures.ThreadPoolExecutor(max_workers=a.host_jobs) as ex:
            for name, rc, sec, fails, log in ex.map(lambda t: run_host(*t), hosts):
                ok = rc == 0
                print(f'{"PASS" if ok else "FAIL"} {name:22} {sec:6.0f} s' + ('' if ok else f'  (rc {rc}; {log.relative_to(ROOT)})'), flush=True)
                for x in fails[:3]: print(f'       {x.strip()[:150]}')
                host_res.append((name, ok, rc, sec, fails))
    vm_rc, vm_summary = None, ''
    if do_vm:
        if not Path(a.iso).exists():
            print(f'== VM tests: no image at {a.iso} (make it with `make`)')
            vm_rc = 'no image'
        else:
            print(f'== VM tests on {a.iso}', flush=True)
            vm_rc = subprocess.run(vm_cmd, cwd=ROOT).returncode
            s = OUT / 'summary.md'
            vm_summary = s.read_text(errors='replace') if s.exists() else ''
    bad_host = [r for r in host_res if not r[1]]
    with open(OUT / 'report.md', 'w') as r:
        r.write(f'# Banana OS: the whole OS tested\n\n{time.strftime("%Y-%m-%d %H:%M")}, {(time.monotonic() - t_start) / 60:.0f} min\n\n')
        if host_res:
            r.write(f'## Host tests: {len(host_res) - len(bad_host)} of {len(host_res)} passed\n\n| test | result | time |\n|---|---|---|\n')
            for name, ok, rc, sec, fails in host_res:
                r.write(f'| {name} | {"pass" if ok else "FAIL (" + str(rc) + ")"} | {sec:.0f} s |\n')
            r.write('\n')
        if do_vm:
            r.write(vm_summary.replace('# VM tests', '## VM tests') if vm_summary else f'## VM tests: not run ({vm_rc})\n')
    ok = not bad_host and vm_rc in (None, 0)
    print(f'== {"all passed" if ok else "FAILED"}: host {len(host_res) - len(bad_host)}/{len(host_res)}'
          + (f', VM {"passed" if vm_rc == 0 else "failed (" + str(vm_rc) + ")"}' if do_vm else '')
          + f'; report: {(OUT / "report.md").relative_to(ROOT)}')
    return 0 if ok else 1


if __name__ == '__main__':
    sys.exit(main())

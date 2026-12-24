#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Every VM test of Banana OS in one go: each tools/test_*_vm.py (QEMU) on an
image, a few at a time, with a log each and a summary.

  tools/test_all_vm.py                      every test, one at a time, on Banana_OS.iso
  tools/test_all_vm.py --iso X --jobs 2     two QEMUs at once (each takes 2-4 cores, 1-3 GiB)
  tools/test_all_vm.py --only ping,lspci    by name (the part between test_ and _vm)
  tools/test_all_vm.py --skip ladybird      leave some out
  tools/test_all_vm.py --list               what would run

A new tools/test_NAME_vm.py is run without being listed here; RUNS below
gives the ones that need arguments of their own (or more than one run).
Logs: build/logs/all/NAME.log; the summary: build/logs/all/summary.md.
Exit code 0 when every test passed."""
import argparse, concurrent.futures, os, re, subprocess, sys, time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
# name -> the runs: (label, extra arguments); None: only with --with NAME
RUNS = {
    'os': [('os-64', []), ('os-32', ['--32'])],
    'network': [('network-e1000', ['--model', 'e1000'])],
    'ladybird_deps': None,                  # (needs the Ladybird dependency build: tools/test_ladybird_deps_vm.py)
}


# run -> what the image must have, or the test is skipped (not failed)
NEEDS = {'ladybird': '/system/apps/ladybird',                # (an image made with LADYBIRD_DIR)
         'os-32': '/boot/kernel.bin', 'desktop32': '/boot/kernel.bin'}       # (Banana_OS-32.iso, or FULL=1)


def image_has(iso, path):
    r = subprocess.run(['xorriso', '-indev', iso, '-find', path, '-maxdepth', '0'],
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    return r.returncode == 0


def last_times():
    """What each test took the last time, from the summary: the longest are
    started first, so that none is left alone at the end."""
    try: text = (ROOT / 'build/logs/all/summary.md').read_text()
    except OSError: return {}
    return {m[1]: int(m[2]) for m in re.finditer(r'^\| (\S+) \| [^|]* \| (\d+) s \|', text, re.M)}


def discover():
    runs = []
    for f in sorted((ROOT / 'tools').glob('test_*_vm.py')):
        name = f.name[len('test_'):-len('_vm.py')]
        if name == 'all': continue
        takes_iso = '--iso' in f.read_text(errors='replace')
        for label, extra in (RUNS[name] if name in RUNS and RUNS[name] is not None else
                             [] if name in RUNS else [(name, [])]):
            runs.append((label, name, f, extra, takes_iso))
    return runs


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--iso', default=str(ROOT / 'Banana_OS.iso'))
    ap.add_argument('--jobs', type=int, default=1)
    ap.add_argument('--only', default='', help='comma-separated names (or parts of them)')
    ap.add_argument('--skip', default='', help='comma-separated names (or parts of them)')
    ap.add_argument('--with', dest='extra', default='', help='also these (ladybird_deps)')
    ap.add_argument('--timeout', type=int, default=5400, help='seconds for each test')
    ap.add_argument('--list', action='store_true')
    a = ap.parse_args()
    iso = str(Path(a.iso).resolve())
    runs = discover()
    for name in filter(None, a.extra.split(',')):
        f = ROOT / 'tools' / f'test_{name}_vm.py'
        if f.exists(): runs.append((name, name, f, [], '--iso' in f.read_text(errors='replace')))
    want = [w for w in a.only.split(',') if w]
    skip = [w for w in a.skip.split(',') if w]
    runs = [r for r in runs if (not want or any(w in r[0] for w in want)) and not any(s in r[0] for s in skip)]
    if a.list:
        for label, _, f, extra, takes_iso in runs:
            print(f'{label:22} {f.relative_to(ROOT)} {" ".join(extra)}' + ('' if takes_iso else '   (its own image: Banana_OS.iso)'))
        return 0
    if a.jobs > 1:
        took = last_times()
        runs.sort(key=lambda r: -took.get(r[0], 0))
    skipped = [r for r in runs if r[0] in NEEDS and not image_has(iso, NEEDS[r[0]])]
    runs = [r for r in runs if r not in skipped]
    for r in skipped:
        print(f'SKIP {r[0]:22} (the image has no {NEEDS[r[0]]})')
    out = ROOT / 'build/logs/all'
    out.mkdir(parents=True, exist_ok=True)

    def run(r):
        label, _, f, extra, takes_iso = r
        cmd = [sys.executable, str(f)] + (['--iso', iso] if takes_iso else []) + extra
        log = out / f'{label}.log'
        t0 = time.monotonic()
        with open(log, 'w') as lf:
            lf.write('$ ' + ' '.join(cmd) + '\n')
            lf.flush()
            try:
                rc = subprocess.run(cmd, cwd=ROOT, stdout=lf, stderr=subprocess.STDOUT, timeout=a.timeout).returncode
            except subprocess.TimeoutExpired:
                rc = 'timeout'
        text = log.read_text(errors='replace')
        fails = re.findall(r'^\s*FAIL\s+(.*)$', text, re.M)
        passes = len(re.findall(r'^\s*(?:PASS|ok)\s', text, re.M))
        return label, rc, time.monotonic() - t0, passes, fails, log

    print(f'{len(runs)} tests on {iso}, {a.jobs} at a time; logs in {out.relative_to(ROOT)}', flush=True)
    results = []
    with concurrent.futures.ThreadPoolExecutor(max_workers=max(1, a.jobs)) as ex:
        for label, rc, sec, passes, fails, log in ex.map(run, runs):
            ok = rc == 0
            print(f'{"PASS" if ok else "FAIL"} {label:22} {sec:6.0f} s  ({passes} ok{", " + str(len(fails)) + " failed" if fails else ""}'
                  f'{", rc " + str(rc) if not ok else ""})', flush=True)
            for x in fails[:5]: print(f'       {x.strip()[:150]}')
            results.append((label, ok, rc, sec, passes, fails))
    bad = [r for r in results if not r[1]]
    with open(out / 'summary.md', 'w') as s:
        s.write(f'# VM tests: {len(results) - len(bad)} of {len(results)} passed\n\nImage: `{iso}`\n\n| test | result | time | checks ok | failed |\n|---|---|---|---|---|\n')
        for r in skipped:
            s.write(f'| {r[0]} | skipped: the image has no {NEEDS[r[0]]} | | | |\n')
        for label, ok, rc, sec, passes, fails in results:
            s.write(f'| {label} | {"pass" if ok else "FAIL (" + str(rc) + ")"} | {sec:.0f} s | {passes} | '
                    + '; '.join(x.strip()[:80].replace('|', '/') for x in fails[:3]) + ' |\n')
    print(f'{len(results) - len(bad)} of {len(results)} passed; summary: {(out / "summary.md").relative_to(ROOT)}')
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())

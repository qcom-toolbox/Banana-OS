#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""An installed system updated from the live CD, in QEMU (UEFI, NVMe, 4
cores - as issue 54's machine):
  - installs --iso onto a blank disk (sysinstall), then boots the live CD
    of --update (default: the same ISO) with the disk and runs `sysinstall
    update`: the system written again, the apps that changed unpacked at
    the next start;
  - the first start from the disk after it: the apps unpacked and read back
    from the disk (none "did not read back"), no app crashed, no kernel
    stop, the shell answers (build 472 stopped on every such start: the
    desktop let in during the unpacking);
  - with --update an all-in-one image (Banana_OS-full.iso): its Java, from
    the image the update left in the disk's boot area, is installed at
    that start (/usr/java, `java -version`) - before, only a system
    updating itself got it ("java not found" in the Minecraft launcher);
  - numbers: the install's, the update's and that start's time."""
import argparse, os, re, shutil, subprocess, sys
from pathlib import Path

root = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser(description=__doc__)
ap.add_argument('--iso', default='Banana_OS.iso')
ap.add_argument('--update', default='', help='the ISO the update is made from (default: --iso)')
ap.add_argument('--smp', default='4')
ap.add_argument('--ovmf', default='/usr/share/OVMF/OVMF_CODE_4M.fd')
ap.add_argument('--ovmf-vars', default='/usr/share/OVMF/OVMF_VARS_4M.fd')
a = ap.parse_args()
upd = a.update or a.iso
out = root / 'build/logs/update'
out.mkdir(parents=True, exist_ok=True)
disk, vars_fd = out / 'disk.qcow2', out / 'vars.fd'
disk.unlink(missing_ok=True)
subprocess.run(['qemu-img', 'create', '-f', 'qcow2', str(disk), '16G'], check=True, stdout=subprocess.DEVNULL)
shutil.copy(a.ovmf_vars, vars_fd)
US = '${EPOCHREALTIME/./}'
S = '/proc/sysinstall'


def run(name, cmds, cd=None):
    q = ['-accel', 'tcg,thread=multi', '-smp', a.smp, '-m', '4G', '-vga', 'std',
         '-drive', f'if=pflash,format=raw,readonly=on,file={a.ovmf}',
         '-drive', f'if=pflash,format=raw,file={vars_fd}',
         '-drive', f'if=none,id=hd0,file={disk},format=qcow2', '-device', 'nvme,serial=banana0,drive=hd0,bootindex=1',
         '-nic', 'user,model=e1000']
    if cd:
        q += ['-drive', f'file={cd},media=cdrom,if=none,id=cd0', '-device', 'ide-cd,drive=cd0,bootindex=0']
    log = out / f'{name}.log'
    args = [sys.executable, 'tools/serialtest.py', '--log', str(log), '--boot-timeout', '900', '--timeout', '1500']
    for c in cmds: args += ['--cmd', c]
    subprocess.run(args + ['--'] + q, cwd=root, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    return re.sub(r'\x1b\[[0-9;?]*[A-Za-z]', '', log.read_text(errors='replace')).replace('\r', '')


t1 = run('install', ['sysinstall scan', f's={US}; sysinstall install 0 "EN (Default)" 1 0 0 0 0; until grep -q "^state 0 1 " {S} || '
                     f'[ $(( {US} - s )) -gt 1500000000 ]; do sleep 2; done; echo "install-us $(( {US} - s ))"',
                     f'grep -E "^result" {S} | sed "s/^/inst-/"'], cd=a.iso)
t2 = run('update', ['sysinstall scan', f's={US}; sysinstall update 0; until grep -q "^state 0 1 " {S} || '
                    f'[ $(( {US} - s )) -gt 1500000000 ]; do sleep 2; done; echo "update-us $(( {US} - s ))"',
                    f'grep -E "^result" {S} | sed "s/^/upd-/"'], cd=upd)
t3 = run('first-start', ['echo first-start-alive', 'ls /usr/java 2>&1 | head -3 | sed "s/^/java-dir /"',
                         'java -version 2>&1 | head -1 | sed "s/^/java-ver /"',
                         'grep -c "^" /proc/sysload | sed "s/^/sysload /"'])

def has(t, rx): return re.search(rx, t) is not None
import filecmp
same = filecmp.cmp(a.iso, upd, shallow=False)
full = 'EXTRAS/' in subprocess.run(['xorriso', '-indev', upd, '-find', '/EXTRAS'], capture_output=True, text=True).stdout
checks = [
    ('installed onto the blank disk', has(t1, r'install-us \d+') and has(t1, r'inst-result\s*\n')),
    ('the live CD updated the installed system', has(t2, r'update-us \d+') and has(t2, r'upd-result\s*\n')),
    # (the same image as installed: no app changed, nothing to unpack - the
    #  start must still check them, quietly)
    ('the first start: the apps unpacked again' if not same else 'the first start: the same apps, none unpacked',
     (has(t3, r'apps: (installed|upgraded) ') or has(t3, r'apps: built-in apps checked .*unpacked')) if not same
     else (has(t3, r'boot: built-in apps') and not has(t3, r'apps: .* (damaged|did not read back)'))),
    ('... and every one read back as written', 'did not read back' not in t3 and 'STILL reads back wrong' not in t3),
    ('no app crashed', 'app crashed' not in t3),
    ('no kernel stop', 'STOP CODE' not in t3 and 'PANIC' not in t3),
    ('the shell answers after it', 'first-start-alive\n' in t3),
]
if full:
    checks += [('the all-in-one image\'s Java installed from the boot area', has(t3, r'java-dir (LICENSES|jdk|lib|lwjgl)')),
               ('... and it runs', has(t3, r'java-ver openjdk version'))]
fails = 0
for name, ok in checks:
    print(('  ok    ' if ok else '  FAIL  ') + name)
    fails += not ok
for t in (t1, t2, t3):
    for rx in [r'install-us \d+', r'update-us \d+', r'apps: built-in apps checked in \d+ ms.*', r'extras: .*\(\d+ ms\)', r'boot: ready \(\d+ ms.*']:
        m = re.search(rx, t)
        if m: print('  ' + m.group(0))
print(f'update: {len(checks) - fails} passed, {fails} failed')
sys.exit(1 if fails else 0)

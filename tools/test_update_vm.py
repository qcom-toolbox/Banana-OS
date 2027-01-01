#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""An installed system updated from the live CD, in QEMU (UEFI, NVMe, 4
cores - as issue 54's machine):
  - installs --iso onto a blank disk (sysinstall), whose apps are copied to it
    as the last part; it is started once;
  - then boots the live CD of --update (default: the same ISO, with the apps
    on the disk made to look like another image's) with the disk and runs
    `sysinstall update`;
  - the first start from the disk after it: the apps are there at once, links
    to the image in the disk's boot area (apps/init/image.c); in the
    background each is copied to the disk and read back (apps/repod/image.c)
    until none but one too big for the disk is a link; no app crashed, no
    kernel stop, no task that kept a processor for seconds;
  - the start after that: the copies used, nothing to put in place, every
    file of theirs right (`pkg verify`); what was left in /tmp is gone;
  - with --update an all-in-one image (Banana_OS-full.iso): its Java is one
    of them (/usr/java, `java -version`);
  - numbers: the install's, the update's and the starts' times."""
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
t0 = run('before', [f's={US}; until grep -q "copied from the image to the disk" /var/log/repod.log || [ $(( {US} - s )) -gt 1200000000 ]; do sleep 3; done; sync; echo "before-alive"'] if a.update else [
    'echo "before-links $(find /apps -maxdepth 1 -type l | wc -l)"', 'grep "copied from the image" /var/log/repod.log',
    'doas sh -c \'for d in /apps/*/; do echo "tree 0" > $d/.builtin; done; echo x >> /var/lib/pkg/image\'; sync; echo "before-alive"'])
t2 = run('update', ['sysinstall scan', f's={US}; sysinstall update 0; until grep -q "^state 0 1 " {S} || '
                    f'[ $(( {US} - s )) -gt 1500000000 ]; do sleep 2; done; echo "update-us $(( {US} - s ))"',
                    f'grep -E "^result" {S} | sed "s/^/upd-/"'], cd=upd)
LEFT = 'find /apps -maxdepth 1 -type l | wc -l'
t3 = run('first-start', ['echo first-start-alive', f'echo "links $({LEFT}) of $(ls /apps | wc -l)"', 'bash --version | head -1', 'ls /usr/java 2>&1 | head -3 | sed "s/^/java-dir /"',
                         'java -version 2>&1 | head -1 | sed "s/^/java-ver /"',
                         # (each command and library is that of the image's app which has it last)
                         'declare -A W; while read -r a h l t; do [ "$h" = s ] && [ -e "/apps/$a" -o "$a" = - ] && W[$l]=$t; done < /system/links; n=0; '
                         'for l in "${!W[@]}"; do [ "$(readlink "$l")" = "${W[$l]}" ] || { echo "wrong-link $l"; n=$((n+1)); }; done; echo "links-wrong $n of ${#W[@]}"',
                         'grep -c "^" /proc/sysload | sed "s/^/sysload /"',
                         f'sleep 20; s={US}; apt install -y m4 > /dev/null; echo "apt-rc $? before-the-end $(grep -c "copied from the image to the disk" /var/log/repod.log) us $(( {US} - s ))"; echo "len(abc)" | m4',
                         f's={US}; until grep -q "copied from the image to the disk" /var/log/repod.log || [ $(( {US} - s )) -gt 1200000000 ]; do sleep 3; done; echo "copied-us $(( {US} - s ))"',
                         'cat /var/log/repod.log', 'test -d /apps/m4 -a ! -L /apps/m4 && echo m4-copied', f'echo "links-left $({LEFT}): $(find /apps -maxdepth 1 -type l | tr "\\n" " ")"', 'df -h / | tail -1',
                         # (what a crash leaves in /tmp: gone after the start)
                         'mkfifo /tmp/left-pipe; mkdir -p /tmp/left/dir; echo x > /tmp/left/dir/f; ln -s /etc/passwd /tmp/left/l; stat -c %a:%u:%g /tmp > ~/tmp-was; cat ~/tmp-was',
                         'cd; mkdir when; echo a > when/a; echo b > when/b; ln -s a when/l; stat -c %y when when/* > when-was; cat when-was',
                         # (a file deleted while it is open, at the moment the power goes)
                         '(cd; head -c 3000000 /dev/zero > left; exec 5<>left; rm left; exec sleep 3000) & sleep 2; sync',
                         'sleep 5; dmesg | grep "sched:" | sed "s/.*sched:/held:/"'])
t4 = run('second-start', ['echo second-start-alive', f'echo "links-left $({LEFT})"', 'pkg verify | tail -4', 'bash --version | head -1',
                          'java -version 2>&1 | head -1 | sed "s/^/java-ver /"', 'dmesg | grep "init:"', 'cat /var/log/init.log | tail -5',
                          'dmesg | grep "deleted while"',
                          'ls -A /tmp | grep -c "^left" | sed "s/^/tmp-left /"; stat -c %a:%u:%g /tmp | cmp - ~/tmp-was && echo tmp-same; rm ~/tmp-was; sleep 3; ls -d /var/old-tmp 2>&1 | sed "s/^/old-tmp /"; '
                          'grep -c root /etc/passwd | sed "s/^/passwd /"', 'cd; stat -c %y when when/* | cmp - when-was && echo dates-same; rm -r when when-was',
                          '(cd; head -c 3000000 /dev/urandom > da; cp da db; exec 3<>da; rm da; echo secret > dc; cmp db /dev/fd/3 && echo del-same; echo into >&3; '
                          'echo new > dn; exec 4<db; mv dn db; stat -L -c %h:%s /dev/fd/4; cat db dc; rm db dc) | tr "\\n" "+" | sed "s/^/deleted /"; fsck; echo "fsck-rc $?"'])

def has(t, rx): return re.search(rx, t) is not None
def num(t, rx):
    m = re.search(rx, t)
    return int(m.group(1)) if m else -1
full = 'java' in subprocess.run(['xorriso', '-indev', upd, '-find', '/system/apps', '-maxdepth', '1'], capture_output=True, text=True).stdout
held = max([int(m) for m in re.findall(r'\nheld: .* ran (\d+) ms', t3)] or [0])
checks = [
    ('installed onto the blank disk', has(t1, r'install-us \d+') and has(t1, r'inst-result\s*\n')),
    ('... with its apps: nothing to copy after its first start', a.update or has(t0, r'\nbefore-links 0\n')),
    ('the live CD updated the installed system', has(t2, r'update-us \d+') and has(t2, r'upd-result\s*\n')),
    ('the first start: the apps there at once, links to the image', num(t3, r'\nlinks (\d+) of') > 40 and has(t3, r"init: the system's apps are in place")),
    ('... their commands and libraries are the image\'s', num(t3, r'\nlinks-wrong (\d+) of \d\d\d') == 0),
    ('... and running from it', has(t3, r'\nGNU bash, version')),
    ('... then copied to the disk, all but one too big for it at most', has(t3, r'\d+ apps copied from the image to the disk') and 0 <= num(t3, r'\nlinks-left (\d+)') <= 1),
    ('... `apt install` meanwhile does not wait for the end of it, and its app is copied too', has(t3, r'\napt-rc 0 before-the-end 0 us \d+\n+3\n') and '\nm4-copied\n' in t3),
    ('... every one read back as written', not has(t3, r'did not read back|could not be copied|is damaged')),
    (f'... no task kept a processor for long meanwhile (at most {held} ms)', held < 5000),
    ('the start after it: from the copies', has(t4, r'\nlinks-left [01]\n') and has(t4, r'\nGNU bash, version') and 'second-start-alive\n' in t4),
    ('... every file of theirs right', has(t4, r', 0 damaged')),
    ('... a file open and deleted when the power went is given back', has(t4, r'ext4: 1 files deleted while they were open given back')),
    ('... files deleted or replaced while open stay theirs who have them', 'deleted del-same+0:3000000+new+secret+' in t4),
    ('... the dates of files are the same, to the nanosecond', '\ndates-same\n' in t4 and has(t3, r'\n20\d\d-\d\d-\d\d \d\d:\d\d:\d\d\.\d*[1-9]\d* ')),
    ('... /tmp starts empty, with the same owner and mode', '\ntmp-left 0\n' in t4 and '\ntmp-same\n' in t4 and has(t4, r'old-tmp .*No such file') and has(t4, r'\npasswd [1-9]')),
    ('... and the disk is right', 'fsck-rc 0' in t4),
    ('no app crashed', 'app crashed' not in t3 + t4),
    ('no kernel stop', not has(t3 + t4, r'STOP CODE|PANIC')),
    ('the shell answers after it', 'first-start-alive\n' in t3),
]
if full:
    checks += [('the all-in-one image\'s Java, from the boot area', has(t3, r'java-dir (LICENSES|jdk|lib|lwjgl)')),
               ('... it runs', has(t3, r'java-ver openjdk version')), ('... and from its copy', has(t4, r'java-ver openjdk version'))]
fails = 0
for name, ok in checks:
    print(('  ok    ' if ok else '  FAIL  ') + name)
    fails += not ok
for t in (t1, t0, t2, t3, t4):
    for rx in [r'install-us \d+', r'update-us \d+', r'apt-rc \d.*', r'init: the system.s apps are in place.*', r'\d+ apps copied from the image to the disk.*', r'boot: ready \(\d+ ms.*']:
        m = re.search(rx, t)
        if m: print('  ' + m.group(0))
print(f'update: {len(checks) - fails} passed, {fails} failed')
sys.exit(1 if fails else 0)

#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The desktop's commands that are programs (apps/desktools; docs/ABI.md, 5.2), on the live CD in QEMU.
In text mode first: theme, language, wallpaper, resolution, brightness, keyboardctl, clip, chsh, elevation,
homecompat. Then with the desktop: its windows (files, notepad, settings, taskmgr...), deskctl, notify,
screenshot, and what a user who is not the desktop's may not do.

    python3 tools/test_desktop_commands_vm.py --iso Banana_OS.iso [--part text|desktop]

Two machines at once, one for each half, unless --part names one."""
import argparse, os, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
def app(name): return 'n=0; until grep -q "^app .* %s$" /proc/sysload || [ $n = 60 ]; do sleep 1; n=$((n+1)); done; grep -c "^app .* %s$" /proc/sysload' % (name, name)

TEXT = [                                        # (command, text its output must have)
    ('theme', 'theme set NAME | show NAME'),
    ('theme list | grep -c "^\\*"', '1'),
    ('theme list | head -20', 'built in'),
    ('theme set nosuch; echo rc-$?', "no theme 'nosuch'"),
    ('t=$(theme list | sed -n "/^ .*built in/{s/^  //;s/  .*//;p;q;}"); theme set $t', 'Theme: '),
    ('theme list | grep "^\\*" | grep -qF "$t" && echo now-$?', 'now-0'),
    ('theme show | head -3', 'shadow    #'),
    ('cd /tmp; theme new "My Own" own.theme; ls -l own.theme', 'Wrote /tmp/own.theme'),
    ('theme check own.theme', '/tmp/own.theme: good - My Own'),
    ('theme install own.theme; theme set my own', 'Theme: My Own'),
    ('ls /usr/share/themes; stat -c %U /usr/share/themes/*wn*', 'root'),
    ('theme check /etc/passwd; echo rc-$?', 'rc-1'),
    ('theme nonsense; echo rc-$?', 'rc-2'),
    ('language', 'Language: English (en)'),
    ('language fr; language | head -1', 'Language: Fran'),
    ('language en', 'Language: English'),
    ('language xx; echo rc-$?', 'rc-2'),
    ('wallpaper | head -1', 'Current wallpaper: '),
    ('wallpaper list', '<- current'),
    ('wallpaper preset 2; wallpaper list | grep -n current', '3:'),
    ('wallpaper preset nosuch; echo rc-$?', 'rc-1'),
    ('wallpaper /etc/passwd; echo rc-$?', 'rc-1'),
    ('wallpaper nosuch.png; echo rc-$?', 'no such file: nosuch.png'),
    ('wallpaper reset', 'Current wallpaper: '),
    ('resolution', 'resolution: '),
    ('resolution 12x; echo rc-$?', 'rc-2'),
    ('resolution 1024x768; resolution | head -1', 'resolution: 1024x768'),
    ('resolution 123x45; echo rc-$?', 'rc-1'),
    ('brightness; echo rc-$?', 'no backlight'),
    ('keyboardctl', 'Current layout: '),
    ('keyboardctl nosuch; echo rc-$?', 'unknown layout: nosuch'),
    ('clip hello  "big  world"; clip -p', 'hello big  world'),
    ('printf "one\\ntwo\\n" | clip -; clip -p | wc -l', '2'),
    ('clip -l', 'hello big'),
    ('clip -c; clip -p; echo rc-$?', 'rc-0'),
    ('chsh', 'Default terminal shell: '),
    ('chsh -s /bin/zsh; chsh | head -1', 'Default terminal shell: /bin/zsh'),
    ('chsh fish; echo rc-$?', 'rc-1'),
    ('chsh bash', 'set to: bash'),
    ('homecompat', 'homecompat: '),
    ('homecompat on; homecompat skip bash', 'not for: '),
    ('homecompat | grep -c bash', '1'),
    ('homecompat unskip bash; homecompat off | head -1', 'homecompat: off'),
    ('elevation', 'desktop prompt: '),
    ('elevation remember 5; elevation', 'remembered for 5 minutes'),
    ('elevation remember 61; echo rc-$?', 'rc-2'),
    ('elevation remember 0 > /dev/null; elevation test; echo rc-$?', 'elevation: allowed'),          # (banana: by doas.conf, not asked)
    ('files; echo rc-$?', 'rc-1'),                                          # (no desktop yet)
    ('adduser --no-password bob | tail -1', 'uid 1001'),
    ("doas su bob -c 'sysadm hostname evil; homecompat on; elevation remember 9'; hostname; homecompat | head -1; elevation", 'homecompat: off'),
    ('elevation', 'remembered for 0 minutes'),
    ("doas su bob -c 'elevation test'; echo rc-$?", 'rc-1'),
    ('hostname', 'banana-os'),
    ("doas su bob -c 'echo sysadm hostname evil > /proc/deskctl'; hostname", 'Permission denied'),
    ("echo nonsense > /proc/deskctl; echo rc-$?", 'Invalid argument'),
    ('for c in deskctl taskctl guikeys sysconf sysadm fileop notify apps settings files browser notepad installer taskmgr diskmgmt.msc devmgmt.msc theme language wallpaper resolution brightness keyboardctl loadctl elevation homecompat clip screenshot chsh; do readlink /bin/$c; done | grep -c desktools', '28'),
]

DESKTOP = [
    ('startx; sleep 8', ''),
    ('adduser --no-password bob | tail -1', 'uid 1001'),
    ('files /usr/share; ' + app('files'), '1'),
    ('files /nosuch; echo rc-$?', 'no such folder'),
    ('cd /etc; notepad fstab; cd; ' + app('notepad'), '1'),
    ('settings about; ' + app('settings'), '1'),
    ('taskmgr; ' + app('taskmgr'), '1'),
    ('diskmgmt.msc; ' + app('diskmgr'), '1'),
    ('devmgmt.msc; ' + app('devmgr'), '1'),
    ("doas su bob -c 'files /; echo files-$?; settings; echo settings-$?; deskctl action lock; echo desk-$?; notify hi there; echo notify-$?'", 'settings-1'),
    ('notify Hello "from the test"; echo rc-$?', 'rc-0'),
    ('deskctl nonsense; echo rc-$?', 'rc-'),
    ('deskctl action nonsense; echo rc-$?', 'rc-1'),
    ('taskctl; echo rc-$?', 'rc-'),
    ('sysconf nonsense; echo rc-$?', 'rc-'),
    ('mkdir -p /tmp/shots; screenshot /tmp/shots; sleep 2; ls /tmp/shots | wc -l', '1'),
    ('apps; echo rc-$?', 'rc-0'),
    ('browser --engine', 'browser engine: '),
    ('wallpaper preset 3; theme set nord 2>&1; theme list | grep "^\\*"', '* '),
    ('doas deskctl nonsense > /dev/null 2>&1; settings --help | head -2', 'settings'),
]

ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
ap.add_argument('--iso', default='Banana_OS.iso')
ap.add_argument('--part', choices=['text', 'desktop'])
a = ap.parse_args()
out = os.path.join(HERE, '../build/logs/desktop_commands')
os.makedirs(out, exist_ok=True)

def start(name, checks):
    cmd = [sys.executable, os.path.join(HERE, 'serialtest.py'), '--log', os.path.join(out, name + '.log'), '--boot-timeout', '300', '--timeout', '120']
    for c, want in checks:
        cmd += ['--cmd', '%s ## %s' % (c, want) if want else c]
    cmd += ['--', '-accel', 'tcg,thread=multi', '-cpu', 'Nehalem', '-m', '2G', '-smp', '2', '-vga', 'std', '-nic', 'user,model=e1000', '-cdrom', a.iso, '-boot', 'd']
    f = open(os.path.join(out, name + '.txt'), 'w+')
    return name, f, subprocess.Popen(cmd, stdout=f, stderr=subprocess.STDOUT)

runs = [start(n, c) for n, c in (('text', TEXT), ('desktop', DESKTOP)) if a.part in (None, n)]
bad = 0
for name, f, p in runs:
    bad |= p.wait() != 0
    f.seek(0)
    print('── %s\n%s' % (name, f.read()))
sys.exit(bad)

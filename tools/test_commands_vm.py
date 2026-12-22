#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The system's commands that are programs, not the kernel's (docs/ABI.md, 5.2), on the live CD in QEMU:
help, man, apropos (apps/help); netstat, arp, route, nslookup, host (apps/nettools, from /proc/net);
lsusb, lsblk, sensors, boottime, sysinfo, proc_info, ram_info, gpu_info, hw_info, lsgpu, lsaudio, lscam, lsinput, disks,
sched, build (apps/hwinfo).

    python3 tools/test_commands_vm.py --iso Banana_OS.iso

QEMU's own network (10.0.2.0/24) is enough: nothing is asked of the Internet."""
import argparse, os, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
CHECKS = [                                      # (command, text its output must have)
    ('help | head -3', 'the commands, by topic'),
    ('man mount | head -2', 'mounted volumes'),
    ('apropos wifi', 'Wi-Fi discovery'),
    ('pkg --help | head -2', 'install and run apps'),
    ('netstat --help | head -2', 'connections and ports in use'),
    ('help nosuchthing; echo rc-$?', 'rc-1'),
    ('n=0; until grep -q nameserver /proc/net/pnp || [ $n = 30 ]; do sleep 1; n=$((n+1)); done; cat /proc/net/pnp', 'nameserver 10.0.2.3'),
    ('route', '0.0.0.0         10.0.2.2        0.0.0.0         UG    eth0'),
    ('netstat -r | tail -1', '10.0.2.0        0.0.0.0         255.255.255.0   U     eth0'),
    ('netstat -i | grep -c eth0', '1'),
    ('ping -c 1 10.0.2.2 > /dev/null; arp', '52:55:0a:00:02:02'),
    ('netstat -u', '0.0.0.0:68'),
    ('host localhost', '127.0.0.1'),
    ('nslookup; echo rc-$?', 'rc-2'),
    ('host nosuch.invalid; echo rc-$?', 'rc-1'),
    ('lsusb', 'QEMU USB Tablet'),
    ('lsusb', 'endpoint 81: absolute pointer'),
    ('lsblk', 'iso9660'),
    ('lsblk | grep -c "^usb0 .*disk"', '1'),
    ('sensors', 'No temperature sensor'),
    ('boottime | tail -1', 'the kernel to the last step:'),
    ('sysinfo', 'arch: x86_64'),
    ('sysinfo | tail -1', 'desktop: off'),
    ('proc_info', 'Vendor: GenuineIntel'),
    ('proc_info -c -t | wc -l', '2'),
    ('ram_info', 'Raw totals: total='),
    ('gpu_info -r', 'Resolution: '),
    ('hw_info', 'Keyboard layout: '),
    ('hw_info -z; echo rc-$?', 'rc-2'),
    ('build', 'Banana OS build'),
    ('lsgpu', 'QEMU / Bochs standard VGA'),
    ('lsgpu', 'presentation:'),
    ('lsaudio', 'sound card:'),
    ('lsaudio', 'microphone:'),
    ('lscam', 'camera: none'),
    ('lsinput', 'PS/2 controller: present'),
    ('disks', 'CD/DVD'),
    ('sched | grep -c "LONGEST  NAME"', '1'),
    ('neofetch --off | grep CPU', 'Nehalem'),
    ('for c in help man netstat arp route nslookup host lsusb lsblk sensors boottime sysinfo proc_info ram_info gpu_info hw_info lsgpu lsaudio lscam lsinput disks sched build; do readlink /bin/$c; done | grep -vc kcmd', '23'),
]

ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
ap.add_argument('--iso', default='Banana_OS.iso')
ap.add_argument('--log', default='build/logs/commands/serial.log')
a = ap.parse_args()
os.makedirs(os.path.dirname(os.path.abspath(a.log)), exist_ok=True)
stick = os.path.join(os.path.dirname(os.path.abspath(a.log)), 'stick.img')
with open(stick, 'wb') as f: f.truncate(8 << 20)
cmd = [sys.executable, os.path.join(HERE, 'serialtest.py'), '--log', a.log, '--boot-timeout', '300', '--timeout', '90']
for c, want in CHECKS:
    cmd += ['--cmd', '%s ## %s' % (c, want)]
cmd += ['--', '-accel', 'tcg', '-cpu', 'Nehalem', '-m', '1G', '-smp', '2', '-nic', 'user,model=e1000', '-cdrom', a.iso, '-boot', 'd',
        '-device', 'qemu-xhci', '-device', 'usb-tablet', '-drive', 'if=none,id=stick,format=raw,file=' + stick, '-device', 'usb-storage,drive=stick']
sys.exit(subprocess.run(cmd).returncode)

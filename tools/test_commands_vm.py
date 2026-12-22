#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The system's commands that are programs, not the kernel's (docs/ABI.md, 5.2), on the live CD in QEMU:
help, man, apropos (apps/help); netstat, arp, route, nslookup, host (apps/nettools, from /proc/net);
lsusb, lsblk, sensors, boottime, sysinfo, proc_info, ram_info, gpu_info, hw_info, lsgpu, lsaudio, lscam, lsinput, disks,
sched, build (apps/hwinfo); ifconfig, dhcp, ipv6, toggle6, firewall (apps/netconf) and
passwd, adduser, deluser, usermod, lsusers (apps/usertools), and who may use them.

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
    ('ifconfig', 'inet 10.0.2.15  netmask 255.255.255.0  gateway 10.0.2.2'),
    ('ifconfig nosuch0; echo rc-$?', 'rc-2'),
    ('firewall', 'Firewall: off'),
    ('id -u; echo on > /proc/net/firewall; echo rc-$?', 'rc-1'),            # (a user, not by doas: refused)
    ('firewall allow tcp 2222', 'allowed in, TCP: 2222'),
    ('firewall on', 'Firewall: on'),
    ('firewall log', 'Nothing blocked yet'),
    ("doas sh -c 'echo nonsense > /proc/net/firewall'; echo rc-$?", 'write error: Invalid argument'),
    ('echo x > /dev/full', 'write error: No space left on device'),
    ("doas sh -c 'echo off > /proc/net/firewall'; firewall", 'Firewall: off'),
    ('adduser --no-password --name "Bob B:c" bob', 'adduser: bob (uid 1001), home /home/bob'),
    ('grep ^bob: /etc/passwd', 'bob:x:1001:1001:Bob B c:/home/bob:/bin/bash'),
    ('doas stat -c "%a %U" /etc/passwd /etc/group /etc/shadow /home/bob /home/bob/Downloads | tr "\\n" "/"', '644 root/644 root/600 root/700 bob/755 bob/'),
    ('lsusers', 'bob              uid 1001  standard       no password  /home/bob'),
    ('adduser --no-password bob; echo rc-$?', 'that name is taken'),
    ('adduser --no-password "x:0:0"; echo rc-$?', 'rc-1'),
    ("doas su bob -c 'id; adduser --no-password eve; usermod --admin bob; deluser banana; passwd -d banana'; lsusers | wc -l", '2'),
    ("doas su bob -c 'echo x >> /etc/passwd; cat /etc/shadow'; echo rc-$?", 'rc-1'),
    ("doas su bob -c 'firewall on'; echo rc-$?; firewall", 'bob is not an administrator'),
    ("doas su bob -c 'firewall on; dhcp; ifconfig reset; toggle6' 2> /dev/null; firewall; ipv6", 'IPv6: off'),
    ("doas su bob -c 'echo on > /proc/net/ipv6'; echo rc-$?", 'rc-1'),
    ('firewall deny tcp 2222', 'allowed in, TCP: none'),
    ('ipv6 on; ipv6', 'scope link'),
    ('toggle6', 'IPv6: off'),
    ('ifconfig 10.0.2.77 gw 10.0.2.2 dns 10.0.2.3', '(static)'),
    ('ping -c 1 10.0.2.2', ' 0% packet loss'),
    ('dhcp', 'inet 10.0.2.15'),
    ('ifconfig priority wifi', 'Network priority: wifi; active: eth0; cards: 1'),
    ('ifconfig reset', 'back to DHCP'),
    ('usermod --admin bob; id bob', '10(wheel)'),
    ('usermod -rG wheel bob; id bob | grep -c wheel', '0'),
    ('usermod --no-admin banana; echo rc-$?', 'the last administrator stays one'),
    ('deluser banana; echo rc-$?', 'not yourself'),
    ('deluser root; echo rc-$?', "not a person's account"),
    ('deluser --remove-home bob', 'removed, and the home folder'),
    ('ls /home; lsusers | wc -l; doas grep -c bob /etc/passwd /etc/group /etc/shadow | tr "\\n" "/"', '/etc/passwd:0//etc/group:0//etc/shadow:0/'),
    ('passwd nosuch; echo rc-$?', 'rc-1'),
    ('neofetch --off | grep CPU', 'Nehalem'),
    ('for c in help man netstat arp route nslookup host lsusb lsblk sensors boottime sysinfo proc_info ram_info gpu_info hw_info lsgpu lsaudio lscam lsinput disks sched build ifconfig dhcp ipv6 toggle6 firewall passwd adduser useradd deluser userdel usermod lsusers; do readlink /bin/$c; done | grep -vc kcmd', '35'),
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

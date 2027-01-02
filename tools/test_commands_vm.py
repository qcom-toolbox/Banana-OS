#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The system's commands that are programs, not the kernel's (docs/ABI.md, 5.2), on the live CD in QEMU:
help, man, apropos (apps/help); netstat, arp, route, nslookup, host (apps/nettools, from /proc/net);
lsusb, lsblk, sensors, boottime, sysinfo, proc_info, ram_info, gpu_info, hw_info, lsgpu, lsaudio, lscam, lsinput, disks,
sched, build (apps/hwinfo); ifconfig, dhcp, ipv6, toggle6, firewall (apps/netconf) ;
passwd, adduser, deluser, usermod, lsusers (apps/usertools); timezone, ntp (apps/timeconf);
sshd, httpd, rdpd, autologin (apps/srvtools); and who may use them.

    python3 tools/test_commands_vm.py --iso Banana_OS.iso

QEMU's own network (10.0.2.0/24) is enough: nothing is asked of the Internet."""
import argparse, base64, http.server, os, re, socket, struct, subprocess, sys, threading

HERE = os.path.dirname(os.path.abspath(__file__))


def ntp_server():
    """answers SNTP on a free port of this machine, always 2030-01-02 03:04:05 UTC: its port"""
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.bind(('127.0.0.1', 0))
    def run():
        t = struct.pack('>II', 1893553445 + 2208988800, 0)
        while True:
            q, who = s.recvfrom(512)
            if len(q) >= 48: s.sendto(bytes([4 << 3 | 4, 2, 0, 0]) + bytes(20) + q[40:48] + t + t, who)
    threading.Thread(target=run, daemon=True).start()
    return s.getsockname()[1]


def router():
    """a home router's UPnP on this machine (QEMU's gateway): it answers searches on UDP 1900 and keeps the port
    mappings asked for. False if that port is taken"""
    kept, WAN = {}, 'urn:schemas-upnp-org:service:WANIPConnection:1'
    class H(http.server.BaseHTTPRequestHandler):
        def log_message(self, *a): pass
        def say(self, code, text):
            self.send_response(code); self.end_headers(); self.wfile.write(text.encode())
        def do_GET(self):
            self.say(200, '<root><serviceType>%s</serviceType><controlURL>/ctl</controlURL></root>' % WAN)
        def do_POST(self):
            body = self.rfile.read(int(self.headers['Content-Length'])).decode()
            get = lambda n: (re.search('<%s>(.*?)</%s>' % (n, n), body) or [0, ''])[1]
            if 'AddPortMapping' in body and get('NewInternalClient') == '10.0.2.15': kept[get('NewExternalPort')] = get('NewInternalPort')
            elif 'GetExternalIPAddress' in body: return self.say(200, '<NewExternalIPAddress>203.0.113.7</NewExternalIPAddress>')
            elif 'DeletePortMapping' in body and get('NewExternalPort') in kept: del kept[get('NewExternalPort')]
            else: return self.say(500, '<errorCode>714</errorCode><errorDescription>NoSuchEntryInArray</errorDescription>')
            self.say(200, '')
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try: s.bind(('127.0.0.1', 1900))
    except OSError: return False
    web = http.server.ThreadingHTTPServer(('127.0.0.1', 0), H)
    threading.Thread(target=web.serve_forever, daemon=True).start()
    def run():
        while True:
            q, who = s.recvfrom(2048)
            if q.startswith(b'M-SEARCH'): s.sendto(b'HTTP/1.1 200 OK\r\nLOCATION: http://10.0.2.2:%d/d.xml\r\n\r\n' % web.server_port, who)
    threading.Thread(target=run, daemon=True).start()
    return True


NTP = '10.0.2.2:%d' % ntp_server()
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
    # accented letters in the GNU tools (the locale is C.UTF-8)
    (r'''printf '\303\211cole\n' > /tmp/e.txt; echo g-$(grep -ic "$(printf '\303\251')cole" /tmp/e.txt)$(grep -c '^[[:upper:]]cole' /tmp/e.txt)$(grep -c '^\w*$' /tmp/e.txt)''', 'g-111'),
    (r'''echo s-$(sed 's/.*/\L&/' /tmp/e.txt | od -An -tx1 | tr -d ' ')-$(sed 's/[[:alpha:]]/x/g' /tmp/e.txt)-$(awk '{print length($0) "-" match($0, /^[[:alpha:]]+$/)}' /tmp/e.txt)''', 's-c3a9636f6c650a-xxxxx-5-1'),
    ('vim -es -u NONE -c "redir! > /tmp/enc.txt" -c "set encoding?" -c "redir END" -c q! < /dev/null; tr -d "\\n " < /tmp/enc.txt', 'encoding=utf-8'),
    ('''why() { "$@" 2>&1 | sed "s,.*: ,,"; }; echo "$(why cat /etc/hostname/x)+$(why ls /etc/hostname/x/y)+$(why mkdir /etc/hostname/d)+$(why cat /etc/none/x)"''', "Not a directory+Not a directory+Not a directory+No such file or directory"),
    # /proc/PID/fd
    ('[ "$(ls -l /proc/self/fd | grep -c "^l")" -ge 3 ] && echo fds-""ok', 'fds-ok'),
    ('exec 7< /etc/hostname; echo f-$(readlink /proc/$$/fd/7)-$(cat /proc/$$/fd/7 | wc -l)', 'f-/etc/hostname-1'),
    ('exec 7<&-; readlink /proc/$$/fd/7; echo rc-$?', 'rc-1'),
    ('echo n-$(readlink /proc/$$/fd/0)-$(tty)', 'n-/dev/ttyS0-/dev/ttyS0'),
    (r'sleep 9 | sleep 8 & P=$!; sleep 0.3; echo p-$(readlink /proc/$P/fd/0 | tr -d "0-9")-$(doas ls /proc/$P/fd | tr "\n" " "); kill $P', 'p-pipe:[]-0 1 2'),
    ('echo t-$(echo through | cat /proc/self/fd/0)-$(stat -L -c %F /proc/self/fd/0 < /etc)', 't-through-directory'),
    ('id -u; echo on > /proc/net/firewall; echo rc-$?', 'rc-1'),            # (a user, not by doas: refused)
    ('firewall allow tcp 2222', 'rule 1: allow in tcp 2222'),
    ('firewall on', 'Firewall: on'),
    ('firewall log', 'Nothing blocked yet'),
    ("doas sh -c 'echo nonsense > /proc/net/firewall'; echo rc-$?", 'write error: Invalid argument'),
    ('echo x > /dev/full', 'write error: No space left on device'),
    ("doas sh -c 'echo off > /proc/net/firewall'; firewall", 'Firewall: off'),
    ('adduser --no-password --name "Bob B:c" bob', 'adduser: bob (uid 1001), home /home/bob'),
    ('grep ^bob: /etc/passwd', 'bob:x:1001:1001:Bob B c:/home/bob:/bin/bash'),
    ('sleep 8 & P=$!; sleep 0.3; doas su bob -c "ls /proc/$P/fd"; kill $P', 'ermission denied'),
    ('doas stat -c "%a %U" /etc/passwd /etc/group /etc/shadow /home/bob /home/bob/Downloads | tr "\\n" "/"', '644 root/644 root/600 root/700 bob/755 bob/'),
    ('lsusers', 'bob              uid 1001  standard       no password  /home/bob'),
    ('adduser --no-password bob; echo rc-$?', 'that name is taken'),
    ('adduser --no-password "x:0:0"; echo rc-$?', 'rc-1'),
    ("doas su bob -c 'id; adduser --no-password eve; usermod --admin bob; deluser banana; passwd -d banana'; lsusers | wc -l", '2'),
    ("doas su bob -c 'echo x >> /etc/passwd; cat /etc/shadow'; echo rc-$?", 'rc-1'),
    ("doas su bob -c 'firewall on'; echo rc-$?; firewall", 'bob is not an administrator'),
    ("doas su bob -c 'firewall on; dhcp; ifconfig reset; toggle6' 2> /dev/null; firewall; ipv6", 'IPv6: off'),
    ("doas su bob -c 'echo on > /proc/net/ipv6'; echo rc-$?", 'rc-1'),
    ('firewall deny tcp 2222', 'rule 1: deny in tcp 2222'),
    ('firewall delete 1 > /dev/null; firewall | grep -c rule.1:', '0'),
    ('ipv6 on; ipv6', 'scope link'),
    ('toggle6', 'IPv6: off'),
    ('ifconfig 10.0.2.77 gw 10.0.2.2 dns 10.0.2.3', '(static)'),
    ('ping -c 1 10.0.2.2', ' 0% packet loss'),
    ('dhcp', 'inet 10.0.2.15'),
    ('ifconfig priority wifi', 'Network priority: wifi; active: eth0; cards: 1'),
    ('ifconfig reset', 'back to DHCP'),
    ('timezone', '(UTC, UTC+00:00)'),
    ('timezone list tokyo', 'Asia/Tokyo                      UTC+09:00'),
    ('timezone tokyo; date +%z; cat /etc/timezone', 'Time zone: Tokyo'),
    ('mkdir -p /tmp/gs; cd /tmp/gs; touch \u00e9 z a B; echo *; [[ \u00e9 > z ]] && echo after; cd; rm -r /tmp/gs', 'B a z \u00e9'),
    ('date +%z; cat /etc/timezone', '+0900'),
    # files' dates in a time zone: now is now (they were hours ahead)
    ('cd /tmp; touch tzf; echo "$(( $(date +%s) - $(stat -c %Y tzf) < 5 )) $(( $(stat -c %Y tzf) <= $(date +%s) )) now"; rm tzf', '1 1 now'),
    ("cd /tmp; TZ=UTC0 touch -d '2026-07-01 12:00:00.123456789' tzf; stat -c %y tzf; rm tzf", '2026-07-01 21:00:00.123456789 +0900'),
    ('cd /tmp; for i in 1 2 3 4 5; do echo > tza; echo > tzb; [ tzb -nt tza ] && [ tza -ot tzb ] && echo -n later-; done; echo; rm tza tzb', 'later-later-later-later-later-'),
    ('date -d @1767225600 +%F-%H-%Z', '2026-01-01-09-JST'),
    ('date -d "2026-07-01 12:00" +%s', '1782874800'),
    ('timezone paris; date -d @1782864000 +%F-%H-%Z-%z', '2026-07-01-02-CEST-+0200'),
    ('date -d "2026-12-22 +40 days" +%F', '2027-01-31'),
    ('timezone tokyo > /dev/null; date +%Z', 'JST'),
    ('timezone nosuchplace; echo rc-$?', 'rc-1'),
    ('timezone europe; echo rc-$?', 'say which'),
    ("doas su bob -c 'timezone UTC; ntp --set %s; date -s 2031-01-01' > /dev/null; timezone" % NTP, 'Asia/Tokyo'),
    ("doas su bob -c 'echo utc 0 > /proc/clock'; echo rc-$?", 'rc-1'),
    ('timezone UTC', 'Time zone: UTC'),
    ('timezone chip utc', 'keeps UTC'),
    ('timezone chip local', 'the local time (as Windows does)'),
    ('doas date -u -s "2027-03-04 05:06:07"; date -u +%F-%H', '2027-03-04-05'),
    ('date -s 2031-01-01; echo rc-$?', 'not permitted'),
    ('ntp %s; date +%%Y' % NTP, 'ntp: UTC 1893553445; stratum 2'),
    ('date +%Y', '2027'),
    ('ntp --set %s' % NTP, 'UTC clock set'),
    ('date -u +%F-%H:%M', '2030-01-02-03:0'),
    ('a=$(date +%%s%%N); ntp --set %s; b=$(date +%%s%%N); c=$(date +%%s%%N); [ $b -gt 1893553445000000000 -a $b -lt 1893553447000000000 -a $c -gt $b ] && echo set-ok || echo $a $b $c' % NTP, 'set-ok'),
    ('doas date -s @1900000000 > /dev/null; b=$(date +%s%N); c=$(date +%s%N); [ $b -gt 1900000000000000000 -a $b -lt 1900000002000000000 -a $c -gt $b ] && echo set2-ok || echo $b $c', 'set2-ok'),
    ('for i in 1 2 3 4 5 6 7 8; do date +%N; done | cut -c1-3 | sort -u | wc -l | sed "s/[2-8]/several/"', 'several'),
    ('ntp 10.0.2.2:1 2>&1; echo rc-$?', 'rc-1'),
    ("doas sh -c 'echo utc 5 > /proc/clock' 2>&1; date +%Y", '2030'),
    ('sshd', 'sshd: stopped'),
    ('sshd status', 'at boot: disabled (`sshd enable`)'),
    ('sshd nonsense; echo rc-$?', 'rc-2'),
    ('sshd start 99999; echo rc-$?', 'bad port number'),
    ("doas su bob -c 'sshd start; httpd enable; autologin on' > /dev/null 2>&1; service | grep -v 'crond\\|dhcpc\\|repod\\|fetchd\\|webhost' | grep -c ' up '; cat /etc/rc.conf; echo", '0'),
    ('sshd enable 2222', 'sshd: running on port 2222'),
    ('sshd', 'host key: ED25519 SHA256:'),
    ('grep sshd /etc/rc.conf | tr "\\n" " "', 'sshd=yes sshd_port=2222'),
    ('sshd disable; grep -c sshd= /etc/rc.conf', '0'),
    ('sshd', 'sshd: stopped'),
    ('httpd start 8080', 'serving /var/www - http://10.0.2.15:8080/'),
    ('curl -s http://10.0.2.15:8080/ > /dev/null; httpd | tail -2', 'at boot: disabled'),
    ('httpd | grep requests', '1 requests in'),
] + ([
    ('httpd expose 8088', 'exposed - from the Internet: http://203.0.113.7:8088/'),
    ('httpd', 'exposed to the Internet on port 8088'),
    ('httpd unexpose', 'no longer forwards port 8088'),
    ('httpd unexpose 9999; echo rc-$?', 'NoSuchEntryInArray'),
] if router() else []) + [
    ('httpd stop', 'httpd: stopped'),
    ('autologin off; grep login= /etc/rc.conf', 'login=yes'),
    ('autologin on; grep login= /etc/rc.conf', 'login=no'),
    ('mount; echo rc-$?', 'rc-0'),
    ('mount nosuch 2>&1; echo rc-$?', 'mount: no such drive'),
    ('swap', 'Compressed memory: on'),
    ('swap off | head -1; doas swap on | head -1', 'Compressed memory: off'),
    ('swap | head -1', 'Compressed memory: on'),
    ('drop_caches', 'KB of programs not running'),
    ('fsck; echo rc-$?', 'Pass 2:'),
    ('fsck -q; echo rc-$?', 'rc-2'),
    ("doas su bob -c 'swap off; fsck; echo swap off > /proc/diskctl' > /dev/null 2>&1; swap | head -1", 'Compressed memory: on'),
    ('diskmgr | head -1', 'DISK    KIND'),
    ('devmgr show cpu; devmgr problems > /dev/null; echo rc-$?', 'rc-0'),
    ('volume 40; volume', 'volume: 40%'),
    ('volume 400 2>&1; echo rc-$?', 'rc-2'),
    ('beep 500 50; echo rc-$?', 'rc-0'),
    ('mic nosuch 2>&1; echo rc-$?', 'rc-2'),
    ('webcam 2>&1; echo rc-$?', 'webcam: no camera'),
    ('play /etc/passwd 2>&1; echo rc-$?', 'not a .wav file'),
    ('play -s', 'stopped'),
    ('pkg list | grep -c "^  [a-z]" | awk \'{print ($1 > 40) ? "many" : "few"}\'', 'many'),
    ('pkg info bash', 'programs: x86_64'),
    ('echo $OSTYPE $MACHTYPE', 'banana x86_64-pc-banana'),
    ('pkg info /usr/share/extras/threads.bpk', 'bytes):'),
    ('pkg verify bash nosuch; echo rc-$?', 'bash           ok'),
    ('pkg install /etc/passwd 2>&1; echo rc-$?', 'rc-1'),
    ('apt search GNU Bash | head -3', 'bash 5'),
    ('apt show bash', 'Installed: '),
    ('apt list --installed | grep -c "^bash "', '1'),
    ('apt install nosuchpkg 2>&1; echo rc-$?', 'E: unknown package nosuchpkg'),
    ('doas apt install threads; echo rc-$?', 'rc-0'),
    ('doas rm -f /apps/threads/app-x86_64; pkg verify threads', 'repaired: '),
    ('apt reinstall threads; pkg verify threads', 'threads        ok'),
    ("doas su bob -c 'pkg remove threads' > /dev/null 2>&1; ls /apps/threads/manifest", '/apps/threads/manifest'),
    ('pkg remove threads; echo rc-$?', 'rc-0'),
    ('pkg remove bash 2>&1; echo rc-$?', 'integrated OS component'),
    ('apt autoremove', 'nothing to remove'),
    ('apt sources', 'builtin:'),
    ('usermod --admin bob; id bob', '10(wheel)'),
    ('usermod -rG wheel bob; id bob | grep -c wheel', '0'),
    ('usermod --no-admin banana; echo rc-$?', 'the last administrator stays one'),
    ('deluser banana; echo rc-$?', 'not yourself'),
    ('deluser root; echo rc-$?', "not a person's account"),
    ('deluser --remove-home bob', 'removed, and the home folder'),
    ('ls /home; lsusers | wc -l; doas grep -c bob /etc/passwd /etc/group /etc/shadow | tr "\\n" "/"', '/etc/passwd:0//etc/group:0//etc/shadow:0/'),
    ('passwd nosuch; echo rc-$?', 'rc-1'),
    # /usr/bin, /usr/sbin and /sbin are /bin
    ("printf '#!/usr/bin/env bash\\necho by-env-$((6*7))\\n' > ~/envtest; chmod +x ~/envtest; ~/envtest; rm ~/envtest", 'by-env-42'),
    ('readlink /usr/bin /usr/sbin /sbin | tr "\\n" "+"; /usr/bin/ls -d /usr/bin/bash', '/bin+/bin+/bin+/usr/bin/bash'),
    # deleted while it is open: the file stays what it was to whoever has it, and nobody else's
    ('(cd /tmp; echo old > da; exec 3<>da; rm da; echo secret > db; stat -L -c links-%h /dev/fd/3; read x <&3; echo got-$x; echo into >&3; cat db; rm db) | tr "\\n" "+"', 'links-0+got-old+secret+'),
    ('(cd /tmp; exec 4>dc; rm dc; echo one >&4 && echo two > dd; echo three >&4; cat /proc/self/fd/4 dd; rm dd) | tr "\\n" "+"', 'one+three+two+'),
    ('(cd /tmp; echo was > de; exec 5<de; echo now > df; mv df de; cat - de <&5; ls -l /proc/self/fd/5 | grep -c "de (deleted)"; rm de) | tr "\\n" "+"', 'was+now+1+'),
    ('seq 5 | tac | tr "\\n" "+"', '5+4+3+2+1+'),
    # tar, gzip, the time zones, and what scripts use of util-linux and vim
    ('(cd /tmp; mkdir -p ta/b; echo hi > ta/b/f; ln -s b ta/l; chmod 750 ta/b; tar czf t.tgz ta; rm -r ta; tar tzf t.tgz | wc -l; tar xzf t.tgz; cat ta/l/f; stat -c %a ta/b; gzip -t t.tgz; echo $?; zcat t.tgz | wc -c; rm -r ta t.tgz) | tr "\\n" "+"', '4+hi+750+0+10240+'),
    # file locks: one at a time, who waits gets it; a pipe by its name; a link in an archive; zip to a pipe
    ('cd /tmp; ( ( flock -n 9 && echo got; flock -n lk echo no; echo $? ) 9>lk; (flock 8; sleep 0.5; echo first) 8>lk & sleep 0.2; flock lk echo then; wait ) | tr "\\n" "+"; rm lk', 'got+1+first+then+'),
    ('(sort -r <(printf "a\\nb\\n") <(echo c); [ -r /dev/stdin ]; echo $?; ls -la /dev/fd/ | grep -c "?") | tr "\\n" "+"', 'c+b+a+0+0+'),
    ('mkdir -p /tmp/tl/d; ln -s d /tmp/tl/l; cd /tmp; tar cf tl.tar tl; rm -r tl; tar xpf tl.tar; echo "$? $(readlink tl/l) $(echo zipped > zz; zip -q - zz | funzip)"; rm -r tl tl.tar zz', '0 d zipped'),
    ('sleep 9 & echo "$(ps -o comm= -p $! | wc -l) line $(ps -o comm= -p $!)"; kill $!', '1 line sleep'),
    # /proc: a program's own words and environment, another user's not; an id for a name, this start's
    ('cd /tmp; touch "x y"; env -i "V=b c" /bin/cat /proc/self/environ /proc/self/cmdline "x y" | tr "\\0" "+"; rm "x y"', 'V=b c+/bin/cat+/proc/self/environ+/proc/self/cmdline+x y+'),
    ('(cd /etc; sleep 3 & readlink /proc/$!/cwd; kill $!)', '/etc'),
    ('[ $(grep -c "^[0-9a-f]*-[0-9a-f]* \\\\(r.xp.*/app-x86_64\\\\|rw-p.*\\\\[stack\\\\]\\\\)$" /proc/$$/maps) -ge 2 ] && echo maps-""ok', 'maps-ok'),
    ('r=/proc/sys/kernel/random; [ $(cat $r/uuid) != $(cat $r/uuid) ] && [ $(cat $r/boot_id) = $(cat $r/boot_id) ] && cat $r/uuid | tr -d "\\n" | wc -c; stat -c %a /proc/self/environ', '36'),
    ('sleep 9 & p=$!; ps -p $p > /dev/null; a=$?; kill $p; wait $p 2> /dev/null; ps -p $p > /dev/null; echo "$a$? there"', '01 there'),
    ('ps -eo pid= --sort=-pid | sort -rnc && ps -eo rss --sort rss | tail -n +2 | sort -nc && ps -eo ppid,pid --sort=ppid,-pid | tail -n +2 | sort -k1n,1 -k2rn -c && echo in order', 'in order'),
    ('sleep 9 & p=$!; echo "$(ps -u root -o user= | sort -u) $(ps -u $(id -un) -o pid= | grep -cw $p) $(ps --ppid $$ -o pid= | grep -cw $p)"; kill $p', 'root 1 1'),
    ('ps -u nosuchuser; ps -e --sort=nosuchkey; echo "rc $?"', 'rc 1'),
    ('sleep 31 & p=$!; sleep 32 & q=$!; sleep 0.3; r=$(echo $(pgrep -u $(id -un) -x sleep | grep -cw $p) $(pgrep -u root -x sleep | grep -cw $p) $(pgrep -P $$ -d, sleep) $(pgrep -fi "SLEEP 32") | sed "s/$p/P/; s/$q/Q/g"); pkill -P $$ -f "sleep 31"; wait $p 2> /dev/null; a=$?; pkill --signal KILL -u $(id -un) -f "sleep 32"; wait $q 2> /dev/null; echo "$r $a $?"', '1 0 P,Q Q 143 137'),
    ('T=$(tty); pgrep -u nosuchuser 2> /dev/null; echo "$? $(ps -t ${T#/dev/} -o pid= | grep -cw $$) $(pgrep -t $T bash | grep -cw $$) $(pgrep -t pts/99 | wc -l)"', '2 1 1 0'),
    ('uptime | grep -qE "^ [0-9:]{8} up .*[0-9]+ users?,  load average: [0-9.]+, [0-9.]+, [0-9.]+$" && uptime -p | grep -qE "^up [0-9]+ minute" && uptime -s | grep -qE "^$(who -b | grep -o "20[0-9-]* [0-9]*"):[0-9][0-9]:[0-9][0-9]$" && echo so long', 'so long'),
    ('last -n 1 $(id -un) | head -1 | grep -qE "^$(id -un) .*still logged in$" && last reboot | head -1 | grep -qF "system boot  $(uname -r | cut -c1-16)" && last reboot | head -1 | grep -q "still running$" && last | tail -n 1 | grep -q "^wtmp begins " && echo history', 'history'),
    ('w > wo; cat wo; [ "$(sed -n 2p wo | tr -s " ")" = "USER TTY FROM LOGIN@ WHAT" ] && grep -qE "^$(id -un) +$(tty | cut -c6-) .* w$" wo && rm wo && echo at work', 'at work'),
    (': > wt; last -f wt; echo "rc $? $(last -f /nonexistent 2>&1)"', 'rc 0 last: /nonexistent: No such file or directory'),
    ('cd /tmp; seq 5 > pa; seq 5 | sed s/3/three/ > pb; diff -u pa pb > pd; patch pa pd && cmp pa pb && patch -R pa < pd > /dev/null && sed -n 3p pa | tr 3 T; rm pa pb pd', 'T'),
    # processor time, not the time of day: a sleep has next to none, a loop some; the shell counts its children's
    ('TIMEFORMAT=%U; a=$({ time sleep 1; } 2>&1); b=$({ time bash -c "for((i=0;i<60000;i++)); do :; done"; } 2>&1); echo "$((10#${a/./} < 500)) $((10#${b/./} > 20)) cpu"', '1 1 cpu'),
    ('for z in Europe/Zurich Asia/Tokyo UTC; do TZ=$z date -d @1700000000 +%H:%M:%Z; done | tr "\\n" "+"', '23:13:CET+07:13:JST+22:13:UTC+'),
    ('TZ=America/New_York date -d "2026-07-01 12:00" +%z; zdump Europe/Paris | cut -c1-14', '-0400'),
    ('(cd /tmp; echo x > ia; install -m 640 ia ib; stat -c %a ib; install -d ic/d; ls -d ic/d; rm -r ia ib ic) | tr "\\n" "+"', '640+ic/d+'),
    ('install --minimal --nosuch 2>&1 | head -1', 'usage: install [number]'),
    ('(echo Banana | xxd -p; echo Banana | hd | head -1 | cut -c1-30; echo abc | rev; printf "a b\\nccc d\\n" | column -t | head -1) | tr "\\n" "+"', '42616e616e610a+00000000  42 61 6e 61 6e 61 0a+cba+a    b+'),
    ("(bash -c 'exec 9>/tmp/fl; flock 9; flock -n /tmp/fl true; echo $?'; flock /tmp/fl echo got; rm /tmp/fl; setsid -w echo own; getopt -o ab: -- -a -b x y) | tr \"\\n\" \"+\"", "1+got+own+ -a -b 'x' -- 'y'+"),
    ('for c in look col colrm hexdump namei mcookie gunzip zgrep zless; do command -v $c; done | wc -l', '9'),
    ('(cd /tmp; printf "a\\none\ntwo\nthree\n.\n2s/two/2/\n1,2w ed.t\nq\nq\n" | ed -s; cat ed.t; rm ed.t) 2>&1 | tr "\\n" "+"', 'one+2+'),
    ('(cd /tmp; rm -rf px py; mkdir -p px/d py; head -c 70000 /bin/bash > px/d/f; ln -s f px/d/l; chmod 640 px/d/f; pax -wf p.pax px; cd py; pax -rf ../p.pax; cmp px/d/f ../px/d/f && readlink px/d/l; stat -c %a px/d/f; cd ..; rm -rf py; mkdir py; find px | cpio -o 2> /dev/null > p.cpio; cd py; cpio -id < ../p.cpio 2> /dev/null; cmp px/d/f ../px/d/f && echo cpio; cd ..; tar tf p.pax | wc -l; rm -rf px py p.pax p.cpio) 2>&1 | tr "\\n" "+"', 'f+640+cpio+4+'),
    # apps/unixtools, and util-linux's commands for System V's queues, semaphores and shared memory
    ('(getconf PAGESIZE; getconf NAME_MAX /tmp; getconf _POSIX_VERSION; getconf NOSUCH; echo "rc $?") 2> /dev/null | tr "\\n" "+"', '4096+255+202405+rc 2+'),
    ('(printf "h\\303\\251llo\\n" | iconv -t ISO-8859-1 | xxd -p; printf "h\\351\\n" | iconv -f ISO-8859-1 -t UTF-8 | xxd -p; echo abc | iconv -f nosuch 2> /dev/null; echo $?) | tr "\\n" "+"', '68e96c6c6f0a+68c3a90a+2+'),
    ('(cd /tmp; printf "\\$set 2\\n1 one\\n4 four\\n" > m.msg; gencat m.cat m.msg && printf "\\$set 2\\n1\\n" | gencat m.cat - && tail -c 5 m.cat | tr "\\0" "."; stat -c %s m.cat; rm m.cat m.msg) | tr "\\n" "+"', 'four.49+'),
    ('(locale charmap; locale -k decimal_point) | tr "\\n" "+"', 'UTF-8+decimal_point="."+'),
    ('(cd /tmp; head -c 5000 /bin/bash > uu.a; for m in "" -m; do uuencode $m uu.a uu.b | uudecode && cmp uu.a uu.b && echo "same$m"; done; rm uu.a uu.b) | tr "\\n" "+"', 'same+same-m+'),
    ('(q=$(ipcmk -Q | grep -o "[0-9]*$"); ipcs -q | grep -c " $q "; ipcrm -q $q; ipcs -q | grep -c " $q ") | tr "\\n" "+"', '1+0+'),
    ('(m=$(ipcmk -M 8192 | grep -o "[0-9]*$"); ipcs -m | grep " $m " | grep -o 8192; ipcrm -m $m; s=$(ipcmk -S 3 | grep -o "[0-9]*$"); ipcs -s -i $s | grep nsems; ipcrm -s $s; ipcrm -s $s 2>&1 | wc -l) | tr "\\n" "+"', '8192+nsems = 3+1+'),
    # apps/cron: a job of at's now and one for later; a crontab's line at its minute, with its input; mail between users
    (r"""(cd /tmp; echo 'echo at-$((6*7)); pwd' | at now 2> /dev/null; echo true | at now + 2 hours 2> /dev/null; sleep 3; mail -H | grep -c 'at job'; grep -A1 ^at- /var/mail/$(id -un); atq | wc -l; atrm $(atq | cut -f1); atq | wc -l) | tr "\n" "+" """.strip(), '1+at-42+/tmp+1+0+'),
    (r"""(printf '# mine\nW=a\\%%b\n* * * * * cat - /etc/hostname > /tmp/cr.o; echo $W >> /tmp/cr.o%%one%%two\n' | crontab -; doas date -s "$(date '+%F %H:%M'):57" > /dev/null 2>&1; for i in $(seq 30); do grep -q a /tmp/cr.o 2> /dev/null && break; sleep 1; done; sleep 1; head -n 2 /tmp/cr.o; crontab -l | grep -c mine; crontab -r; crontab -l 2>&1 | sed "s/ for.*//"; rm -f /tmp/cr.o) | tr "\n" "+" """.strip(), 'one+two+1+crontab: no crontab+'),
    (r"""(echo 'From here' | mail -s 'su bj' $(id -un); mail -H | grep -c 'su bj'; mail -H | grep 'su bj' | cut -c3-5 > /tmp/mn; printf "$(cat /tmp/mn)\nd\nq\n" | mail | grep '^>From'; mail -H | grep -c 'su bj'; rm /tmp/mn; echo x | mail nosuch; printf '61 * * * * x\n' | crontab -; echo | at 25:00; cat /var/log/crond.log) 2>&1 | tr "\n" "+" """.strip(), '1+>From here+0+mail: there is no user nosuch+crontab: line 1: bad minute+at: I do not understand that time: 25:00+cat: /var/log/crond.log: Permission denied+'),
    # apps/unixtools: compress (gzip and tar read what it makes), the line printer's first column, time without a shell
    (r"""(cd /tmp; seq 9000 > cw; for b in 9 12 16; do compress -c -b $b cw | gzip -dc | cmp - cw && echo $b; done; compress cw && ls cw*; uncompress cw.Z && wc -l < cw; printf ' a\n+b\n0c\n' | asa | od -An -c | tr -d ' '; env time -p sleep 0.3 2>&1 | sed -n 's/\.[0-9]*$//p'; rm cw) | tr "\n" "+" """.strip(), r'9+12+16+cw.Z+9000+a\rb\n\nc\n+real 0+user 0+sys 0+'),
    # ... newgrp and sg: a group one is in, no other; a terminal's owner and mode, and mesg; a date that may not be set
    (r"""(cd /tmp; rm -f ng; sg users 'touch ng; id -g; id -G | tr " " "\n" | grep -cx 1000'; stat -c %G ng; rm ng; echo 'id -gn; id -un' | newgrp wheel; sg root true; echo $?; echo id | newgrp nosuch; localedef -i x y 2> /dev/null; echo $?) 2>&1 | tr "\n" "+" """.strip(), '100+1+users+wheel+banana+sg: banana is not in the group root+1+newgrp: there is no group nosuch+3+'),
    ('(who | grep -c "banana *ttyS0"; who | grep -c "banana *tty1"; users | tr " " "\\n" | sort -u; who -b | grep -c "system boot") | tr "\\n" "+"', '1+1+banana+1+'),
    (r"""T=$(tty); (stat -c '%U %a %F' $T; mesg; echo $?; mesg y; mesg; echo $?; stat -c %a $T; mesg n; stat -L -c %a /dev/stdin; stat -c '%t:%T' /dev/null; touch -c -d yesterday /etc/hostname) < $T 2>&1 | tr "\n" "+" """.strip(), 'banana 600 character special file+is n+1+is y+0+620+600+1:3+touch: setting times of \'/etc/hostname\': Operation not permitted+'),
    # ... write and talk: bob's terminal is closed to banana until he says mesg y; then a line arrives, and a conversation
    ('echo %s | base64 -d > /tmp/wt.sh; bash /tmp/wt.sh 2>&1 | tr "\\n" "+"; rm /tmp/wt.sh' % base64.b64encode(open(os.path.join(HERE, 'tests/two_users.sh'), 'rb').read()).decode(),
     'write: bob takes no message+op-42+rc 0+Message from banana@banana-os+bonjour é^[[2J+answer with:  talk banana+bob above, banana below+banana above, bob below+salut bob+salut banana+0+The other one has left+write: bob is not logged in+'),
    (r"""(cd /tmp; printf 'int one(void) {\n}\nstruct two { int a; };\n' > t.c; ctags -f t.tags t.c && cut -f1 t.tags; vim -u NONE -es -c 'set tags=/tmp/t.tags' -c 'tag two' -c 'call writefile([line(".")], "/tmp/t.at")' -c 'q!' < /dev/null > /dev/null 2>&1; cat t.at; rm t.c t.tags t.at) | tr "\n" "+" """.strip(), 'one+two+3+'),
    # the other compressors, and tar with them; make, rsync, tmux, jq and the rest of the everyday programs
    ('cd /tmp; seq 5000 > cz; for c in xz bzip2 zstd; do $c -q -k cz; done; xzcat cz.xz | cmp - cz && bzcat cz.bz2 | cmp - cz && zstdcat cz.zst | cmp - cz && echo "same3 $(xzgrep -c 77 cz.xz)"; rm cz*', 'same3 95'),
    ('(cd /tmp; mkdir -p tz/d; echo hi > tz/d/f; for e in xz bz2 zst; do tar caf t.tar.$e tz && file -b t.tar.$e | cut -d" " -f1; rm -r tz; tar xf t.tar.$e; cat tz/d/f; done; rm -r tz t.tar.*) | tr "\\n" "+"', 'XZ+hi+bzip2+hi+Zstandard+hi+'),
    (r"""cd /tmp; printf 'all: a b\n\t@echo done $^\na b:\n\t@sleep 0.2; echo make-$@\n' > mk; make -f mk -j2 | sort | tr "\n" "+"; rm mk""", 'done a b+make-a+make-b+'),
    ('(echo "scale=9; 2^70; 1/3" | bc; echo "s(1)" | bc -l; dc -e "16 o 255 p") | tr "\\n" "+"', '1180591620717411303424+.333333333+.84147098480789650665+FF+'),
    ('(cd /tmp; mkdir -p tr/a; touch tr/a/f; ln -s a tr/l; tree -if --noreport tr; file -b /bin/bash /dev/null tr | cut -c1-12; rm -r tr) | tr "\\n" "+"', 'tr+tr/a+tr/a/f+tr/l -> a+symbolic lin+character sp+directory+'),
    ("echo '{\"a\":[1,2,{\"b\":\"x\"}],\"c\":1.5}' | jq -c '.a[2].b, (.a[:2]|add), (.c|floor)' | tr \"\\n\" \"+\"", '"x"+3+1+'),
    ('(cd /tmp; mkdir -p rs/d; echo 1 > rs/f; echo 2 > rs/d/g; ln -s f rs/l; chmod 640 rs/f; touch -d "2020-01-02 03:04:05.5" rs/f; rsync -a rs/ rt/; rsync -ai rs/ rt/ | wc -l; stat -c "%a %Y" rt/f; rm rs/d/g; rsync -ai --delete rs/ rt/ | grep del; diff -r rs rt && echo same; rm -r rs rt) | tr "\\n" "+"', '0+640 1577934245+*deleting   d/g+same+'),
    ('(sleep 77 & sleep 78 & pstree -A $$ | grep -o "2\\*\\[sleep\\]"; killall sleep; wait; killall nosuch 2>&1; sleep 30 > /tmp/fu & sleep 0.3; [ $(fuser /tmp/fu 2> /dev/null) = $! ] && echo mine; fuser -s -k /tmp/fu; wait; rm /tmp/fu) 2> /dev/null | tr "\\n" "+"', '2*[sleep]+nosuch: no process found+mine+'),
    ('(tmux -L t new -d -x 60 -y 10 bash; sleep 1; tmux -L t send-keys "echo in-\\$((6*7))" Enter; sleep 1; tmux -L t capture-pane -p | grep ^in; tmux -L t split-window; tmux -L t list-panes | wc -l; grep -c tmux- /proc/net/unix; tmux -L t kill-server; echo $?) | tr "\\n" "+"', 'in-42+2+1+0+'),
    ('echo "price 42 eur" | grep -oP "(?<=price )\\d+(?= eur)"; zsh -fc "zmodload zsh/mathfunc zsh/stat zsh/regex zsh/net/tcp && echo \\$((int(sqrt(81))))" | sed s/^/mods-/', 'mods-9'),
    # ... who calls whom, who uses what; SCCS: a file checked in, a second version, the first one again
    (r"""(cd /tmp; printf 'static int two(int n) { return n * 2; }\nint main(void) {\n  return two(two(1));\n}\n' > x.c; cxref -s x.c | grep '^two' | tr -s ' '; doas apt install cflow > /dev/null; cflow x.c | tr -s ' '; rm x.c) | tr '\n' '+'""",
     'two x.c -- *1+two x.c main 3+main() <int main (void) at x.c:2>:+ two() <int two (int n) at x.c:1>+'),
    (r"""(mkdir /tmp/sc; cd /tmp/sc; doas apt install cssc > /dev/null; printf 'one %%I%% %%W%%\n' > f; admin -if s.f && rm f; get -e s.f; echo two >> f; delta -y'the second' s.f; get -s s.f; cat f; get -s -p -r1.1 s.f; what f; val s.f; echo rc-$?; prs -d':I: :C:' s.f; cd; rm -rf /tmp/sc) 2>&1 | tr '\n' '+'""",
     '1.1+new delta 1.2+1 lines+1.2+1 inserted+0 deleted+1 unchanged+one 1.2 @(#)f\t1.2+two+one 1.1 @(#)f\t1.1+f:+\tf\t1.2+rc-0+1.2 the second+'),
    ('doas apt install lua m4 > /dev/null; (lua -e "for w in (\\"a b\\"):gmatch(\\"%a\\") do io.write(w, 7 // 2, \\",\\") end print()"; echo "eval(2**10)" | m4) | tr "\\n" "+"', 'a3,b3,+1024+'),
    ('doas apt install python > /dev/null; python3 -c "import ssl, sqlite3, ctypes, lzma, bz2, curses, asyncio, decimal; print(\\"py\\", 2**70, sqlite3.connect(\\":memory:\\").execute(\\"select 6*7\\").fetchone()[0], len(ssl.create_default_context().get_ca_certs()) > 100, ctypes.CDLL(None).abs(-5))"', 'py 1180591620717411303424 42 True 5'),
    ('(openssl version | cut -d" " -f1,2; printf abc | openssl sha256 | cut -c1-25; openssl req -x509 -newkey rsa:2048 -nodes -keyout /tmp/ok -out /tmp/oc -subj /CN=banana -days 2 2> /dev/null; openssl x509 -in /tmp/oc -noout -subject; openssl verify -CAfile /tmp/oc /tmp/oc; grep -c BEGIN /etc/ssl/certs/ca-certificates.crt | sed "s/^1[0-9][0-9]$/many/"; rm /tmp/ok /tmp/oc) | tr "\\n" "+"', 'OpenSSL 3.5.4+SHA2-256(stdin)= ba7816bf+subject=CN=banana+/tmp/oc: OK+many+'),
    ('pip --version | cut -d" " -f1,2; printf "import threading, subprocess\\nt = [threading.Thread(target=lambda: subprocess.run([\\"true\\"])) for _ in range(5)]\\n[x.start() for x in t]; [x.join() for x in t]\\nprint(\\"threads ok\\")\\n" | python3 -', 'threads ok'),
    ('(printf \'import multiprocessing as m\\nfrom multiprocessing import shared_memory\\ndef f(x): return x * x\\ndef g(q, v, s):\\n    with v.get_lock(): v.value += 5\\n    s.buf[0] = 9\\n    q.put("kid")\\nif __name__ == "__main__":\\n    with m.Pool(4) as p: a = sum(p.map(f, range(1000)))\\n    q = m.Queue(); v = m.Value("i", 1); s = shared_memory.SharedMemory(create=True, size=100)\\n    k = m.Process(target=g, args=(q, v, s)); k.start(); r = q.get(); k.join()\\n    print("mp", a, r, v.value, s.buf[0]); s.close(); s.unlink()\\n\' > /tmp/mp.py; python3 /tmp/mp.py; ls /dev/shm | wc -l; rm /tmp/mp.py) 2>&1 | tr "\\n" "+"', 'mp 332833500 kid 6 9+0+'),
    ('(ulimit -Sn 20; ulimit -Sn; ulimit -Hn; grep -c "^Max open files *20 *256 *files" /proc/self/limits; ulimit -n 400 2>&1 | grep -o "cannot modify limit"; (ulimit -f 4; head -c 9000 /dev/zero > /tmp/big; echo $?; stat -c %s /tmp/big); rm /tmp/big) 2> /dev/null | tr "\\n" "+"', '20+256+1+cannot modify limit+153+4096+'),
    ('(ulimit -St 1; bash -c "while :; do :; done"; echo $?; ulimit -Ht 2; bash -c "trap : XCPU; while :; do :; done"; echo $?) 2> /dev/null | tr "\\n" "+"', '152+137+'),
    ('(logger -t unit "said $((40+2))"; dmesg | tail -n 5 | grep -c "syslog: unit: said 42") | tr "\\n" "+"', '1+'),
    ('(prlimit --nofile=30:40 bash -c "ulimit -Sn; ulimit -Hn"; prlimit -p $$ --nproc -o RESOURCE,UNITS --noheadings | tr -s " "; taskset -c 0 nproc; sleep 9 & taskset -p -c 0 $! > /dev/null; taskset -p $! | sed "s/.*mask//"; kill $!) 2> /dev/null | tr "\\n" "+"', '30+40+NPROC processes+1+: 1+'),
    ('(S=/dev/shm; echo named > $S/note && cat $S/note && ls $S && stat -c "%a %s" $S/note && rm $S/note && ls $S | wc -l; stat -c "%F %a" $S) | tr "\\n" "+"', 'named+note+644 6+0+directory 1777+'),
    ('(python3 -c "import mmap; f = open(\'/tmp/mw\', \'w+b\'); f.write(b\'.\' * 9000); f.flush(); m = mmap.mmap(f.fileno(), 9000); m[8000:8005] = b\'hello\'; print(open(\'/tmp/mw\', \'rb\').read()[7998:8007])"; grep -c hello /tmp/mw; rm /tmp/mw) | tr "\\n" "+"', "b'..hello..'+1+"),
    # (not sleep itself: coreutils is one program, which goes by its name)
    ('( (exec -a -bash bash -c "sleep 2; :") & sleep 0.7; cat /proc/$!/comm; ps -o comm=,args= -p $!; wait) 2> /dev/null | tr -s " " | tr "\\n" "+"', 'bash+bash -bash -c sleep 2; :+'),
    # (a shell child whose output becomes a pipe or a file after it wrote something)
    ('(cd /tmp; bash -c "echo x; echo y | cat; echo z" > w4; echo $?; cat w4; rm w4) 2>&1 | tr "\\n" "+"', '0+x+y+z+'),
    ('env -i A=1 B=2 env | tr "\\n" "+"', 'A=1+B=2+'),
    ('neofetch --off | grep CPU', 'Nehalem'),
    ('for c in help man netstat arp route nslookup host lsusb lsblk sensors boottime sysinfo proc_info ram_info gpu_info hw_info lsgpu lsaudio lscam lsinput disks sched build ifconfig dhcp ipv6 toggle6 firewall passwd adduser useradd deluser userdel usermod lsusers timezone ntp sshd httpd rdpd autologin diskmgr diskpart mkfs.fat mkfs.vfat mkfs.exfat mount umount eject fsck e2fsck swap drop_caches devmgr lsdev play beep volume mic webcam pkg apt apt-get deskctl taskctl guikeys sysconf sysadm fileop notify apps settings files browser notepad installer taskmgr diskmgmt.msc devmgmt.msc theme language wallpaper resolution brightness keyboardctl loadctl elevation homecompat clip screenshot chsh startx stopx start stop store code mediaplayer music amethyst shutdown poweroff reboot halt wifi doas su laptop usbc gamepad irqaffinity drivers driver gpu gpu3d gpubench usb usbctl vmtools latency prof install update repair checkmedium sysinstall ping6 adb fastboot; do readlink /bin/$c; done | grep -vc kcmd', '129'),
]

ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
ap.add_argument('--iso', default='Banana_OS.iso')
ap.add_argument('--log', default='build/logs/commands/serial.log')
ap.add_argument('--only', help='the checks whose command this regular expression finds')
a = ap.parse_args()
os.makedirs(os.path.dirname(os.path.abspath(a.log)), exist_ok=True)
stick = os.path.join(os.path.dirname(os.path.abspath(a.log)), 'stick.img')
with open(stick, 'wb') as f: f.truncate(8 << 20)
cmd = [sys.executable, os.path.join(HERE, 'serialtest.py'), '--log', a.log, '--boot-timeout', '300', '--timeout', '90']
for c, want in CHECKS:
    if a.only and not re.search(a.only, c): continue
    cmd += ['--cmd', '%s ## %s' % (c, want)]
cmd += ['--', '-accel', 'tcg', '-cpu', 'Nehalem', '-m', '1G', '-smp', '2', '-nic', 'user,model=e1000', '-cdrom', a.iso, '-boot', 'd',
        '-device', 'qemu-xhci', '-device', 'usb-tablet', '-drive', 'if=none,id=stick,format=raw,file=' + stick, '-device', 'usb-storage,drive=stick']
sys.exit(subprocess.run(cmd).returncode)

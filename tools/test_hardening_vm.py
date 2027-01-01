#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""What keeps a program from getting more than it should, in QEMU (64-bit):
  - programs, their libraries, stacks and mappings are at another place each time;
  - `permit nopass USER cmd NAME [args ...]` in /etc/doas.conf: only that command, with those
    arguments, from the system's folders - and not the program that asks (tools/tests/ask_root.c
    asks the system as doas does), nor with its LD_PRELOAD;
  - what only root may read or do is refused to another user;
  - a terminal is its user's: what is typed there, its settings; another writes text there
    once it is opened to others, and no control codes;
  - no hard link to another's file, no symbolic link of another's followed in /tmp;
  - `confine`: a command gets what it is given - files, network - and nothing else."""
import argparse, functools, http.server, os, re, socket, struct, subprocess, sys, tempfile, threading, time
from pathlib import Path

root = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
ap.add_argument('--iso', default=str(root / 'Banana_OS.iso'))
KVM = os.access('/dev/kvm', os.R_OK | os.W_OK)
ap.add_argument('--accel', default='kvm' if KVM else 'tcg,thread=multi')
a = ap.parse_args()
a.iso = os.path.abspath(a.iso)
out = root / 'build/logs/hardening'
out.mkdir(parents=True, exist_ok=True)
good = bad = 0


def check(what, ok, more=''):
    global good, bad
    good += bool(ok); bad += not ok
    print(('PASS ' if ok else 'FAIL ') + what + ('' if ok else '\n     ' + str(more)[-1200:].replace('\n', '\n     ')), flush=True)


tmp = tempfile.mkdtemp(prefix='hard', dir=out)
subprocess.run(['gcc', '-O1', '-static-pie', '-fpie', '-nostdlib', '-ffreestanding', '-fno-stack-protector', '-fcf-protection=none', '-Wall', '-Wextra',
                '-o', f'{tmp}/ask_root', str(root / 'tools/tests/ask_root.c')], check=True)
with open(f'{tmp}/d.img', 'wb') as f: f.seek(512); f.write(b'hello drive'); f.truncate(64 << 20)
with open(f'{tmp}/p.bmp', 'wb') as f: f.write(struct.pack('<2sIHHIIiiHHIIiiII', b'BM', 70, 0, 0, 54, 40, 2, 2, 1, 24, 0, 16, 2835, 2835, 0, 0) + bytes(16))
web = http.server.ThreadingHTTPServer(('127.0.0.1', 0), functools.partial(type('Q', (http.server.SimpleHTTPRequestHandler,), {'log_message': lambda *x: None}), directory=tmp))
threading.Thread(target=web.serve_forever, daemon=True).start()
os.chdir(tmp)
q = subprocess.Popen(['qemu-system-x86_64', '-accel', a.accel, '-cpu', 'host' if KVM else 'max,avx2=off', '-smp', '2', '-m', '1G', '-display', 'none',
                      '-chardev', f'socket,id=s,path=s,server=on,wait=off,logfile={out}/serial.log', '-serial', 'chardev:s', '-monitor', 'none',
                      '-nic', 'user,model=e1000', '-drive', 'file=d.img,format=raw,if=ide', '-cdrom', a.iso, '-boot', 'd'], stderr=open(out / 'qemu.err', 'w'))
s = socket.socket(socket.AF_UNIX)
for _ in range(200):
    try: s.connect('s'); break
    except OSError: time.sleep(0.05)
buf, n = '', 0


def wait(rx, secs):
    global buf
    end = time.time() + secs
    while not (m := re.search(rx, buf)):
        s.settimeout(max(0.05, min(1, end - time.time())))
        try: x = s.recv(65536)
        except socket.timeout: x = b''
        if time.time() > end or q.poll() is not None: return None
        buf = re.sub(r'\x1b\[[0-9;?]*[A-Za-z]|\r', '', buf + x.decode(errors='replace'))
    return m


def sh(cmd, secs=60):
    global buf, n
    n += 1; buf = ''
    s.sendall(f'{cmd}; echo "rc-$? E{n}_$((40+2))"\n'.encode())
    wait(rf'E{n}_42', secs)
    return buf[buf.find('\n') + 1:]


def bob(cmd):
    """as the user bob: what it said"""
    sh(f"cat > /tmp/b.sh <<'EOB'\n{cmd}\nEOB\n:")
    return sh('doas su - bob -c "bash /tmp/b.sh" 2>&1')


def rule(text):
    sh(f"printf '%s\\n' 'permit persist :wheel' '{text}' | doas tee /etc/doas.conf > /dev/null")


try:
    check('it starts', wait(r'banana@banana-os.*\$ $', 600), buf[-600:])
    sh('stty -echo; for i in $(seq 100); do ifconfig | grep -q "inet 10.0.2.15" && break; sleep 0.1; done')

    # where programs are
    t = sh('cat /proc/sys/kernel/randomize_va_space')
    check('randomize_va_space says 2', re.search(r'^2$', t, re.M), t)
    maps = [sh('cat /proc/self/maps') for _ in range(4)]
    def spot(m, rx): return (re.search(r'^([0-9a-f]+)-[0-9a-f]+ ' + rx, m, re.M) or [0, ''])[1]
    code = [spot(m, r'r.xp .*/') for m in maps]
    check('a program is at another place each time', len(set(code)) == 4 and all(code), code)
    args = [spot(m, r'.*\[stack\]') for m in maps]
    check('its arguments too', len(set(args)) == 4 and all(args), args)
    far = {int(x, 16) - int(y, 16) for x, y in zip(code, args)}
    check('and not at the same distance from it', len(far) == 4, far)
    t = sh('for i in 1 2 3 4 5 6 7 8 9 10; do bash -c "ls / | wc -l"; done | sort -u | wc -l')
    check('programs run as they did', re.search(r'^1$', t, re.M), t)

    # one command only
    sh('doas adduser --no-password bob > /dev/null 2>&1; curl -s -o /tmp/ask_root http://10.0.2.2:%d/ask_root; chmod 755 /tmp/ask_root; cp /bin/id /tmp/id' % web.server_port, 90)
    t = bob('/tmp/ask_root id /bin/id; doas -n id')
    check('no rule: nothing', 'auth -1 uid 1001,1001' in t and 'uid=0' not in t and 'not permitted' in t, t)
    rule('permit nopass bob cmd id')
    t = bob('doas id; doas -n whoami; /tmp/ask_root id /bin/whoami; /tmp/ask_root id /bin/bash -c "id"')
    check('the command runs as root', re.search(r'^uid=0', t, re.M), t)
    check('... another one does not', 'not permitted' in t, t)
    check('... nor what asks for it, whatever it starts', t.count('auth 0 uid 1001,1001') == 2 and t.count('exec -13') == 2 and t.count('uid=0') == 1, t)
    t = bob('/tmp/ask_root id /bin/id')
    check('... but the command it asked for', 'auth 0 uid 1001,1001' in t and 'uid=0' in t, t)
    t = bob('doas /tmp/id; /tmp/ask_root id /tmp/id; cd /tmp; /tmp/ask_root id id; /tmp/ask_root id /bin/../tmp/id; PATH=/tmp:$PATH doas id')
    check('... and no other file of that name', t.count('uid=0') == 1 and t.count('exec -13') == 3, t)
    rule('permit nopass bob cmd env')
    t = bob('LD_PRELOAD=/tmp/evil.so BASH_ENV=/tmp/evil PYTHONPATH=/tmp TERM=/tmp/evil LANG=fr_CH /tmp/ask_root env /bin/env')
    check('its environment is not the asker\'s', 'evil' not in t and 'PYTHONPATH' not in t and 'LANG=fr_CH' in t and 'HOME=/root' in t and 'DOAS_USER=bob' in t and 'PATH=/bin:' in t, t)
    rule('permit nopass bob cmd echo args one "two words"')
    t = bob('doas echo one "two words"; doas echo one two words; doas echo; doas echo one "two words" three')
    check('args: those only', t.count('one two words') == 1 and t.count('doas: echo') == 3, t)
    rule('permit nopass bob cmd echo args')
    t = bob('doas echo; echo =; doas echo x')
    check('args alone: none', '=\n' in t and 'x\n' not in t, t)
    rule('permit nopass bob')
    t = bob('/tmp/ask_root id /bin/whoami')
    check('a rule for every command: as before', re.search(r'auth 0 uid \d+,0$', t, re.M) and 'root\n' in t, t)
    sh("echo 'permit persist :wheel' | doas tee /etc/doas.conf > /dev/null")

    t = bob("s=$(date +%s); for i in 1 2 3 4 5 6; do /tmp/ask_root '?' wrong$i & done; wait; echo took-$(($(date +%s) - s))")
    took = re.search(r'took-(\d+)', t)
    check('six wrong passwords at once take six seconds', t.count('guess 0') == 6 and took and int(took[1]) >= 5, t)

    # others' and the system's
    sh('sleep 300 & echo $! > /tmp/pid')
    t = bob('p=$(cat /tmp/pid); cat /proc/$p/maps /proc/$p/environ; ls /proc/$p/fd; kill $p; renice -n 5 -p $p; ls /home/banana; cat /etc/shadow')
    check("another user's process and home are closed", not re.search(r'^[0-9a-f]+-[0-9a-f]+ r|PATH=', t, re.M) and len(re.findall(r'(?i)permission denied|not permitted', t)) >= 6, t)
    check('... and it still runs', 'yes' in sh('kill -0 $(cat /tmp/pid) && echo yes'))
    # (a second terminal of banana's)
    sh('(/tmp/ask_root pty x > /tmp/typed 2>&1 &); for i in $(seq 100); do [ -s /tmp/typed ] && break; sleep 0.1; done; sed -n "s,^pty ,/dev/pts/,p" /tmp/typed > /tmp/tty2')
    t = sh('cat /tmp/tty2; stat -c "%a %U %F" $(cat /tmp/tty2); echo hello > $(cat /tmp/tty2) && echo wrote; sleep 1; grep -c hello /tmp/typed')
    check('a terminal of one\'s own is opened by its name', '/dev/pts/' in t and 'wrote' in t and re.search(r'^1$', t, re.M), t)
    t = bob('T=$(cat /tmp/tty2); stat -c "%a %U %F" $T; timeout 3 head -c 1 $T; echo evil > $T; stty -F $T -a; stty -F $T echo; chmod 666 $T; chown bob $T; '
            'for f in /dev/tty1 /dev/tty3 /dev/console; do timeout 3 head -c 1 $f; echo evil > $f; done')
    check("another user's terminal is closed: what is typed, what it shows, its settings", len(re.findall(r'(?i)permission denied|not permitted', t)) == 12 and '600 banana character special file' in t, t)
    sh('chmod 620 $(cat /tmp/tty2)')
    t = bob(r'T=$(cat /tmp/tty2); printf "hi from bob \\303\\251\\033[2J\\302\\233c\\rX\\n" > $T && echo wrote; timeout 3 head -c 1 $T; stty echo < $T; exec 5> $T; stty echo <&5; echo end')
    u = sh('sleep 1; grep -a "from bob" /tmp/typed | od -An -c')
    check('opened to others: text, and no control codes', 'wrote' in t and len(re.findall(r'(?i)permission denied|not permitted', t)) >= 2 and '033' not in u and '^   [' in u and '303 251' in re.sub(' +', ' ', u) and '302' not in u, t + u)
    t = bob('tty < /dev/tty; echo mine > /dev/tty; T=$(tty); echo again > $T')
    check('the terminal one is on is open to one, whoever began there', 'mine' in t and 'again' in t and 'denied' not in t, t)

    t = bob('for f in clock net/interfaces net/firewall net/ipv6 hw/ctl; do (echo off > /proc/$f) 2>&1; done; hostname evil; date -s 10:00; reboot')
    check("the system's orders are root's", len(re.findall(r'(?i)permission denied|not permitted|administrator|authorization|refused', t)) >= 7, t)
    t = bob('for d in $(lsblk | grep -o "^[a-z]*[0-9]*"); do head -c 512 /dev/$d | wc -c; done; head -c 512 /dev/ide0')
    check('whole drives are not read by just anybody', not re.search(r'^512$', t, re.M) and re.search('(?i)permission denied', t), t)
    t = sh('doas head -c 1024 /dev/ide0 | tail -c 512 | head -c 11; echo; echo x | doas dd of=/dev/ide0 bs=512 conv=sync 2>&1 | head -1')
    check('... by root, and not written', 'hello drive' in t and 'ead-only' in t, t)
    sh('echo > /tmp/shared; chmod 666 /tmp/shared; curl -s -o /tmp/p.bmp http://10.0.2.2:%d/p.bmp' % web.server_port)
    t = bob('cd /tmp; ln /etc/doas.conf kept; ln /bin/bash kept2; echo mine > b1; ln b1 b2 && cat b2; ln -s /etc/made trap; ln -s /etc trapdir; ln -s /etc/passwd pw; head -c 4 pw; echo')
    check('no second name for what is not yours', len(re.findall('not permitted', t)) == 2 and 'mine' in t, t)
    check('... one\'s own link works', re.search(r'^root$', t, re.M), t)
    t = sh('echo a > /tmp/trap; doas sh -c "echo a > /tmp/trap"; doas cp /etc/hosts /tmp/trap; doas cat /tmp/pw; doas touch /tmp/trapdir/made; cat /tmp/pw; ls /etc/made; ls -l /tmp/pw')
    check('another\'s link in /tmp leads nobody anywhere, root neither', len(re.findall(r'(?i)permission denied', t)) == 6 and 'No such file' in t and 'root:' not in t and 'pw -> /etc/passwd' in t, t)
    t = bob('/tmp/ask_root fd /etc/passwd; (echo x >> /etc/passwd) 2>&1')
    check('a file opened to read gives no right over it', 'fd open mode -1 owner -1 group -1 date -1 touch -13' in t and re.search('(?i)permission denied', t), t)
    t = bob('echo > mine; /tmp/ask_root fd mine; stat -c "%a %u %g" mine; touch -h -d @5 /bin/true; touch -h /bin/true; touch -d @5 /tmp/shared; touch /tmp/shared; stat -c %Y-%n /bin/true /tmp/shared')
    check('... over one\'s own, yes', 'fd open mode 0 owner 0 group -1 date 0 touch 0' in t and '666 1001 1001' in t, t)
    check('another\'s file: its dates only to now, and only if one may write it; a link\'s not', len(re.findall(r'^touch: ', t, re.M)) == 3 and not re.search(r'^5-', t, re.M), t)
    sh('mkdir -p /tmp/own/in; cp /tmp/p.bmp /tmp/own/; cp /tmp/p.bmp /tmp/shut.bmp; chmod 600 /tmp/shut.bmp; chmod 700 /tmp/own')
    t = bob('/tmp/ask_root img /tmp/p.bmp /tmp; /tmp/ask_root img /tmp/own/p.bmp /tmp/own/in; /tmp/ask_root img /tmp/shut.bmp /tmp/own')
    check('a picture one may not read is not decoded, a closed folder not looked into', 'image 2 folder 0' in t and 'image -1 folder -1' in t and 'image -1 folder 0 no permission' in t, t)
    # a command with fewer rights
    sh('mkdir -p ~/c/in ~/c/out; echo mine > ~/c/secret; echo read > ~/c/in/a; cd ~/c')
    t = sh('confine cat secret in/a; confine -r in cat secret in/a; confine -r in ls in; confine -r in sh -c "echo x > in/b; echo x > out/b"; ls in out', 90)
    check('confine: no file but what it is given', len(re.findall('(?i)permission denied', t)) == 5 and 'mine' not in t and len(re.findall(r'^read$', t, re.M)) == 1 and len(re.findall(r'^a$', t, re.M)) == 2 and not re.search(r'^b$', t, re.M), t)
    t = sh('confine -r in -w out sh -c "cp in/a out/c && mv out/c out/d && mkdir out/e && echo x > out/e/f && ln -s ../secret out/l; cat out/l out/d"; ls -R out')
    check('... and what it may write', re.search(r'(?i)out/l: permission denied', t) and re.search(r'^read$', t, re.M) and re.search(r'^f$', t, re.M) and 'mine' not in t, t)
    t = sh('confine curl -sS -m 9 http://10.0.2.2:%d/p.bmp | wc -c; confine -k net curl -sS -m 9 http://10.0.2.2:%d/p.bmp | wc -c; confine -k net sh -c "cat secret; curl -sS -m 9 -o out/p http://10.0.2.2:%d/p.bmp"; ls out' % ((web.server_port,) * 3), 90)
    check('... no network but with -k net, which opens no file', re.search(r'^0$', t, re.M) and re.search(r'^70$', t, re.M) and 'mine' not in t and not re.search(r'^p$', t, re.M), t)
    t = sh('sleep 300 & P=$!; confine sh -c "ps aux | wc -l; kill $P; ls /proc/$P; doas -n id; cat /etc/shadow; grep Confined /proc/self/status; echo off > /proc/clock"; kill -0 $P && echo alive; kill $P; grep Confined /proc/self/status', 90)
    check('... nobody else\'s processes, no root', re.search(r'^[1-5]$', t, re.M) and 'alive' in t and 'uid=0' not in t and 'root:' not in t and re.search(r'Confined:\s+1', t) and re.search(r'Confined:\s+0', t), t)
    t = sh('confine -k nothing ls; echo r-$?; confine -r /nosuch ls; echo r-$?; confine; echo r-$?; confine nosuch; echo r-$?; confine sh -c "exit 7"; echo r-$?')
    check('... what it says when it cannot', re.findall(r'^r-(\d+)$', t, re.M) == ['125', '125', '125', '127', '7'], t)
    sh('cd; rm -r ~/c')
    t = sh('ls -l /etc /home/banana 2>/dev/null | grep -c "^-......rw"')
    check('nothing in /etc is for everybody to write', re.search(r'^0$', t, re.M), t)
    t = sh('dmesg | grep -ic "page fault\\|panic\\|overrun"')
    check('the kernel has nothing to say', re.search(r'^0$', t, re.M), t)
finally:
    q.kill(); q.wait()
    os.chdir(root)
    subprocess.run(['rm', '-r', tmp])
print(f'{good} ok, {bad} failed; log: {out}/serial.log')
sys.exit(1 if bad else 0)

#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The servers in ring 3 (64-bit), in QEMU: OpenSSH (ports/openssh) for
`sshd start` and Apache (ports/apache2) for `httpd start`, reached from
this machine through QEMU's port forwarding:
  - both run as programs: sshd as root (its pre-login half as sshd),
    Apache as www-data; `sshd status` / `httpd status` say so;
  - Apache: a file, HEAD, a folder's listing, 404, a .php page refused,
    its access log;
  - OpenSSH: a password login (checked by Banana OS's own passwords), a
    wrong password refused, a command's output and the user's id, scp
    both ways, sftp, the host key's fingerprint the one `sshd status`
    shows; the client: ssh-keygen and ssh to this machine itself with a key;
  - stopping both leaves none of their processes;
  - numbers: the starts, 50 page requests, 5 logins (run with --iso of an
    older build for the kernel's own servers)."""
import argparse, os, re, subprocess, sys, threading, time, tempfile
from pathlib import Path

root = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser(description=__doc__)
ap.add_argument('--iso', default='Banana_OS.iso')
ap.add_argument('--smp', default='2')
ap.add_argument('--ssh-port', type=int, default=12222)
ap.add_argument('--http-port', type=int, default=18080)
a = ap.parse_args()
out = root / 'build/logs/servers'
out.mkdir(parents=True, exist_ok=True)
PW = 'sshtest-pw1'
US = '${EPOCHREALTIME/./}'
H = '/home/banana'
cmds = [
    # (doas without a password from here: the password set next would make it ask)
    'doas sh -c "echo permit nopass :wheel >> /etc/doas.conf"',
    f'(umask 077; printf "\\n{PW}\\n" > {H}/pw); sysconf passwd {H}/pw | tail -1 | sed "s/^/pw /"',
    'doas sh -c "mkdir -p /var/www/dir; printf hello-apache > /var/www/t.txt; printf \'<?php echo 1;\' > /var/www/x.php; '
    'printf a > /var/www/dir/a.txt; head -c 1000000 /dev/urandom > /var/www/big.bin"',
    f'for i in 1 2 3; do s={US}; sha256sum /var/www/big.bin > /dev/null; echo "cpu-off-us $(( {US} - s ))"; done',
    f's={US}; doas sshd start | sed "s/^/sshd: /"; echo "sshd-start-us $(( {US} - s ))"',
    f's={US}; doas httpd start | sed "s/^/httpd: /"; echo "httpd-start-us $(( {US} - s ))"',
    'for d in /proc/[0-9]*; do n=$(cat $d/comm 2>/dev/null); case "$n" in *ssh*|httpd) '
    'echo "proc $n $(grep ^Uid: $d/status | cut -f2) $(grep ^VmRSS: $d/status | tr -s \"\t \" \" \")";; esac; done',
    'ssh -V 2>&1 | sed "s/^/ver /"',
    f'mkdir -p {H}/.ssh; ssh-keygen -q -t ed25519 -N "" -f {H}/.ssh/id_ed25519 < /dev/null; '
    f'cat {H}/.ssh/id_ed25519.pub >> {H}/.ssh/authorized_keys; chmod 600 {H}/.ssh/authorized_keys; ls {H}/.ssh | sed "s/^/keys /"',
    'ssh -o StrictHostKeyChecking=no -o BatchMode=yes -o UserKnownHostsFile=/dev/null localhost "echo client-ok \\$(id -u)" 2>&1 | sed "s/^/cl /"',
    # (OpenSSL's kinds: a key of each lets in alone)
    f'for t in rsa ecdsa; do ssh-keygen -q -t $t -N "" -f {H}/k-$t < /dev/null; cat {H}/k-$t.pub >> {H}/.ssh/authorized_keys; '
    f'ssh -F none -i {H}/k-$t -o IdentitiesOnly=yes -o StrictHostKeyChecking=no -o BatchMode=yes -o UserKnownHostsFile=/dev/null localhost "echo by-$t \\$(id -u)" 2>&1 | sed "s/^/kt /"; done',
    # ssh-agent, by its AF_UNIX socket: it alone has the private key now
    f'eval $(ssh-agent -s) > /dev/null; ssh-add -q {H}/.ssh/id_ed25519; ssh-add -l 2>&1 | sed "s/^/agent /"; mv {H}/.ssh/id_ed25519 {H}/key-off; '
    'ssh -o StrictHostKeyChecking=no -o BatchMode=yes -o UserKnownHostsFile=/dev/null localhost "echo by-agent \\$(id -u)" 2>&1 | sed "s/^/ag /"; '
    f'mv {H}/key-off {H}/.ssh/id_ed25519; ssh-agent -k > /dev/null; ssh-add -l 2>&1 | sed "s/^/agent-gone /"',
    f'for i in 1 2 3; do s={US}; sha256sum /var/www/big.bin > /dev/null; echo "cpu-on-us $(( {US} - s ))"; done',
    'echo SERVERS-UP; sleep 240',
    'tail -4 /var/log/apache2/access.log | sed "s/^/acc /"',
    # another user, with a terminal of their own: theirs, and noted while they are on it
    f'doas adduser --no-password bob > /dev/null 2>&1; doas sh -c "mkdir -p /home/bob/.ssh; cp {H}/.ssh/id_ed25519.pub /home/bob/.ssh/authorized_keys; '
    'chown -R bob /home/bob/.ssh; chmod 700 /home/bob/.ssh; chmod 600 /home/bob/.ssh/authorized_keys"; '
    'ssh -tt -o StrictHostKeyChecking=no -o BatchMode=yes -o UserKnownHostsFile=/dev/null bob@localhost '
    '"stat -c \'%U %a\' \\$(tty); echo open > \\$(tty); who; id -un" 2>&1 | sed "s/^/bt /"; who | sed "s/^/after /"; who -b | sed "s/^/boot /"',
    'doas grep Accepted /var/log/sshd.log | sed "s/^/slog /"',
    f'doas sshd stop; s={US}; doas httpd stop; echo "httpd-stop-us $(( {US} - s ))"; doas tail -4 /var/log/apache2/error.log | sed "s/^/elog /"',
    f'cmp -s {H}/up.bin /var/www/big.bin && echo scp-up-same',
    'sleep 1; cat /proc/[0-9]*/comm 2>/dev/null | grep -cE "^(sshd|httpd)" | sed "s/^/left /"',
]
qemu = ['-accel', 'tcg,thread=multi', '-smp', a.smp, '-m', '2G', '-vga', 'std', '-cdrom', a.iso, '-boot', 'd',
        '-nic', 'none', '-netdev', f'user,id=n0,hostfwd=tcp:127.0.0.1:{a.ssh_port}-:22,hostfwd=tcp:127.0.0.1:{a.http_port}-:80',
        '-device', 'e1000,netdev=n0']
log = out / (Path(a.iso).stem + '-serial.log')
args = [sys.executable, 'tools/serialtest.py', '--log', str(log), '--boot-timeout', '900', '--timeout', '400']
for c in cmds: args += ['--cmd', c]

host = {}
def run(cmd, **kw):
    t0 = time.monotonic()
    r = subprocess.run(cmd, capture_output=True, text=True, errors='replace', timeout=kw.pop('timeout', 120), **kw)
    return r, time.monotonic() - t0

SSH = ['-p', str(a.ssh_port), '-o', 'StrictHostKeyChecking=no', '-o', 'UserKnownHostsFile=/dev/null',
       '-o', 'PreferredAuthentications=password', '-o', 'PubkeyAuthentication=no', '-o', 'ConnectTimeout=60']
def phases(cmd, marks):
    """run cmd, time stamping its stderr lines: [(mark, seconds)] for each mark seen"""
    t0 = time.monotonic()
    pr = subprocess.Popen(cmd, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True, errors='replace')
    seen = []
    for line in pr.stderr:
        for m in marks:
            if m in line and m not in [x for x, _ in seen]: seen.append((m, time.monotonic() - t0))
    pr.wait(timeout=120)
    seen.append(('end', time.monotonic() - t0))
    return seen

SSH_MARKS = ['Connection established', 'Remote protocol version', 'kex: algorithm', 'SSH2_MSG_KEX_ECDH_REPLY received',
             'SSH2_MSG_NEWKEYS received', 'SSH2_MSG_SERVICE_ACCEPT received', 'Authentications that can continue',
             'Authenticated to', 'channel 0: open confirm', 'exit-status']

def host_side():
    while True:
        time.sleep(2)
        if log.exists() and 'SERVERS-UP\n' in log.read_text(errors='replace').replace('\r', ''):
            break
        if host.get('stop'): return
    U = f'http://127.0.0.1:{a.http_port}'
    try:
        host['t'], _ = run(['curl', '-s', U + '/t.txt'])
        host['head'], _ = run(['curl', '-sI', U + '/t.txt'])
        host['dir'], _ = run(['curl', '-s', U + '/dir/'])
        host['404'], _ = run(['curl', '-s', '-o', '/dev/null', '-w', '%{http_code}', U + '/nope'])
        host['php'], _ = run(['curl', '-s', '-o', '/dev/null', '-w', '%{http_code}', U + '/x.php'])
        t0 = time.monotonic()
        ok = 0
        for _ in range(50):
            r, _ = run(['curl', '-s', U + '/t.txt'])
            ok += r.stdout == 'hello-apache'
        host['http50'] = (ok, time.monotonic() - t0)
        host['curlw'] = [run(['curl', '-s', '-o', '/dev/null', '-w', '%{time_connect} %{time_starttransfer} %{time_total}',
                              U + '/t.txt'])[0].stdout for _ in range(3)]
        big = Path(tempfile.mkdtemp(dir=out)) / 'big.bin'
        r, dt = run(['curl', '-s', '-o', str(big), U + '/big.bin'])
        host['bigdl'] = (big.stat().st_size if big.exists() else 0, dt)
        host['bad'], _ = run(['sshpass', '-p', 'wrong-pw', 'ssh', *SSH, 'banana@127.0.0.1', 'echo no'])
        times = []
        for i in range(5):
            r, dt = run(['sshpass', '-p', PW, 'ssh', *SSH, 'banana@127.0.0.1', 'echo ssh-ok; id -u; uname -s'])
            times.append(dt)
            if i == 0: host['ssh'] = r
        host['ssh5'] = times
        host['sshph'] = phases(['sshpass', '-p', PW, 'ssh', '-vvv', *SSH, 'banana@127.0.0.1', 'echo ph'], SSH_MARKS)
        r, dt = run(['sshpass', '-p', PW, 'scp', '-P', str(a.ssh_port), *SSH[2:], str(big), 'banana@127.0.0.1:up.bin'])
        host['scpup'] = (r.returncode, dt)
        back = big.with_name('back.bin')
        r, dt = run(['sshpass', '-p', PW, 'scp', '-P', str(a.ssh_port), *SSH[2:], 'banana@127.0.0.1:/var/www/big.bin', str(back)])
        host['scpdown'] = (r.returncode, dt, back.exists() and back.read_bytes() == big.read_bytes())
        host['sftp'], _ = run(['sshpass', '-p', PW, 'sftp', '-P', str(a.ssh_port), *SSH[2:], 'banana@127.0.0.1'],
                               input='ls /var/www\nbye\n')
        ks, _ = run(['ssh-keyscan', '-p', str(a.ssh_port), '-t', 'ed25519', '127.0.0.1'])
        fp, _ = run(['ssh-keygen', '-lf', '-'], input=ks.stdout)
        host['fp'] = fp.stdout
    except Exception as e:
        host['error'] = repr(e)

th = threading.Thread(target=host_side, daemon=True)
th.start()
subprocess.run(args + ['--'] + qemu, cwd=root, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
host['stop'] = True
th.join(5)
text = re.sub(r'\x1b\[[0-9;?]*[A-Za-z]', '', log.read_text(errors='replace')).replace('\r', '')

def has(rx): return re.search(rx, text) is not None
def hs(k, attr='stdout'): v = host.get(k); return getattr(v, attr) if v is not None else ''
fpm = re.search(r'host key: ED25519 (SHA256:\S+)', text)
checks = [
    ('a password set', has(r'pw ok\n')),
    ('sshd: OpenSSH, in ring 3', has(r'sshd: sshd: running on port 22 - OpenSSH, in ring 3')),
    ('httpd: Apache as www-data', has(r'httpd: httpd: running on port 80') and has(r'Apache, in ring 3 as www-data')),
    ('processes: sshd as root, Apache as www-data', has(r'\nproc sshd 0 ') and has(r'\nproc httpd 33 ')),
    ('ssh -V: OpenSSH', has(r'ver OpenSSH_10\.6p2')),
    ('client: ssh-keygen, ssh with a key to itself', has(r'keys id_ed25519\.pub') and has(r'cl client-ok 1000')),
    ('client: RSA and ECDSA keys', has(r'kt by-rsa 1000') and has(r'kt by-ecdsa 1000')),
    ('client: ssh-agent has the key, ssh uses it', has(r'agent 256 SHA256:') and has(r'ag by-agent 1000') and has(r'agent-gone ')),
    ('Apache: a file', hs('t') == 'hello-apache'),
    ('Apache: HEAD', 'Server: Apache' in hs('head') and 'HTTP/1.1 200' in hs('head')),
    ('Apache: a folder listing', 'a.txt' in hs('dir') and 'Index of /dir' in hs('dir')),
    ('Apache: 404, .php refused', hs('404') == '404' and hs('php') == '403'),
    ('Apache: 50 requests', host.get('http50', (0,))[0] == 50),
    ('Apache: a 1 MB file', host.get('bigdl', (0,))[0] == 1000000),
    ('Apache: its access log', has(r'acc 10\.0\.2\.2 .*"GET /\S* HTTP/1\.1" 200')),
    ('ssh: a wrong password refused', host.get('bad') is not None and host['bad'].returncode != 0),
    ('ssh: a password login, a command', re.search(r'ssh-ok\n1000\nBanana', hs('ssh')) is not None),
    ('scp: up and down', host.get('scpup', (1,))[0] == 0 and 'scp-up-same' in text and host.get('scpdown', (1, 0, False))[0] == 0 and host['scpdown'][2]),
    ('sftp: a folder listed', 'big.bin' in hs('sftp') and 't.txt' in hs('sftp')),
    ('host key: the fingerprint sshd status shows', bool(fpm) and fpm.group(1) in host.get('fp', '')),
    ('ssh: another user, on a terminal of their own', has(r'\nbt bob 600\n') and has(r'\nbt open\n') and has(r'\nbt bob\n')),
    ('who: the one on ssh, and from where; not after', has(r'\nbt bob +pts/\d+ .*\((127\.0\.0\.1|::1|localhost)\)') and has(r'\nafter banana +ttyS0 ') and not has(r'\nafter bob ') and has(r'\nboot +system boot +\d{4}-')),
    ('sshd log: the login', has(r'slog .*Accepted password for banana')),
    ('stopped: no server left', has(r'left 0\n')),
]
bad = 0
for name, ok in checks:
    bad += not ok
    print(('PASS ' if ok else 'FAIL ') + name)
for rx in [r'cpu-(?:off|on)-us \d+', r'sshd-start-us \d+', r'httpd-start-us \d+', r'httpd-stop-us \d+', r'\nelog .*', r'\nproc .*', r'\nver .*']:
    for mm in re.finditer(rx, text): print('  ' + mm.group(0).strip())
if 'http50' in host: print(f"  50 page requests: {host['http50'][1]:.2f} s ({host['http50'][0]} ok)")
if 'bigdl' in host: print(f"  1 MB download: {host['bigdl'][1]:.2f} s")
if 'ssh5' in host: print('  5 ssh logins + command: ' + ', '.join(f'{t:.2f}' for t in host['ssh5']) + ' s')
if 'curlw' in host: print('  curl connect / first byte / total: ' + ' | '.join(host['curlw']))
if 'sshph' in host: print('  ssh phases: ' + ', '.join(f'{m} {t:.2f}' for m, t in host['sshph']))
if 'scpup' in host: print(f"  scp 1 MB up: {host['scpup'][1]:.2f} s, down: {host['scpdown'][1]:.2f} s")
if 'error' in host: print('  host side: ' + host['error'])
print(f'log: {log}')
sys.exit(1 if bad else 0)

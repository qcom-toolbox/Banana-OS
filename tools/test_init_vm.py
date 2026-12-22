#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""init, process 1 (apps/init), in QEMU: it is there and cannot be killed
by a signal, takes the orphans and their status, starts a service at a
request and again when it dies (sshd, Apache with its children), says why
one does not start, is started again itself without stopping its services,
and refuses a request that is not root's."""
import argparse, re, subprocess, sys
from pathlib import Path
root = Path(__file__).resolve().parent.parent
ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
ap.add_argument('--iso', default=str(root / 'Banana_OS.iso'))
a = ap.parse_args()
out = root / 'build/logs/init'
out.mkdir(parents=True, exist_ok=True)
PID = "$(sed 's/^[^ ]* [^ ]* \\([0-9]*\\).*/\\1/' /run/init/%s.state)"
S, W = PID % 'sshd', PID % 'httpd'
UP = 'for i in $(seq 100); do service %s status > /tmp/st && ! grep -q "process %s," /tmp/st && break; sleep 0.2; done'
cmds = [
    'doas sh -c "echo permit nopass :wheel >> /etc/doas.conf"',
    'grep "^Name\\|^PPid\\|^Uid" /proc/1/status | tr "\\n\\t" "  " | sed "s/^/one /"; echo',
    'doas kill -9 1; doas kill -TERM 999999; sleep 0.3; echo "alive $(cat /proc/1/comm)"',
    # an orphan: init is its parent, and nothing of it stays
    'bash -c "sleep 3 & echo \\$! > /tmp/o"; o=$(cat /tmp/o); grep PPid /proc/$o/status | sed "s/^/orphan /"; sleep 4; ls -d /proc/$o 2>&1 | sed "s/^/gone /"',
    'service sshd start 2>&1 | sed "s/^/user /"',
    'doas sshd start | sed "s/^/ssh /"; service | sed "s/^/list /"',
    f'p={S}; doas kill -9 $p; ' + UP % ('sshd', '$p') + '; sed "s/^/again /" /tmp/st',
    'doas service httpd start; echo "http-rc $?"; curl -s http://127.0.0.1/ | grep -c "Banana OS web server" | sed "s/^/page /"',
    f'p={W}; doas kill -9 $p; ' + UP % ('httpd', '$p') + '; sed "s/^/wagain /" /tmp/st; curl -s http://127.0.0.1/ | grep -c "Banana OS web server" | sed "s/^/wpage /"',
    # init itself, another one: the services go on, still watched
    f'p={S}; doas service init restart; sleep 3; echo "$p {S} $(cat /proc/1/comm)"; grep "taken over" /var/log/init.log | sed "s/^/over /"'.replace('echo "', 'echo "new '),
    f'p={S}; grep PPid /proc/$p/status | sed "s/^/newp /"; doas kill -9 $p; ' + UP % ('sshd', '$p') + '; sed "s/^/new2 /" /tmp/st',
    'doas sysadm service httpd stop | sed "s/^/sys /"; service httpd status | sed "s/^/sysst /"; doas sysadm service httpd start | sed "s/^/sys2 /"; httpd status | sed "s/^/sysst2 /"',
    'doas sh -c "echo Nonsense >> /etc/apache2/httpd.conf"; doas service httpd restart 2>&1 | sed "s/^/bad /"; service httpd status | sed "s/^/badst /"',
    'doas service httpd start 2>&1 | head -1 | sed "s/^/bad2 /"; doas service nothing start 2>&1 | sed "s/^/none /"',
    'doas service sshd stop; echo "stop-rc $?"; service sshd status | sed "s/^/stopped /"; cat /proc/[0-9]*/comm | grep -c "^sshd" | sed "s/^/left /"',
    # the consoles: init's child, the user's, a terminal of its own, not a service
    'ps -o ppid=,user=,tty= -p $$ | tr -s " " | sed "s/^ */con /"; echo "env $HOME $USER $TERM ${TERMCAP:0:5} $PWD"; echo "groups $(id -Gn)"',
    'echo "before $$"; doas service init restart; sleep 3; echo "after $$ $(sed -n "s/ttyS0 //p" /run/init/consoles.run)"',
    'echo $$ > /tmp/old; exit',
    'echo "shells $(cat /tmp/old) $$ $PPID"',
    'cat /var/log/init.log | sed "s/^/log /"',
]
log = out / (Path(a.iso).stem + '-serial.log')
args = [sys.executable, 'tools/serialtest.py', '--log', str(log), '--boot-timeout', '600', '--timeout', '120']
for c in cmds: args += ['--cmd', c]
subprocess.run(args + ['--', '-accel', 'tcg,thread=multi', '-smp', '2', '-m', '1G', '-vga', 'std', '-cdrom', a.iso, '-boot', 'd',
                       '-nic', 'user,model=e1000'], cwd=root, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
text = re.sub(r'\x1b\[[0-9;?]*[A-Za-z]', '', log.read_text(errors='replace')).replace('\r', '')
def g(k): return '\n'.join(re.findall(rf'^{k} (.*)$', text, re.M))
checks = [
    ('process 1: init, root, no parent', re.search(r'init .*PPid: *0 .*Uid: *0', g('one'))),
    ('SIGKILL does not end it', g('alive') == 'init'),
    ('an orphan is its child', 'PPid:\t1' in g('orphan') or 'PPid: 1' in g('orphan')),
    ('and leaves nothing when it ends', 'No such file' in g('gone')),
    ('a user cannot ask', 'only root' in g('user')),
    ('sshd start: up', 'running on port 22' in g('ssh') and re.search(r'sshd +up +process', g('list'))),
    ('sshd killed: started again', re.search(r'sshd +up .*started again 1 time', g('again'))),
    ('httpd start: its page', g('http-rc') == '0' and g('page') == '1'),
    ('Apache killed: started again, its page', re.search(r'httpd +up .*started again 1 time', g('wagain')) and g('wpage') == '1'),
    ('another init: sshd goes on', re.match(r'(\d+) \1 init$', g('new')) and 'sshd' in g('over')),
    ('its child now, started again when killed', '1' in g('newp') and re.search(r'sshd +up .*started again 2 times', g('new2'))),
    ("sysadm (Settings): Apache stopped and started", g('sys') == 'ok' and 'down' in g('sysst') and g('sys2') == 'ok' and 'running on port 80' in g('sysst2')),
    ('a service that cannot start says why', 'Nonsense' in g('bad') and 'failed' in g('badst') and 'Nonsense' in g('bad2')),
    ('no such service', 'no service nothing' in g('none')),
    ('sshd stopped', g('stop-rc') == '0' and 'down' in g('stopped') and g('left') == '0'),
    ("a console's shell: init's child, the user's, on ttyS0", re.search(r'^1 banana ttyS0', g('con'), re.M)),
    ('its environment, folder and groups', g('env') == '/home/banana banana xterm-256color xterm /home/banana' and 'wheel' in g('groups')),
    ('another init: the shell goes on, known to it', (m := re.search(r'^before (\d+)', text, re.M)) and g('after').endswith(f'{m[1]} {m[1]}')),
    ('exit: another shell', (m := re.match(r'(\d+) (\d+) 1$', g('shells'))) and m[1] != m[2]),
]
for name, ok in checks: print('PASS' if ok else 'FAIL', name)
if not all(ok for _, ok in checks):
    for k in 'one alive orphan gone user ssh list again http-rc page wagain wpage new over newp new2 sys sysst sys2 sysst2 bad badst bad2 none stop-rc stopped left con env groups before after shells log'.split():
        for l in g(k).split('\n'): print(f'  {k}: {l}')
print('log:', log)
sys.exit(not all(ok for _, ok in checks))

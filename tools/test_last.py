#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""last (apps/procps/last.c) on histories of logins made for it: sessions that
ended with a logout, with the next login, with the system going down, with a
crash; a file cut short; names that fill their field. Built for this computer."""
import os, subprocess, sys, tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
WRITER = r'''
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <utmpx.h>
/* TYPE LINE USER HOST TIME PID, a record a line, "-": empty */
int main(void) {
    char type[16], line[64], user[64], host[300];
    long t; int pid;
    while (scanf("%15s %63s %63s %299s %ld %d", type, line, user, host, &t, &pid) == 6) {
        struct utmpx u;
        memset(&u, 0, sizeof u);
        u.ut_type = !strcmp(type, "boot") ? BOOT_TIME : !strcmp(type, "down") ? RUN_LVL : !strcmp(type, "in") ? USER_PROCESS : DEAD_PROCESS;
        strncpy(u.ut_line, line, sizeof u.ut_line);
        if (strcmp(user, "-")) strncpy(u.ut_user, user, sizeof u.ut_user);
        if (strcmp(host, "-")) strncpy(u.ut_host, host, sizeof u.ut_host);
        u.ut_tv.tv_sec = t;
        u.ut_pid = pid;
        fwrite(&u, sizeof u, 1, stdout);
    }
    return 0;
}
'''
MAIN = '#include "last.h"\nint main(int c, char** v) { return last_main(c, v); }\n'
H, D = 3600, 86400
T = 1798761600                                      # 2027-01-01 00:00 UTC, a Friday
bad = 0

def check(name, ok, seen=''):
    global bad
    bad += not ok
    print(('PASS ' if ok else 'FAIL ') + name + ('' if ok else '\n' + seen))

with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)
    (tmp / 'w.c').write_text(WRITER)
    (tmp / 'm.c').write_text(MAIN)
    flags = ['-O1', '-g', '-Wall', '-Wextra', '-fsanitize=address,undefined', '-fno-sanitize-recover=all', '-D_GNU_SOURCE']
    subprocess.run(['gcc', *flags, '-o', tmp / 'w', tmp / 'w.c'], check=True)
    subprocess.run(['gcc', *flags, '-I', ROOT / 'apps/procps', '-o', tmp / 'last', tmp / 'm.c', ROOT / 'apps/procps/last.c'], check=True)

    def last(records, *args, cut=None):
        data = subprocess.run([tmp / 'w'], input=''.join(' '.join(map(str, r)) + '\n' for r in records).encode(), stdout=subprocess.PIPE, check=True).stdout
        (tmp / 'wtmp').write_bytes(data[:cut] if cut else data)
        r = subprocess.run([tmp / 'last', '-f', tmp / 'wtmp', *args], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, env={**os.environ, 'TZ': 'UTC'})
        return [' '.join(l.split()) for l in r.stdout.splitlines()], r.stdout + f'rc {r.returncode}'

    me = os.getpid()
    R = [('boot', '~', 'reboot', '0.5', T, 0), ('in', 'tty1', 'ann', '-', T + 60, 11), ('in', ':0', 'ann', '-', T + 120, 1), ('out', ':0', '-', '-', T + 2 * H, 1),
         ('in', 'pts/0', 'bob', '10.0.0.7', T + H, 30), ('in', 'pts/0', 'cat', '10.0.0.8', T + H + 300, 31), ('down', '~', 'shutdown', '0.5', T + 3 * H, 0),
         ('boot', '~', 'reboot', '0.6', T + D, 0), ('in', 'tty1', 'ann', '-', T + D + 60, 12),
         ('boot', '~', 'reboot', '0.6', T + 4 * D, 0), ('in', 'tty1', 'ann', '-', T + 4 * D + 60, me), ('in', 'pts/0', 'bob', '10.0.0.7', T + 4 * D + 90, 2 ** 22 - 3)]
    got, raw = last(R)
    want = ['bob pts/0 10.0.0.7 Tue Jan 5 00:01 - gone, no logout',
            'ann tty1 Tue Jan 5 00:01 still logged in',
            'reboot system boot 0.6 Tue Jan 5 00:00 still running',
            'ann tty1 Sat Jan 2 00:01 - crash (2+23:59)',
            'reboot system boot 0.6 Sat Jan 2 00:00 - crash (3+00:00)',
            'cat pts/0 10.0.0.8 Fri Jan 1 01:05 - down (01:55)',
            'bob pts/0 10.0.0.7 Fri Jan 1 01:00 - 01:05 (00:05)',
            'ann :0 Fri Jan 1 00:02 - 02:00 (01:58)',
            'ann tty1 Fri Jan 1 00:01 - down (02:59)',
            'reboot system boot 0.5 Fri Jan 1 00:00 - 03:00 (03:00)',
            '', 'wtmp begins Fri Jan 1 00:00:00 2027']
    order = lambda a: sorted(a)
    check('logout, next login, going down, crash, still there', order(got) == order(want), raw)
    check('the newest first', got[0].startswith('bob pts/0') and got[2].startswith('reboot') and got[-3].startswith('reboot system boot 0.5'), raw)
    got, raw = last(R, '-x', 'shutdown')
    check('-x: how long it was off', got[0] == 'shutdown system down 0.5 Fri Jan 1 03:00 - 00:00 (21:00)' and len(got) == 3, raw)
    got, raw = last(R, '-F', '-R', '-n', '1', 'cat')
    check('-F -R -n USER', got[0] == 'cat pts/0 Fri Jan 1 01:05:00 2027 - down (01:55)' and len(got) == 3, raw)
    got, raw = last(R, '-2')
    check('-NUMBER', len(got) == 4, raw)
    got, raw = last(R, '1')
    check('a terminal by its number', len([l for l in got if ' tty1 ' in l]) == 3 and len(got) == 5, raw)
    full = [('boot', '~', 'reboot', '9' * 256, T, 0), ('in', 't' * 32, 'u' * 32, 'h' * 256, T + 60, me)]
    got, raw = last(full, '-F')
    check('names that fill their field', 'u' * 32 in raw and 'rc 0' in raw and 'ERROR' not in raw, raw)
    got, raw = last(R, cut=3 * 384 + 100)
    check('a file cut in the middle of a record', len(got) == 5 and 'rc 0' in raw, raw)
    got, raw = last([('in', f'pts/{i}', 'ann', '-', T + i, me) for i in range(200)])
    check('more terminals than it keeps', len(got) == 202 and 'rc 0' in raw, raw)
    got, raw = last([])
    check('an empty file', got == [] and 'rc 0' in raw, raw)
    r = subprocess.run([tmp / 'last', '-f', tmp / 'none'], stderr=subprocess.PIPE, text=True)
    check('no file', r.returncode == 1 and 'No such file' in r.stderr, r.stderr)
sys.exit(1 if bad else 0)

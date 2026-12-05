#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""A Remote Desktop server on this machine for tools/test_rdp_vm.py: an X
screen (Xvfb) with an xterm in it, shared by FreeRDP's shadow server with
NLA (a SAM file with one user). The guest reaches it as 10.0.2.2:PORT.
  rdpsrv.py DIR PORT USER PASSWORD   (runs until killed)"""
import os, struct, subprocess, sys, time, signal

def md4(msg):
    def F(x, y, z): return (x & y) | (~x & z)
    def G(x, y, z): return (x & y) | (x & z) | (y & z)
    def H(x, y, z): return x ^ y ^ z
    rol = lambda v, s: ((v << s) | (v >> (32 - s))) & 0xFFFFFFFF
    m = msg + b'\x80' + b'\0' * ((55 - len(msg)) % 64) + struct.pack('<Q', len(msg) * 8)
    a, b, c, d = 0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476
    for i in range(0, len(m), 64):
        X = struct.unpack('<16I', m[i:i + 64])
        aa, bb, cc, dd = a, b, c, d
        for k, s in zip(range(16), [3, 7, 11, 19] * 4):
            j = k
            if k % 4 == 0: a = rol((a + F(b, c, d) + X[j]) & 0xFFFFFFFF, s)
            elif k % 4 == 1: d = rol((d + F(a, b, c) + X[j]) & 0xFFFFFFFF, s)
            elif k % 4 == 2: c = rol((c + F(d, a, b) + X[j]) & 0xFFFFFFFF, s)
            else: b = rol((b + F(c, d, a) + X[j]) & 0xFFFFFFFF, s)
        for k, s in zip(range(16), [3, 5, 9, 13] * 4):
            j = (k % 4) * 4 + k // 4
            t = 0x5A827999
            if k % 4 == 0: a = rol((a + G(b, c, d) + X[j] + t) & 0xFFFFFFFF, s)
            elif k % 4 == 1: d = rol((d + G(a, b, c) + X[j] + t) & 0xFFFFFFFF, s)
            elif k % 4 == 2: c = rol((c + G(d, a, b) + X[j] + t) & 0xFFFFFFFF, s)
            else: b = rol((b + G(c, d, a) + X[j] + t) & 0xFFFFFFFF, s)
        order = [0, 8, 4, 12, 2, 10, 6, 14, 1, 9, 5, 13, 3, 11, 7, 15]
        for k, s in zip(range(16), [3, 9, 11, 15] * 4):
            j = order[k]
            t = 0x6ED9EBA1
            if k % 4 == 0: a = rol((a + H(b, c, d) + X[j] + t) & 0xFFFFFFFF, s)
            elif k % 4 == 1: d = rol((d + H(a, b, c) + X[j] + t) & 0xFFFFFFFF, s)
            elif k % 4 == 2: c = rol((c + H(d, a, b) + X[j] + t) & 0xFFFFFFFF, s)
            else: b = rol((b + H(c, d, a) + X[j] + t) & 0xFFFFFFFF, s)
        a, b, c, d = (a + aa) & 0xFFFFFFFF, (b + bb) & 0xFFFFFFFF, (c + cc) & 0xFFFFFFFF, (d + dd) & 0xFFFFFFFF
    return struct.pack('<4I', a, b, c, d)

assert md4(b'abc').hex() == 'a448017aaf21d8525fc10ae87aa6729d'
d, port, user, pw = sys.argv[1], sys.argv[2], sys.argv[3], sys.argv[4]
os.makedirs(d, exist_ok=True)
sam = os.path.join(d, 'SAM')
with open(sam, 'w') as f:
    f.write(f'{user}:::{md4(pw.encode("utf-16-le")).hex()}:::\n')
disp = ':' + str(40 + int(port) % 50)
env = dict(os.environ, DISPLAY=disp, HOME=d)
procs = [subprocess.Popen(['Xvfb', disp, '-screen', '0', '1024x768x24', '-nolisten', 'tcp'],
                          stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)]
time.sleep(1.5)
# an xterm over the whole screen (it has the keyboard: nothing else is there)
procs.append(subprocess.Popen(['xterm', '-geometry', '120x40+0+0', '-bg', '#3060a0', '-fg', 'white', '-e',
                               'bash', '--norc', '-i'], cwd=d, env=env,
                              stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL))
time.sleep(1)
procs.append(subprocess.Popen(['freerdp-shadow-cli3', f'/port:{port}', f'/sam-file:{sam}', '/bind-address:127.0.0.1'],
                              env=env, stdout=open(os.path.join(d, 'shadow.log'), 'w'), stderr=subprocess.STDOUT))
print('ready', flush=True)
def stop(*_):
    for p in procs[::-1]: p.kill()
    sys.exit(0)
signal.signal(signal.SIGTERM, stop)
signal.signal(signal.SIGINT, stop)
while True:
    time.sleep(1)

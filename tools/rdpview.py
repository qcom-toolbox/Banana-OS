#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""FreeRDP's client on this machine, onto a Remote Desktop server (the
guest's rdpd, for tools/test_rdp_vm.py): on its own X screen (Xvfb), so
what it shows can be looked at and keys typed into it.
  rdpview.py HOST:PORT USER PASSWORD OUTDIR [--wait S] [--type TEXT] [--shot NAME]
Prints "rc N" (xfreerdp's exit code, or "rc running" if it was still up and
was stopped), "connect-ms N" (until its window had the remote screen), the
screenshot's file (a .ppm) and the client's log, OUTDIR/<NAME>.log."""
import argparse, ctypes, os, signal, struct, subprocess, sys, time
from pathlib import Path

ap = argparse.ArgumentParser()
ap.add_argument('server'); ap.add_argument('user'); ap.add_argument('password'); ap.add_argument('outdir')
ap.add_argument('--wait', type=float, default=20)
ap.add_argument('--type', default='')
ap.add_argument('--dclick', default='', help='X,Y: double-click there first (then --type)')
ap.add_argument('--shot', default='view')
ap.add_argument('--display', default=':57')
a = ap.parse_args()
out = Path(a.outdir); out.mkdir(parents=True, exist_ok=True)
W, H = 1024, 768
xv = subprocess.Popen(['Xvfb', a.display, '-screen', '0', f'{W}x{H}x24', '-nolisten', 'tcp'],
                      stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
time.sleep(1.5)
env = dict(os.environ, DISPLAY=a.display, HOME=str(out))
log = out / (a.shot + '.log')
t0 = time.monotonic()
cl = subprocess.Popen(['xfreerdp3', f'/v:{a.server}', f'/u:{a.user}', f'/p:{a.password}', '/cert:ignore',
                       f'/size:{W}x{H}', '/bpp:32', '-grab-keyboard', '/log-level:INFO', '+f'],
                      env=env, stdout=open(log, 'w'), stderr=subprocess.STDOUT)

def xwd():
    r = subprocess.run(['xwd', '-root', '-silent', '-display', a.display], capture_output=True)
    d = r.stdout
    if len(d) < 100: return None
    hdr = struct.unpack('>25I', d[:100])
    hsize, w, h, bpp, bpl, ncol = hdr[0], hdr[4], hdr[5], hdr[11], hdr[12], hdr[19]
    px = d[hsize + ncol * 12:]
    if bpp != 32 or len(px) < bpl * h: return None
    rgb = bytearray(w * h * 3)
    for y in range(h):
        row = px[y * bpl:y * bpl + w * 4]
        rgb[y * w * 3:(y + 1) * w * 3] = bytes(b for i in range(0, len(row), 4) for b in (row[i + 2], row[i + 1], row[i]))
    return w, h, bytes(rgb)

def busy(img):                              # share of the screen that is not one colour
    w, h, b = img
    first = b[(h // 2 * w + w // 2) * 3:(h // 2 * w + w // 2) * 3 + 3]
    n = d = 0
    for y in range(0, h, 16):
        for x in range(0, w, 16):
            i = (y * w + x) * 3
            n += 1; d += b[i:i + 3] != first
    return d / n

# the remote screen: when Xvfb's root is no longer all black
connect_ms = None
end = time.monotonic() + a.wait
while time.monotonic() < end and cl.poll() is None:
    img = xwd()
    if img and busy(img) > 0.05 and connect_ms is None:
        connect_ms = int((time.monotonic() - t0) * 1000)
        break
    time.sleep(0.5)
def save(img, name):
    w, h, b = img
    f = out / (name + '.ppm')
    f.write_bytes(b'P6\n%d %d\n255\n' % (w, h) + b)
    return f
if connect_ms is not None:
    print('connect-ms', connect_ms, flush=True)
    time.sleep(3)                           # (the whole screen in)
    img = xwd()
    if img:
        print('first', save(img, a.shot + '-first'), flush=True)

if (a.type or a.dclick) and cl.poll() is None:
    x = ctypes.CDLL('libX11.so.6'); xt = ctypes.CDLL('libXtst.so.6')
    x.XOpenDisplay.restype = ctypes.c_void_p
    dpy = x.XOpenDisplay(a.display.encode())
    x.XKeysymToKeycode.argtypes = [ctypes.c_void_p, ctypes.c_ulong]
    x.XStringToKeysym.restype = ctypes.c_ulong
    xt.XTestFakeKeyEvent.argtypes = [ctypes.c_void_p, ctypes.c_uint, ctypes.c_int, ctypes.c_ulong]
    x.XFlush.argtypes = [ctypes.c_void_p]
    xt.XTestFakeMotionEvent.argtypes = [ctypes.c_void_p, ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_ulong]
    xt.XTestFakeButtonEvent.argtypes = [ctypes.c_void_p, ctypes.c_uint, ctypes.c_int, ctypes.c_ulong]
    names = {' ': 'space', '\n': 'Return', '-': 'minus', '/': 'slash', '.': 'period'}
    time.sleep(2)
    if a.dclick:
        px, py = map(int, a.dclick.split(','))
        xt.XTestFakeMotionEvent(dpy, -1, px, py, 0); x.XFlush(dpy); time.sleep(0.5)
        for _ in range(2):
            xt.XTestFakeButtonEvent(dpy, 1, 1, 0); x.XFlush(dpy); time.sleep(0.05)
            xt.XTestFakeButtonEvent(dpy, 1, 0, 0); x.XFlush(dpy); time.sleep(0.1)
        time.sleep(8)                       # (the window it opens)
    for c in a.type:
        kc = x.XKeysymToKeycode(dpy, x.XStringToKeysym(names.get(c, c).encode()))
        xt.XTestFakeKeyEvent(dpy, kc, 1, 0); x.XFlush(dpy); time.sleep(0.08)
        xt.XTestFakeKeyEvent(dpy, kc, 0, 0); x.XFlush(dpy); time.sleep(0.12)

while time.monotonic() < end and cl.poll() is None:     # (connected until --wait is up)
    time.sleep(0.5)
img = xwd()
if img:
    print('shot', save(img, a.shot), 'busy', round(busy(img), 3), flush=True)
if cl.poll() is None:
    cl.send_signal(signal.SIGTERM)
    try: cl.wait(5)
    except subprocess.TimeoutExpired: cl.kill(); cl.wait()
    print('rc running', flush=True)
else:
    print('rc', cl.returncode, flush=True)
xv.terminate(); xv.wait(5)
print('log', log, flush=True)

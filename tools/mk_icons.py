#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The system's programs' icon.png (the App Store's page, the Apps), from the
drawings the desktop has of them (gui/vecicon.c): 128 x 128, in apps/NAME/.

  tools/mk_icons.py            writes them
  tools/mk_icons.py --check    says whether one is not as its drawing is
  tools/mk_icons.py --sheet F  all drawings at 16, 32 and 48 pixels, on dark and light, in one PNG"""
import ctypes, re, struct, subprocess, sys, tempfile, zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
OF = {'amethyst': 'AMETHYST', 'browser': 'BROWSER', 'code': 'CODEEDITOR', 'devmgr': 'DEVMGR', 'diskmgr': 'DISKMGR', 'files': 'FILES',
      'installer': 'INSTALL', 'launcher': 'APPS', 'mediaplayer': 'MEDIAPLAYER', 'music': 'MUSICPLAYER', 'notepad': 'NOTEPAD',
      'photos': 'PHOTOS', 'settings': 'SETTINGS', 'taskmgr': 'TASKMGR'}
STUB = {
    'types.h': '#include <stdint.h>\n#include <stddef.h>\n',
    'kstring.h': '#include <string.h>\n',
    'kheap.h': '#include <stdlib.h>\n#define kmalloc malloc\n#define kfree free\n#define kzalloc(n) calloc(1, n)\n',
    'gfx.h': '#include <stdint.h>\nuint32_t gfx_mix(uint32_t a, uint32_t b, int t);\nvoid gfx_blend_px(int x, int y, uint32_t c, int a);\nvoid gfx_fill_rect(int x, int y, int w, int h, uint32_t c);\n',
}
MORE = '''
uint32_t gfx_mix(uint32_t a, uint32_t b, int t) { uint32_t r = 0; for (int s = 0; s < 24; s += 8) { int x = a >> s & 255, y = b >> s & 255; r |= (uint32_t)(x + (y - x) * t / 256) << s; } return r; }
void gfx_blend_px(int x, int y, uint32_t c, int a) { (void)x; (void)y; (void)c; (void)a; }
void gfx_fill_rect(int x, int y, int w, int h, uint32_t c) { (void)x; (void)y; (void)w; (void)h; (void)c; }
'''


def png(w, h, rows):
    def part(kind, d): return struct.pack('>I', len(d)) + kind + d + struct.pack('>I', zlib.crc32(kind + d))
    return b'\x89PNG\r\n\x1a\n' + part(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 6, 0, 0, 0)) + part(b'IDAT', zlib.compress(b''.join(b'\0' + r for r in rows), 9)) + part(b'IEND', b'')


with tempfile.TemporaryDirectory() as t:
    for n, x in STUB.items(): (Path(t) / n).write_text(x)
    # (vecicon.c's own folder comes first for "...": a copy of the two alone)
    for n in ('vecicon.c', 'vecicon.h'): (Path(t) / n).write_text((ROOT / 'gui' / n).read_text())
    (Path(t) / 'all.c').write_text('#include "vecicon.c"\n' + MORE)
    subprocess.run(['gcc', '-O2', '-Wall', '-Wextra', '-Werror', '-shared', '-fPIC', '-o', f'{t}/v.so', f'{t}/all.c'], check=True)
    lib = ctypes.CDLL(f'{t}/v.so')
lib.vecicon_drawing.restype = ctypes.c_char_p
names = re.findall(r'\bVI_(\w+)\b', re.sub(r'/\*.*?\*/', '', re.search(r'typedef enum \{(.*?)\} vecicon_t', (ROOT / 'gui/vecicon.h').read_text(), re.S)[1], flags=re.S))[:-1]


def picture(name, size):
    b = (ctypes.c_uint32 * (size * size))()
    lib.vecicon_render(ctypes.c_char_p(lib.vecicon_drawing(names.index(name))), size, b)
    return b


def rgba(c): return bytes((c >> 16 & 255, c >> 8 & 255, c & 255, c >> 24))


if '--sheet' in sys.argv:
    W, CW, CH = 11, 76, 88
    high = -(-len(names) // W) * CH
    im = [bytearray(bytes(g) * (W * CW)) for g in ((30, 38, 50, 255), (236, 240, 245, 255)) for _ in range(high)]
    for k, n in enumerate(names):
        for size, dx, dy in ((48, 14, 2), (16, 6, 60), (32, 30, 52)):
            b = picture(n, size)
            for i, c in enumerate(b):
                for half in (0, high):
                    r, x = im[half + k // W * CH + dy + i // size], (k % W * CW + dx + i % size) * 4
                    a = c >> 24
                    for j, s in enumerate((16, 8, 0)): r[x + j] = ((c >> s & 255) * a + r[x + j] * (255 - a)) // 255
    Path(sys.argv[sys.argv.index('--sheet') + 1]).write_bytes(png(W * CW, high * 2, im))
    sys.exit(0)
stale = []
for app, n in OF.items():
    b = picture(n, 128)
    d = png(128, 128, [b''.join(rgba(c) for c in b[y * 128:y * 128 + 128]) for y in range(128)])
    f = ROOT / 'apps' / app / 'icon.png'
    if '--check' in sys.argv:                                 # (the pixels: another zlib packs them otherwise)
        q = f.read_bytes() if f.exists() else b''
        if not q or zlib.decompress(q[q.index(b'IDAT') + 4:-16]) != zlib.decompress(d[d.index(b'IDAT') + 4:-16]): stale.append(app)
    else: f.write_bytes(d)
if stale: sys.exit(f'not as gui/vecicon.c draws them: {", ".join(stale)} (run tools/mk_icons.py)')
print(f'{len(OF)} icons' + (' are as they are drawn' if '--check' in sys.argv else ' written'))

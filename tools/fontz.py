#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""fontz.py FONT.ttf OUT.z OUT.cov: a built-in font for gui/fontzbin.asm.

OUT.z is the file compressed with zlib. OUT.cov says which blocks of 256 code
points it has something in, one bit each (0x0000-0x10FFFF: 544 bytes), so that
gui/font.c knows without inflating it that a big font has no glyph for a text."""
import struct, sys, zlib


def blocks(d):
    """the numbers of the blocks the font's Unicode tables (format 4 and 12) name"""
    n, = struct.unpack_from('>H', d, 4)
    tables = {d[12 + 16 * i:16 + 16 * i]: struct.unpack_from('>II', d, 20 + 16 * i) for i in range(n)}
    at, _ = tables[b'cmap']
    count, = struct.unpack_from('>H', d, at + 2)
    out = set()
    for i in range(count):
        platform, _, off = struct.unpack_from('>HHI', d, at + 4 + 8 * i)
        t = at + off
        kind, = struct.unpack_from('>H', d, t)
        if platform not in (0, 3): continue
        if kind == 4:
            segs = struct.unpack_from('>H', d, t + 6)[0] // 2
            ends = struct.unpack_from(f'>{segs}H', d, t + 14)
            starts = struct.unpack_from(f'>{segs}H', d, t + 16 + 2 * segs)
            pairs = [(a, b) for a, b in zip(starts, ends) if a != 0xFFFF]
        elif kind == 12:
            groups, = struct.unpack_from('>I', d, t + 12)
            pairs = [struct.unpack_from('>II', d, t + 16 + 12 * k) for k in range(groups)]
        else: continue
        for a, b in pairs: out.update(range(a >> 8, (min(b, 0x10FFFF) >> 8) + 1))
    return out


def main():
    d = open(sys.argv[1], 'rb').read()
    cov = bytearray(0x1100 // 8)
    for b in blocks(d): cov[b >> 3] |= 1 << (b & 7)
    open(sys.argv[3], 'wb').write(cov)
    open(sys.argv[2], 'wb').write(zlib.compress(d, 9))


if __name__ == '__main__': main()

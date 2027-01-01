#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Reads a PDF as the office programs write them (apps/office/pdf.c), strictly:
every place its table names, every stream, every font's tables and letters.
pdfcheck.py FILE prints the text; read(path) gives (pages, title), a page being
(width, height, text, links)."""
import re, struct, sys, zlib


def font(d):
    """a subset: its tables are where they say, whole, and each letter is inside"""
    n = struct.unpack('>H', d[4:6])[0]
    t = {}
    for i in range(n):
        tag, s, o, l = struct.unpack('>4sIII', d[12 + 16 * i:28 + 16 * i])
        b = d[o:o + l]
        assert len(b) == l, tag
        if tag != b'head': assert sum(struct.unpack(f'>{(l + 3) // 4}I', b + b'\0' * (-l % 4))) & 0xFFFFFFFF == s, (tag, 'sum')
        t[tag.decode()] = b
    assert set(t) >= {'glyf', 'head', 'hhea', 'hmtx', 'loca', 'maxp'}, set(t)
    assert sum(struct.unpack(f'>{len(d) // 4}I', d)) & 0xFFFFFFFF == 0xB1B0AFBA, 'the sum of all'
    glyphs = struct.unpack('>H', t['maxp'][4:6])[0]
    loca = struct.unpack(f'>{glyphs + 1}I', t['loca'])
    assert struct.unpack('>h', t['head'][50:52])[0] == 1 and loca[-1] == len(t['glyf']) and list(loca) == sorted(loca)
    for a, b in zip(loca, loca[1:]):                                  # those a letter is made of are there
        g, i = t['glyf'][a:b], 10
        while g and struct.unpack('>h', g[:2])[0] < 0:
            f, k = struct.unpack('>HH', g[i:i + 4])
            assert loca[k + 1] > loca[k] or k == 3 or k == 0, ('a part is missing', k)
            i += 4 + (4 if f & 1 else 2) + (2 if f & 8 else 4 if f & 0x40 else 8 if f & 0x80 else 0)
            if not f & 0x20: break
    return {g for g in range(glyphs) if loca[g + 1] > loca[g]}, glyphs


def read(path):
    d = open(path, 'rb').read()
    assert d.startswith(b'%PDF-1.5\n') and d.endswith(b'%%EOF\n')
    at = int(re.search(rb'startxref\n(\d+)\n%%EOF\n$', d).group(1))
    m = re.compile(rb'xref\n0 (\d+)\n').match(d, at)
    n, p, obj = int(m.group(1)), m.end(), {}
    for i in range(n):
        line = d[p + 20 * i:p + 20 * i + 20]
        assert re.fullmatch(rb'\d{10} \d{5} [nf] \n', line), line
        if not i: continue
        o = int(line[:10])
        h = b'%d 0 obj\n' % i
        assert d[o:o + len(h)] == h, f'object {i} is not there'
        e = d.index(b'\nendobj\n', o)
        body = d[o + len(h):e]
        s = body.find(b'stream\n')
        if s >= 0:
            size = int(re.search(rb'/Length (\d+)>>$', body[:s]).group(1))
            a = o + len(h) + s + 7
            assert d[a + size:a + size + 18] == b'\nendstream\nendobj\n', i
            data = d[a:a + size]
            obj[i] = (body[:s], zlib.decompress(data) if b'FlateDecode' in body[:s] else data)
        else: obj[i] = (body, None)
    trailer = d[p + 20 * n:]
    ref = lambda key, where: int(re.search(rb'/' + key + rb' (\d+) 0 R', where).group(1))
    string = lambda b: bytes.fromhex(b[1:-1].decode()).decode('utf-16') if b[:1] == b'<' else re.sub(rb'\\(.)', rb'\1', b[1:-1]).decode()
    for i, (b, _) in obj.items():
        for r in re.findall(rb'(\d+) 0 R', b): assert int(r) in obj, (i, r)
    fonts = {}
    res = obj[ref(b'Resources', obj[int(re.search(rb'/Kids\[(\d+)', obj[ref(b'Pages', obj[ref(b'Root', trailer)][0])][0]).group(1))][0])][0]
    for name, o in re.findall(rb'/(F\d+) (\d+) 0 R', res):
        b = obj[int(o)][0]
        cid = obj[int(re.search(rb'/DescendantFonts\[(\d+)', b).group(1))][0]
        drawn, glyphs = font(obj[ref(b'FontFile2', obj[ref(b'FontDescriptor', cid)][0])][1])
        means = {int(a, 16): bytes.fromhex(u.decode()).decode('utf-16-be') for a, u in re.findall(rb'^<(\w{4})> <(\w+)>$', obj[ref(b'ToUnicode', b)][1], re.M)}
        fonts[name] = means, drawn, glyphs
    for b, data in obj.values():
        if b'/Image' not in b or b'DCTDecode' in b: continue
        w, h, c = (int(re.search(rb'/' + k + rb' (\d+)', b).group(1)) for k in (b'Width', b'Height', b'Colors'))
        assert len(data) == (w * c + 1) * h, 'a picture'
    pages = []
    for o in re.findall(rb'(\d+) 0 R', re.search(rb'/Kids\[([^]]*)\]', obj[ref(b'Pages', obj[ref(b'Root', trailer)][0])][0]).group(1)):
        b = obj[int(o)][0]
        w, h = map(float, re.search(rb'/MediaBox\[0 0 ([\d.]+) ([\d.]+) \]', b).groups())
        what, text, y = obj[ref(b'Contents', b)][1], '', None
        assert what.count(b'q ') == what.count(b' Q\n') + what.count(b'\nQ\n'), 'q and Q'
        for f, ty, tj in re.findall(rb'BT /(F\d+) [\d.]+ Tf 1 0 [\d.]+ -1 [-\d.]+ ([-\d.]+) Tm \[(.*?)\]TJ ET', what):
            means, drawn, _ = fonts[f]
            if y is not None and ty != y: text += '\n'
            y = ty
            for g in re.findall(rb'\w{4}', b''.join(re.findall(rb'<(\w*)>', tj))):
                k = int(g, 16)
                assert k in drawn or means.get(k, '?').isspace(), ('a letter that is not in its font', k, means.get(k))
                text += means.get(k, '\ufffd')
        pages.append((w, h, text, [x.decode() for x in re.findall(rb'/URI\(((?:[^()\\]|\\.)*)\)', b)]))
    info = obj[ref(b'Info', trailer)][0]
    t = re.search(rb'/Title(\((?:[^()\\]|\\.)*\)|<\w*>)', info)
    marks = [string(x) for x in re.findall(rb'^<</Title(\((?:[^()\\]|\\.)*\)|<\w*>)', b'\n'.join(b for b, _ in obj.values() if b'/Dest[' in b), re.M)]
    return pages, string(t.group(1)) if t else None, marks


if __name__ == '__main__':
    pages, title, marks = read(sys.argv[1])
    print(f'{title!r}: {len(pages)} pages; headings {marks}')
    for w, h, text, links in pages: print(f'── {w:g} x {h:g}', *links); print(text)

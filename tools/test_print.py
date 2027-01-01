#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""lp, lpstat, cancel and printers (apps/print) on this computer, against a
printer written for the tests (ipp_printer.py): what it is sent, and answers
of every kind - in pieces, late, cut short, garbage. CUPS' own ippeveprinter is asked too where it is installed."""
import os, random, re, shutil, socket, struct, subprocess, sys, tempfile, threading, time
from pathlib import Path
ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / 'tools'))
import pdfcheck
from ipp_printer import Found, Printer, answer, attr, label, raster, record

checks = 0
def ok(good, what, more=''):
    global checks
    if not good: sys.exit(f'FAIL {what}\n{more}')
    checks += 1

work = Path(tempfile.mkdtemp(prefix='print-'))
try:
    exe = work / 'lp'
    subprocess.run(['cc', '-std=gnu11', '-O1', '-g', '-Wall', '-Wextra', '-Werror', '-Wno-format-truncation', '-Wno-stringop-truncation', '-fsanitize=address,undefined', '-fno-sanitize-recover=all', '-DFONT_HOST',
                    str(ROOT / 'tools/tests/print_host.c'), *(str(ROOT / f'apps/print/{n}.c') for n in ('main', 'ipp', 'mdns', 'printers', 'job', 'topdf', 'raster')),
                    *(str(ROOT / f) for f in ('apps/office/pack.c', 'apps/office/pdf.c', 'apps/repod/inflate.c', 'gui/ttf.c', 'kernel/deflate.c')),
                    '-o', str(exe), '-lm', '-include', str(ROOT / 'web/test/shim/types.h'), '-I' + str(ROOT / 'kernel'), '-I' + str(ROOT / 'gui')], check=True)
    for n in ('lpstat', 'cancel', 'printers'): (work / n).symlink_to('lp')
    env = {**{k: v for k, v in os.environ.items() if k not in ('LPDEST', 'PRINTER')}, 'HOME': str(work), 'FONTS': str(ROOT / 'fonts'), 'PRINTERS_CONF': str(work / 'everybody')}
    def run(*a, stdin=b'', **more):
        r = subprocess.run([str(work / a[0]), *map(str, a[1:])], input=stdin, capture_output=True, env={**env, **more}, timeout=60, cwd=work)
        out, err = r.stdout.decode(), r.stderr.decode(errors='replace')
        ok(r.returncode in (0, 1) and 'Sanitizer' not in err and 'runtime error' not in err, f'{a} ends well', err[-3000:])
        return r.returncode, out, err
    p = Printer()
    uri = f'ipp://127.0.0.1:{p.port}/ipp/print'

    # the list
    rc, out, _ = run('printers'); ok(rc == 0 and 'No printer' in out, 'no printer at first', out)
    rc, out, _ = run('printers', 'add', 'essai', uri); ok(rc == 0 and out == 'essai is added: Banana[31m 9000\n', 'a printer is added, its model without control characters', repr(out))
    for bad in (('a/b', uri), ('-x', uri), ('a b', uri), ('x' * 64, uri), ('x', 'http:'), ('x', 'ftp://h/'), ('x', 'ipp://h:0/'), ('x', 'ipp://h:70000/'), ('x', 'ipp://h/a b'), ('x', 'ipp://h/\r\nX: y'), ('x', 'ipp://' + 'h' * 500)):
        rc, out, err = run('printers', 'add', *bad); ok(rc == 1 and err, f'{bad} is refused', out)
    (work / 'everybody').write_text('# all\nprinter commune ipp://192.0.2.1/ipp/print\nprinter ESSAI ipp://192.0.2.2/\nprinter bad/name ipp://h/\nprinter x nothing\ngarbage\nusual commune\n')
    rc, out, _ = run('printers'); ok([l.split() for l in out.splitlines()] == [['essai', uri, '(the', 'usual', 'one)'], ['commune', 'ipp://192.0.2.1/ipp/print', "(everybody's)"]], "one's own first, then everybody's", out)
    rc, _, err = run('printers', 'remove', 'commune'); ok(rc == 1 and 'doas' in err, "everybody's stays", err)
    (work / 'everybody').unlink()
    rc, out, _ = run('lpstat', '-p', '-l', '-d'); ok(rc == 0 and all(t in out for t in ('usual printer: essai', 'essai is idle', 'place: Fond du couloir', 'paper: iso_a4_210x297mm', 'black and white, both sides')), 'what lpstat says', out)

    # texts: what is on the pages
    (work / 't.txt').write_text('Été\tà 8\n漢字x\n' + 'm' * 100 + '\n\n\fdeux\x1b[0m\r\nligne\b_\n', encoding='utf-8')
    rc, out, err = run('lp', 't.txt'); ok(rc == 0 and out == 'request id is essai-1 (1 file)\n', 'lp says the id', out + err)
    def pages(job, doc=0):
        kind, d = p.jobs[job - 1]['docs'][doc]; ok(kind == 'application/pdf', 'a PDF', kind)
        (work / 'x.pdf').write_bytes(d); return pdfcheck.read(work / 'x.pdf')
    pg, title, _ = pages(1)
    ok(len(pg) == 2 and title == 't.txt' and abs(pg[0][0] - 595.5) < 1 and abs(pg[0][1] - 842.25) < 1, 'two A4 pages', str(pg))
    flat = [re.sub(r'\s', '', t) for _, _, t in (q[:3] for q in pg)]
    ok(flat[0] == 'Étéà8漢字x' + 'm' * 100 and flat[1] == 'deux[0mligne_'.replace('e_', '_e') or flat[1].startswith('deux[0mlign'), 'the letters', str(flat))
    rc, out, _ = run('lp', '-', stdin='depuis un tube'.encode()); ok(rc == 0 and re.sub(r'\s', '', pages(2)[0][0][2]) == 'depuisuntube', 'standard input', out)
    rc, out, _ = run('lp', '-s', stdin=b'\xff\xfe' + 'utf-16'.encode('utf-16-le')); ok(rc == 0 and out == '' and 'utf-16' in pages(3)[0][0][2], 'UTF-16, and -s says nothing', out)
    rc, _, _ = run('lp', stdin=b'caf\xe9\n'); ok('café' in pages(4)[0][0][2], 'a text in Latin-1', str(pages(4)))
    rc, _, _ = run('lp', stdin=b'\n'.join(b'%d' % i for i in range(200))); ok(len(pages(5)[0]) == 4 and pages(5)[0][3][2].split()[-1] == '199', '200 lines on four pages', str(len(pages(5)[0])))

    # options
    rc, _, err = run('lp', '-d', 'essai', '-n', '3', '-o', 'duplex,high', '-o', 'media=letter', '-o', 'finishings=4', '-o', 'x-y=z', '-P', '2-5', '-t', 'Mon titre', 't.txt'); ok(rc == 0, 'options', err)
    o, I = p.jobs[5]['options'], lambda n: struct.pack('>i', n)
    ok(p.jobs[5]['name'] == 'Mon titre' and o == {'copies': [(0x21, I(3))], 'sides': [(0x44, b'two-sided-long-edge')], 'print-quality': [(0x23, I(5))], 'media': [(0x44, b'na_letter_8.5x11in')],
       'page-ranges': [(0x33, I(2) + I(5))], 'finishings': [(0x21, I(4))], 'x-y': [(0x44, b'z')]}, 'as attributes', str(o))
    ok(abs(pages(6)[0][0][0] - 612) < 1, 'pages of the paper asked for')
    run('lp', '-o', 'landscape', 't.txt'); ok(pages(7)[0][0][0] > pages(7)[0][0][1] and p.jobs[6]['options'] == {'orientation-requested': [(0x23, I(4))]}, 'landscape', str(p.jobs[6]['options']))
    for bad in (('-n', '0'), ('-n', 'x'), ('-o', 'nothing'), ('-o', 'sides=three'), ('-P', '5-2'), ('-o', 'A=b'), ('-o', 'copies='), ('-o', 'color'), ('-z',)):
        n = len(p.jobs); rc, _, err = run('lp', *bad, 't.txt'); ok(rc == 1 and err and len(p.jobs) == n, f'{bad} is refused', err)

    # files as they are, and what cannot be printed
    jpeg = b'\xff\xd8\xff\xe0' + b'\0\x10JFIF\0' + bytes(9) + b'\xff\xc0\0\x0b\x08\0\x10\0\x20\x01\x01\x11\0' + b'\xff\xd9'
    (work / 'a.jpg').write_bytes(jpeg); (work / 'a.pdf').write_bytes(b'%PDF-1.4\nanything'); (work / 'z').write_bytes(b'ab\0cd'); (work / 'e').write_bytes(b''); (work / 'a.ps').write_text('%!PS\n')
    run('lp', 'a.jpg'); ok(p.jobs[-1]['docs'] == [('image/jpeg', jpeg)], 'a JPEG as it is')
    run('lp', 'a.pdf'); ok(p.jobs[-1]['docs'] == [('application/pdf', b'%PDF-1.4\nanything')], 'a PDF as it is')
    run('lp', '-o', 'raw', 'z'); ok(p.jobs[-1]['docs'] == [('application/octet-stream', b'ab\0cd')], 'raw')
    for bad, why in (('z', 'neither'), ('e', 'empty'), ('a.ps', 'PostScript'), ('/', 'folder'), ('none', 'No such file')):
        n = len(p.jobs); rc, _, err = run('lp', bad); ok(rc == 1 and why in err and len(p.jobs) == n, f'{bad}: {why}', err)
    rc, out, err = run('lp', 'none', 't.txt'); ok(rc == 1 and '1 file' in out, 'the others are printed', out + err)
    p.formats = ['application/pdf']; run('lp', 'a.jpg'); g = p.jobs[-1]['docs'][0]; ok(g[0] == 'application/pdf' and b'/DCTDecode' in g[1], 'a JPEG in a PDF', str(g)[:300])
    p.formats = ['image/urf']; rc, _, err = run('lp', 't.txt'); ok(rc == 1 and 'no PDF' in err, 'a printer without PDF', err)
    p.formats = ['application/pdf', 'image/jpeg']

    # several files: one job where the printer can, one each where not
    n = len(p.jobs); rc, out, _ = run('lp', 't.txt', 'a.pdf', 'a.jpg'); ok(len(p.jobs) == n + 3 and out.count('request id') == 3, 'three jobs', out)
    p.several = True
    rc, out, err = run('lp', '-n', '2', 't.txt', 'a.pdf', 'a.jpg'); j = p.jobs[-1]
    ok(len(p.jobs) == n + 4 and out == f'request id is essai-{n + 4} (3 files)\n' and [d[0] for d in j['docs']] == ['application/pdf', 'application/pdf', 'image/jpeg'] and j['last'] == b'\1' and 'copies' in j['options'], 'one job of three', out + err)

    # jobs
    me = p.jobs[0]['user']
    rc, out, _ = run('lpstat'); ok(rc == 0 and len(out.splitlines()) == len(p.jobs) and f'essai-{n + 4}' in out.splitlines()[0] and me in out and 'waiting' in out, 'lpstat', out)
    rc, _, _ = run('cancel', 'essai-1'); ok(rc == 0 and p.jobs[0]['state'] == 7, 'cancel')
    rc, _, err = run('cancel', 'essai-1', 'essai-999', 'essai', 'x-0'); ok(rc == 1 and len(err.splitlines()) == 4 and 'too late' in err, 'what cannot be cancelled', err)
    rc, out, _ = run('lpstat', '-W', 'completed'); ok(len(out.splitlines()) == 1 and 'cancelled' in out, 'the finished ones', out)
    run('cancel', '-a'); ok(all(j['state'] == 7 for j in p.jobs), 'all of them')

    # answers in other ways
    for mode in ('chunked', 'to the end', '1.1'):
        p.mode = mode; n = len(p.jobs); rc, out, err = run('lp', 't.txt'); ok(rc == 0 and len(p.jobs) == n + 1 and len(p.jobs[-1]['docs'][0][1]) > 1000, f'an answer {mode}', err)
    p.mode, p.busy = '', 1; t = time.time(); rc, _, err = run('lp', 'a.pdf'); ok(rc == 0 and time.time() - t > 4 and p.jobs[-1]['docs'][0][1] == b'%PDF-1.4\nanything', 'a busy one is asked again', err)
    for mode, why in (('401', 'password'), ('404', 'no printer at this address'), ('silent', 'printer does'), ('ssh', 'printer does'), ('cut', 'cut short'), (b'', 'printer does'), (b'\2\0\5', 'printer does'), (answer(1, 0x0502), 'not take jobs')):
        p.mode = mode; rc, _, err = run('lp', 't.txt'); ok(rc == 1 and why in err, f'{mode}: {why}', err)
    p.mode = ''
    rc, _, err = run('lp', '-d', 'ipp://127.0.0.1:1/ipp/print', 't.txt'); ok(rc == 1 and 'refused' in err, 'nobody there', err)
    rc, _, _ = run('lp', 'a.pdf', LPDEST=uri); ok(rc == 0, 'LPDEST')
    rc, _, err = run('lp', 'a.pdf', LPDEST='nobody'); ok(rc == 1 and 'LPDEST' in err, 'a printer that is not there', err)
    ok(not p.wrong, 'every request was right', str(p.wrong))

    # found on the network
    f = Found(p.port)
    at = f'127.0.0.1:{f.s.getsockname()[1]}'
    for f.whole in (True, False):
        f.asked = []
        rc, out, _ = run('printers', 'find', at)
        ok(rc == 0 and out.split('\n')[0].split() == ['Bureau_n.°_2_été', uri] and 'Banana 9000, Fond du couloir' in out and len(out.splitlines()) == 2, f'found (whole: {f.whole})', out)
    ok({k for k, _ in f.asked} == {12, 33, 16, 1} or {k for k, _ in f.asked} == {12, 33, 16}, 'what was missing is asked for', str(f.asked))

    # garbage: the printer's answers and the network's, broken in every way
    rnd = random.Random(7)
    def broken(b):
        b = bytearray(b)
        for _ in range(rnd.randint(1, 6)):
            i = rnd.randrange(len(b)); k = rnd.randrange(5)
            if k == 0: b[i] = rnd.choice((0, 1, 0x34, 0x37, 0x4a, 0x7f, 0x80, 0xc0, 0xff))
            elif k == 1: b[i] ^= 1 << rnd.randrange(8)
            elif k == 2: del b[i:i + rnd.randint(1, 9)]
            elif k == 3: b[i:i] = b[max(0, i - 20):i]
            elif len(b) > 20: del b[i:]
            if not b: b = bytearray(b'\0')
        return bytes(b)
    fixed = struct.pack('>HHI', 0x0200, 11, 1) + b'\1' + attr(0x47, 'attributes-charset', 'utf-8') + attr(0x48, 'attributes-natural-language', 'en') + attr(0x45, 'printer-uri', uri) + b'\3'
    good = p.reply(fixed)
    deep = answer(1, 0, b'\4' + b'\x34\0\1a\0\0' + b'\x4a\0\0\0\1b\x34\0\0\0\0' * 40)
    for i in range(160): p.mode = deep if i == 0 else broken(good); run('lpstat', '-pl' if i % 2 else '-o', 'essai')
    service = label(b'_ipp', b'_tcp', b'local') + b'\0'
    loop = struct.pack('>HHHHHH', 0, 0x8400, 0, 1, 0, 0) + b'\xc0\x0c' + struct.pack('>HHIH', 12, 1, 1, 2) + b'\xc0\x0c'
    whole = struct.pack('>HHHHHH', 0, 0x8400, 0, 1, 0, 3) + record(service, 12, label(b'x') + b'\xc0\x0c') + record(label(b'x') + service, 33, struct.pack('>HHH', 0, 0, 1) + label(b'h') + b'\0') + record(label(b'x') + service, 16, b'\4rp=a\xff') + record(label(b'h') + b'\0', 1, b'\1\2\3\4')
    f.garbage = lambda who: [f.s.sendto(loop if i == 0 else broken(whole), who) for i in range(100)]
    stop = time.time() + 12
    while time.time() < stop: run('printers', 'find', at)
    f.garbage, p.mode = None, ''
    rc, out, _ = run('printers', 'find', at); ok(rc == 0 and uri in out, 'and it is found after them', out)
    print('the printer written here: every request and answer')

    # a printer that takes no PDF: pictures of the pages
    fake = work / 'mutool'
    fake.write_text(f'''#!{sys.executable}
import sys
a = sys.argv[1:]
open({str(work / 'mutool.log')!r}, 'a').write(' '.join(a[:-2]) + ' ' + a[-1] + chr(10))
assert open(a[-2], 'rb').read(5) == b'%PDF-'
n = 1 if 'pgm' in a else 3
mode = open({str(work / 'mutool.mode')!r}).read()
if mode == 'fail': sys.exit(1)
if mode == 'nothing': sys.exit(0)
if mode == 'garbage': sys.stdout.buffer.write(b'P6 5'); sys.exit(0)
if mode == 'cut': sys.stdout.buffer.write(b'P%d\\n20 20\\n255\\n' % (5 if n == 1 else 6) + bytes(30)); sys.exit(0)
for page, (w, h) in enumerate(eval(mode)):
    d = bytearray(b'\\xff' * (w * h * n))
    for y in range(min(h, 25)):                                  # a mark in the corner, noise beside it, and a line that is the page's
        for x in range(min(w, 200)):
            if x < 5 and y < 9: d[(y * w + x) * n:(y * w + x + 1) * n] = bytes([10 + page])* n
            elif 10 <= x < 200 and 20 <= y < 25: d[(y * w + x) * n:(y * w + x + 1) * n] = bytes(((x * x * (i + 3) + y * 7) >> 3) & 255 for i in range(n))
    sys.stdout.buffer.write(b'P%d\\n%d %d\\n255\\n' % (5 if n == 1 else 6, w, h) + d)
'''); fake.chmod(0o755)
    def mode(m): (work / 'mutool.mode').write_text(m)
    def asked(): return (work / 'mutool.log').read_text().splitlines()[-1]
    def res(*l): return b''.join((b'\x32' + (struct.pack('>H', 40) + b'pwg-raster-document-resolution-supported' if i == 0 else b'\0\0')) + b'\0\x09' + struct.pack('>iib', d, d, u) for i, (d, u) in enumerate(l))
    def pwg(colors, back, *l): return res(*l) + attr(0x44, 'pwg-raster-document-type-supported', *colors) + attr(0x44, 'pwg-raster-document-sheet-back', back)
    TOOL = {'PRINT_MUTOOL': str(fake)}
    p.formats, p.extra = ['image/pwg-raster', 'image/urf'], pwg(('black_1', 'sgray_8', 'srgb_8'), 'rotated', (600, 3), (300, 3))
    n = len(p.jobs); rc, _, err = run('lp', 'a.pdf', PRINT_MUTOOL='/nowhere'); ok(rc == 1 and 'apt install mupdf' in err and len(p.jobs) == n, 'without MuPDF: what to install', err)
    A4 = (2480, 3507)                                # (as CUPS counts: 297 mm are 3507.9)
    def last(**more): j = p.jobs[-1]; return j, raster(j['docs'][0][1])
    mode('[(2480, 3508), (2479, 3509), (3508, 2480)]')
    rc, out, err = run('lp', '-o', 'duplex', '-P', '2-4', 'a.pdf', **TOOL); ok(rc == 0, 'a PDF as PWG Raster', out + err)
    j, r = last()
    ok(j['docs'][0][0] == 'image/pwg-raster' and 'page-ranges' not in j['options'] and j['options']['sides'] == [(0x44, b'two-sided-long-edge')], 'its type, and no pages to choose any more', str(j['options']))
    ok(asked() == 'draw -q -F pgm -c gray -r 300 -o - 2-4', 'what MuPDF is asked: gray, on a printer without colors', asked())
    ok([(g['W'], g['H'], g['n'], g['dpi'], g['duplex'], g['tumble'], g['paper'], g['back']) for g in r] == [(*A4, 1, 300, 1, 0, 'iso_a4_210x297mm', b) for b in ((1, 1), (-1, -1), (1, 1))], 'three sides of A4, the second one turned', str([{k: v for k, v in g.items() if k != 'px'} for g in r]))
    at = lambda g, x, y: g['px'][(y * g['W'] + x) * g['n']]
    noise = lambda g: [at(g, x, 22) for x in range(10, 200)]
    ok(at(r[0], 0, 0) == 10 and at(r[0], 4, 8) == 10 and at(r[0], 5, 0) == 255 and noise(r[0]) == [((x * x * 3 + 22 * 7) >> 3) & 255 for x in range(10, 200)], 'the page as it was drawn')
    ok(at(r[1], 2479, 3506) == 11 and at(r[1], 0, 0) == 255, "the back of the sheet upside down, its page a pixel narrower and longer")
    ok(at(r[2], 0, 3506) == 12 and at(r[2], 8, 3503) == 12 and at(r[2], 0, 3502) == 255 and at(r[2], 0, 0) == 255, 'a page that lies is turned to the left')
    p.extra = pwg(('srgb_8',), 'flipped', (236, 4)); mode('[(4960, 7016), (1000, 500)]')
    rc, _, err = run('lp', '-o', 'sides=two-sided-short-edge', '-o', 'landscape', 't.txt', **TOOL); ok(rc == 0, 'a text', err)
    j, r = last(); ok(asked() == 'draw -q -F ppm -c rgb -r 599 -o - 1-N' and 'orientation-requested' not in j['options'] and (r[0]['n'], r[0]['tumble'], r[1]['back']) == (3, 1, (-1, 1)), 'in colors, at the only resolution it has', asked())
    ok((r[0]['W'], r[0]['H']) == (21000 * 599 // 2540, 29700 * 599 // 2540), 'the sheet at that resolution', str(r[0]['W']))
    for what, want, extra in ((b'V1.4 CP1 W8 SRGB24 DM3 PQ3-4-5 RS300-600', (3, 300), b'\x22\0\x0fcolor-supported\0\1\1'), (b'V1.4 W8 RS600', (1, 600), b''), (b'SRGB24 DM1 RS203', (3, 203), b'')):
        p.formats, p.extra = ['image/urf', 'image/jpeg'], attr(0x44, 'urf-supported', *what.split()) + extra
        mode('[(100, 100), (100, 100)]'); rc, _, err = run('lp', '-o', 'duplex', 'a.pdf', **TOOL); ok(rc == 0, 'a PDF as URF', err)
        j, r = last(); ok(j['docs'][0][0] == 'image/urf' and (r[0]['n'], r[0]['dpi'], r[0]['duplex'], r[0]['tumble'], len(r)) == (*want, True, False, 2), f'URF: {what}', str({k: v for k, v in r[0].items() if k != 'px'}))
        x0, y0 = (r[0]['W'] - 100) // 2, (r[0]['H'] - 100) // 2; ok(at(r[0], x0, y0) == 10 and at(r[0], x0 - 1, y0) == 255, 'a small page in the middle')
    p.extra = attr(0x44, 'urf-supported', 'W8', 'SRGB24', 'RS600') + b'\x22\0\x0fcolor-supported\0\1\1'
    run('lp', '-o', 'mono,draft', 'a.pdf', **TOOL); ok(asked().split()[3:8] == ['pgm', '-c', 'gray', '-r', '600'] and last()[1][0]['quality'] == 3, 'black and white when asked', asked())
    run('lp', 'a.jpg', **TOOL); ok(p.jobs[-1]['docs'][0][0] == 'image/jpeg', 'a JPEG as it is, still')
    n = len(p.jobs)
    for m in ('fail', 'nothing', 'garbage', 'cut', '[(30000, 5)]'):
        mode(m); rc, _, err = run('lp', 'a.pdf', **TOOL); ok(rc == 1 and 'a.pdf: the document could not be read' in err and len(p.jobs) == n, f'MuPDF: {m}', err)
        rc, _, err = run('lp', 't.txt', **TOOL); ok(rc == 1 and 't.txt: the document could not be read' in err, f'MuPDF on a text: {m}', err)
    for bad in (('RS', 'W8'), ('RS0-99999-x', 'SRGB24'), ('W9',), ('',)):
        p.extra = attr(0x44, 'urf-supported', *bad); mode('[(10, 10)]'); rc, _, err = run('lp', 'a.pdf', **TOOL); ok((rc == 0) == (bad[0] != 'W9' and bad[0] != ''), f'odd answers: {bad}', err)
    real = os.environ.get('MUTOOL') or shutil.which('mutool')
    if real:
        p.formats, p.extra = ['image/pwg-raster'], pwg(('sgray_8',), 'normal', (300, 3))
        (work / 'page.txt').write_text('Bonjour\n'); rc, _, err = run('lp', 'page.txt', PRINT_MUTOOL=real); ok(rc == 0, 'the real MuPDF', err)
        g = last()[1][0]; dark = [i for i, v in enumerate(g['px']) if v < 128]; ok((g['W'], g['H']) == A4 and 200 < len(dark) < 20000 and max(dark) // g['W'] < 500, 'a line of text at the top of the page', f'{len(dark)}')
        print('and with MuPDF')
    cups = os.environ.get('CUPSLIB')
    if cups:
        import ctypes
        L = ctypes.CDLL(cups); L.cupsRasterOpen.restype = ctypes.c_void_p
        for a in ((L.cupsRasterReadHeader2, 2), (L.cupsRasterReadPixels, 3)): a[0].argtypes = [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_uint][:a[1]]
        both = 0
        for j in p.jobs:
            kind, d = j['docs'][0]
            if kind not in ('image/pwg-raster', 'image/urf'): continue
            (work / 'r').write_bytes(d); fd = os.open(work / 'r', os.O_RDONLY); r = L.cupsRasterOpen(fd, 0); ok(r, 'CUPS opens it')
            for g in raster(d):
                h = ctypes.create_string_buffer(1796 + 64); ok(L.cupsRasterReadHeader2(r, h) == 1, 'CUPS reads the header')
                b = ctypes.create_string_buffer(len(g['px'])); ok(L.cupsRasterReadPixels(r, b, len(g['px'])) == len(g['px']) and b.raw == g['px'], 'CUPS reads the same page'); both += 1
            os.close(fd)
        print(f'CUPS reads the same {both} pages')
    p.formats, p.extra = ['application/pdf', 'image/jpeg', 'application/octet-stream'], b''

    # another's printer
    ev = shutil.which('ippeveprinter') or os.environ.get('IPPEVEPRINTER')
    if ev:
        s = socket.create_server(('127.0.0.1', 0)); port = s.getsockname()[1]; s.close()
        (work / 'spool').mkdir()
        e = subprocess.Popen([ev, '-r', 'off', '-p', str(port), '-d', str(work / 'spool'), '-k', '-2', '-s', '200,200', '-f', 'application/pdf,image/jpeg', 'Essai'], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        try:
            uri2 = f'ipp://127.0.0.1:{port}/ipp/print'
            for _ in range(50):
                time.sleep(0.1)
                if run('printers', 'add', 'cups', uri2)[1].startswith('cups is added'): break
            rc, out, err = run('lp', '-d', 'cups', '-n', '2', '-o', 'duplex', '-t', 'Titre', 't.txt'); ok(rc == 0 and out == 'request id is cups-1 (1 file)\n', 'ippeveprinter takes a job', out + err)
            got = list((work / 'spool').glob('1-*.pdf')); ok(len(got) == 1 and pdfcheck.read(got[0])[1] == 'Titre', 'and keeps the PDF', str(got))
            rc, out, err = run('lpstat', '-t', 'cups'); ok(rc == 0 and 'cups' in out, 'lpstat on it', out + err)
        finally: e.kill(); e.wait()
        print("CUPS' ippeveprinter takes the same jobs")
    print(f'print: {checks} checks passed')
finally:
    shutil.rmtree(work, ignore_errors=True)

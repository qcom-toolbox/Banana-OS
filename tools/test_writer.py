#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Writer's document (apps/writer) on the build machine: what is typed, looks,
lists, tables, undo, copies, the lines and pages; .docx and .txt files there
and back, damaged ones, and a file as Word writes them (tests/writer_files.h)."""
import struct, subprocess, sys, tempfile, xml.dom.minidom, zipfile, zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import bent, pdfcheck

ROOT = Path(__file__).resolve().parents[1]
APP = ROOT / 'apps/writer'

with tempfile.TemporaryDirectory(prefix='writer-') as d:
    d = Path(d)
    exe = d / 'test'
    subprocess.run(['cc', '-std=gnu11', '-O1', '-g', '-Wall', '-Wextra', '-Werror', '-Wno-format-truncation', '-Wno-stringop-truncation', '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
                    str(ROOT / 'tools/tests/writer.c'), *(str(APP / f'{n}.c') for n in ('doc', 'layout', 'docx', 'files')), str(ROOT / 'apps/office/pack.c'), str(ROOT / 'apps/repod/inflate.c'), '-o', str(exe), '-lm',
                    '-include', str(ROOT / 'web/test/shim/types.h'), '-I' + str(APP), '-I' + str(ROOT / 'kernel'), str(ROOT / 'kernel/deflate.c')], check=True)
    if subprocess.run([str(exe), str(d)]).returncode: raise SystemExit(1)
    (d / 'bent').mkdir()
    bent.bend(d / 'word.docx', d / 'bent', r'\.(xml|rels)$', 400)
    if subprocess.run([str(exe), str(d / 'bent'), 'bent']).returncode: raise SystemExit(1)
    # what it writes, looked at by somebody else: sound ZIPs of sound XML
    n = 0
    for f in sorted(d.glob('*.docx')):
        if f.name in ('bad.docx', 'word.docx'): continue             # (damaged on purpose; not ours)
        with zipfile.ZipFile(f) as z:
            assert z.testzip() is None, f.name
            names = set(z.namelist())
            assert {'[Content_Types].xml', '_rels/.rels', 'word/document.xml', 'word/styles.xml'} <= names, (f.name, names)
            for m in names:
                if m.endswith(('.xml', '.rels')): xml.dom.minidom.parseString(z.read(m))
        n += 1
    assert n > 30, n
print(f'its {n} .docx files are sound ZIPs of sound XML')

# as a PDF, read by pdfcheck.py: its text with every kind of letter, looks, pictures, a link, headings, pages
def picture(rgb, w=64, h=40):
    rows = b''.join(b'\0' + b''.join(bytes((x * 4 % 256, y * 6 % 256, 128)) if rgb else bytes((x * 4 % 256,)) for x in range(w)) for y in range(h))
    part = lambda k, d: struct.pack('>I', len(d)) + k + d + struct.pack('>I', zlib.crc32(k + d))
    return b'\x89PNG\r\n\x1a\n' + part(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2 if rgb else 0, 0, 0, 0)) + part(b'IDAT', zlib.compress(rows)) + part(b'IEND', b'')

with tempfile.TemporaryDirectory(prefix='writer-') as d:
    d = Path(d)
    exe, out = d / 'pdf', d / 'out.pdf'
    subprocess.run(['cc', '-std=gnu11', '-O1', '-g', '-Wall', '-Wextra', '-Werror', '-Wno-format-truncation', '-Wno-stringop-truncation', '-fsanitize=address,undefined', '-fno-sanitize-recover=all', '-DFONT_HOST',
                    str(ROOT / 'tools/tests/writer_pdf.c'), *(str(APP / f'{n}.c') for n in ('doc', 'layout', 'docx', 'files', 'print', 'picture')), *(str(ROOT / f) for f in ('apps/office/pack.c', 'apps/office/pdf.c', 'apps/repod/inflate.c', 'gui/ttf.c', 'kernel/deflate.c')),
                    '-o', str(exe), '-lm', '-include', str(ROOT / 'web/test/shim/types.h'), '-I' + str(APP), '-I' + str(ROOT / 'kernel'), '-I' + str(ROOT / 'gui')], check=True)
    (d / 'a.png').write_bytes(picture(True)); (d / 'g.png').write_bytes(picture(False))
    subprocess.run([str(exe), str(ROOT / 'fonts'), str(d / 'a.png'), str(d / 'g.png'), str(ROOT / 'assets/test/photo.jpg') if (ROOT / 'assets/test/photo.jpg').exists() else str(d / 'a.png'), str(out)], check=True)
    pages, title, marks = pdfcheck.read(out)
    text = '\n'.join(p[2] for p in pages)
    assert title == "Une lettre (d'essai) \\ café" and marks == ['Chapitre premier', 'Une partie', 'Chapitre second'], (title, marks)
    for want in ("Une lettre (d'essai) \\ café", 'en gras, en italique, souligné, barré et en rouge', 'AVAST, To, Wa.', '你好, 한국어, 😀 et αβγ Ж.', '2.\ndeuxième', 'int main(void) { return 0; }', 'Ligne numéro 89 de la suite'):
        assert want.replace('\n', '') in text.replace('\n', ''), want
    assert len(pages) > 2 and pages[0][:2] == (595.5, 842.25) and pages[0][3] == ['https://example.org/a\\(b\\)?q=%C3%A9'], pages[0]
print('its PDF has', len(pages), 'pages that say what the document does')

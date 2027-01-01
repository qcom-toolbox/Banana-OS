#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Writer's document (apps/writer) on the build machine: what is typed, looks,
lists, tables, undo, copies, the lines and pages; .docx and .txt files there
and back, damaged ones, and a file as Word writes them (tests/writer_files.h)."""
import subprocess, tempfile, xml.dom.minidom, zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
APP = ROOT / 'apps/writer'

with tempfile.TemporaryDirectory(prefix='writer-') as d:
    d = Path(d)
    exe = d / 'test'
    subprocess.run(['cc', '-std=gnu11', '-O1', '-g', '-Wall', '-Wextra', '-Werror', '-Wno-format-truncation', '-Wno-stringop-truncation', '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
                    str(ROOT / 'tools/tests/writer.c'), *(str(APP / f'{n}.c') for n in ('doc', 'layout', 'docx', 'files')), str(ROOT / 'apps/office/pack.c'), str(ROOT / 'apps/repod/inflate.c'), '-o', str(exe), '-lm',
                    '-include', str(ROOT / 'web/test/shim/types.h'), '-I' + str(APP), '-I' + str(ROOT / 'kernel'), str(ROOT / 'kernel/deflate.c')], check=True)
    if subprocess.run([str(exe), str(d)]).returncode: raise SystemExit(1)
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

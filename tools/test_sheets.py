#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Sheets' workbook (apps/sheets) on the build machine: formulas, formats, what
is typed, undo, copies, rows and columns; .xlsx and .csv files there and back,
and a file as Excel writes them, made here."""
import subprocess, sys, tempfile, xml.dom.minidom, zipfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import pdfcheck

ROOT = Path(__file__).resolve().parents[1]
MAIN = 'xmlns="http://schemas.openxmlformats.org/spreadsheetml/2006/main" xmlns:r="http://schemas.openxmlformats.org/officeDocument/2006/relationships"'
REL = 'http://schemas.openxmlformats.org/officeDocument/2006/relationships'
HEAD = '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>\r\n'


def rels(*r): return HEAD + '<Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships">' + ''.join(f'<Relationship Id="{i}" Type="{REL}/{t}" Target="{f}"/>' for i, t, f in r) + '</Relationships>'


def excel(path):
    f = {
        '[Content_Types].xml': HEAD + '<Types xmlns="http://schemas.openxmlformats.org/package/2006/content-types"/>',
        '_rels/.rels': rels(('rId1', 'officeDocument', 'xl/workbook.xml')),
        'xl/_rels/workbook.xml.rels': rels(('rId3', 'worksheet', 'worksheets/sheet3.xml'), ('rId1', 'worksheet', 'worksheets/sheet1.xml'), ('rId2', 'worksheet', '/xl/worksheets/sheet2.xml'),
                                           ('rId4', 'styles', 'styles.xml'), ('rId5', 'sharedStrings', 'sharedStrings.xml'), ('rId6', 'chartsheet', 'chartsheets/sheet1.xml')),
        'xl/workbook.xml': HEAD + f'<workbook {MAIN}><workbookPr defaultThemeVersion="166925"/><bookViews><workbookView xWindow="0" activeTab="0"/></bookViews><sheets><sheet name="Data &amp; more" sheetId="1" r:id="rId1"/>'
                           '<sheet name="Two" sheetId="4" r:id="rId2"/><sheet name="Chart" sheetId="5" r:id="rId6"/><sheet name="Last" sheetId="2" state="hidden" r:id="rId3"/></sheets>'
                           '<definedNames><definedName name="_xlnm.Print_Area" localSheetId="0">A1</definedName></definedNames></workbook>',
        'xl/sharedStrings.xml': HEAD + f'<sst {MAIN} count="3" uniqueCount="3"><si><t>Hello</t></si><si><r><rPr><b/></rPr><t xml:space="preserve">rich </t></r><r><t>text</t></r><rPh sb="0" eb="1"><t>no</t></rPh></si><si><t>1 &lt; 2</t></si></sst>',
        'xl/styles.xml': HEAD + f'<styleSheet {MAIN}><numFmts count="1"><numFmt numFmtId="164" formatCode="yyyy\\-mm\\-dd"/></numFmts><fonts count="2"><font><sz val="11"/><color theme="1"/><name val="Calibri"/></font>'
                         '<font><b/><sz val="11"/><color rgb="FFFF0000"/><name val="Calibri"/></font></fonts><fills count="3"><fill><patternFill patternType="none"/></fill><fill><patternFill patternType="gray125"/></fill>'
                         '<fill><patternFill patternType="solid"><fgColor theme="4"/><bgColor indexed="64"/></patternFill></fill></fills><borders count="2"><border><left/><right/><top/><bottom/><diagonal/></border>'
                         '<border><left style="thin"><color auto="1"/></left><right style="thin"/><top style="medium"/><bottom style="double"/></border></borders><cellStyleXfs count="1"><xf numFmtId="0"/></cellStyleXfs>'
                         '<cellXfs count="6"><xf numFmtId="0" fontId="0" fillId="0" borderId="0"/><xf numFmtId="0" fontId="1" fillId="0" borderId="0"/><xf numFmtId="0" fontId="0" fillId="2" borderId="1"/>'
                         '<xf numFmtId="164" fontId="0" fillId="0" borderId="0"/><xf numFmtId="9" fontId="0" fillId="0" borderId="0"/><xf numFmtId="4" fontId="0" fillId="0" borderId="0"><alignment horizontal="right"/></xf></cellXfs>'
                         '<dxfs count="1"><dxf><font><b/></font></dxf></dxfs></styleSheet>',
        'xl/worksheets/sheet1.xml': HEAD + f'<worksheet {MAIN}><dimension ref="A1:F3"/><sheetViews><sheetView tabSelected="1" workbookViewId="0"><pane ySplit="1" topLeftCell="A2" activePane="bottomLeft" state="frozen"/></sheetView></sheetViews>'
                                    '<sheetFormatPr defaultRowHeight="15"/><cols><col min="1" max="1" width="20" customWidth="1"/></cols><sheetData>'
                                    '<row r="1" spans="1:6"><c r="A1" s="1" t="s"><v>0</v></c><c r="B1"><v>10</v></c><c r="C1"><f t="shared" ref="C1:C3" si="0">B1*2</f><v>20</v></c><c r="D1" s="3"><v>46387</v></c><c r="E1" t="b"><v>1</v></c><c r="F1" t="str"><f>_xlfn.IFS(B1&gt;50,"a",TRUE,"b")</f><v>b</v></c></row>'
                                    '<row r="2"><c r="A2" s="2" t="s"><v>1</v></c><c r="B2"><v>20</v></c><c r="C2"><f t="shared" si="0"/><v>40</v></c><c r="D2" s="4"><v>0.5</v></c><c r="E2" t="e"><f>1/0</f><v>#DIV/0!</v></c><c r="F2"><f>SUM(B1:B3)</f><v>60</v></c></row>'
                                    '<row r="3"><c r="A3" t="s"><v>2</v></c><c r="B3"><v>30</v></c><c r="C3"><f t="shared" si="0"/><v>60</v></c><c r="D3" s="5"><v>1234.5</v></c><c r="E3" t="inlineStr"><is><t>in line</t></is></c><c r="F3"><f>Table1[[#This Row],[x]]</f><v>77</v></c></row>'
                                    '</sheetData><mergeCells count="1"><mergeCell ref="A5:B5"/></mergeCells></worksheet>',
        'xl/worksheets/sheet2.xml': HEAD + f'<x:worksheet xmlns:x="http://schemas.openxmlformats.org/spreadsheetml/2006/main"><x:sheetData><x:row><x:c><x:f>\'Data &amp; more\'!F2</x:f><x:v>60</x:v></x:c></x:row><x:row r="7"><x:c r="B7"><x:v>7</x:v></x:c></x:row></x:sheetData></x:worksheet>',
        'xl/worksheets/sheet3.xml': HEAD + f'<worksheet {MAIN}><sheetData/></worksheet>',
        'xl/charts/chart1.xml': '<c/>',
    }
    with zipfile.ZipFile(path, 'w', zipfile.ZIP_DEFLATED) as z:
        for name, text in f.items(): z.writestr(name, text)


with tempfile.TemporaryDirectory(prefix='sheets-') as d:
    d = Path(d)
    excel(d / 'excel.xlsx')
    with zipfile.ZipFile(d / 'other.zip', 'w') as z: z.writestr('a.txt', 'a')
    with zipfile.ZipFile(d / 'open.ods', 'w') as z: z.writestr('mimetype', 'application/vnd.oasis.opendocument.spreadsheet'); z.writestr('content.xml', '<a/>')
    exe = d / 'test'
    app = ROOT / 'apps/sheets'
    subprocess.run(['cc', '-std=gnu11', '-O1', '-g', '-Wall', '-Wextra', '-Werror', '-Wno-format-truncation', '-Wno-stringop-truncation', '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
                    str(ROOT / 'tools/tests/sheets.c'), *(str(app / f'{n}.c') for n in ('book', 'formula', 'funcs', 'numfmt', 'files', 'xlsx')), str(ROOT / 'apps/office/pack.c'), str(ROOT / 'apps/repod/inflate.c'), '-o', str(exe), '-lm',
                    '-include', str(ROOT / 'web/test/shim/types.h'), '-I' + str(ROOT / 'kernel'), str(ROOT / 'kernel/deflate.c')], check=True)
    r = subprocess.run([str(exe), str(d)])
    if r.returncode: raise SystemExit(1)
    # what it writes, looked at by somebody else: a sound ZIP of sound XML
    with zipfile.ZipFile(d / 'a.xlsx') as z:
        assert z.testzip() is None
        for n in z.namelist(): xml.dom.minidom.parseString(z.read(n))
        assert '_xlfn.CONCAT(' in z.read('xl/worksheets/sheet1.xml').decode() and {'[Content_Types].xml', '_rels/.rels', 'xl/workbook.xml', 'xl/styles.xml', 'xl/worksheets/sheet2.xml'} <= set(z.namelist())
print('its .xlsx is a sound ZIP of sound XML')

# as PDFs, read by pdfcheck.py: every sheet, frozen rows and columns on each page, a wide one on its side
with tempfile.TemporaryDirectory(prefix='sheets-') as d:
    d = Path(d)
    exe = d / 'pdf'
    app = ROOT / 'apps/sheets'
    subprocess.run(['cc', '-std=gnu11', '-O1', '-g', '-Wall', '-Wextra', '-Werror', '-Wno-format-truncation', '-Wno-stringop-truncation', '-fsanitize=address,undefined', '-fno-sanitize-recover=all', '-DFONT_HOST',
                    str(ROOT / 'tools/tests/sheets_pdf.c'), *(str(app / f'{n}.c') for n in ('book', 'formula', 'funcs', 'numfmt', 'files', 'xlsx', 'paper')), *(str(ROOT / f) for f in ('apps/office/pack.c', 'apps/office/pdf.c', 'apps/repod/inflate.c', 'gui/ttf.c', 'kernel/deflate.c')),
                    '-o', str(exe), '-lm', '-include', str(ROOT / 'web/test/shim/types.h'), '-I' + str(ROOT / 'kernel'), '-I' + str(ROOT / 'gui')], check=True)
    subprocess.run([str(exe), str(ROOT / 'fonts'), str(d)], check=True)
    pages, title, marks = pdfcheck.read(d / 'small.pdf')
    assert title == 'small' and len(marks) == len(pages) == 2 and marks[1] == 'Autre', (title, marks)
    for want in ('Dépenses du mois', '850,50', '900,00', 'Un commentaire qui dépasse sur les voisines', '#DIV/0!', 'Une ligne beaucoup trop longue'): assert want in pages[0][2], want
    assert pages[1][2] == 'Une autre feuille', pages[1]
    pages, _, _ = pdfcheck.read(d / 'long.pdf')
    assert len(pages) > 3 and all(p[2].startswith('Col0Col1Col2Col3Col4') for p in pages) and [int(l) for p in pages for l in p[2].split('\n')[1:] for l in [l[:len(l) // 5]]] == [r * 10 for r in range(1, 200)], pages[0][2][:200]
    pages, _, _ = pdfcheck.read(d / 'wide.pdf')
    assert len(pages) == 1 and pages[0][:2] == (842.25, 595.5) and pages[0][2].endswith('W13'), pages
    pages, _, _ = pdfcheck.read(d / 'wider.pdf')
    assert len(pages) > 2 and all('Nom0' in p[2] and 'Nom2' in p[2] for p in pages) and ''.join(p[2] for p in pages).count('R1C') == 59, [p[2][:60] for p in pages]
    assert len(pdfcheck.read(d / 'nothing.pdf')[0]) == 1
print('its PDFs have every cell, once')

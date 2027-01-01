#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Sheets' workbook (apps/sheets) on the build machine: formulas, formats, what
is typed, undo, copies, rows and columns; .xlsx and .csv files there and back,
and a file as Excel writes them, made here."""
import posixpath, re, subprocess, sys, tempfile, xml.dom.minidom, zipfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import bent, pdfcheck

ROOT = Path(__file__).resolve().parents[1]
MAIN = 'xmlns="http://schemas.openxmlformats.org/spreadsheetml/2006/main" xmlns:r="http://schemas.openxmlformats.org/officeDocument/2006/relationships"'
REL = 'http://schemas.openxmlformats.org/officeDocument/2006/relationships'
HEAD = '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>\r\n'


def rels(*r): return HEAD + '<Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships">' + ''.join(f'<Relationship Id="{i}" Type="{REL}/{t}" Target="{f}"/>' for i, t, f in r) + '</Relationships>'


CHART = 'xmlns:c="http://schemas.openxmlformats.org/drawingml/2006/chart" xmlns:a="http://schemas.openxmlformats.org/drawingml/2006/main" xmlns:r="http://schemas.openxmlformats.org/officeDocument/2006/relationships"'


def fill(c): return f'<a:solidFill>{c}</a:solidFill>'
def ser(i, head, color, cats, vals, more=''):
    return (f'<c:ser><c:idx val="{i}"/><c:order val="{i}"/><c:tx>{head}</c:tx><c:spPr>{color}<a:effectLst/></c:spPr><c:invertIfNegative val="0"/>{more}'
            f'<c:cat><c:strRef><c:f>{cats}</c:f><c:strCache><c:ptCount val="3"/><c:pt idx="0"><c:v>Hello</c:v></c:pt></c:strCache></c:strRef></c:cat><c:val><c:numRef><c:f>{vals}</c:f><c:numCache><c:formatCode>General</c:formatCode><c:ptCount val="3"/></c:numCache></c:numRef></c:val></c:ser>')


def title(t): return f'<c:title><c:tx><c:rich><a:bodyPr rot="0"/><a:lstStyle/><a:p><a:pPr><a:defRPr sz="1400"/></a:pPr>{t}</a:p></c:rich></c:tx><c:overlay val="0"/></c:title>'
def axis(i, other, pos, more='', gone=0, head=''): return f'<c:axId val="{i}"/><c:scaling><c:orientation val="minMax"/>{more}</c:scaling><c:delete val="{gone}"/><c:axPos val="{pos}"/>{head}<c:crossAx val="{other}"/>'


def chart_files():
    """two charts and a picture, the way Excel has them: columns with a line on an axis of its own, a ring"""
    data = "'Data &amp; more'!"
    space = lambda inner: HEAD + f'<c:chartSpace {CHART}><c:date1904 val="0"/><mc:AlternateContent xmlns:mc="http://schemas.openxmlformats.org/markup-compatibility/2006"><mc:Choice Requires="c14" xmlns:c14="http://schemas.microsoft.com/office/drawing/2007/8/2/chart"><c14:style val="102"/></mc:Choice></mc:AlternateContent><c:chart>{inner}</c:chart><c:spPr>{fill('<a:schemeClr val="bg1"/>')}</c:spPr></c:chartSpace>'
    frame = lambda name, rid: f'<xdr:graphicFrame macro=""><xdr:nvGraphicFramePr><xdr:cNvPr id="2" name="{name}"/><xdr:cNvGraphicFramePr/></xdr:nvGraphicFramePr><xdr:xfrm><a:off x="0" y="0"/><a:ext cx="0" cy="0"/></xdr:xfrm><a:graphic><a:graphicData uri="http://schemas.openxmlformats.org/drawingml/2006/chart"><c:chart xmlns:c="http://schemas.openxmlformats.org/drawingml/2006/chart" r:id="{rid}"/></a:graphicData></a:graphic></xdr:graphicFrame><xdr:clientData/>'
    corner = lambda tag, col, dx, row, dy: f'<xdr:{tag}><xdr:col>{col}</xdr:col><xdr:colOff>{dx * 9525}</xdr:colOff><xdr:row>{row}</xdr:row><xdr:rowOff>{dy * 9525}</xdr:rowOff></xdr:{tag}>'
    line = '<a:ln w="28575" cap="rnd">' + fill('<a:srgbClr val="FF0000"/>') + '<a:round/></a:ln>'
    return {
        'xl/worksheets/_rels/sheet1.xml.rels': rels(('rId1', 'drawing', '../drawings/drawing7.xml')),
        'xl/drawings/_rels/drawing7.xml.rels': rels(('rId1', 'chart', '../charts/chart3.xml'), ('rId2', 'chart', '/xl/charts/chart9.xml'), ('rId3', 'image', '../media/image1.png')),
        'xl/media/image1.png': 'x',
        'xl/drawings/drawing7.xml': HEAD + f'<xdr:wsDr xmlns:xdr="http://schemas.openxmlformats.org/drawingml/2006/spreadsheetDrawing" {CHART[CHART.index("xmlns:a"):]}>'
            f'<xdr:twoCellAnchor>{corner("from", 1, 10, 5, 2)}{corner("to", 4, 20, 15, 4)}{frame("Chart 1", "rId1")}</xdr:twoCellAnchor>'
            f'<xdr:twoCellAnchor editAs="oneCell">{corner("from", 1, 0, 30, 0)}{corner("to", 2, 0, 31, 0)}<xdr:pic><xdr:blipFill><a:blip r:embed="rId3"/></xdr:blipFill></xdr:pic><xdr:clientData/></xdr:twoCellAnchor>'
            f'<xdr:oneCellAnchor>{corner("from", 6, 0, 5, 0)}<xdr:ext cx="{300 * 9525}" cy="{200 * 9525}"/>{frame("Chart 2", "rId2")}</xdr:oneCellAnchor></xdr:wsDr>',
        'xl/charts/chart3.xml': space(
            title('<a:r><a:rPr lang="en-US"/><a:t>Sales &amp; more</a:t></a:r><a:r><a:t> of 2026</a:t></a:r>') + '<c:autoTitleDeleted val="0"/><c:plotArea><c:layout/>'
            '<c:barChart><c:barDir val="col"/><c:grouping val="clustered"/><c:varyColors val="0"/>'
            + ser(0, '<c:v>First</c:v>', fill('<a:schemeClr val="accent1"/>'), data + '$A$1:$A$3', data + '$B$1:$B$3', '<c:trendline><c:trendlineType val="linear"/></c:trendline>')
            + ser(1, f'<c:strRef><c:f>{data}$A$1</c:f></c:strRef>', fill('<a:schemeClr val="accent1"><a:lumMod val="60000"/><a:lumOff val="40000"/></a:schemeClr>'), data + '$A$1:$A$3', data + '$C$1:$C$3')
            + '<c:gapWidth val="219"/><c:axId val="11"/><c:axId val="12"/></c:barChart><c:lineChart><c:grouping val="standard"/><c:varyColors val="0"/>' + ser(2, '<c:v>Third</c:v>', line, data + '$A$1:$A$3', 'Two!$B$7:$B$7')
            + '<c:marker val="1"/><c:axId val="13"/><c:axId val="14"/></c:lineChart>'
            + f'<c:catAx>{axis(11, 12, "b", head=title("<a:r><a:t>Who</a:t></a:r>"))}</c:catAx><c:valAx>{axis(12, 11, "l", "<c:max val=%s100%s/>" % (chr(34), chr(34)), head="<c:majorGridlines/>" + title("<a:r><a:t>CHF</a:t></a:r>"))}</c:valAx>'
            + f'<c:valAx>{axis(14, 13, "r")}</c:valAx><c:catAx>{axis(13, 14, "b", gone=1)}</c:catAx></c:plotArea><c:legend><c:legendPos val="t"/><c:overlay val="0"/></c:legend><c:plotVisOnly val="1"/>'),
        'xl/charts/chart9.xml': space(
            f'<c:title><c:tx><c:strRef><c:f>{data}$A$2</c:f><c:strCache><c:ptCount val="1"/><c:pt idx="0"><c:v>from a cell</c:v></c:pt></c:strCache></c:strRef></c:tx></c:title><c:plotArea><c:layout/><c:doughnutChart><c:varyColors val="1"/>'
            + ser(0, '<c:v>x</c:v>', '', data + '$A$1:$A$3', data + '$B$1:$B$3') + '<c:holeSize val="75"/></c:doughnutChart></c:plotArea>'),
    }


def parts(z):
    """every part has a type, every entry of a .rels file leads to one, nobody speaks of a part that is not there"""
    names = set(z.namelist())
    types = z.read('[Content_Types].xml').decode()
    kinds, known = set(re.findall(r'<Default Extension="([^"]+)"', types)), {p[1:] for p in re.findall(r'<Override PartName="([^"]+)"', types)}
    assert known <= names, known - names
    for n in names - known - {'[Content_Types].xml'}: assert n.rsplit('.', 1)[-1] in kinds and (n.endswith('.rels') or n.rsplit('.', 1)[-1] != 'xml'), ('no type', n)
    told = set()
    for n in names:
        if not n.endswith('.rels'): continue
        owner = posixpath.join(posixpath.dirname(posixpath.dirname(n)), posixpath.basename(n)[:-5])
        assert owner in names or owner == '', owner
        ids = []
        for i, t in re.findall(r'<Relationship Id="([^"]+)"[^>]*Target="([^"]+)"', z.read(n).decode()):
            to = t[1:] if t[0] == '/' else posixpath.normpath(posixpath.join(posixpath.dirname(owner), t))
            assert to in names, (n, t, to)
            ids.append(i); told.add(to)
        assert len(ids) == len(set(ids)) and (not owner or set(re.findall(r'r:id="([^"]+)"', z.read(owner).decode())) <= set(ids)), n
    assert names - told - {'[Content_Types].xml'} == {n for n in names if n.endswith('.rels')}, 'nobody speaks of a part'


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
                                    '</sheetData><mergeCells count="1"><mergeCell ref="A5:B5"/></mergeCells><pageMargins left="0.7" right="0.7" top="0.75" bottom="0.75" header="0.3" footer="0.3"/><drawing r:id="rId1"/></worksheet>',
        'xl/worksheets/sheet2.xml': HEAD + f'<x:worksheet xmlns:x="http://schemas.openxmlformats.org/spreadsheetml/2006/main"><x:sheetData><x:row><x:c><x:f>\'Data &amp; more\'!F2</x:f><x:v>60</x:v></x:c></x:row><x:row r="7"><x:c r="B7"><x:v>7</x:v></x:c></x:row></x:sheetData></x:worksheet>',
        'xl/worksheets/sheet3.xml': HEAD + f'<worksheet {MAIN}><sheetData/></worksheet>',
        **chart_files(),
    }
    with zipfile.ZipFile(path, 'w', zipfile.ZIP_DEFLATED) as z:
        for name, text in f.items(): z.writestr(name, text)


with tempfile.TemporaryDirectory(prefix='sheets-') as d:
    d = Path(d)
    excel(d / 'excel.xlsx')
    bent.bend(d / 'excel.xlsx', d, r'chart|drawing|sheet|styles|sharedS|workbook', 400)
    with zipfile.ZipFile(d / 'other.zip', 'w') as z: z.writestr('a.txt', 'a')
    with zipfile.ZipFile(d / 'open.ods', 'w') as z: z.writestr('mimetype', 'application/vnd.oasis.opendocument.spreadsheet'); z.writestr('content.xml', '<a/>')
    exe = d / 'test'
    app = ROOT / 'apps/sheets'
    subprocess.run(['cc', '-std=gnu11', '-O1', '-g', '-Wall', '-Wextra', '-Werror', '-Wno-format-truncation', '-Wno-stringop-truncation', '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
                    str(ROOT / 'tools/tests/sheets.c'), *(str(app / f'{n}.c') for n in ('book', 'chart', 'formula', 'funcs', 'numfmt', 'files', 'xlsx', 'xchart')), str(ROOT / 'apps/office/pack.c'), str(ROOT / 'apps/repod/inflate.c'), '-o', str(exe), '-lm',
                    '-include', str(ROOT / 'web/test/shim/types.h'), '-I' + str(ROOT / 'kernel'), str(ROOT / 'kernel/deflate.c')], check=True)
    r = subprocess.run([str(exe), str(d)])
    if r.returncode: raise SystemExit(1)
    # what it writes, looked at by somebody else: a sound ZIP of sound XML
    with zipfile.ZipFile(d / 'a.xlsx') as z:
        assert z.testzip() is None
        for n in z.namelist(): xml.dom.minidom.parseString(z.read(n))
        parts(z)
        assert '_xlfn.CONCAT(' in z.read('xl/worksheets/sheet1.xml').decode() and {'[Content_Types].xml', '_rels/.rels', 'xl/workbook.xml', 'xl/styles.xml', 'xl/worksheets/sheet2.xml'} <= set(z.namelist())
    with zipfile.ZipFile(d / 'charts.xlsx') as z:
        for n in z.namelist(): xml.dom.minidom.parseString(z.read(n))
        parts(z)
        charts = [z.read(n).decode() for n in z.namelist() if n.startswith('xl/charts/')]
        assert len(charts) == 18 and sum('pieChart' in c for c in charts) == 2 and sum('doughnutChart' in c for c in charts) == 1 and all(c.count('<c:ser>') in (1, 2, 4) for c in charts)
        # each axis a group names is there, each crosses the other
        for c in charts: assert set(re.findall(r'<c:axId val="(\d+)"', c)) == set(re.findall(r'<c:crossAx val="(\d+)"', c)), c[:300]
print('its .xlsx is a sound ZIP of sound XML')

# as PDFs, read by pdfcheck.py: every sheet, frozen rows and columns on each page, a wide one on its side
with tempfile.TemporaryDirectory(prefix='sheets-') as d:
    d = Path(d)
    exe = d / 'pdf'
    app = ROOT / 'apps/sheets'
    subprocess.run(['cc', '-std=gnu11', '-O1', '-g', '-Wall', '-Wextra', '-Werror', '-Wno-format-truncation', '-Wno-stringop-truncation', '-fsanitize=address,undefined', '-fno-sanitize-recover=all', '-DFONT_HOST',
                    str(ROOT / 'tools/tests/sheets_pdf.c'), *(str(app / f'{n}.c') for n in ('book', 'chart', 'formula', 'funcs', 'numfmt', 'files', 'xlsx', 'xchart', 'paper')), *(str(ROOT / f) for f in ('apps/office/pack.c', 'apps/office/pdf.c', 'apps/repod/inflate.c', 'gui/ttf.c', 'kernel/deflate.c')),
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
    pages, _, _ = pdfcheck.read(d / 'charts.pdf')
    where = [[i for i, p in enumerate(pages) if f'Chart {k} of this year' in p[2]] for k in range(8)]
    assert where == [[0], [0], [1], [1], [1], [1], [2], [2]] and len(pages) == 3, (len(pages), where)
    for i, want in ((where[0][0], 'January'), (where[4][0], '13%'), (where[6][0], 'First half of the year'), (where[6][0], 'Left over')): assert want in pages[i][2], want
print('its PDFs have every cell, once')

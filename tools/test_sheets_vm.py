#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Sheets, the spreadsheet (apps/sheets), in QEMU, typed at with `guikeys`:
  - `sheets FILE.csv` opens it in a window titled after it;
  - Ctrl+G goes to a cell; formulas typed there are worked out, and saved as
    their values in a .csv (after a question: it keeps nothing else);
  - a new name ending in .xlsx: a workbook that unzip reads, with the formulas;
  - that one opened again, a number changed: what depends on it follows;
  - Ctrl+Z takes it back; closing with changes asks.
What it works out and every file's details: tools/test_sheets.py (no QEMU)."""
import argparse, base64, re, subprocess, sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import pdfcheck

root = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser(description=__doc__)
ap.add_argument('--iso', default='Banana_OS.iso')
ap.add_argument('--smp', default='2')
ap.add_argument('--first', action='append', default=[], help='a command to run before the others')
a = ap.parse_args()
out = root / 'build/logs/sheets'
out.mkdir(parents=True, exist_ok=True)

US = '${EPOCHREALTIME/./}'
W = 'grep "^win .*Sheets" /proc/sysload'
def until(cond, n=40): return f'for i in $(seq {n}); do {cond} && break; sleep 0.5; done'
TITLE = lambda t: until(f'{W} | grep -q "{t}"')
cmds = a.first + [
    'startx', 'sleep 5',
    "printf 'Item,Qty,Price\\nPaper,3,4.5\\nPens,12,0.8\\n' > ~/sh1.csv",
    f's={US}; (sheets ~/sh1.csv &); ' + TITLE('sh1.csv - Sheets') + f'; echo "sh-start-us $(( {US} - s ))"',
    'sleep 2', W, 'grep "^app .* sheets$" /proc/sysload',
    r"guikeys '\x07D2\n=B2*C2\n=B3*C3\n=SUM(D2:D3)\n'", TITLE(r'\*sh1.csv'),
    r"guikeys '\x13'", 'sleep 2', r"guikeys '\n'", until('grep -q 23.1 ~/sh1.csv'), 'echo "csv: $(tr "\\r\\n" " ;" < ~/sh1.csv)"',
    f'(sheets ~/sh2.xlsx &); ' + TITLE('sh2.xlsx - Sheets'), 'sleep 2',
    r"guikeys '2\n3\n=A1*A2+1\n'", 'sleep 1', r"guikeys '\x13'", until('[ -s ~/sh2.xlsx ]'), 'sleep 1',
    'unzip -t ~/sh2.xlsx | tail -1', 'echo "xlsx: $(unzip -p ~/sh2.xlsx xl/worksheets/sheet1.xml | grep -o "<f>[^<]*</f><v>[^<]*</v>")"',
    r"guikeys '\F10'", 'sleep 1', r"guikeys '\e[B\e[B\e[B\e[B\n'", 'sleep 2', r"guikeys '\n'", until('[ -s ~/sh2.pdf ]'), 'sleep 1', 'echo; echo sh2-begin; base64 ~/sh2.pdf; echo sh2-end',
    # a chart of a table: on paper too, and gone again with Ctrl+Z
    'cut -d, -f1-3 ~/sh1.csv | head -3 > ~/sh3.csv; (sheets ~/sh3.csv &); ' + TITLE('sh3.csv - Sheets'), 'sleep 1',
    r"guikeys '\x07B2\n\x0b'", 'sleep 3', r"guikeys '\n'", TITLE(r'\*sh3.csv'),
    r"guikeys '\F10'", 'sleep 1', r"guikeys '\e[B\e[B\e[B\e[B\n'", 'sleep 2', r"guikeys '\n'", until('[ -s ~/sh3.pdf ]'), 'sleep 1', 'echo; echo sh3-begin; base64 ~/sh3.pdf; echo sh3-end',
    r"guikeys '\x1a'", 'sleep 2', f'echo "chart undone: $({W} | grep -c "sh3.csv") $({W} | grep -c "[*]sh3.csv")"', r"guikeys '\x17'", 'sleep 3',
    r"guikeys '\x07A1\n10\n\x13'", 'sleep 3', 'echo "changed: $(unzip -p ~/sh2.xlsx xl/worksheets/sheet1.xml | grep -o "<f>[^<]*</f><v>[^<]*</v>")"',
    r"guikeys '\x1a\x13'", 'sleep 3', 'echo "undone: $(unzip -p ~/sh2.xlsx xl/worksheets/sheet1.xml | grep -o "<f>[^<]*</f><v>[^<]*</v>")"',
    r"guikeys '\x07B1\nx\n\x17'", 'sleep 2', f'echo "asking: $({W} | grep -c "[*]sh2.xlsx") $(grep -c "^app .* sheets$" /proc/sysload)"',
    r"guikeys '\t\n'", until('[ $(grep -c "^app .* sheets$" /proc/sysload) = 1 ]'), 'sleep 1',
    'echo "closed: apps=$(grep -c "^app .* sheets$" /proc/sysload) $(unzip -p ~/sh2.xlsx xl/worksheets/sheet1.xml | grep -c "B1")"',
    'sleep 8', 'grep "^task .* sheets$" /proc/sysload | sed "s/^/idle /"',
]
qemu = ['-accel', 'tcg,thread=multi', '-smp', a.smp, '-m', '2G', '-vga', 'std', '-cdrom', a.iso, '-boot', 'd', '-nic', 'user,model=e1000']
log = out / 'serial.log'
args = [sys.executable, 'tools/serialtest.py', '--log', str(log), '--boot-timeout', '900', '--timeout', '300']
for c in cmds: args += ['--cmd', c]
subprocess.run(args + ['--'] + qemu, cwd=root, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
text = re.sub(r'\x1b\[[0-9;?]*[A-Za-z]', '', log.read_text(errors='replace')).replace('\r', '')

checks = [
    ('its window, titled after the file', r'win \d+ 0 1 sh1\.csv - Sheets'),
    ('an app in ring 3', r'app \d+ \d+ \d+ \d+ sheets'),
    ('formulas typed in a .csv: saved as their values', r'\ncsv: Item,Qty,Price, ;Paper,3,4\.5,13\.5 ;Pens,12,0\.8,9\.6 ;,,,23\.1 ;\n'),
    ('a new .xlsx: a sound archive', r'No errors detected in compressed data'),
    ('... with the formula and its result', r'xlsx: <f>A1\*A2\+1</f><v>7</v>'),
    ('a chart, and Ctrl+Z: as it was', r'chart undone: 1 0'),
    ('a number changed: the result follows', r'changed: <f>A1\*A2\+1</f><v>31</v>'),
    ('Ctrl+Z: as it was', r'undone: <f>A1\*A2\+1</f><v>7</v>'),
    ('closing with changes: it asks', r'asking: 1 2'),
    ("Don't Save: closed, the file as saved", r'closed: apps=1 0'),
]
def pdf(name):
    """the file the system made, brought here as text on its serial line, and read"""
    m = re.search(rf'\n{name}-begin\n((?:[A-Za-z0-9+/=\n]|sched: .*)+)\n{name}-end', text)     # (the kernel may have said something meanwhile)
    try:
        (out / f'{name}.pdf').write_bytes(base64.b64decode(re.sub(r'sched: .*\n|\n', '', m.group(1))))
        return pdfcheck.read(out / f'{name}.pdf')
    except Exception as e: print(f'  {name}: {type(e).__name__} {e}')
    return [], None, []
bad = 0
for name, rx in checks:
    ok = re.search(rx, text) is not None
    bad += not ok
    print(('PASS ' if ok else 'FAIL ') + name)
pages, title, _ = pdf('sh2')
ok = len(pages) == 1 and title == 'sh2' and pages[0][2].split('\n') == ['2', '3', '7']
bad += not ok
print(('PASS ' if ok else 'FAIL ') + 'Ctrl+P: a PDF with its cells')
pages, _, _ = pdf('sh3')
said = pages[0][2] if pages else ''
ok = len(pages) == 1 and [said.count(w) for w in ('Qty', 'Price', 'Paper', 'Pens')] == [2, 2, 2, 2]
bad += not ok
print(('PASS ' if ok else 'FAIL ') + 'a chart in a PDF: what its columns and its legend say')
for rx in [r'sh-start-us \d+', r'app \d+ \d+ \d+ \d+ sheets', r'idle task .*']:
    m = re.search(rx, text)
    if m: print('  ' + m.group(0))
print(f'log: {log}')
sys.exit(1 if bad else 0)

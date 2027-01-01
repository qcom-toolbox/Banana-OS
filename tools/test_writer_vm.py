#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Writer, for letters and documents (apps/writer), in QEMU, typed at with
`guikeys`:
  - `writer FILE.docx` (a new name) opens a window titled after it;
  - a heading, bold letters, a list typed as "* ": saved, unzip reads the file
    and each is there;
  - that one opened again and changed: saved, then Ctrl+Z and saved;
  - a text file: opened, added to, saved as text;
  - Ctrl+P: a PDF, brought here and read: its text, in the system's fonts;
  - closing with changes asks.
The document itself, its lines and every file's details: tools/test_writer.py
(no QEMU)."""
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
out = root / 'build/logs/writer'
out.mkdir(parents=True, exist_ok=True)

US = '${EPOCHREALTIME/./}'
W = 'grep "^win .*Writer" /proc/sysload'
RUNS = '[ $(grep -c "^app .* writer$" /proc/sysload) = %d ]'
def until(cond, n=40): return f'for i in $(seq {n}); do {cond} && break; sleep 0.5; done'
TITLE = lambda t: until(f'{W} | grep -q "{t}"')
XML = 'unzip -p ~/wr1.docx word/document.xml'
TEXT = f'$({XML} | grep -o "<w:t[ >][^<]*" | sed "s/.*>//" | tr "\\n" "|")'
cmds = a.first + [
    'startx', 'sleep 5',
    f's={US}; (writer ~/wr1.docx &); ' + TITLE('wr1.docx - Writer') + f'; echo "wr-start-us $(( {US} - s ))"',
    'sleep 2', W, 'grep "^app .* writer$" /proc/sysload',
    # Ctrl+B: what is typed next is bold
    r"guikeys 'Hello there\nSome \x02bold\x02 words\n* one\ntwo\n'", TITLE(r'\*wr1.docx'), 'sleep 1',
    r"guikeys '\x13'", until('[ -s ~/wr1.docx ]'), 'sleep 1',
    'unzip -t ~/wr1.docx | tail -1', f'echo "docx: {TEXT}"',
    f'echo "bold: $({XML} | grep -o "<w:b/>[^/]*/w:rPr><w:t[^<]*" | sed "s/.*>//")"', f'echo "list: $({XML} | grep -o "<w:numPr>" | wc -l)"',
    'echo "fonts: $(ls /proc/fonts | tr "\\n" " ") $(head -c 4 /proc/fonts/sans | od -An -tx1)"',
    r"guikeys '\F10'", 'sleep 1', r"guikeys '\e[B\e[B\e[B\e[B\n'", 'sleep 2', r"guikeys '\n'", until('[ -s ~/wr1.pdf ]'), 'sleep 1', f'echo "title: $({W})"', 'echo; echo wr1-begin; base64 ~/wr1.pdf; echo wr1-end',
    r"guikeys '\x01\x18\x13'", 'sleep 3', f'echo "cut: {TEXT}"',
    r"guikeys '\x1a\x13'", 'sleep 3', f'echo "undone: {TEXT}"',
    r"guikeys 'x\x17'", 'sleep 2', f'echo "asking: $({W} | grep -c "[*]wr1.docx") $(grep -c "^app .* writer$" /proc/sysload)"',
    r"guikeys '\t\n'", until(RUNS % 0), 'sleep 1', f'echo "closed: $(grep -c "^app .* writer$" /proc/sysload) {TEXT}"',
    "printf 'first line\\nsecond line\\n' > ~/wr2.txt", '(writer ~/wr2.txt &); ' + TITLE('wr2.txt - Writer'), 'sleep 2',
    r"guikeys 'the \x13'", 'sleep 2', 'echo "txt: $(tr "\\n" "|" < ~/wr2.txt)"',
    'sleep 8', 'grep "^task .* writer$" /proc/sysload | sed "s/^/idle /"',
]
qemu = ['-accel', 'tcg,thread=multi', '-smp', a.smp, '-m', '2G', '-vga', 'std', '-cdrom', a.iso, '-boot', 'd', '-nic', 'user,model=e1000']
log = out / 'serial.log'
args = [sys.executable, 'tools/serialtest.py', '--log', str(log), '--boot-timeout', '900', '--timeout', '300']
for c in cmds: args += ['--cmd', c]
subprocess.run(args + ['--'] + qemu, cwd=root, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
text = re.sub(r'\x1b\[[0-9;?]*[A-Za-z]', '', log.read_text(errors='replace')).replace('\r', '')

ALL = r'Hello there\|Some \|bold\| words\|one\|two\|'
checks = [
    ('its window, titled after the file', r'win \d+ 0 1 wr1\.docx - Writer'),
    ('an app in ring 3', r'app \d+ \d+ \d+ \d+ writer'),
    ('a new .docx: a sound archive', r'No errors detected in compressed data'),
    ('... with what was typed', r'\ndocx: ' + ALL),
    ('... the bold word, and only it', r'\nbold: bold\n'),
    ('"* ": a list of it and what follows', r'\nlist: [23]\n'),
    ('/proc/fonts: the files of the system\'s fonts', r'\nfonts: .*mono .*sans-bold.* 00 01 00 00\n'),
    ('Export as PDF: the document stays the one in the window', r'\ntitle: .* wr1\.docx - Writer'),
    ('all cut, saved', r'\ncut: \|?\n'),
    ('Ctrl+Z: as it was', r'\nundone: ' + ALL),
    ('closing with changes: it asks', r'\nasking: 1 1'),
    ("Don't Save: closed, the file as saved", r'\nclosed: 0 ' + ALL),
    ('a text file: added to, still text', r'\ntxt: the first line\|second line\|'),
]
def pdf(name):
    """the file the system made, brought here as text on its serial line, and read"""
    m = re.search(rf'\n{name}-begin\n([A-Za-z0-9+/=\n]+)\n{name}-end', text)
    try:
        (out / f'{name}.pdf').write_bytes(base64.b64decode(m.group(1).replace('\n', '')))
        return pdfcheck.read(out / f'{name}.pdf')
    except Exception as e: print(f'  {name}: {type(e).__name__} {e}')
    return [], None, []
bad = 0
for name, rx in checks:
    ok = re.search(rx, text) is not None
    bad += not ok
    print(('PASS ' if ok else 'FAIL ') + name)
pages, title, _ = pdf('wr1')
ok = len(pages) == 1 and title == 'wr1' and all(w in pages[0][2] for w in ('Hello there', 'Some bold words', 'one', 'two'))
bad += not ok
print(('PASS ' if ok else 'FAIL ') + 'Ctrl+P: a PDF that says what the document does')
for rx in [r'wr-start-us \d+', r'app \d+ \d+ \d+ \d+ writer', r'idle task .*']:
    m = re.search(rx, text)
    if m: print('  ' + m.group(0))
print(f'log: {log}')
sys.exit(1 if bad else 0)

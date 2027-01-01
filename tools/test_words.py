#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The desktop's languages (gui/i18n.h): every text in _() or tr_n(), in gui/
and the programs built with the desktop's catalogs, has its words in French,
German, Italian and Romansh - in gui/lang_*.c, or in the program's own
words.c, or words.h for the programs built with the SDK alone (apps/words.h) - and a text that printf fills has the same %s and %d in each.

    python3 tools/test_words.py            # what is missing
    python3 tools/test_words.py --list X   # ... in apps/X only, one a line
"""
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
LANGS = ('fr', 'de', 'it', 'rm')
# the same in every language
SAME = {'Banana OS', 'CPU', 'IPv6', 'UTC', 'Wi-Fi', 'GPT (GUID Partition Table)', 'MBR (Master Boot Record)', 'Banana OS 0.6', '32-bit (i686)', '64-bit (x86_64)'}
STR = r'"(?:[^"\\\n]|\\.)*"'
STRS = rf'{STR}(?:\s*{STR})*'


def text(s):
    """a C string, as it is written ("a" "b" joined)"""
    return ''.join(re.findall(r'"((?:[^"\\]|\\.)*)"', s))


def fills(s):
    s = s.replace('% ', '')                     # (a percent sign, not for printf)
    return re.findall(r'%[-+ #0]*\d*(?:\.\d+)?(?:hh|h|ll|l|z)?([a-zA-Z%])', s)


def no_comments(t):
    return re.sub(rf'({STR}|\'(?:[^\'\\]|\\.)+\')|/\*.*?\*/|//[^\n]*', lambda m: m.group(1) or ' ', t, flags=re.S)


def used(t, also=()):
    """the texts of a source; also: functions that translate the first text they are given"""
    out = set()
    for m in re.finditer(rf'\b(?:{"|".join(also)})\((?:\w+,\s*)?({STRS})', t) if also else ():
        out.add(text(m.group(1)))
    for m in re.finditer(rf'\b_\(\s*({STRS})\s*\)', t):
        out.add(text(m.group(1)))
    for m in re.finditer(rf'\bN_\(\s*({STRS})\s*\)', t):      # (in a table: _(NAMES[i]) where it is used)
        out.add(text(m.group(1)))
    # _(x ? "a" : "b"), tr_n(n, "a", "b")
    for m in re.finditer(rf'\b_\((?:[^"()]|\([^()]*\))*\?\s*({STRS})\s*:\s*({STRS})\s*\)', t):
        out |= {text(m.group(1)), text(m.group(2))}
    for m in re.finditer(rf'\b(?:tr_n|word_n|count)\((?:[^"()]|\([^()]*\))*,\s*({STRS})\s*,\s*({STRS})\s*\)', t):
        out |= {text(m.group(1)), text(m.group(2))}
    # what a file says it could not do: _(err) where it is shown
    for m in re.finditer(rf'\bsnprintf\(err, cap, ({STRS})\)', t):
        out.add(text(m.group(1)))
    # the labels of a menu: ctxmenu_open translates them
    for m in re.finditer(rf'\(ctx_item_t\)\{{\s*(?:[^{{}}",;]*\?\s*)?({STRS})(?:\s*:\s*({STRS}))?\s*,', t):
        out |= {k for s in m.groups() if s for k in text(s).split('\\t')}      # ("Copy\tCtrl+C")
    for m in re.finditer(rf'\bADD\(({STRS}),', t):
        out |= set(text(m.group(1)).split('\\t'))
    return {s for s in out if not re.fullmatch(r'(?:(?:Ctrl|Shift|Alt)\+)*(?:F?\d+|[A-Z])', s)}


def rights():
    """what the desktop asks an administrator for ("Settings wants to / update the system"): the kernel's words, said by gui/eprompt.c"""
    ask = (ROOT / 'kernel/elevate.c').read_text().split('elevate_cmd_privileged(int argc, char** argv) {')[1].split('\n}\n')[0]
    ask += (ROOT / 'kernel/diskctl.c').read_text().split('static const char* asks(')[1].split('\n}\n')[0]
    out = {s for s in re.findall(r'"([a-zA-Z][^"]* [^"]*)"', no_comments(ask))}
    out |= set(re.findall(r'g_p\.err, "([^"]+)"', (ROOT / 'kernel/elevate.c').read_text()))
    return out | set(re.findall(r'admin_begin\(cur\(\), "([^"]+)"', (ROOT / 'kernel/app.c').read_text()))


def main():
    only = sys.argv[2] if sys.argv[1:2] == ['--list'] else None
    bad = []
    shared = {}
    for l in LANGS:
        t = no_comments((ROOT / f'gui/lang_{l}.c').read_text())
        for m in re.finditer(rf'\{{\s*({STRS})\s*,\s*({STRS})\s*\}}', t):
            shared.setdefault(text(m.group(1)), {})[l] = text(m.group(2))
    groups = [('gui', sorted((ROOT / 'gui').glob('*.c')), {}, False, ())]
    for mk in sorted((ROOT / 'apps').glob('*/Makefile')):
        m = mk.read_text()
        w = mk.parent / 'words.h'
        sdk = w.exists()
        if 'i18n.c' not in m and not sdk:
            continue
        own = {}
        if not sdk:
            w = mk.parent / 'words.c'
        if w.exists():
            if not sdk and ('-DI18N_WORDS' not in m or 'words.c' not in m):
                bad.append(f'{w.relative_to(ROOT)}: not in its Makefile (words.c, -DI18N_WORDS)')
            rows = re.findall(rf'\{{\s*({STRS})\s*,\s*({STRS})\s*,\s*({STRS})\s*,\s*({STRS})\s*,\s*({STRS})\s*,?\s*\}}', no_comments(w.read_text()))
            n = len(re.findall(r'^\s*\{ "', w.read_text(), re.M))
            if n != len(rows):
                bad.append(f'{w.relative_to(ROOT)}: {n} rows, {len(rows)} with five columns')
            for r in rows:
                k = text(r[0])
                if k in own:
                    bad.append(f'{w.relative_to(ROOT)}: twice: {k}')
                own[k] = dict(zip(LANGS, map(text, r[1:])))
        files = [f for f in mk.parent.glob('*.c') if f.name != 'words.c']
        for other in re.findall(r'\.\./(\w+/\w+\.c)', m):
            f = ROOT / 'apps' / other
            if f.exists():
                files.append(f)
        also = re.search(r'functions that translate[^:]*: ([\w ]+?) \*/', w.read_text()) if sdk else None
        groups.append((mk.parent.name, sorted(files), own, sdk, tuple(also.group(1).split()) if also else ()))
    total = 0
    for name, files, own, sdk, also in groups:
        if only and name != only:
            continue
        seen = set()
        for f in files:
            if f.name.startswith('lang_'):
                continue
            for s in sorted(used(no_comments(f.read_text(errors='replace')), also)):
                if not re.search('[A-Za-z]{2}', s) or s in seen or s in SAME:
                    continue
                seen.add(s)
                total += 1
                tr = {**({} if sdk else shared.get(s, {})), **own.get(s, {})}
                miss = [l for l in LANGS if not tr.get(l)]
                if only:
                    if miss:
                        print(f'{s}')
                elif miss:
                    bad.append(f'{f.relative_to(ROOT)}: no {", ".join(miss)}: {s}')
        for k, v in own.items():
            for l, s in v.items():
                if fills(k) != fills(s):
                    bad.append(f'{name} ({l}): not the same %: {k} / {s}')
    for s in sorted(rights()) if not only else ():
        total += 1
        if len(shared.get(s, {})) < len(LANGS):
            bad.append(f'the question for an administrator: not in every language: {s}')
    for k, v in shared.items():
        for l, s in v.items():
            if fills(k) != fills(s):
                bad.append(f'gui/lang_{l}.c: not the same %: {k} / {s}')
    if only:
        return 0
    for b in bad:
        print('FAIL', b)
    print(f'{total} texts, {len(bad)} faults')
    return bool(bad)


if __name__ == '__main__':
    sys.exit(main())

#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Every command the system knows (shell/shell.c's known_cmds) has a page in
shell/help_pages.h, no page is there twice, each is of a topic there is."""
import re, sys
from pathlib import Path
root = Path(__file__).resolve().parent.parent
sh, h = (root / 'shell/shell.c').read_text(), (root / 'shell/help_pages.h').read_text()
known = re.findall(r'"([^"]+)"', re.search(r'known_cmds\[\] = \{(.*?)\};', sh, re.S)[1])
h = re.sub(r'^#else\n.*?^#endif\n', '', h, flags=re.S | re.M)     # (the 64-bit system's pages: a command may have another on 32-bit)
topics = re.findall(r'^    \{ "(\w+)",\s+"', h[:h.index('PAGES[] = {')], re.M)
pages = re.findall(r'^    \{ "([^"]+)", "([a-z]+)"', h[h.index('PAGES[] = {'):], re.M)
names = [n for n, _ in pages]
bad = [f'no page for {k}' for k in known if k not in names and k != 'version']    # (build's other name)
bad += [f'two pages for {n}' for n in sorted(set(names)) if names.count(n) > 1]
bad += [f'{n}: no topic {t}' for n, t in pages if t not in topics]
print('\n'.join(bad) or f'help: {len(pages)} pages, {len(known)} commands, {len(topics)} topics')
sys.exit(bool(bad))

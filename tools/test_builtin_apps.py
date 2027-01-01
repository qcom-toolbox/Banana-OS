#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The programs that come with the system are named in three places; a name that is missing in
one of them breaks the build of the 32-bit kernel, which is only linked at a release:
kernel/builtin_apps.c (the list), kernel/appbin.asm (their files in the kernel), Makefile."""
import re, subprocess, sys
from pathlib import Path

root = Path(__file__).resolve().parents[1]
c = subprocess.run(['cc', '-m32', '-E', '-P', '-Ikernel', '-Idrivers', '-Ifs', '-Igui', '-Iweb', '-Inet', 'kernel/builtin_apps.c'], cwd=root, capture_output=True, text=True)
src = c.stdout if c.returncode == 0 else (root / 'kernel/builtin_apps.c').read_text()
src = re.sub(r'extern const uint8_t app_[^;]*;', '', src)
used = set(re.findall(r'\b(app_\w+?)_end\b', src)) | set(re.findall(r'BLOB\((app_\w+)\)', src))
asm = '\n'.join(p.read_text() for p in (root / 'kernel').glob('*bin.asm'))
made = set(re.findall(r'^(app_\w+):\s*(?:incbin|$)', asm, re.M))
apps = set(re.search(r'^APPS\s*=(.*)$', (root / 'Makefile').read_text(), re.M)[1].split())
lost = sorted(u for u in used if u not in made)
unbuilt = sorted(re.findall(r'incbin "apps/(\w+)/', asm))
unbuilt = [u for u in unbuilt if u not in apps and not re.search(rf'apps/{u}/', (root / 'Makefile').read_text())]
print(f'{len(used)} programs of the system' + (f'; not in kernel/appbin.asm: {lost}' if lost else '') + (f'; not built by the Makefile: {unbuilt}' if unbuilt else ''))
sys.exit(1 if lost or unbuilt or not used else 0)

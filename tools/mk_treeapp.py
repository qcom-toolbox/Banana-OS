#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""mk_treeapp.py NAME DIR MANIFEST CRC32C_SUM OUT - an app the image carries
as its installed folder, not as a package (too big to be unpacked in memory:
Ladybird). tools/mkiso.sh puts DIR at /system/apps/NAME and adds what this
writes into OUT:

  OUT/manifest   MANIFEST, as it is
  OUT/.files     "crc32c size name" of every file (what `pkg verify` checks)
  OUT/.builtin   "tree <id>": which build of it (<id>: the CRC-32C of .files)
  OUT/trees      "NAME <id>" - the image's /system/trees, the list
                 kernel/imageapps.c reads (appended to)

The live system mounts the folder at /apps/NAME; an installed one copies it
there (kernel/imageapps.c).
"""
import os
import shutil
import subprocess
import sys


def main():
    if len(sys.argv) != 6:
        sys.exit(__doc__)
    name, src, manifest, tool, out = sys.argv[1:]
    os.makedirs(out, exist_ok=True)
    shutil.copyfile(manifest, os.path.join(out, "manifest"))
    os.chmod(os.path.join(out, "manifest"), 0o644)
    paths = []
    for root, dirs, files in os.walk(src):
        dirs.sort()
        for f in sorted(files):
            p = os.path.join(root, f)
            if not os.path.islink(p):
                paths.append(p)
    paths.append(os.path.join(out, "manifest"))
    sums = {}
    for i in range(0, len(paths), 200):
        r = subprocess.run([tool] + paths[i:i + 200], capture_output=True, text=True, check=True)
        for line in r.stdout.splitlines():
            crc, size, p = line.split(" ", 2)
            sums[p] = (crc, size)
    lines = []
    for p in paths:
        rel = "manifest" if p == paths[-1] else os.path.relpath(p, src).replace(os.sep, "/")
        crc, size = sums[p]
        lines.append(f"{crc} {size} {rel}\n")
    fl = os.path.join(out, ".files")
    with open(fl, "w") as f:
        f.write("".join(lines))
    tid = subprocess.run([tool, fl], capture_output=True, text=True, check=True).stdout.split(" ", 1)[0]
    with open(os.path.join(out, ".builtin"), "w") as f:
        f.write(f"tree {tid}\n")
    with open(os.path.join(out, "..", "trees"), "a") as f:
        f.write(f"{name} {tid}\n")
    for f in (".files", ".builtin"):
        os.chmod(os.path.join(out, f), 0o644)
    print(f"mk_treeapp: {name}: {len(paths)} files, build {tid}")


main()

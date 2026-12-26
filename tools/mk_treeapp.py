#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""mk_treeapp.py DIR MANIFEST CRC32C_SUM OUT BASE - an app that is a folder,
not a package (Ladybird), among the image's: tools/mkiso.sh puts DIR at
/system/apps/NAME and adds what this writes into OUT:

  OUT/manifest   MANIFEST, as it is
  OUT/.files     "crc32c size name" of every file (what `pkg verify` checks)
  OUT/.builtin   "tree ID": which build of it (the CRC-32C of .files)
  OUT/lists/     BASE's trees, links and index (tools/mk_sysapps.py), with it
"""
import os
import shutil
import sys

import mk_sysapps as m


def main():
    if len(sys.argv) != 6:
        sys.exit(__doc__)
    src, manifest, tool, out, base = sys.argv[1:]
    os.makedirs(os.path.join(out, "lists"), exist_ok=True)
    mf = open(manifest).read()
    shutil.copyfile(manifest, os.path.join(out, "manifest"))
    os.chmod(os.path.join(out, "manifest"), 0o644)
    names = []
    for root, dirs, files in os.walk(src):
        dirs.sort()
        for f in sorted(files):
            p = os.path.join(root, f)
            # (a folder of a running system's /system: without what this wrote there)
            if not os.path.islink(p) and not (root == src and f in ("manifest", ".files", ".builtin")):
                names.append((os.path.relpath(p, src).replace(os.sep, "/"), p))
    names.append(("manifest", os.path.join(out, "manifest")))
    paths = [p for _, p in names]
    s = m.sums(tool, paths)
    tid = m.finish(tool, out, [f"{s[p][0]} {s[p][1]} {n}" for n, p in names])
    i = m.info(mf)
    trees, lnk, index = m.read_lists(base)
    trees.append(m.tree_line(i, tid, "", m.kb(paths), ""))
    lnk += m.links(mf, i, {n for n, _ in names if "/" not in n or n.startswith("bin/")}, "", False)
    index += m.stanza(i, i["name"] + ".bpk", sum(os.path.getsize(p) for p in paths))
    m.write_lists(os.path.join(out, "lists"), trees, lnk, index)
    print(f"mk_treeapp: {i['name']}: {len(paths)} files, build {tid}")


main()

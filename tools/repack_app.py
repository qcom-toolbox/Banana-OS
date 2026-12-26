#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""repack_app.py [--root ROOT] NAME OUT.bpk - an app that is on this Banana OS, as the
package it came in: what `make SYSTEM_PORTS=1` puts in an image made on Banana
OS itself in the place of a port built from its source (docs/SELFHOST.md).

It is taken from ROOT/system (what came with the system: tools/mk_sysapps.py
made it) or, for one installed since, from ROOT/apps. The size of each file
is checked against its .files; its unpack= ZIP is made again from the unpacked files."""
import io
import os
import struct
import sys
import zipfile

ENT = struct.Struct("<56sII")


def main():
    args, root = sys.argv[1:], "/"
    if args[:1] == ["--root"]:
        root, args = args[1], args[2:]
    if len(args) != 2:
        sys.exit(__doc__)
    name, out = args
    system = os.path.join(root, "system/apps", name)
    adir = next((d for d in (system, os.path.join(root, "apps", name)) if os.path.isfile(os.path.join(d, "manifest"))), None)
    if not adir:
        sys.exit(f"repack_app: {name} is not on this system")
    mf = open(os.path.join(adir, "manifest")).read()
    unpack = next((l[7:].strip() for l in mf.splitlines() if l.startswith("unpack=")), "")
    ufile, udest = unpack.split(":", 1) if unpack else ("", "")
    udest = udest.rstrip("/")
    udir = os.path.join(root, "system/unpack", name) if adir == system else root.rstrip("/") + udest
    files, zipped = [], io.BytesIO()
    with zipfile.ZipFile(zipped, "w", zipfile.ZIP_DEFLATED, compresslevel=6) as z:
        for line in open(os.path.join(adir, ".files")).read().splitlines():
            _, size, path = line.split(" ", 2)
            inside = path.startswith("/")
            p = os.path.join(udir, os.path.relpath(path, udest)) if inside else os.path.join(adir, path)
            body = open(p, "rb").read()
            if len(body) != int(size):
                sys.exit(f"repack_app: {p}: {len(body)} bytes, not {size} (pkg verify)")
            if not inside:
                files.append((path, body))
                continue
            e = zipfile.ZipInfo.from_file(p, os.path.relpath(path, udest), strict_timestamps=False)
            e.compress_type = zipfile.ZIP_DEFLATED
            z.writestr(e, body)
    if ufile:
        files.append((ufile, zipped.getvalue()))
    off, table = 8 + len(files) * ENT.size, b""
    for n, body in files:
        table += ENT.pack(n.encode(), off, len(body))
        off += len(body)
    os.makedirs(os.path.dirname(os.path.abspath(out)), exist_ok=True)
    with open(out + ".part", "wb") as f:
        f.write(b"BPK1" + struct.pack("<I", len(files)) + table)
        for _, body in files:
            f.write(body)
    os.replace(out + ".part", out)
    print(f"repack_app: {out}: {len(files)} files, {off} bytes")


if __name__ == "__main__":
    main()

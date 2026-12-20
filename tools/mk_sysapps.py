#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""mk_sysapps.py OUT CRC32C_SUM NAME=PACKAGE.bpk.z ... - the built-in apps,
installed, as a folder of the image (/system, tools/mkiso.sh).

The live system mounts each app from there read-only where `pkg install`
would have put it (kernel/pkg.c pkg_attach_image) instead of unpacking the
kernel's copy into RAM: a file is read from the CD when it is used. Each
package becomes exactly what pkg_install_mem makes of it:

  OUT/apps/<name>/      its files (app-*, driver-* and ELF programs 0755),
                        .files (the list `pkg verify` checks: "crc32c size
                        name", the unpacked files by their full paths) and
                        .builtin ("crc zcrc": the package's and the kernel's
                        compressed copy's CRC-32C - which kernel copy it is)
  OUT/unpack/<name>/    its unpack= ZIP, unpacked (mounted at its folder)
  OUT/packages/<NAME>.bpk.z  the compressed package itself, as given: the
                        64-bit kernel has none of them, it reads one from
                        here to install or repair the app (kernel/builtin_apps.c)
"""
import os
import shutil
import struct
import subprocess
import sys
import zipfile
import zlib
import io

ENT = struct.Struct("<56sII")


def entries(data):
    if data[:4] != b"BPK1":
        raise SystemExit("mk_sysapps: not a .bpk package")
    (count,) = struct.unpack_from("<I", data, 4)
    for i in range(count):
        raw, off, size = ENT.unpack_from(data, 8 + i * ENT.size)
        yield raw.split(b"\0", 1)[0].decode(), data[off:off + size]


def mf_get(mf, key):
    for line in mf.splitlines():
        if line.startswith(key + "="):
            return line[len(key) + 1:].strip()
    return ""


def is_prog(name, body):
    elf = len(body) > 18 and body[:4] == b"\x7fELF" and body[16] in (2, 3)
    return name.startswith("app-") or name.startswith("driver-") or elf


def sums(tool, paths):
    out = {}
    for i in range(0, len(paths), 500):
        r = subprocess.run([tool] + paths[i:i + 500], check=True, capture_output=True, text=True)
        for line in r.stdout.splitlines():
            crc, size, path = line.split(" ", 2)
            out[path] = (crc, size)
    return out


def main():
    out, tool, pkgs = sys.argv[1], sys.argv[2], sys.argv[3:]
    shutil.rmtree(out, ignore_errors=True)
    for spec in pkgs:
        kname, zpath = spec.split("=", 1)
        zdata = open(zpath, "rb").read()
        os.makedirs(os.path.join(out, "packages"), exist_ok=True)
        shutil.copyfile(zpath, os.path.join(out, "packages", kname + ".bpk.z"))
        os.chmod(os.path.join(out, "packages", kname + ".bpk.z"), 0o644)
        bpk = zlib.decompress(zdata)
        files = list(entries(bpk))
        mf = next((b for n, b in files if n == "manifest"), b"").decode(errors="replace")
        name = mf_get(mf, "name")
        if not name:
            raise SystemExit(f"mk_sysapps: {zpath} has no name= in its manifest")
        unpack = mf_get(mf, "unpack")
        ufile, udest = unpack.split(":", 1) if unpack else ("", "")
        udest = udest.rstrip("/")
        adir = os.path.join(out, "apps", name)
        os.makedirs(adir)
        lines, written = [], []
        for n, body in files:
            p = os.path.join(adir, n)
            os.makedirs(os.path.dirname(p), exist_ok=True)
            with open(p, "wb") as f:
                f.write(body)
            os.chmod(p, 0o755 if is_prog(n, body) else 0o644)
            if n != ufile:
                written.append((n, p))
        s = sums(tool, [p for _, p in written])
        lines = [f"{s[p][0]} {s[p][1]} {n}" for n, p in written]
        if ufile:
            os.remove(os.path.join(adir, ufile))
            udir = os.path.join(out, "unpack", name)
            os.makedirs(udir)
            body = next(b for n, b in files if n == ufile)
            with zipfile.ZipFile(io.BytesIO(body)) as z:
                z.extractall(udir)
            got = []
            for root, dirs, fns in os.walk(udir):
                for d in dirs:
                    os.chmod(os.path.join(root, d), 0o755)
                for fn in fns:
                    p = os.path.join(root, fn)
                    os.chmod(p, 0o644)
                    got.append(p)
            s = sums(tool, got)
            for p in sorted(got):
                rel = os.path.relpath(p, udir).replace(os.sep, "/")
                lines.append(f"{s[p][0]} {s[p][1]} {udest}/{rel}")
        with open(os.path.join(adir, ".files"), "w") as f:
            f.write("".join(l + "\n" for l in lines))
        bp = os.path.join(adir, ".bpk.tmp")
        with open(bp, "wb") as f:
            f.write(bpk)
        crc = sums(tool, [bp])[bp][0]
        os.remove(bp)
        zcrc = sums(tool, [zpath])[zpath][0]
        with open(os.path.join(adir, ".builtin"), "w") as f:
            f.write(f"{crc} {zcrc}\n")
        os.chmod(os.path.join(adir, ".files"), 0o644)
        os.chmod(os.path.join(adir, ".builtin"), 0o644)
    print(f"mk_sysapps: {len(pkgs)} apps into {out}")


main()

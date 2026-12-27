#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""mk_sysapps.py OUT CRC32C_SUM [--opt NAME,...] [--extra FILE.bpk ...] [--remote URL FILE.bpk ...] [--remote-as DIR] -- PACKAGE...
- the apps that come with the 64-bit system, installed, as the image's /system
(tools/mkiso.sh). PACKAGE: a .bpk, or one compressed (.bpk.z).

The kernel mounts that folder read-only at /system and init links each app to
where `pkg install` would have put it (apps/init/image.c): nothing is unpacked
at a start, and a file is read from the CD or the disk's boot area when it is
used. On an installed system apps/repod then copies them, one after the other.

  OUT/apps/NAME/      its files (app-*, driver-*, ELF programs and scripts 0755), .files
                      (the list `pkg verify` checks: "crc32c size name", the
                      unpacked files by their full paths) and .builtin
                      ("tree ID": which build of it, the CRC-32C of .files)
  OUT/unpack/NAME/    its unpack= ZIP, unpacked
  OUT/extras/         the SDK's examples, as packages (/usr/share/extras)
  OUT/trees           a line for each app: NAME ID VERSION FLAGS KB FOLDER
                      (o: only when asked for; FOLDER: of its unpack=, or -)
  OUT/links           the links they have: APP s|w LINK TARGET (w: only where
                      nothing else is) - of commands, libraries and licences;
                      APP -: the system's own
  OUT/index           what the App Store shows of them, as a repository's
  OUT/commands        the commands of the packages that are not installed, a line for each:
                      COMMAND PACKAGE (the shells say how to get one: ports/bash/bashrc)

--remote: a package too big for the CD. Only its description is on the image, with
the URL it is downloaded from and its SHA-256: `apt install` fetches and checks it.
--remote-as: the ones a system has already (DIR: its /system), as it has them.

mk_treeapp.py adds an app that is a folder already (Ladybird) to those lists.
"""
import io
import os
import re
import shutil
import struct
import subprocess
import sys
import time
import zipfile
import zlib

ENT = struct.Struct("<56sII")
LICENCE = re.compile("(copying|license|licence|notice|copyright|third_party|third-party)", re.I)
LINK_OK = re.compile(r"[A-Za-z0-9\-_.+\[]{1,32}$")
# kernel/pkg.h pkg_info_t: the room each field has
FIELDS = (("name", 25), ("title", 48), ("version", 16), ("type", 8), ("description", 96), ("author", 48), ("category", 24), ("depends", 128))


def entries(data, what):
    if data[:4] != b"BPK1":
        raise SystemExit(f"mk_sysapps: {what} is not a .bpk package")
    (count,) = struct.unpack_from("<I", data, 4)
    for i in range(count):
        raw, off, size = ENT.unpack_from(data, 8 + i * ENT.size)
        yield raw.split(b"\0", 1)[0].decode(), data[off:off + size]


def mf_get(mf, key):
    for line in mf.splitlines():
        if line.startswith(key + "="):
            return line[len(key) + 1:].strip()
    return ""


def info(mf):
    """a manifest's fields, as kernel/bpk.c bpk_manifest reads them"""
    i = {k: mf_get(mf, k).encode()[:cap - 1].decode(errors="ignore") for k, cap in FIELDS}
    i["title"] = i["title"] or i["name"]
    if i["type"] not in ("gui", "driver"):
        i["type"] = "console"
    return i


def is_prog(name, body):
    elf = len(body) > 18 and body[:4] == b"\x7fELF" and body[16] in (2, 3)
    return name.startswith("app-") or name.startswith("driver-") or elf or body[:2] == b"#!"


def sums(tool, paths):
    out = {}
    for i in range(0, len(paths), 500):
        r = subprocess.run([tool] + paths[i:i + 500], check=True, capture_output=True, text=True)
        for line in r.stdout.splitlines():
            crc, size, path = line.split(" ", 2)
            out[path] = (crc, size)
    return out


def write(path, text):
    with open(path, "w") as f:
        f.write(text)
    os.chmod(path, 0o644)


def kb(paths):
    """what they take on a disk"""
    return sum((os.path.getsize(p) + 4095) // 4096 * 4 for p in paths)


def stanza(i, file, size, sha=""):
    """a package in an index (kernel/bpk.c bpk_index_add)"""
    return (f"Package: {i['name']}\nVersion: {i['version'] or '0'}\nTitle: {i['title']}\nType: {i['type']}\n"
            f"Category: {i['category']}\nDescription: {i['description']}\nAuthor: {i['author']}\nDepends: {i['depends']}\n"
            f"Arch: x86_64\nFilename: {file}\nSize: {size}\n" + (f"SHA256: {sha}\n" if sha else "") + "\n")


def links(mf, i, top, udest, ulic):
    """an app's links, as apps/repod/inst.c makes them (links_of, licences_add).
    top: the files right in its folder, and those of its bin/ ("bin/x"); ulic: its unpacked folder has LICENSES"""
    app, out = i["name"], []

    def names(key):
        return [n for n in (x.strip() for x in mf_get(mf, key).split(",")) if LINK_OK.match(n) and n not in (".", "..")]

    def bins(ns, how):
        for n in ns:
            to = n if n in top else "bin/" + n if "bin/" + n in top else "app-x86_64"
            if to in top:
                out.append(f"{app} {how} /bin/{n} /apps/{app}/{to}")

    cmds = names("bin")
    bins(cmds, "s")
    if not cmds and i["type"] == "console":
        bins([app], "w")
    out += [f"{app} s /lib/{n} /apps/{app}/{n}" for n in names("lib") if n in top]
    for n in sorted(top):
        if LICENCE.match(n) and "/" not in n:
            if " " in n:
                raise SystemExit(f"mk_sysapps: {app}: {n!r}: a space in a licence's name")
            out.append(f"{app} s /usr/share/licenses/{app}/{n} /apps/{app}/{n}")
    if ulic:
        out.append(f"{app} s /usr/share/licenses/{app}/LICENSES {udest}/LICENSES")
    return out


def tree_line(i, tid, flags, size, udest):
    for v in (i["version"], udest):
        if " " in v:
            raise SystemExit(f"mk_sysapps: {i['name']}: a space in {v!r}")
    return f"{i['name']} {tid} {i['version'] or '-'} {flags or '-'} {size} {udest or '-'}"


def one_owner(lnk):
    """--one-owner: a name two apps want would be the one's whose turn comes
    last (tar was once an empty shell of kcmd's)"""
    seen = {}
    for app, _, link, _ in (t.split(" ", 3) for t in lnk):
        if seen.setdefault(link, app) != app:
            raise SystemExit(f"mk_sysapps: {link} is {seen[link]}'s and {app}'s")


def read(path):
    try:
        return open(path).read()
    except FileNotFoundError:
        return ""


def write_lists(out, trees, lnk, index):
    write(os.path.join(out, "trees"), "".join(t + "\n" for t in trees))
    write(os.path.join(out, "links"), "".join(t + "\n" for t in lnk))
    write(os.path.join(out, "index"), f"#stamp {zlib.crc32(index.encode()):x}\n{index}")


def read_lists(d):
    trees = open(os.path.join(d, "trees")).read().splitlines()
    lnk = open(os.path.join(d, "links")).read().splitlines()
    return trees, lnk, open(os.path.join(d, "index")).read().split("\n", 1)[1]


def finish(tool, adir, lines):
    """.files and .builtin of an app's folder: its build's ID"""
    fl = os.path.join(adir, ".files")
    write(fl, "".join(l + "\n" for l in lines))
    tid = sums(tool, [fl])[fl][0]
    write(os.path.join(adir, ".builtin"), f"tree {tid}\n")
    return tid


def unzip(body, udir):
    got, progs = [], set()
    with zipfile.ZipFile(io.BytesIO(body)) as z:
        z.extractall(udir)
        for e in z.infolist():
            if not e.is_dir():
                t = time.mktime(e.date_time + (0, 0, -1))
                os.utime(os.path.join(udir, e.filename), (t, t))
                # (the x bit, from a ZIP made on Unix: as apps/repod/inst.c)
                if e.create_system == 3 and e.external_attr >> 16 & 0o111:
                    progs.add(os.path.join(udir, e.filename))
    for root, dirs, fns in os.walk(udir):
        for d in dirs:
            os.chmod(os.path.join(root, d), 0o755)
        for fn in fns:
            got.append(os.path.join(root, fn))
            os.chmod(got[-1], 0o755 if got[-1] in progs else 0o644)
    return sorted(got)


def main():
    out, tool, args = sys.argv[1], sys.argv[2], sys.argv[3:]
    cut = args.index("--")
    head, pkgs = args[:cut], args[cut + 1:]
    opt, extras, remote, remote_as, strict = [], [], [], None, False
    while head:
        if head[0] == "--one-owner":
            strict, head = True, head[1:]
            continue
        if head[0] == "--opt":
            opt, head = head[1].split(","), head[2:]
        elif head[0] == "--extra":
            extras, head = extras + [head[1]], head[2:]
        elif head[0] == "--remote":
            remote, head = remote + [(head[1], head[2])], head[3:]
        elif head[0] == "--remote-as":
            remote_as, head = head[1], head[2:]
        else:
            raise SystemExit(f"mk_sysapps: {head[0]}?")
    shutil.rmtree(out, ignore_errors=True)
    os.makedirs(os.path.join(out, "apps"))
    os.makedirs(os.path.join(out, "unpack"))
    os.makedirs(os.path.join(out, "extras"))
    trees, lnk, index, cmds = [], [], "", {}
    for path in pkgs:
        bpk = open(path, "rb").read()
        if path.endswith(".z"):
            bpk = zlib.decompress(bpk)
        files = list(entries(bpk, path))
        mf = next((b for n, b in files if n == "manifest"), b"").decode(errors="replace")
        i = info(mf)
        name = i["name"]
        if not name:
            raise SystemExit(f"mk_sysapps: {path} has no name= in its manifest")
        unpack = mf_get(mf, "unpack")
        ufile, udest = unpack.split(":", 1) if unpack else ("", "")
        udest = udest.rstrip("/")
        adir = os.path.join(out, "apps", name)
        os.makedirs(adir)
        written, got = [], []
        for n, body in files:
            if n == ufile:
                continue
            p = os.path.join(adir, n)
            os.makedirs(os.path.dirname(p), exist_ok=True)
            with open(p, "wb") as f:
                f.write(body)
            os.chmod(p, 0o755 if is_prog(n, body) else 0o644)
            written.append((n, p))
        if ufile:
            udir = os.path.join(out, "unpack", name)
            os.makedirs(udir)
            got = unzip(next(b for n, b in files if n == ufile), udir)
        s = sums(tool, [p for _, p in written] + got)
        lines = [f"{s[p][0]} {s[p][1]} {n}" for n, p in written]
        lines += [f"{s[p][0]} {s[p][1]} {udest}/{os.path.relpath(p, udir).replace(os.sep, '/')}" for p in got]
        tid = finish(tool, adir, lines)
        paths = [p for _, p in written] + got
        trees.append(tree_line(i, tid, "o" if name in opt else "", kb(paths), udest))
        its = links(mf, i, {n for n, _ in written if "/" not in n}, udest, bool(ufile) and os.path.isdir(os.path.join(udir, "LICENSES")))
        lnk += its
        if name in opt:
            for t in its:
                link = t.split(" ")[2]
                if link.startswith("/bin/"):
                    cmds.setdefault(link[5:], name)
        index += stanza(i, name + ".bpk", sum(os.path.getsize(p) for p in paths))
    for path in extras:
        bpk = open(path, "rb").read()
        file = os.path.basename(path)
        mf = next((b for n, b in entries(bpk, path) if n == "manifest"), b"").decode(errors="replace")
        p = os.path.join(out, "extras", file)
        shutil.copyfile(path, p)
        os.chmod(p, 0o644)
        lnk.append(f"- s /usr/share/extras/{file} /system/extras/{file}")
        r = subprocess.run(["sha256sum", p], check=True, capture_output=True, text=True)
        index += stanza(info(mf), file, len(bpk), r.stdout.split()[0])
    for url, path in remote:
        bpk = open(path, "rb").read()
        mf = next((b for n, b in entries(bpk, path) if n == "manifest"), b"").decode(errors="replace")
        i = info(mf)
        if len(url) >= 160:
            raise SystemExit(f"mk_sysapps: {url}: too long (kernel/repo.h repo_pkg_t)")
        r = subprocess.run(["sha256sum", path], check=True, capture_output=True, text=True)
        index += stanza(i, url, len(bpk), r.stdout.split()[0])
        for c in (mf_get(mf, "bin") or i["name"]).split(","):
            cmds.setdefault(c.strip(), i["name"])
    if remote_as:
        here = {l.split(": ", 1)[1] for l in index.split("\n") if l.startswith("Package: ")}
        took = set()
        for st in read(os.path.join(remote_as, "index")).split("\n\n"):
            f = dict(l.split(": ", 1) for l in st.split("\n") if ": " in l)
            if "://" in f.get("Filename", "") and f.get("Package") not in here:
                index += st.split("\n", 1)[1] + "\n\n" if st.startswith("#") else st.strip("\n") + "\n\n"
                took.add(f["Package"])
        for l in read(os.path.join(remote_as, "commands")).splitlines():
            c, _, n = l.partition(" ")
            if n in took:
                cmds.setdefault(c, n)
    missing = [o for o in opt if o and not any(t.startswith(o + " ") for t in trees)]
    if missing:
        raise SystemExit(f"mk_sysapps: --opt {','.join(missing)}: no such package here")
    if strict:
        one_owner(lnk)
    write_lists(out, trees, lnk, index)
    have = {t.split(" ")[2][5:] for t in lnk if " /bin/" in t and t.split(" ", 1)[0] not in opt}
    write(os.path.join(out, "commands"), "".join(f"{c} {p}\n" for c, p in sorted(cmds.items()) if c not in have))
    print(f"mk_sysapps: {len(trees)} apps, {len(extras)} examples, {len(lnk)} links into {out}")


if __name__ == "__main__":
    main()

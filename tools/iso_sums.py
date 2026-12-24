#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""iso_sums.py ISOROOT FILE... - BANANA.SUM in ISOROOT: "crc32 size path" per
file (CRC-32 as zlib's, the kernel's crc32_update; paths as the ISO's level-1
names, upper case). update / repair / checkmedium read the CD or USB stick's
files back against it before using it (fs/fsdisk.c: fsdisk_check_medium).

iso_sums.py --system IMAGE.iso - the same for the apps (/system: thousands of
files, one run of blocks), in the finished image: "crc32 block blocks" for each
32 MB of it, written over the blank SYSTEM.SUM the image was made with."""
import os, re, subprocess, sys, zlib
if sys.argv[1] == "--system":
    iso, at = sys.argv[2], {}
    r = subprocess.run(["xorriso", "-indev", iso, "-find", "/system", "-type", "f", "-exec", "report_lba", "--",
                        "-find", "/SYSTEM.SUM", "-exec", "report_lba", "--"], capture_output=True, text=True, check=True)
    for m in re.finditer(r"File data lba:\s*\d+\s*,\s*(\d+)\s*,\s*(\d+)\s*,\s*(\d+)\s*,\s*'(.*)'", r.stdout):
        at[m[4]] = (int(m[1]), int(m[2]), int(m[3]))
    sums, blank, room = at.pop("/SYSTEM.SUM")
    used = [(b, b + n) for b, n, size in at.values() if size]
    first, end = min(b for b, _ in used), max(e for _, e in used)
    if first <= sums < end:
        raise SystemExit("iso_sums: SYSTEM.SUM is among the files of /system")
    text = ""
    with open(iso, "r+b") as f:
        for b in range(first, end, 16384):
            n = min(16384, end - b)
            f.seek(b * 2048)
            text += "%08x %u %u\n" % (zlib.crc32(f.read(n * 2048)), b, n)
        if len(text) > room:
            raise SystemExit("iso_sums: SYSTEM.SUM is too small")
        f.seek(sums * 2048)
        f.write(text.encode().ljust(room))
    print("iso_sums: /system, %u files in %u MB, summed" % (len(used), (end - first) >> 9))
    sys.exit(0)
root = sys.argv[1]
lines = []
for rel in sys.argv[2:]:
    crc, size = 0, 0
    with open(os.path.join(root, rel), "rb") as f:
        while True:
            b = f.read(1 << 20)
            if not b:
                break
            crc = zlib.crc32(b, crc)
            size += len(b)
    lines.append("%08x %u %s\n" % (crc, size, rel.upper()))
with open(os.path.join(root, "BANANA.SUM"), "w") as f:
    f.write("".join(lines))

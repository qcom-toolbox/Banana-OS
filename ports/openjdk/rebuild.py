#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""rebuild.py REFOBJS OUT [names...] - compile a native part of OpenJDK again
for Banana OS.

REFOBJS: a folder of the reference Linux build holding *.o.cmdline files
(hotspot/variant-zero/libjvm/objs, support/native/java.base/libjava...).
The command lines are replayed with the headers of a library for either C
library (ports/mlibc/either: EITHER_CFLAGS, EITHER_CXXFLAGS of its flags.sh,
in the environment) in place of the system's; objects go to OUT/objs, errors to OUT/logs/<name>.log and a summary is printed.
EXTRA (environment): more compiler flags, after the original ones."""
import collections, glob, os, re, shlex, subprocess, sys
from concurrent.futures import ThreadPoolExecutor

HERE = os.path.dirname(os.path.abspath(__file__))
REF, OUT = os.path.abspath(sys.argv[1]), os.path.abspath(sys.argv[2])
NAMES = sys.argv[3:]
PRE = os.environ["EITHER_CFLAGS"].split() + ["-I" + HERE + "/include"]
PRE_CXX = os.environ["EITHER_CXXFLAGS"].split() + ["-I" + HERE + "/include"]
EXTRA = os.environ.get("EXTRA", "").split()
JOBS = int(os.environ.get("JOBS", os.cpu_count() or 2))
os.makedirs(OUT + "/objs", exist_ok=True)
os.makedirs(OUT + "/logs", exist_ok=True)


def rewrite(cmd, name):
    a = shlex.split(cmd)
    out, i = [a[0]] + (PRE_CXX if a[0].endswith("++") else PRE), 1
    while i < len(a):
        x = a[i]
        if x in ("-MMD", "-pipe") or x.startswith("-fstack-protector"):
            i += 1
            continue
        if x == "-MF":
            i += 2
            continue
        if x.startswith("-I") and x.endswith("/objs/precompiled"):
            i += 1
            continue
        if x == "-o":
            out += ["-o", OUT + "/objs/" + name + ".o"]
            i += 2
            continue
        out.append(x)
        i += 1
    return out + EXTRA


def build(path):
    name = os.path.basename(path)[:-len(".o.cmdline")]
    r = subprocess.run(rewrite(open(path).read().strip(), name), capture_output=True, text=True)
    log = OUT + "/logs/" + name + ".log"
    if r.returncode == 0:
        if os.path.exists(log):
            os.remove(log)
        return name, True, ""
    open(log, "w").write(r.stderr)
    return name, False, r.stderr


paths = sorted(glob.glob(REF + "/*.o.cmdline"))
if NAMES:
    paths = [p for p in paths if os.path.basename(p)[:-len(".o.cmdline")] in NAMES]
with ThreadPoolExecutor(JOBS) as ex:
    res = list(ex.map(build, paths))
bad = [r for r in res if not r[1]]
print("ok %d, failed %d" % (len(res) - len(bad), len(bad)))
if bad:
    missing, errs = collections.Counter(), collections.Counter()
    for _, _, e in bad:
        for m in re.findall(r"fatal error: ([^:]+): No such file", e):
            missing[m] += 1
        for m in re.findall(r"error: (.*)", e):
            errs[re.sub(r"[‘’'\"][^‘’'\"]*[‘’'\"]", "X", m)[:90]] += 1
    print("missing headers: " + ", ".join("%s(%d)" % kv for kv in missing.most_common(60)))
    print("errors:")
    for m, n in errs.most_common(40):
        print("  %4d %s" % (n, m))
    print("failed: " + " ".join(r[0] for r in bad[:80]))
    sys.exit(1)

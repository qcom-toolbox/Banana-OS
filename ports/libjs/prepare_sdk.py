#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Prepare private declaration shims; C runtime headers come only from the SDK."""
from pathlib import Path
import os,shutil,subprocess
here=Path(__file__).resolve().parent
out=Path(os.environ.get("LIBJS_OUT",str(here/"build/banana")))/"include"
(out/"sys").mkdir(parents=True,exist_ok=True)
if subprocess.check_output(["g++","-dumpversion"],text=True).strip().split(".")[0]!="14":
    raise SystemExit("LibJS for Banana OS currently requires GCC 14 (Debian 13)")
for name in ["shadow.h","uchar.h","sys/auxv.h"]:
    shutil.copy2(here/"include"/name,out/name)
print("SDK declaration shims prepared")

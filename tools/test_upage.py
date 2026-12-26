#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests kernel/upage.c (the pages of apps' memory) on Linux, without Banana
OS: tools/tests/upage.c stands in for the kernel's heap and high memory and
checks every page given, shared and taken back against a model, then that
it is as fast with much memory in use as with little."""
import shutil, subprocess, sys
from pathlib import Path

root = Path(__file__).resolve().parents[1]
out = root / "build/test/upage"
out.mkdir(parents=True, exist_ok=True)
# (in a folder of its own with stand-in headers: a quoted include looks next to the file first)
for f in ("upage.c", "upage.h"):
    shutil.copy(root / "kernel" / f, out / f)
(out / "types.h").write_text("#pragma once\n#include <stdint.h>\n#include <stddef.h>\n")
(out / "kstring.h").write_text("#pragma once\n#include <string.h>\n")
(out / "kheap.h").write_text('#pragma once\n#include "types.h"\nvoid* kzalloc(size_t n);\nvoid* kmalloc_aligned(size_t n, size_t a);\nvoid kfree(void* p);\n'
                             "uint32_t kheap_total_bytes(void);\nuint32_t kheap_used_bytes(void);\n")
(out / "hmem.h").write_text('#pragma once\n#include "types.h"\nuint64_t hmem_alloc(uint32_t n);\nvoid hmem_free(uint64_t p, uint32_t n);\n')
(out / "spinlock.h").write_text("#pragma once\ntypedef struct { volatile int v; } spinlock_t;\n#define SPINLOCK_INIT { 0 }\n"
                                "static inline uintptr_t spin_lock_irq(spinlock_t* l) { if (l->v++) __builtin_trap(); return 0; }\n"
                                "static inline void spin_unlock_irq(spinlock_t* l, uintptr_t f) { (void)f; if (--l->v) __builtin_trap(); }\n")
subprocess.run(["gcc", "-O2", "-g", "-Wall", "-Wextra", "-I", str(out), str(out / "upage.c"), str(root / "tools/tests/upage.c"), "-o", str(out / "test")], check=True)
sys.exit(subprocess.run([str(out / "test")]).returncode)

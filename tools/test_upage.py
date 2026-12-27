#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests kernel/upage.c (the pages of apps' memory) on Linux, without Banana
OS: tools/tests/upage.c stands in for the kernel's heap and high memory and
checks every page given, shared and taken back against a model, then that
it is as fast with much memory in use as with little. tools/tests/uproom.c
runs it on the real heap (kernel/kheap.c), full and in pieces: a big block
has to be found all the same."""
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
(out / "kheap.h").write_text('#pragma once\n#include "types.h"\nvoid* kzalloc(size_t n);\nvoid* kmalloc(size_t n);\nvoid* kmalloc_aligned(size_t n, size_t a);\nvoid kfree(void* p);\n'
                             "uint32_t kheap_total_bytes(void);\nuint32_t kheap_used_bytes(void);\n"
                             "#define KHEAP_HEADER 32u\nint kheap_reach(void*, uint32_t, int (*)(void*), void**, int, int*, uintptr_t*, uintptr_t*);\n")
(out / "hmem.h").write_text('#pragma once\n#include "types.h"\nuint64_t hmem_alloc(uint32_t n);\nvoid hmem_free(uint64_t p, uint32_t n);\n')
(out / "spinlock.h").write_text("#pragma once\ntypedef struct { volatile int v; } spinlock_t;\n#define SPINLOCK_INIT { 0 }\n"
                                "static inline uintptr_t spin_lock_irq(spinlock_t* l) { if (l->v++) __builtin_trap(); return 0; }\n"
                                "static inline void spin_unlock_irq(spinlock_t* l, uintptr_t f) { (void)f; if (--l->v) __builtin_trap(); }\n")
subprocess.run(["gcc", "-O2", "-g", "-Wall", "-Wextra", "-I", str(out), str(out / "upage.c"), str(root / "tools/tests/upage.c"), "-o", str(out / "test")], check=True)
bad = subprocess.run([str(out / "test")]).returncode

# with the real heap (its stand-in headers: tools/test_kheap.py)
room = out / "room"
room.mkdir(exist_ok=True)
for f in ("upage.c", "upage.h", "kheap.c", "kheap.h"):
    shutil.copy(root / "kernel" / f, room / f)
for h in (root / "tools/tests/kheap_stub").iterdir():
    shutil.copy(h, room / h.name)
shutil.copy(out / "hmem.h", room / "hmem.h")
# (_kernel_end is an absolute address: no PIE)
subprocess.run(["gcc", "-O2", "-g", "-Wall", "-Wextra", "-no-pie", "-fno-pie", "-I", str(room), str(room / "upage.c"), str(room / "kheap.c"),
                str(root / "tools/tests/uproom.c"), "-Wl,--defsym=_kernel_end=0x100000", "-o", str(out / "uproom")], check=True)
sys.exit(subprocess.run([str(out / "uproom")]).returncode or bad)

#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""A C++ program that banana-c++ links with libstdc++ gets libstdc++'s
runtime, not the SDK's stand-ins for code built without it:

 - the virtual tables of std::type_info's subclasses (dynamic_cast and catch
   call into them; the SDK's are empty, and dynamic_cast jumped to address 0),
 - the posix_spawn file actions, wait4 and iconv (ports/llvm/compat.c had
   ENOSYS stubs of them that shadowed the C library's).
"""
from pathlib import Path
import os
import subprocess
import tempfile

repo = Path(__file__).resolve().parents[1]
os.environ['BANANA_LIBC'] = 'sdk'       # (the SDK's own C library; mlibc's C++ is tools/test_mlibc_vm.py's cxxtest)
SOURCE = r'''
#include <spawn.h>
#include <stdio.h>
#include <sys/wait.h>
#include <iconv.h>
struct Base { virtual ~Base() {} };
struct Middle : Base { int m = 1; };
struct Other { virtual ~Other() {} };
struct Both : Middle, Other { int b = 2; };
// (a static with a destructor: __cxa_atexit, which brought the stand-ins along)
struct Global { ~Global() { puts("bye"); } };
static Global g_global;
int main(int argc, char**) {
    Base* p = argc > 5 ? static_cast<Base*>(new Middle) : new Both;
    Both* both = dynamic_cast<Both*>(p);
    Other* other = dynamic_cast<Other*>(p);
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    int r = posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", 0, 0)
          | posix_spawn_file_actions_adddup2(&fa, 1, 2);
    iconv_t cd = iconv_open("UTF-8", "ISO-8859-1");
    int status;
    wait4(-1, &status, WNOHANG, nullptr);
    printf("%d %d %d %d\n", both != nullptr, other != nullptr, r, cd != (iconv_t)-1);
    return 0;
}
'''
VTABLES = ['_ZTVN10__cxxabiv117__class_type_infoE', '_ZTVN10__cxxabiv120__si_class_type_infoE',
           '_ZTVN10__cxxabiv121__vmi_class_type_infoE']

with tempfile.TemporaryDirectory(prefix='banana-cxx-runtime-') as name:
    d = Path(name)
    (d / 'main.cpp').write_text(SOURCE)
    out = d / 'app'
    subprocess.run([str(repo / 'sdk/tools/banana-c++'), '-O1', '-o', str(out), str(d / 'main.cpp')], check=True)
    symbols = {}
    for line in subprocess.check_output(['nm', '-S', '--defined-only', str(out)], text=True).splitlines():
        parts = line.split()
        if len(parts) == 4:
            symbols[parts[3]] = int(parts[1], 16)
    for vtable in VTABLES:
        assert vtable in symbols, vtable + ' missing'
        # libstdc++'s have the slots that dynamic_cast calls; the SDK's 8 are empty
        assert symbols[vtable] > 64, '%s is the SDK stand-in (%d bytes)' % (vtable, symbols[vtable])
    # the C library's, which are real: the stubs returned ENOSYS straight away
    dis = subprocess.check_output(['objdump', '-d', '--no-show-raw-insn', str(out)], text=True)
    for function in ['posix_spawn_file_actions_addopen', 'posix_spawn_file_actions_adddup2']:
        start = dis.index('<%s>:' % function)
        body = dis[start:dis.index('\n\n', start)]
        assert 'mov    $0x26,%eax' not in body, function + ' is the ENOSYS stub'
print('C++ runtime: libstdc++ type_info vtables and the C library posix_spawn file actions: ok')

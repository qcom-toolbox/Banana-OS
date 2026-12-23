#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The apps' windows, both halves (kernel/winsrv.c, gui/appwin.c), with a host's heap and screen."""
from pathlib import Path
import argparse
import subprocess
root=Path(__file__).resolve().parents[1]
p=argparse.ArgumentParser(description=__doc__)
p.add_argument('--32',dest='bits32',action='store_true')
p.add_argument('--sanitize',action='store_true')
a=p.parse_args()
out=root/'build/test/mouse';out.mkdir(parents=True,exist_ok=True)
flags=['-std=gnu11','-DAPPWIN_HOST_TEST','-O1','-g','-Wall','-Wextra','-ffunction-sections','-fdata-sections',
       '-Iweb/test/shim','-Ikernel','-Idrivers','-Igpu','-Ifs','-Igui','-Iweb','-include','web/test/shim/types.h']
if a.bits32:flags+=['-m32']
if a.sanitize:flags+=['-fsanitize=address,undefined','-fno-omit-frame-pointer','-fno-pie','-no-pie']
binary=out/('test32' if a.bits32 else 'test64')
sdk_object=out/('sdk32.o' if a.bits32 else 'sdk64.o')
subprocess.run(['cc',*flags,'-Isdk/include','-c','sdk/lib/banana.c','-o',sdk_object],cwd=root,check=True)
subprocess.run(['cc',*flags,'tools/tests/mouse_capture.c','drivers/mouse_capture.c',
                'drivers/mouse_capture_test.c','kernel/winsrv.c','gui/appwin.c',sdk_object,'-Wl,--gc-sections','-o',binary],cwd=root,check=True)
subprocess.run([binary],cwd=root,check=True)

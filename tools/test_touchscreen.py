#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Touchscreens and touchpads of laptops (drivers/i2chid.c, touchscreen.c) on a
simulated I2C bus: found through ACPI (AMD's controllers too), switched to all
their fingers, and what taps, drags, resting fingers and two fingers do."""
import subprocess, sys
from pathlib import Path

root = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(root / 'tools/tests'))
import touchdesc as T

out = root / 'build/test/touchscreen'
out.mkdir(parents=True, exist_ok=True)
X, Y = T.XMAX, T.YMAX
A, NEAR, FAR = (X // 4, Y // 2), (X // 4 + 30, Y // 2 + 10), (X // 2, Y // 4)
pad = T.descriptor(3).replace(bytes.fromhex('050d0904a101'), bytes.fromhex('050d0905a101'), 1)   # (a touchpad: the same fingers)
one = lambda p, down=1, i=5: (i, down, *p)
R = {
    'DOWN': T.report(5, [one(A)]), 'UP': T.report(5, [one(A, 0)]),
    'NEAR': T.report(5, [one(NEAR)]), 'FAR': T.report(5, [one(FAR)]), 'FAR_UP': T.report(5, [one(FAR, 0)]),
    'TWO': T.report(5, [one(A), one((X // 2, Y // 2), 1, 6)]),
    'TWO_DOWN': T.report(5, [one((X // 4, Y // 2 + Y // 13)), one((X // 2, Y // 2 + Y // 13), 1, 6)]),
    'ONE_LEFT': T.report(5, [one(A), one((X // 2, Y // 2), 0, 6)]),
    'NONE': T.report(5, [], 0),
    'PALM': bytes([1, 1]) + T.report(5, [one(A)])[2:],
    'SEVEN_A': T.report(5, [one((100 * i, 50), 1, i) for i in range(1, 6)], 7),
    'SEVEN_B': T.report(5, [one((100 * i, 50), 1, i) for i in range(6, 8)], 0),
    'CORNER': T.report(5, [one((X, Y))]),
    'CUT': T.report(5, [one(A)])[:5], 'OTHER': bytes([9]) + T.report(5, [one(A)])[1:],
    'PAD': T.report(3, [one(A)]),
}
c = lambda b: '{ ' + ', '.join('0x%02x' % x for x in b) + ' }'
(out / 'touchdesc.h').write_text(
    'static const uint8_t TOUCH[] = %s;\nstatic const uint8_t PAD[] = %s;\nenum { %s };\n' %
    (c(T.descriptor(5)), c(pad), ', '.join('R_' + k for k in R)) +
    'static const uint8_t REPORTS[][64] = { %s };\nstatic const int R_LEN[] = { %s };\n' %
    (',\n    '.join(c(v) for v in R.values()), ', '.join(str(len(v)) for v in R.values())))
subprocess.run(['cc', '-std=gnu11', '-O1', '-g', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function', '-DI2CHID_HOST_TEST',
                '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
                *('-I' + d for d in ('kernel', 'drivers', 'usb', str(out))), '-include', 'web/test/shim/types.h',
                'tools/tests/touchscreen.c', 'drivers/touchscreen.c', 'drivers/hidparse.c', '-o', str(out / 'test')], cwd=root, check=True)
subprocess.run([str(out / 'test')], cwd=root, check=True)

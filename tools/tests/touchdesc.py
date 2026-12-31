# SPDX-License-Identifier: GPL-3.0-or-later
"""HID report descriptors of a touchscreen, laid out like the ones laptops and
monitors have (Windows' "Required HID Top-Level Collections"), and their
reports: for tools/test_touchscreen.py and tools/test_touchscreen_vm.py."""
import struct

XMAX, YMAX = 4095, 2399
REPORT, CONFIG, MOST, CERT = 1, 3, 2, 0x44          # report IDs: the fingers, Input Mode, how many, the certificate


def finger():
    return bytes.fromhex(
        '050d 0922 a102'                            # Digitizers, Finger, logical collection
        ' 0942 1500 2501 7501 9501 8102'            #  Tip Switch
        ' 0947 8102'                                #  Confidence
        ' 9506 8103'                                #  6 bits of nothing
        ' 0951 26ff00 7508 9501 8102'               #  Contact Identifier
        ' 0501 550e 6511 7510 3500'                 #  Generic Desktop, cm, 16 bits
        ' 26%s 46%s 0930 8102'                      #  X, 0 to XMAX, 30.9 cm
        ' 26%s 46%s 0931 8102'                      #  Y, 0 to YMAX, 17.4 cm
        ' 4500 6500 5500 c0' % tuple(struct.pack('<H', v).hex() for v in (XMAX, 3090, YMAX, 1740)))


def descriptor(fingers):
    return (bytes.fromhex('050d 0904 a101 85%02x' % REPORT) + finger() * fingers +
            bytes.fromhex('050d 0956 1500 27ffff0000 7510 9501 8102'        # Scan Time
                          ' 0954 257f 7508 8102'                            # Contact Count
                          ' 85%02x 0955 250a b102'                          # feature: Contact Count Maximum
                          ' 85%02x 0600ff 09c5 1500 26ff00 960001 b102 c0'  # feature: the certificate, 256 bytes
                          ' 050d 090e a101 85%02x 0923 a102 0952 1500 250a 7508 9501 b102 c0 c0'    # Input Mode
                          % (MOST, CERT, CONFIG)))


def report(places, touches, count=None, scan=0):
    """touches: (id, down, x, y) in a report with room for `places`; count: the Contact Count, if not all of them"""
    r = bytes([REPORT])
    for i in range(places):
        r += struct.pack('<BBHH', *((3 if touches[i][1] else 2, touches[i][0], touches[i][2], touches[i][3])
                                    if i < len(touches) else (0, 0, 0, 0)))
    return r + struct.pack('<HB', scan & 0xffff, len(touches) if count is None else count)

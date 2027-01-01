#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""net/roots.c: the authorities net/x509.c trusts, from Mozilla's list as curl publishes it.
    curl -O https://curl.se/ca/cacert-YYYY-MM-DD.pem
    python3 tools/mkroots.py cacert-YYYY-MM-DD.pem > net/roots.c
Of each: the SHA-256 of its name (8 bytes), its key, the end of its time."""
import base64, calendar, hashlib, re, sys
from pathlib import Path

RSA, P256, P384, P521 = 1, 2, 3, 4


def tlv(b, at=0):
    """tag, content, where the next one starts"""
    n, p = b[at + 1], at + 2
    if n & 0x80: k = n & 0x7f; n = int.from_bytes(b[p:p + k], 'big'); p += k
    return b[at], b[p:p + n], p + n


def parts(b):
    out, at = [], 0
    while at < len(b): t, v, e = tlv(b, at); out.append((t, v, b[at:e])); at = e
    return out


src = Path(sys.argv[1])
date = re.search(r'(\d{4})-(\d\d)-(\d\d)', src.name)
if not date: sys.exit('mkroots: the date is taken from the name: cacert-YYYY-MM-DD.pem')
roots, keys = [], b''
for name, pem in re.findall(r'\n([^\n]+)\n=+\n(?:#[^\n]*\n)*-----BEGIN CERTIFICATE-----\n(.*?)-----END CERTIFICATE-----', src.read_text(), re.S):
    tbs = parts(parts(tlv(base64.b64decode(pem))[1])[0][1])
    if tbs[0][0] == 0xa0: tbs = tbs[1:]
    _, _, issuer, validity, subject, spki = tbs[:6]
    alg, bits = parts(spki[1])
    oids = [v for t, v, _ in parts(alg[1]) if t == 6]
    if oids[0] == bytes.fromhex('2a864886f70d010101'):
        n, e = [v for _, v, _ in parts(tlv(bits[1][1:])[1])]
        e = int.from_bytes(e, 'big')
        if not 2 < e < 1 << 24: sys.exit(f'{name}: exponent {e}')
        kind, key = RSA, n.lstrip(b'\0')
        if not 2048 <= len(key) * 8 <= 4096: sys.exit(f'{name}: {len(key) * 8} bits')
    else:
        kind = {'2a8648ce3d030107': P256, '2b81040022': P384, '2b81040023': P521}[oids[1].hex()]
        key, e = bits[1][1:], 0
    t, end = parts(validity[1])[1][:2]
    end = end.decode()
    if t == 0x17: end = ('20' if end[:2] < '50' else '19') + end
    until = calendar.timegm(tuple(int(end[i:i + 2]) if i else int(end[:4]) for i in (0, 4, 6, 8, 10, 12)))
    roots.append((hashlib.sha256(subject[2]).digest()[:8], kind, len(key), len(keys), e, min(until, 0xffffffff), name))
    keys += key
if not roots or len(roots) != src.read_text().count("-----BEGIN CERTIFICATE-----"): sys.exit("mkroots: some certificates were not read")
roots.sort()
out = sys.stdout
out.write(f'''/* SPDX-License-Identifier: MPL-2.0 */
/* Made by tools/mkroots.py from {src.name} (https://curl.se/docs/caextract.html):
 * the authorities of Mozilla's list for web servers. Do not edit. */
#include "x509.h"

const uint32_t g_roots_date = {calendar.timegm((*map(int, date.groups()), 0, 0, 0))}u;      /* {date.group()} */
const uint32_t g_nroots = {len(roots)};
const root_t g_roots[] = {{
''')
for h, kind, n, at, e, until, name in roots:
    out.write(f'    {{ {{ {", ".join(f"0x{x:02x}" for x in h)} }}, {("PK_NONE", "PK_RSA ", "PK_P256", "PK_P384", "PK_P521")[kind]}, {n:3}, {at:5}, {e:5}, {until}u }},      /* {name.encode("ascii", "replace").decode().replace("*/", "")} */\n')
out.write('};\nconst uint8_t g_root_keys[] =\n')
for i in range(0, len(keys), 40): out.write('    "' + ''.join(f'\\x{x:02x}' for x in keys[i:i + 40]) + '"\n')
out.write('    ;\n')

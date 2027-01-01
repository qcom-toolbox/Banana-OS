# SPDX-License-Identifier: GPL-3.0-or-later
"""Office files damaged where a program has to think: a sound ZIP whose XML has
tags that are gone, twice or another's, numbers that make no sense, or an end
too early. (A byte changed in the archive itself is found by its checksum and
never gets that far.) Used by test_sheets.py and test_writer.py."""
import random, re, zipfile

VALUES = ('', '-1', '0', '1', '2147483647', '-2147483648', '4294967296', '99999999999999999999', '1e308', '-1e308', 'nan', '0.0000001', 'A1:XFD1048576', "'Data &amp; more'!$A$1:$ZZZ$9",
          'zz', 'none', '../' * 90, 'x' * 5000, '\u6771' * 90)
JUNK = ('<', '>', '&', '&#0;', '&#x110000;', '"', '<!--', '<![CDATA[', '<?', '</', '/>', '\0')


def bend(source, where, parts, count, seed=55):
    """`count` files bent-N + the suffix of `source` in `where`, the parts whose names match `parts` changed"""
    dice = random.Random(seed)
    with zipfile.ZipFile(source) as z: sound = {n: z.read(n) for n in z.namelist()}
    mine = [n for n in sound if re.search(parts, n)]
    for k in range(count):
        f = dict(sound)
        for _ in range(dice.choice((1, 1, 2, 5, 20))):
            n = dice.choice(mine)
            t = f[n].decode(errors='replace')
            marks = [m.span() for m in re.finditer(r'<[^>]*>', t)] or [(0, 0)]
            values = [m.span() for m in re.finditer(r'(?<=[">])([^"<>]+)(?=["<])', t)] or [(0, 0)]
            (a, b), what = dice.choice(marks), dice.randrange(7)
            if what == 0: t = t[:a] + t[b:]
            elif what == 1: t = t[:b] + t[a:b] * dice.choice((1, 3, 300)) + t[b:]
            elif what == 2: c, e = dice.choice(marks); t = t[:a] + t[c:e] + t[b:]
            elif what == 3: t = t[:dice.randrange(len(t) + 1)]
            elif what == 4: c = dice.randrange(len(t) + 1); t = t[:c] + dice.choice(JUNK) + t[c:]
            else: c, e = dice.choice(values); t = t[:c] + dice.choice(VALUES) + t[e:]
            f[n] = t.encode()
        with zipfile.ZipFile(where / f'bent-{k}{source.suffix}', 'w') as z:
            for n, t in f.items(): z.writestr(n, t)

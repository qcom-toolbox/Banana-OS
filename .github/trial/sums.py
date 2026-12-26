import re, sys, zlib
b = open(sys.argv[1], "rb").read(); s = open("sum.txt").read()
n = re.sub(r"(?mi)^[0-9a-f]{8} \d+ (\S*kernel64\.bin)$", lambda l: f"{zlib.crc32(b):08x} {len(b)} {l[1]}", s)
assert n != s; open("sum.txt", "w").write(n)

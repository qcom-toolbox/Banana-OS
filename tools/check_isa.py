#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Lists instructions above the x86-64-v1 baseline in 64-bit ELF files.

x86-64-v1 is what every 64-bit x86 processor has: SSE and SSE2, CMOV, CX8,
FXSR, MMX. Anything newer (SSE3 and up, POPCNT, LZCNT/TZCNT, BMI, AVX,
CMPXCHG16B, MOVBE, CRC32, AES-NI, PCLMUL, F16C, FMA, RDRAND...) must only run
after a CPUID check. This finds where such instructions are, by function,
so each can be checked by hand for its guard.

  tools/check_isa.py FILE...        a line per function: file, function, count, mnemonics
  tools/check_isa.py -q FILE...     a line per file
FILE: an ELF, or a package (.bpk, .bpk.z: each 64-bit ELF in it).

tzcnt is listed too: GCC writes `rep bsf` for __builtin_ctz, which an older
processor runs as bsf (the same result for any input but 0, where ctz is
undefined anyway) - safe, but check that it is ctz.
"""
import os
import re
import struct
import subprocess
import sys
import tempfile
import zlib

# mnemonic -> feature (an instruction's mnemonic as objdump prints it, AT&T)
NEWER = {}
def add(feat, names):
    for n in names.split():
        NEWER[n] = feat

add('SSE3', 'addsubpd addsubps haddpd haddps hsubpd hsubps lddqu movddup movshdup movsldup fisttp fisttps fisttpl fisttpll monitor mwait')
add('SSSE3', 'pabsb pabsw pabsd palignr phaddw phaddd phaddsw phsubw phsubd phsubsw pmaddubsw pmulhrsw pshufb psignb psignw psignd')
add('SSE4.1', 'blendpd blendps blendvpd blendvps dppd dpps extractps insertps movntdqa mpsadbw packusdw pblendvb pblendw pcmpeqq pextrb pextrd pextrq pinsrb pinsrd pinsrq pmaxsb pmaxsd pmaxud pmaxuw pminsb pminsd pminud pminuw pmovsxbw pmovsxbd pmovsxbq pmovsxwd pmovsxwq pmovsxdq pmovzxbw pmovzxbd pmovzxbq pmovzxwd pmovzxwq pmovzxdq pmuldq pmulld ptest roundpd roundps roundsd roundss phminposuw')
add('SSE4.2', 'pcmpestri pcmpestrm pcmpistri pcmpistrm pcmpgtq crc32 crc32b crc32w crc32l crc32q')
add('POPCNT', 'popcnt popcntw popcntl popcntq')
add('LZCNT', 'lzcnt lzcntw lzcntl lzcntq')
add('BMI', 'tzcnt tzcntw tzcntl tzcntq andn bextr blsi blsmsk blsr bzhi mulx pdep pext rorx sarx shlx shrx')
add('CX16', 'cmpxchg16b')
add('MOVBE', 'movbe movbew movbel movbeq')
add('AES', 'aesenc aesenclast aesdec aesdeclast aesimc aeskeygenassist')
add('PCLMUL', 'pclmulqdq pclmullqlqdq pclmulhqlqdq pclmullqhqdq pclmulhqhqdq')
add('RDRAND', 'rdrand rdseed')
add('SHA', 'sha1rnds4 sha1nexte sha1msg1 sha1msg2 sha256rnds2 sha256msg1 sha256msg2')
add('ADX', 'adcx adox')

FN = re.compile(r'^[0-9a-f]+ <(.+)>:$')
INS = re.compile(r'^\s*[0-9a-f]+:\s+(?:(?:lock|rep|repz|repnz|data16|addr32|notrack|bnd)\s+)*([a-z0-9]+)')

def elves(path):
    """(label, ELF bytes) for a file: itself, or each 64-bit ELF in a .bpk / .bpk.z"""
    data = open(path, 'rb').read()
    if path.endswith('.z'):
        data = zlib.decompress(data)
    if data[:4] != b'BPK1':
        return [(path, None)]
    (count,) = struct.unpack_from('<I', data, 4)
    out = []
    for i in range(count):
        raw, off, size = struct.unpack_from("<56sII", data, 8 + i * 64)
        blob = data[off:off + size]
        if blob[:4] == b'\x7fELF' and blob[4] == 2:
            out.append((path + ':' + raw.split(b'\0')[0].decode(errors='replace'), blob))
    return out

def scan(path, blob=None):
    tmp = None
    if blob is not None:
        tmp = tempfile.NamedTemporaryFile(suffix='.elf', delete=False)
        tmp.write(blob)
        tmp.close()
        path = tmp.name
    out = subprocess.run(['objdump', '-d', '--no-show-raw-insn', '-M', 'att', path],
                         capture_output=True, text=True, errors='replace').stdout
    if tmp:
        os.unlink(tmp.name)
    found = {}
    fn = '?'
    for line in out.splitlines():
        m = FN.match(line)
        if m:
            fn = m.group(1)
            continue
        m = INS.match(line)
        if not m:
            continue
        mn = m.group(1)
        feat = NEWER.get(mn)
        if not feat and mn.startswith('v') and len(mn) > 3:
            feat = 'AVX'      # VEX/EVEX-encoded (vmovdqa, vpxor, vzeroupper...): all AVX or later
            if mn in ('verr', 'verw', 'vmcall', 'vmlaunch', 'vmresume', 'vmxoff', 'vmxon', 'vmread', 'vmwrite', 'vmptrld', 'vmptrst', 'vmclear', 'vmrun', 'vmload', 'vmsave', 'vmmcall'):
                feat = None
        if feat:
            d = found.setdefault(fn, {})
            d[mn] = d.get(mn, 0) + 1
    return found

def main(argv):
    quiet = '-q' in argv
    files = [a for a in argv if a != '-q']
    total = 0
    for f, blob in [e for a in files for e in elves(a)]:
        found = scan(f, blob)
        n = sum(sum(d.values()) for d in found.values())
        total += n
        if quiet:
            feats = sorted({NEWER.get(m, 'AVX') for d in found.values() for m in d})
            print(f'{f}: {n} newer instructions in {len(found)} functions' + (f' ({", ".join(feats)})' if feats else ''))
        else:
            for fn, d in sorted(found.items()):
                print(f'{f}\t{fn}\t{sum(d.values())}\t' + ' '.join(f'{m}x{c}' for m, c in sorted(d.items())))
    return 0

if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))

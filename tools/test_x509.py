#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Who a server is (net/x509.c, crypto/pkverify.c), on this PC with the sanitizers: certificates
made by openssl, good ones and every kind of bad one (another name, out of date, signed by one that
may not, an authority's limits, damaged), signatures of every kind, a fuzz test, and net/tls.c with
openssl's server: has it the key its certificate is about?

usage: tools/test_x509.py [--seed N] [--rounds N] [--real HOST ...]   (--real: asks these servers, over the network)"""
import argparse, os, shlex, socket, subprocess, sys, time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

root = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
ap.add_argument('--seed', type=int, default=1)
ap.add_argument('--rounds', type=int, default=1500)
ap.add_argument('--real', nargs='*', default=[])
a = ap.parse_args()
out = root / 'build/test/x509'; out.mkdir(parents=True, exist_ok=True)
exe = out / 'x509'
BASE = ['crypto/pkverify.c', 'crypto/sha256.c', 'crypto/sha512.c', 'net/x509.c', 'net/roots.c']
FLAGS = ['-std=gnu11', '-O1', '-g', '-Wall', '-Wextra', '-D_ENDIAN_H', '-include', 'web/test/shim/types.h', '-Iweb/test/shim', '-Inet', '-Icrypto', '-Ikernel', '-Idrivers',
         '-fsanitize=address,undefined', '-fno-sanitize-recover=all', '-fno-omit-frame-pointer']
builds = [subprocess.Popen([*shlex.split(os.environ.get('CC', 'cc')), *FLAGS, *w, *BASE], cwd=root) for w in (
    ['tools/tests/x509.c', '-o', str(exe)],
    ['-D_GNU_SOURCE', '-DBANANA_USER_WORKER', '-DTLS_OWN_ROOTS="root.pem"', 'tools/tests/tls.c', 'crypto/aead.c', 'crypto/chacha20.c', 'crypto/x25519.c', 'crypto/p256.c', '-o', str(out / 'tls')])]
if any([b.wait() for b in builds]): sys.exit('not built')
good = bad = 0
now, DAY = int(time.time()) + 3600, 86400


def check(what, ok, more=''):
    global good, bad
    good += bool(ok); bad += not ok
    if not ok: print(f'FAIL {what}: {more}', flush=True)


def ssl(*w, **k): return subprocess.run(['openssl', *map(str, w)], cwd=out, check=True, capture_output=True, **k)
def run(*w): r = subprocess.run([str(exe), *map(str, w)], cwd=out, capture_output=True, text=True); return (r.stdout + r.stderr).strip()


pool, todo = ThreadPoolExecutor(4), []
KEYS = {'rsa2': ('RSA', 'rsa_keygen_bits:2048'), 'rsa3': ('RSA', 'rsa_keygen_bits:3072'), 'rsa4': ('RSA', 'rsa_keygen_bits:4096'), 'rsa1': ('RSA', 'rsa_keygen_bits:1024'),
        'p256': ('EC', 'ec_paramgen_curve:P-256'), 'p384': ('EC', 'ec_paramgen_curve:P-384'), 'p521': ('EC', 'ec_paramgen_curve:P-521'),
        'k1': ('EC', 'ec_paramgen_curve:secp256k1'), 'pb': ('EC', 'ec_paramgen_curve:P-256'), 'pc': ('EC', 'ec_paramgen_curve:P-384')}
list(pool.map(lambda k: ssl('genpkey', '-algorithm', KEYS[k][0], '-pkeyopt', KEYS[k][1], '-out', f'{k}.key'), KEYS))

CA = 'basicConstraints=critical,CA:true\nkeyUsage=critical,keyCertSign,cRLSign\n'
LEAF = 'basicConstraints=CA:false\nkeyUsage=critical,digitalSignature\nextendedKeyUsage=serverAuth\nsubjectAltName=DNS:www.example.test,DNS:*.wild.test,IP:10.0.2.2,IP:fec0::2\n'


def cert(name, key, by=None, bykey=None, ext=LEAF, md='sha256', days=3650, subject=None, more=()):
    """a certificate NAME.pem for KEY, signed by BY (itself without one)"""
    (out / f'{name}.ext').write_text('[e]\n' + ext)
    ssl('req', '-new', '-key', f'{key}.key', '-subj', f'/O=Test/CN={subject or name}', '-out', f'{name}.csr')
    who = ['-CA', f'{by}.pem', '-CAkey', f'{bykey}.key', '-set_serial', abs(hash(name)) % 10**9 + 1] if by else ['-signkey', f'{key}.key']
    ssl('x509', '-req', '-in', f'{name}.csr', *who, f'-{md}', '-days', days, '-extfile', f'{name}.ext', '-extensions', 'e', *more, '-out', f'{name}.pem')


def chain(*names): p = out / f'{len(todo)}.chain'; p.write_text(''.join((out / f'{n}.pem').read_text() for n in names)); return p.name


def says(what, want, *names, host='www.example.test', at=now, trust='root.pem'):
    todo.append((what, want, pool.submit(run, 'check', host, at, trust, chain(*names))))


check('the rules for names', run('names') == 'ok', run('names'))
PSS = ('-sigopt', 'rsa_padding_mode:pss', '-sigopt', 'rsa_pss_saltlen:digest')
cert('root', 'rsa4', ext=CA)
cert('other', 'p256', ext=CA)                                              # an authority nobody trusts
cert('mid', 'p384', 'root', 'rsa4', CA, 'sha384')
cert('mid0', 'pc', 'root', 'rsa4', CA.replace('CA:true', 'CA:true,pathlen:0'))
cert('leaf', 'rsa2', 'mid', 'p384', md='sha384')

# the ways that are good
says('a chain of two', 'ok', 'leaf', 'mid')
says('the root sent too, in any order', 'ok', 'leaf', 'root', 'other', 'mid')
says('a name with *', 'ok', 'leaf', 'mid', host='a.wild.test')
says('an IPv4 address', 'ok', 'leaf', 'mid', host='10.0.2.2')
says('an IPv6 address', 'ok', 'leaf', 'mid', host='fec0::2')
for key, md, pss in (('rsa2', 'sha256', 0), ('rsa3', 'sha384', 1), ('rsa4', 'sha512', 0), ('rsa2', 'sha256', 1), ('p256', 'sha256', 0), ('p256', 'sha384', 0), ('p384', 'sha256', 0), ('p384', 'sha512', 0), ('p521', 'sha512', 0), ('p521', 'sha256', 0)):
    n = f'ca-{key}-{md}-{pss}'
    cert(n, key, ext=CA, md=md)
    cert('x-' + n, 'pb', n, key, md=md, more=PSS if pss else ())
    says(f'signed with {n}', 'ok', 'x-' + n, trust=n + '.pem')
cert('self', 'pb')
says('the owner trusts one certificate', 'ok', 'self', trust='self.pem')
cert('below-self', 'p256', 'self', 'pb')
says('... which cannot vouch for another', 'may not sign', 'below-self', trust='self.pem')

# the ones that are not
says('another name', 'for another name', 'leaf', 'mid', host='www.example.org')
says('another address', 'for another name', 'leaf', 'mid', host='10.0.2.3')
says('an address is not a name', 'for another name', 'leaf', 'mid', host='10.0.2.2.')
says('out of date', 'out of date since', 'leaf', 'mid', at=now + 3651 * DAY)
says('not yet', 'not valid before', 'leaf', 'mid', at=now - 30 * DAY)
says('a clock that stopped', 'set its clock', 'leaf', 'mid', at=1_000_000)
says('no authority', 'not from an authority', 'leaf')
says('another authority', 'not from an authority', 'leaf', 'mid', trust='other.pem')
says('only Mozilla\'s', 'not from an authority', 'leaf', 'mid', trust='-')
says('signed by itself', 'signed its certificate itself', 'self')
cert('cn', 'pb', 'root', 'rsa4', LEAF.replace('subjectAltName=DNS:www.example.test,DNS:*.wild.test,IP:10.0.2.2,IP:fec0::2\n', ''), subject='www.example.test')
says('the name in the common name only', 'for another name', 'cn')
cert('client', 'pb', 'root', 'rsa4', LEAF.replace('serverAuth', 'clientAuth'))
says('a client\'s', 'not meant for a server', 'client')
cert('odd', 'pb', 'root', 'rsa4', LEAF + '1.2.3.4=critical,ASN1:NULL\n')
says('a critical extension nobody knows', 'of a kind', 'odd')
cert('odd2', 'pb', 'root', 'rsa4', LEAF + '1.2.3.4=ASN1:NULL\n')
says('one that is not critical', 'ok', 'odd2')
cert('by-leaf', 'pb', 'leaf', 'rsa2')
says('signed by a server\'s certificate', 'may not sign', 'by-leaf', 'leaf', 'mid')
cert('midx', 'p256', 'mid0', 'pc', CA)
cert('deep', 'pb', 'midx', 'p256')
says('further than an authority may reach', 'may not sign', 'deep', 'midx', 'mid0')
cert('near', 'pb', 'mid0', 'pc')
says('as far as it may', 'ok', 'near', 'mid0')
cert('mid-old', 'p256', 'root', 'rsa4', CA, days=1)
cert('late', 'pb', 'mid-old', 'p256')
says('its authority is out of date', 'authority above', 'late', 'mid-old', at=now + 3 * DAY)
cert('mid', 'p256', 'other', 'p256', CA)                                   # the same name, another key
(out / 'fake.pem').write_bytes((out / 'mid.pem').read_bytes())
cert('mid', 'p384', 'root', 'rsa4', CA, 'sha384')
says('an authority of the same name', '', 'leaf', 'fake')
says('... beside the true one', 'ok', 'leaf', 'fake', 'mid')
cert('limits', 'p256', 'root', 'rsa4', CA + 'nameConstraints=critical,permitted;DNS:example.test,permitted;IP:10.0.2.0/255.255.255.0,excluded;DNS:bad.example.test\n')
cert('in', 'pb', 'limits', 'p256', LEAF.replace('DNS:*.wild.test', 'DNS:*.wild.test,DNS:x.bad.example.test,DNS:notexample.test'))
says('within its authority\'s limits', 'ok', 'in', 'limits')
says('... an address', 'ok', 'in', 'limits', host='10.0.2.2')
for h in ('a.wild.test', 'x.bad.example.test', 'notexample.test'): says(f'outside them: {h}', 'may not speak', 'in', 'limits', host=h)
for key, md in (('p256', 'sha1'), ('rsa1', 'sha256')):
    cert(f'weakca-{key}', key, ext=CA)
    cert('weak', 'pb', f'weakca-{key}', key, md=md)
    says(f'signed with {key} {md}', 'no longer safe', 'weak', trust=f'weakca-{key}.pem')
cert('k1', 'k1', 'root', 'rsa4')
says('a key of a kind not known here', 'of a kind', 'k1')

# signatures on their own
(out / 'data').write_bytes(bytes(range(256)) * 9)
for key in ('rsa2', 'rsa3', 'rsa4', 'p256', 'p384', 'p521'):
    cert('k-' + key, key)
    for md in (256, 384, 512):
        for how in (('ec',) if key[0] == 'p' else ('rsa', 'pss')):
            ssl('dgst', f'-sha{md}', '-sign', f'{key}.key', *(PSS if how == 'pss' else ()), '-out', 'sig', 'data')
            r = run('sig', f'k-{key}.pem', how, md, 'data', 'sig')
            check(f'{key} {how} sha{md}', r == 'good 0', r)

# the whole handshake, with openssl's server
def proves(key, md, alg, how=()):
    (out / f'pv-{key}.in').write_bytes(b' ' * 64 + b'TLS 1.3, server CertificateVerify\0' + b'\7' * 32)
    ssl('dgst', f'-{md}', '-sign', f'{key}.key', *how, '-out', f'pv-{key}.sig', f'pv-{key}.in')
    for n in (key, 'pb' if key != 'pb' else 'pc'):
        if not (out / f'k-{n}.pem').exists(): cert(f'k-{n}', n)
        ssl('x509', '-in', f'k-{n}.pem', '-outform', 'DER', '-out', f'k-{n}.der')
    r = subprocess.run([str(out / 'tls'), 'proof', f'k-{key}.der', 'k-pb.der', alg, f'pv-{key}.sig'], cwd=out, capture_output=True, text=True)
    check(f'the proof of {key}', r.stdout.strip() == 'good 0', r.stdout + r.stderr[-800:])


for w in (('rsa2', 'sha256', '0804', PSS), ('rsa3', 'sha384', '0805', PSS), ('rsa4', 'sha512', '0806', PSS), ('p256', 'sha256', '0403'), ('p384', 'sha384', '0503'), ('p521', 'sha512', '0603')): proves(*w)


def shakes(what, want, name, key, *more, host='www.example.test', ciphers=0, insecure=0):
    """net/tls.c and a server with NAME's certificate"""
    s = socket.socket(); s.bind(('127.0.0.1', 0)); port = s.getsockname()[1]; s.close()
    srv = subprocess.Popen(['openssl', 's_server', '-accept', f'127.0.0.1:{port}', '-cert', f'{name}.pem', '-key', f'{key}.key', '-cert_chain', 'mid.pem', '-tls1_3', '-www', '-quiet', *more],
                           cwd=out, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        for _ in range(200):
            try: c = socket.create_connection(('127.0.0.1', port), 20); break
            except OSError: time.sleep(0.05)
        r = subprocess.run([str(out / 'tls'), 'get', host, str(port), str(ciphers), str(insecure)], cwd=out, stdin=c, capture_output=True, text=True, timeout=60)
        c.close()
    finally: srv.kill(); srv.wait()
    check(what, want in r.stdout, f'{r.stdout!r} {r.stderr[-800:]}')


for key in ('rsa2', 'rsa4', 'p256', 'p384', 'p521'):
    cert('s-' + key, key, 'mid', 'p384', md='sha384')
    shakes(f'a server with {key}', 'ok TLS_', 's-' + key, key)
shakes('one that wants P-256 and AES', 'ok TLS_AES', 's-p256', 'p256', '-groups', 'P-256', ciphers=1)
shakes('one that asks for our certificate', 'ok TLS_', 's-p256', 'p256', '-verify', '1')
shakes('another name', 'for another name', 's-p256', 'p256', host='www.example.org')
shakes('... which is fine when asked to', 'ok TLS_', 's-p256', 'p256', host='www.example.org', insecure=1)
shakes('its own signature', 'signed its certificate itself', 'self', 'pb')

jobs = [subprocess.Popen([str(exe), 'fuzz', str(s), str(a.rounds), 'root.pem', chain('leaf', 'mid')], cwd=out, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True) for s in (a.seed, a.seed + 1)]
for what, want, f in todo:
    r = f.result()
    check(what, r == 'ok' if want == 'ok' else want in r and r != 'ok', f'{r!r}, not {want!r}')
for j in jobs: o = j.communicate()[0]; check('damaged certificates', j.returncode == 0, o[-1500:]); print(o.strip().splitlines()[-1] if o.strip() else '')
for h in a.real:
    r = subprocess.run(['openssl', 's_client', '-connect', h + ':443', '-servername', h, '-showcerts'], input='', capture_output=True, text=True).stdout
    (out / 'real.pem').write_text(r)
    print(f'{h}: {run("check", h, now, "-", "real.pem")}')
print(f'x509: {good} checks passed, {bad} failed')
sys.exit(bad != 0)

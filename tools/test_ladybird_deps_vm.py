#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""test_ladybird_deps_vm.py - the libraries ports/ladybird/build-deps.sh
built work in Banana OS: a program draws with that Skia (anti-aliased circle,
a stroked cubic, alpha blending) on a 64x64 raster surface and prints a
checksum of the pixels; it must match the same program on the build machine.

    tools/test_ladybird_deps_vm.py --iso Banana_OS.iso

--native PREFIX: a Skia for the build machine (vcpkg's installed/<triplet>)
to build the program against and compare with; without it, the checksum
recorded below (the same Skia, built natively, x86_64) is the expected one.
"""
import argparse, functools, http.server, os, re, shutil, socketserver, subprocess, sys, threading
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
HERE = ROOT / 'ports/ladybird'
SRC = HERE / 'tests/skiatest'
EXPECTED = 'skia ok sum 2447064 fnv 2e94817d7baad097 center ff5f00a0 edge ffff0f0f'


def cmake():
    tool = shutil.which('cmake')
    if not tool:
        sys.exit('install cmake')
    return tool


def build(out, extra):
    if out.exists():
        shutil.rmtree(out)
    subprocess.run([cmake(), '-S', str(SRC), '-B', str(out), '-G', 'Ninja', '-DCMAKE_BUILD_TYPE=Release'] + extra,
                   check=True, stdout=subprocess.DEVNULL)
    subprocess.run([cmake(), '--build', str(out)], check=True, stdout=subprocess.DEVNULL)
    return out / 'skiatest'


class Quiet(http.server.SimpleHTTPRequestHandler):
    def log_message(self, *a):
        pass


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--iso', default=str(ROOT / 'Banana_OS.iso'))
    ap.add_argument('--deps', default=os.environ.get('LADYBIRD_DEPS', str(HERE / 'build/installed')))
    ap.add_argument('--vcpkg', default=os.environ.get('VCPKG_ROOT', str(HERE / 'build/vcpkg')))
    ap.add_argument('--native', help="a native Skia's prefix to compare with")
    ap.add_argument('--out', default=str(ROOT / 'build/logs/ladybird-deps'))
    a = ap.parse_args()
    out = Path(a.out)
    out.mkdir(parents=True, exist_ok=True)

    target = build(out / 'banana', [
        '-DCMAKE_TOOLCHAIN_FILE=' + str(Path(a.vcpkg) / 'scripts/buildsystems/vcpkg.cmake'),
        '-DVCPKG_CHAINLOAD_TOOLCHAIN_FILE=' + str(ROOT / 'ports/mlibc/tools/mlibc-toolchain.cmake'),
        '-DVCPKG_TARGET_TRIPLET=x64-banana', '-DVCPKG_INSTALLED_DIR=' + a.deps,
        '-DVCPKG_MANIFEST_MODE=OFF', '-DPKG_CONFIG_EXECUTABLE=' + (shutil.which('pkg-config') or 'pkg-config')])
    expected = EXPECTED
    if a.native:
        native = build(out / 'native', ['-DCMAKE_PREFIX_PATH=' + a.native])
        env = dict(os.environ, LD_LIBRARY_PATH=str(Path(a.native) / 'lib'))
        expected = subprocess.run([str(native)], env=env, capture_output=True, text=True, check=True).stdout.strip()
    print('expected:', expected)

    serve = out / 'serve'
    serve.mkdir(exist_ok=True)
    shutil.copy(target, serve / 'skiatest')
    httpd = socketserver.TCPServer(('127.0.0.1', 0), functools.partial(Quiet, directory=str(serve)))
    port = httpd.server_address[1]
    threading.Thread(target=httpd.serve_forever, daemon=True).start()
    log = out / 'serial.log'
    try:
        subprocess.run([sys.executable, str(ROOT / 'tools/serialtest.py'), '--log', str(log),
                        '--boot-timeout', '900', '--timeout', '180',
                        '--cmd', 'curl -o /tmp/skiatest http://10.0.2.2:%d/skiatest' % port,
                        '--cmd', 'chmod +x /tmp/skiatest; /tmp/skiatest; echo skiatest-rc=$?',
                        '--', '-accel', 'tcg,thread=multi', '-smp', '2', '-m', '1G',
                        '-nic', 'user,model=e1000', '-cdrom', a.iso, '-boot', 'd'],
                       cwd=ROOT, stdout=subprocess.DEVNULL)
    finally:
        httpd.shutdown()
    text = re.sub(r'\x1b\[[0-9;?]*[A-Za-z]', '', log.read_text(errors='replace')).replace('\r', '')
    got = next((l.strip() for l in text.splitlines() if l.startswith('skia ')), '(no output)')
    rc = re.search(r'^skiatest-rc=(\d+)', text, re.M)
    print('banana:  ', got)
    ok = got == expected and rc and rc.group(1) == '0'
    print('PASS' if ok else 'FAIL', 'Skia draws the same pixels in Banana OS')
    sys.exit(0 if ok else 1)


main()

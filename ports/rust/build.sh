#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Rust 1.101 for Banana OS: rustc, cargo, rustdoc, rustfmt and clippy, which
# run on it and make programs for it, and the standard library.
#     ports/rust/build.sh <output.bpk>
# rust.patch: Banana OS is a target of rustc's own (x86_64-banana-linux-musl).
# Built on another machine: a rustc for that machine first, which then makes
# Banana OS's, with ports/gcc's cross compiler for LLVM and the C code. That
# takes hours and 30 GB. RUST_CCACHE=true keeps LLVM's objects in ccache.
set -e
[ -n "$1" ] || { echo "usage: $0 <output.bpk>"; exit 1; }
OUT=$(realpath -m "$1")
P=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$P/../.." && pwd)
VER=1.101.0
SHA=cbf1722005834f9a35d2154c8030a20a948da03c5299d6aa33dbca82ea43a04a
T=x86_64-banana-linux-musl
X=$ROOT/ports/gcc/build/cross/bin/x86_64-pc-banana
B=$P/build
S=$B/rustc-$VER-src
mkdir -p "$P/src" "$B"

[ -f "$P/src/rustc-$VER-src.tar.xz" ] || curl -fL --retry 5 --retry-all-errors -sS -o "$P/src/rustc-$VER-src.tar.xz" \
    "https://static.rust-lang.org/dist/rustc-$VER-src.tar.xz"
echo "$SHA  $P/src/rustc-$VER-src.tar.xz" | sha256sum -c --quiet
"$ROOT/ports/gcc/cross.sh"
"$ROOT/ports/openssl/build.sh" "$B/openssl.bpk" > "$B/openssl.log" 2>&1 || { tail -30 "$B/openssl.log"; exit 1; }

want=$(cat "$P/rust.patch" | sha256sum | cut -d' ' -f1)
if [ "$(cat "$S/.patched" 2>/dev/null)" != "$want" ]; then
    rm -rf "$S"

    tar xJf "$P/src/rustc-$VER-src.tar.xz" -C "$B"
    patch -s -p1 -d "$S" < "$P/rust.patch"
    echo "$want" > "$S/.patched"
fi
# what programs are linked with: as gcc's own, without its libgcc_s
cat > "$S/bootstrap.toml" <<E2
change-id = "ignore"
profile = "dist"
[llvm]
download-ci-llvm = false
link-shared = false
static-libstdcpp = false
targets = "X86"
experimental-targets = ""
ninja = true
[build]
build = "x86_64-unknown-linux-gnu"
host = ["$T"]
target = ["$T"]
extended = true
tools = ["cargo", "rustfmt", "clippy", "rustdoc"]
docs = false
compiler-docs = false
submodules = false
vendor = true
locked-deps = true
cargo-native-static = false
optimized-compiler-builtins = false
profiler = false
ccache = ${RUST_CCACHE:-false}
description = "Banana OS"
sanitizers = false
print-step-timings = true
[install]
prefix = "/usr/lib/rust"
sysconfdir = "etc"
[rust]
channel = "stable"
codegen-backends = ["llvm"]
debuginfo-level = 0
debuginfo-level-std = 0
strip = true
lld = false
bootstrap-override-lld = false
llvm-tools = false
llvm-bitcode-linker = false
jemalloc = false
rpath = true
deny-warnings = false
remap-debuginfo = true
[target.x86_64-unknown-linux-gnu]
cc = "gcc"
cxx = "g++"
[target.$T]
cc = "$X-gcc"
cxx = "$X-g++"
ar = "$X-ar"
ranlib = "$X-ranlib"
linker = "$X-gcc"
crt-static = false
[dist]
compression-formats = ["gz"]
E2
cd "$S"
export X86_64_BANANA_LINUX_MUSL_OPENSSL_DIR=$ROOT/ports/openssl/build/x86_64/inst
export X86_64_BANANA_LINUX_MUSL_OPENSSL_NO_VENDOR=1
export PKG_CONFIG_ALLOW_CROSS=0
# (LLVM and the crates' C code see a Linux with mlibc, as the crates do; the cross compiler does not say so itself)
export CFLAGS_x86_64_banana_linux_musl="-D__linux__=1 -D__linux=1" CXXFLAGS_x86_64_banana_linux_musl="-D__linux__=1 -D__linux=1"
rm -rf "$B/inst"
DESTDIR="$B/inst" python3 x.py install --stage 2 rustc library/std cargo rustfmt clippy

# what goes in /usr/lib/rust; the programs of /bin are scripts that start
# them there (each finds its libraries beside it), but cargo: the app itself
rm -rf "$B/pkg"
mkdir -p "$B/pkg"
cd "$B/pkg"
cp -r "$B/inst/usr/lib/rust" tree
rm -rf tree/share/doc tree/share/man tree/share/zsh tree/etc/bash_completion.d tree/src tree/lib/rustlib/uninstall.sh tree/lib/rustlib/install.log \
    tree/lib/rustlib/components tree/lib/rustlib/rust-installer-version tree/lib/rustlib/manifest-* tree/bin/rust-gdb* tree/bin/rust-lldb tree/lib/rustlib/etc
find tree -type d -empty -delete
mv tree/bin/cargo cargo
# whose the parts are: each licence text of the crates' and LLVM's once, with the names it goes with
python3 - "$S" tree/THIRD-PARTY.txt <<'PY'
import sys
from pathlib import Path
S = Path(sys.argv[1])
texts = {}
def take(name, d):
    for f in sorted(d.iterdir()):
        if f.is_file() and f.name.upper().startswith(('LICENSE', 'LICENCE', 'COPYING', 'COPYRIGHT', 'NOTICE', 'UNLICENSE')) and f.suffix not in ('.rs', '.py'):
            texts.setdefault(f.read_text(errors='replace').strip(), []).append(name)
for d in sorted((S / 'vendor').iterdir()): take(d.name, d)
take('LLVM', S / 'src/llvm-project/llvm')
if len(texts) < 100 or 'LLVM' not in sum(texts.values(), []): sys.exit(f'rust: only {len(texts)} licences found')
with open(sys.argv[2], 'w') as f:
    f.write('Rust, its tools and its library are made with these; each text is the licence of what is named above it.\n')
    for t, names in sorted(texts.items(), key=lambda x: x[1][0]): f.write('\n' + '=' * 78 + '\n' + ', '.join(dict.fromkeys(names)) + '\n' + '=' * 78 + '\n' + t + '\n')
PY
# every function the programs want is in the system's C library, or beside them
python3 - "$ROOT/ports/mlibc/build" tree cargo <<'PY'
import subprocess, sys
from pathlib import Path
def names(f, *a): return {l.split()[-1].split('@')[0] for l in subprocess.run(['nm', '-D', *a, str(f)], capture_output=True, text=True).stdout.splitlines() if l.strip()}
B = Path(sys.argv[1])
progs = [Path(sys.argv[3])] + [f for f in Path(sys.argv[2]).rglob('*') if f.is_file() and f.open('rb').read(4) == b'\x7fELF' and f.suffix != '.o']
have = set()
for f in [*B.rglob('libc.so'), *progs, *Path(B).parents[1].glob('openssl/build/x86_64/inst/**/lib*.so*')]: have |= names(f, '--defined-only')
bad = 0
for f in progs:
    miss = {l.split()[-1] for l in subprocess.run(['nm', '-D', '--undefined-only', str(f)], capture_output=True, text=True).stdout.splitlines() if ' U ' in l}
    miss = {m.split('@')[0] for m in miss} - have
    if miss: print(f'{f.name}: nothing has {" ".join(sorted(miss)[:20])}'); bad = 1
sys.exit(bad)
PY
python3 - <<'PY'
import os, zipfile
z = zipfile.ZipFile("rust-files.zip", "w", zipfile.ZIP_DEFLATED)
for root, dirs, files in os.walk("tree"):
    dirs.sort()
    for f in sorted(files):
        p = os.path.join(root, f)
        z.write(p, os.path.relpath(p, "tree"))
z.close()
PY
bins=cargo
files=()
for f in tree/bin/*; do
    n=$(basename "$f")
    printf '#!/bin/sh\nexec /usr/lib/rust/bin/%s "$@"\n' "$n" > "$n.sh"
    bins="$bins,$n"
    files+=("$n=$n.sh")
done
cat > manifest <<E2
name=rust
title=Rust
version=$VER
type=console
description=The Rust language: cargo, rustc, rustfmt, clippy, rustdoc (gcc links its programs)
author=The Rust Project
category=Developer Tools
depends=gcc
bin=$bins
unpack=rust-files.zip:/usr/lib/rust
E2
python3 "$ROOT/sdk/tools/bpkg" pack -o "$OUT" manifest app-x86_64=cargo "${files[@]}" rust-files.zip \
    LICENSE-APACHE="$S/LICENSE-APACHE" LICENSE-MIT="$S/LICENSE-MIT" > /dev/null
python3 "$ROOT/sdk/tools/bpkg" check "$OUT"

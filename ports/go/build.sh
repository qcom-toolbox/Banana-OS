#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Go 1.27 for Banana OS: the go command and gofmt, its compiler, assembler and
# linker, and the standard library (its sources: go compiles them as needed).
#     ports/go/build.sh <output.bpk>
# go.patch: Banana OS is a system of Go's own, GOOS=banana - Linux to packages
# (their _linux.go files and `linux` build tag), without Linux's kernel: what
# the runtime and syscall ask of it goes to mlibc (__linux_syscall,
# ports/mlibc/extra/linuxcall.c). From another machine:
#     GOOS=banana GOARCH=amd64 ports/go/build/go/bin/go build
set -e
[ -n "$1" ] || { echo "usage: $0 <output.bpk>"; exit 1; }
OUT=$(realpath -m "$1")
P=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$P/../.." && pwd)
VER=1.27.5
SHA=174b28eaedab04ef98bf14ee72d24122d14f66fcde618c76028b61d9f88fff91
B=$P/build
A=$P/src/go$VER.linux-amd64.tar.gz         # (Go's own build for Linux: what compiles this one - and all of its sources)
mkdir -p "$P/src" "$B"
[ -f "$A" ] || { curl -fL --retry 5 --retry-all-errors -sS -o "$A.part" "https://go.dev/dl/go$VER.linux-amd64.tar.gz" && mv "$A.part" "$A"; }
echo "$SHA  $A" | sha256sum -c --quiet

want=$( (echo "1 $SHA"; cat "$P/go.patch") | sha256sum | cut -d' ' -f1)
if [ "$(cat "$B/.made" 2>/dev/null)" != "$want" ]; then
    rm -rf "$B/host" "$B/go" "$B/.made"
    mkdir "$B/host" "$B/go"
    tar xzf "$A" -C "$B/host" --strip-components=1
    tar xzf "$A" -C "$B/go" --strip-components=1 --exclude=go/pkg --exclude=go/bin
    patch -s -p1 -d "$B/go" < "$P/go.patch"
    cd "$B/go/src"
    echo "go: compiling (its compiler with itself, then all of it for Banana OS)"
    env -u GOROOT -u GOFLAGS GOROOT_BOOTSTRAP="$B/host" GOTOOLCHAIN=local GOOS=banana GOARCH=amd64 CGO_ENABLED=0 \
        bash ./make.bash > "$B/make.log" 2>&1 || { tail -40 "$B/make.log"; exit 1; }
    rm -rf "$B/host"
    echo "$want" > "$B/.made"
fi

# what goes in /usr/lib/go: no tests, nor the compiler's own sources
cd "$B"
rm -rf tree go-files.zip
mkdir -p tree/bin tree/pkg
cp go/bin/banana_amd64/go tree/bin/
cp -r go/pkg/tool go/pkg/include tree/pkg/
rm -rf tree/pkg/tool/linux_amd64
cp -r go/src go/lib tree/
cp go/VERSION go/LICENSE go/PATENTS go/go.env tree/
rm -rf tree/src/cmd/dist/dist tree/src/cmd/compile/internal/test
find tree/src \( -name '*_test.go' -o -name '*.bat' -o -name '*.rc' \) -type f -delete
find tree/src -name testdata -type d -prune -exec rm -rf {} +
python3 - <<'PY'
import os, zipfile
z = zipfile.ZipFile("go-files.zip", "w", zipfile.ZIP_DEFLATED)
for root, dirs, files in os.walk("tree"):
    dirs.sort()
    for f in sorted(files):
        p = os.path.join(root, f)
        z.write(p, os.path.relpath(p, "tree"))
z.close()
PY
printf '#!/bin/sh\nexec /usr/lib/go/bin/go "$@"\n' > go.sh
cat > manifest <<E2
name=go
title=Go
version=$VER
type=console
description=The Go language: go build, go run, gofmt (/bin/go)
author=The Go Authors
category=Developer Tools
bin=go,gofmt
unpack=go-files.zip:/usr/lib/go
E2
python3 "$ROOT/sdk/tools/bpkg" pack -o "$OUT" manifest app-x86_64=go/bin/banana_amd64/gofmt go=go.sh go-files.zip \
    LICENSE=go/LICENSE PATENTS=go/PATENTS > /dev/null
python3 "$ROOT/sdk/tools/bpkg" check "$OUT"

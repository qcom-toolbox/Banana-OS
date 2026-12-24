#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause
# stage.sh OUT - the image's Ladybird folder (Makefile: LADYBIRD_DIR=OUT), from
# what build-ladybird.sh built: bin/ (the browser and its processes, stripped)
# and share/ (Lagom: the fonts, themes and pages Ladybird uses; licenses/:
# Ladybird's and those of the libraries build-deps.sh built into it).
# The image carries it as an app, /system/apps/ladybird (tools/mkiso.sh).
#
# Environment: OUT_BUILD (build-ladybird.sh's OUT; default build/ladybird),
# LADYBIRD_DEPS (as for build-deps.sh), STRIP (default strip), CA_BUNDLE (the
# certificates https trusts; default the build machine's ca-certificates).
set -eu
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$HERE/../.." && pwd)
OUT=${1:?usage: stage.sh OUT}
B=${OUT_BUILD:-$HERE/build/ladybird}
DEPS=${LADYBIRD_DEPS:-$HERE/build/installed}
LB=${LADYBIRD_SOURCE:-$ROOT/ports/libjs/src/ladybird-480fdb1da07946a6230a089aed32876638e657b0}
STRIP=${STRIP:-strip}
CA_BUNDLE=${CA_BUNDLE:-/etc/ssl/certs/ca-certificates.crt}
CA_COPYRIGHT=${CA_COPYRIGHT:-/usr/share/doc/ca-certificates/copyright}
[ -s "$CA_BUNDLE" ] || { echo "ladybird stage: no certificate bundle at $CA_BUNDLE (CA_BUNDLE=..., or install ca-certificates)" >&2; exit 1; }
# (-audio, -media, -video: sound and video, <audio> and <video>)
PROGRAMS="ladybird ladybird-render ladybird-net ladybird-image ladybird-gpu ladybird-hub ladybird-probe ladybird-audio ladybird-media ladybird-video"
for p in $PROGRAMS; do
    [ -f "$B/bin/$p" ] || { echo "ladybird stage: no $B/bin/$p (build-ladybird.sh)" >&2; exit 1; }
    # (ten programs, one C library: the system's /lib/libc.so)
    LC_ALL=C grep -aq /lib/ld-banana.so "$B/bin/$p" || { echo "ladybird stage: $B/bin/$p is not linked with libc.so (build-ladybird.sh)" >&2; exit 1; }
done
rm -rf "$OUT"
mkdir -p "$OUT/bin" "$OUT/share/licenses"
for p in $PROGRAMS; do
    "$STRIP" -o "$OUT/bin/$p" "$B/bin/$p"
    chmod 755 "$OUT/bin/$p"
done
cp -r "$B/share/Lagom" "$OUT/share/"
# the certificates https trusts (Mozilla's, as the build machine has them):
# Banana OS keeps no store of its own; ladybird-net reads this one
mkdir -p "$OUT/share/certs"
cp "$CA_BUNDLE" "$OUT/share/certs/cacert.pem"
[ -f "$CA_COPYRIGHT" ] && cp "$CA_COPYRIGHT" "$OUT/share/licenses/ca-certificates"
cp "$LB/LICENSE" "$OUT/share/licenses/ladybird"
[ -d "$DEPS/x64-banana/share" ] || { echo "ladybird stage: no licences of the libraries in $DEPS (LADYBIRD_DEPS)" >&2; exit 1; }
for c in "$DEPS"/x64-banana/share/*/copyright; do
    [ -f "$c" ] || continue
    cp "$c" "$OUT/share/licenses/$(basename "$(dirname "$c")")"
done
chmod -R a+rX,go-w "$OUT"
echo "ladybird stage: $OUT ($(du -sm "$OUT" | cut -f1) MB, $(find "$OUT" -type f | wc -l) files)"

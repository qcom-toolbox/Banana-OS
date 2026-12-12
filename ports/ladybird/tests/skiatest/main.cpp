// SPDX-License-Identifier: BSD-2-Clause
// Draws with Skia on a raster surface and prints a checksum of the pixels
// (tools/test_ladybird_deps_vm.py runs it in Banana OS and on the build machine).
#include <core/SkCanvas.h>
#include <core/SkPaint.h>
#include <core/SkPath.h>
#include <core/SkPathBuilder.h>
#include <core/SkSurface.h>
#include <core/SkPixmap.h>
#include <cstdio>
#include <cstdint>
int main() {
    auto info = SkImageInfo::MakeN32Premul(64, 64);
    auto surface = SkSurfaces::Raster(info);
    if (!surface) { puts("skia: no surface"); return 1; }
    SkCanvas* c = surface->getCanvas();
    c->clear(SK_ColorWHITE);
    SkPaint p; p.setAntiAlias(true); p.setColor(SK_ColorRED);
    c->drawCircle(32, 32, 20, p);
    p.setColor(SkColorSetARGB(160, 0, 0, 255)); p.setStyle(SkPaint::kStroke_Style); p.setStrokeWidth(3);
    SkPathBuilder b; b.moveTo(4, 60); b.cubicTo(20, 0, 44, 64, 60, 4);
    c->drawPath(b.detach(), p);
    SkPixmap pm;
    if (!surface->peekPixels(&pm)) { puts("skia: no pixels"); return 1; }
    uint64_t sum = 0, h = 1469598103934665603ull;
    for (int y = 0; y < 64; y++) for (int x = 0; x < 64; x++) { uint32_t v = *pm.addr32(x, y); sum += (v & 0xff) + ((v >> 8) & 0xff) + ((v >> 16) & 0xff); h = (h ^ v) * 1099511628211ull; }
    printf("skia ok sum %llu fnv %016llx center %08x edge %08x\n", (unsigned long long)sum, (unsigned long long)h, *pm.addr32(32, 32), *pm.addr32(12, 32));
    return 0;
}

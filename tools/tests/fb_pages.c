/* SPDX-License-Identifier: GPL-3.0-or-later */
/* kernel/fb.c with a card of two video pages (as gpu/gpu_bga.c): whatever is
 * shown whole or in part, the page on the screen is the picture. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "fb.h"
#include "gpu.h"
#include "gpu_surface.h"

enum { W = 200, H = 120 };
static uint32_t vram[2 * W * H], bb[W * H];
static int front, flips, pages = 2, active;

void* kmalloc(size_t n) { return malloc(n); }
void kfree(void* p) { free(p); }
void memset32(uint32_t* d, uint32_t v, size_t n) { while (n--) *d++ = v; }
uint64_t timer_counter(void) { return 0; }
uint64_t timer_counter_near(void) { return 0; }
void gpu_note_present(uint64_t bytes, uint64_t ns) { (void)bytes; (void)ns; }
void gpu_note_damage(uint64_t a, uint64_t b) { (void)a; (void)b; }
void gpu_wait_vblank(void) {}
void gpu_dirty_raw(void) {}
void gpu_flush(int x, int y, int w, int h) { (void)x; (void)y; (void)w; (void)h; }
int gpu_present_begin(gpu_surface_t* t) {
    if (pages < 2) return 0;
    *t = (gpu_surface_t){ vram + (size_t)(1 - front) * W * H, W, H, W };
    int fresh = !active;
    active = 1;
    return fresh ? 2 : 1;
}
void gpu_present_end(gpu_surface_t s, const gpu_rect_t* r, int n) {
    front = 1 - front;
    fb_scanout_addr((uintptr_t)(vram + (size_t)front * W * H));
    flips++;
    gpu_surface_t back = { vram + (size_t)(1 - front) * W * H, W, H, W };
    for (int i = 0; i < n; i++) gpu_surface_copy(back, s, r[i]);
}

static gpu_rect_t scribble(void) {
    gpu_rect_t r = { rand() % W, rand() % H, 1 + rand() % 90, 1 + rand() % 60 };
    gpu_rect_clip(&r, W, H);
    uint32_t c = (uint32_t)rand() & 0xFFFFFF;
    for (int y = r.y; y < r.y + r.h; y++) for (int x = r.x; x < r.x + r.w; x++) bb[y * W + x] = c + (uint32_t)x;
    return r;
}
static int run(int seed) {
    srand((unsigned)seed);
    memset(vram, 0, sizeof(vram)); memset(bb, 0, sizeof(bb));
    front = active = 0;
    fb_set_framebuffer((uintptr_t)vram, W, H, W * 4);
    fb_set_backbuffer(bb, W, H);
    for (int i = 0; i < 400; i++) {
        gpu_rect_t r = scribble();
        int what = rand() % 20;
        if (what == 0) fb_present();
        else if (what == 1) { fb_invalidate_damage(); fb_present_damage(); }
        else if (what < 9) fb_present_damage();
        else fb_present_part(r.x, r.y, r.w, r.h);
        if (memcmp(vram + (size_t)front * W * H, bb, sizeof(bb))) {
            printf("FAIL %d page(s), seed %d, step %d (%s): the screen is not the picture\n", pages, seed, i, what < 9 ? "whole" : "part");
            return 1;
        }
    }
    return 0;
}
int main(void) {
    int bad = 0;
    for (int s = 1; s <= 200 && !bad; s++) bad = run(s);
    int two = flips;
    pages = 1;
    for (int s = 1; s <= 200 && !bad; s++) bad = run(s);
    if (!bad && (!two || flips != two)) { puts("FAIL: no page was turned, or one where there is one only"); bad = 1; }
    if (!bad) printf("ok: 160000 frames, %d page turns\n", two);
    return bad;
}

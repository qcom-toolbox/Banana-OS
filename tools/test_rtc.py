#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The system's time (drivers/rtc.c, with kernel/tz.c), on this machine with a clock chip and a timer that are
variables: as fine as the timer, never back while nobody sets it - the timer faster or slower than the chip, the chip set
a little or much by somebody else, summer time beginning and ending with a chip that keeps the local time."""
import re, subprocess, sys, tempfile
from pathlib import Path

R = Path(__file__).resolve().parent.parent
STUBS = {
    'types.h': '#include <stdint.h>\n#include <stddef.h>\n',
    'timer.h': '#include "types.h"\nuint64_t timer_counter(void);\nuint64_t timer_counter_near(void);\nstatic inline uint32_t timer_ms(void) { return (uint32_t)(timer_counter() / 1000000u); }\n',
    'kstring.h': '#include <string.h>\n#include <strings.h>\n#include <stdio.h>\n#define ksnprintf snprintf\n',
    'settings.h': 'int settings_get(const char*, char*, int); int settings_set(const char*, const char*);\n',
    'fs.h': '#include "types.h"\nint fs_find_file(const char*); int fs_read(int, uint32_t, void*, uint32_t); int fs_write_path(const char*, const void*, uint32_t);\n',
}
MAIN = r'''
#include "rtc.h"
#include "tz.h"
#include "timer.h"
#include <stdio.h>
#include <stdlib.h>
int settings_get(const char* a, char* b, int c) { (void)a; (void)b; (void)c; return 0; }
int settings_set(const char* a, const char* b) { (void)a; (void)b; return 0; }
int fs_find_file(const char* p) { (void)p; return -1; }
int fs_read(int f, uint32_t o, void* b, uint32_t n) { (void)f; (void)o; (void)b; (void)n; return -1; }
int fs_write_path(const char* p, const void* b, uint32_t n) { (void)p; (void)b; (void)n; return 0; }

#define S 1000000000ll
static uint64_t up;                 /* the timer */
static int64_t chip;                /* the chip's time: raw, in ns */
static int ppm;                     /* how much faster the timer runs */
static int reg, set, looks;
static uint8_t held[16];
uint64_t timer_counter(void) { up += 40; return up; }       /* (a reading takes a moment) */
uint64_t timer_counter_near(void) { return up - (up % 1000000u) / 256u; }     /* (a little behind, no reading) */
static void pass(int64_t ns) { up += ns; chip += ns - ns / 1000000 * ppm; }
static uint8_t bcd(int v) { return (uint8_t)(v / 10 << 4 | v % 10); }
static int bin(int v) { return (v >> 4) * 10 + (v & 15); }
uint8_t chip_in(uint16_t p) {
    (void)p;
    rtc_datetime_t d;
    rtc_split_time((uint32_t)(chip / S), &d);
    switch (reg) {
    case 0x00: looks++; return bcd(d.second);
    case 0x02: return bcd(d.minute);
    case 0x04: return bcd(d.hour);
    case 0x07: return bcd(d.day);
    case 0x08: return bcd(d.month);
    case 0x09: return bcd(d.year % 100);
    case 0x0B: return (uint8_t)(0x02 | set);
    }
    return 0;
}
void chip_out(uint16_t p, uint8_t v) {
    if (p == 0x70) { reg = v; return; }
    if (reg != 0x0B) { held[reg] = v; return; }
    if (set && !(v & 0x80))         /* (where it is in its second stays: the divider is not reset) */
        chip = rtc_make_time(2000 + bin(held[9]), bin(held[8]), bin(held[7]), bin(held[4]), bin(held[2]), bin(held[0])) * S + chip % S;
    set = v & 0x80;
}

static int bad, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { bad++; printf("  FAIL  line %d: %s - ", __LINE__, #c); printf(__VA_ARGS__); puts(""); } } while (0)
static double sec(int64_t ns) { return (double)ns / 1e9; }

/* for so long, read every step: the largest step back, and what it is off from truth (both in ns) */
static int64_t truth;               /* UTC, as a good clock has it */
static int nears;
static void run(int64_t for_ns, int64_t step, int64_t* back, int64_t* off) {
    int64_t last = (int64_t)rtc_now_utc_ns();
    *back = *off = 0;
    for (int64_t t = 0; t < for_ns; t += step) {
        pass(step);
        truth += step - step / 1000000 * ppm;
        int64_t near = (int64_t)rtc_now_utc_ns_near(), n = (int64_t)rtc_now_utc_ns(), o = n - truth;
        if (near > n || n - near > 5000) nears++;        /* (a file date: a little behind, never ahead) */
        if (last - n > *back) *back = last - n;
        if (llabs(o) > llabs(*off)) *off = o;
        last = n;
    }
}

int main(void) {
    int64_t back, off;
    uint32_t start = rtc_make_time(2026, 5, 1, 12, 0, 0);
    tz_use(tz_find("Europe/Paris"));
    chip = tz_to_local(start) * S + 300000000;
    truth = start * S + 300000000;
    CHECK(rtc_now_utc() == start && rtc_now() == start + 7200, "%u", rtc_now_utc());
    uint64_t a = rtc_now_utc_ns(), b = rtc_now_utc_ns();
    CHECK(b > a && b - a < 1000, "%llu", (unsigned long long)(b - a));

    /* a timer 100 ppm fast, then slow: three days each */
    for (ppm = 100; ppm >= -100; ppm -= 200) {
        looks = 0;
        run(3 * 86400 * S, 7 * S + 123456789, &back, &off);
        CHECK(back == 0 && llabs(off) < 3 * S, "%d ppm: back %.3f s, off %.3f s", ppm, sec(back), sec(off));
        CHECK(looks > 800 && looks < 1000, "the chip read %d times", looks);
    }
    CHECK(nears == 0, "%d dates ahead of the clock or far behind it", nears);
    ppm = 0;

    /* set: to the nanosecond; the chip has its second */
    CHECK(rtc_set_utc_ns(1900000000123456789ull) == 0, "refused");
    a = rtc_now_utc_ns();
    CHECK(a >= 1900000000123456789ull && a < 1900000000123457789ull, "%llu", (unsigned long long)a);
    CHECK(chip / S == tz_to_local(1900000000u), "%lld", (long long)(chip / S));
    CHECK(rtc_set_utc_ns(5 * S) == -1 && rtc_set_utc_ns(4200000000ull * S) == -1 && rtc_now_utc_ns() - a < 1000, "a time the chip cannot hold");
    truth = (int64_t)rtc_now_utc_ns();
    run(86400 * S, 11 * S, &back, &off);
    CHECK(back == 0 && llabs(off) < 100000000, "after it was set: back %.3f s, off %.3f s", sec(back), sec(off));

    /* the zone, and what the chip keeps, changed: the same instant */
    a = rtc_now_utc_ns();
    tz_set(tz_find("Asia/Tokyo"));
    CHECK(rtc_now_utc_ns() - a < 1000 && chip / S == tz_to_local((uint32_t)(a / S)) && rtc_now() == a / S + 32400, "another zone");
    rtc_set_keeps_utc(1);
    CHECK(rtc_now_utc_ns() - a < 2000 && chip / S == (int64_t)(a / S), "a chip that keeps UTC");
    rtc_set_keeps_utc(0);
    tz_set(tz_find("Europe/Paris"));
    CHECK(rtc_now_utc_ns() - a < 4000 && chip / S == tz_to_local((uint32_t)(a / S)), "and back");

    /* somebody else sets the chip: an hour on, a day back - seen within ten minutes */
    chip += 7200 * S;
    pass(601 * S);
    b = rtc_now_utc_ns();
    CHECK(llabs((int64_t)(b - a) - 7801 * S) < 2 * S, "%.3f s on", sec((int64_t)(b - a)));
    chip -= 86400 * S;
    pass(601 * S);
    CHECK(llabs((int64_t)(rtc_now_utc_ns() - b) + 85799 * S) < 2 * S, "back");

    /* summer time begins, ends: UTC goes on, the local time jumps, the chip goes along */
    static const struct { int mo, d, was, is; } C[2] = { { 3, 29, 3600, 7200 }, { 10, 25, 7200, 3600 } };
    for (int i = 0; i < 2; i++) {
        uint32_t t = rtc_make_time(2026, C[i].mo, C[i].d, 1, 0, 0);
        rtc_set_utc_ns((t - 1800) * (uint64_t)S);
        truth = (int64_t)rtc_now_utc_ns();
        run(1799 * S, S / 2, &back, &off);
        CHECK(rtc_now() - rtc_now_utc() == (uint32_t)C[i].was, "before: %d s", (int)(rtc_now() - rtc_now_utc()));
        CHECK(back == 0 && llabs(off) < S, "before: back %.3f s, off %.3f s", sec(back), sec(off));
        run(4 * 3600 * S, S / 2, &back, &off);
        CHECK(rtc_now() - rtc_now_utc() == (uint32_t)C[i].is, "after: %d s", (int)(rtc_now() - rtc_now_utc()));
        CHECK(back == 0 && llabs(off) < S, "after: back %.3f s, off %.3f s", sec(back), sec(off));
        CHECK(llabs(chip / S - (int64_t)rtc_now()) <= 1, "the chip is %lld s off", (long long)(chip / S - rtc_now()));
    }
    printf("clock: %d checks, %d failed\n", checks, bad);
    return bad != 0;
}
'''
with tempfile.TemporaryDirectory(dir=R / 'build' if (R / 'build').is_dir() else None) as d:
    d = Path(d)
    for n, s in STUBS.items(): (d / n).write_text(s)
    (d / 'main.c').write_text(MAIN)
    for n in ('tz.c', 'tz.h'): (d / n).write_text((R / 'kernel' / n).read_text())
    (d / 'rtc.h').write_text((R / 'drivers/rtc.h').read_text())
    src = (R / 'drivers/rtc.c').read_text()
    # the ports: the variables above; no interrupts to turn off here
    src, n = re.subn(r'__asm__ volatile\("outb[^;]*;', 'chip_out(port, v);', src)
    src, m = re.subn(r'__asm__ volatile\("inb[^;]*;', 'v = chip_in(port);', src)
    src = re.sub(r'__asm__ volatile\("pushf.*?"memory"\);', 'f = 0;', src)
    src = re.sub(r'__asm__ volatile\("push %0; popf".*?"cc"\);', '(void)f;', src)
    if (n, m) != (1, 1) or '"cli' in src or 'pushf' in src: sys.exit('test_rtc.py: drivers/rtc.c has other port code now')
    (d / 'rtc.c').write_text('#include <stdint.h>\nuint8_t chip_in(uint16_t); void chip_out(uint16_t, uint8_t);\n' + src)
    subprocess.run(['gcc', '-Wall', '-Wextra', '-Wno-format-truncation', '-O1', '-fsanitize=address,undefined', '-I', d, d / 'main.c', d / 'tz.c', d / 'rtc.c', '-o', d / 't'], check=True)
    sys.exit(subprocess.run([d / 't']).returncode)

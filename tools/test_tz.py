#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The time zones of kernel/tz.c: /etc/localtime, as the system writes it for each of them, gives this machine's C
library the same offset as the system's own code, all year round and at every change of the clocks."""
import subprocess, sys, tempfile
from pathlib import Path

R = Path(__file__).resolve().parent.parent
STUBS = {
    'types.h': '#include <stdint.h>\n#include <stddef.h>\n',
    'kstring.h': '#include <string.h>\n#include <strings.h>\n#include <stdio.h>\n#define ksnprintf snprintf\n',
    'settings.h': 'int settings_get(const char*, char*, int); int settings_set(const char*, const char*);\n',
    'fs.h': '#include "types.h"\nint fs_find_file(const char*); int fs_read(int, uint32_t, void*, uint32_t); int fs_write_path(const char*, const void*, uint32_t);\n',
    'rtc.h': '#include "types.h"\ntypedef struct { int year, month, day, hour, minute, second; } rtc_datetime_t;\n'
             'uint32_t rtc_make_time(int, int, int, int, int, int); void rtc_split_time(uint32_t, rtc_datetime_t*); uint32_t rtc_now_utc(void); void rtc_zone_changed(uint32_t);\n',
}
MAIN = r'''
#define _GNU_SOURCE
#include "tz.h"
#include "rtc.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
int settings_get(const char* a, char* b, int c) { (void)a; (void)b; (void)c; return 0; }
int settings_set(const char* a, const char* b) { (void)a; (void)b; return 0; }
int fs_find_file(const char* p) { (void)p; return -1; }
int fs_read(int f, uint32_t o, void* b, uint32_t n) { (void)f; (void)o; (void)b; (void)n; return -1; }
int fs_write_path(const char* p, const void* b, uint32_t n) { (void)p; (void)b; (void)n; return 0; }
uint32_t rtc_now_utc(void) { return 0; }
void rtc_zone_changed(uint32_t u) { (void)u; }
uint32_t rtc_make_time(int y, int m, int d, int h, int mi, int s) {
    struct tm t = { .tm_year = y - 1900, .tm_mon = m - 1, .tm_mday = d, .tm_hour = h, .tm_min = mi, .tm_sec = s };
    return (uint32_t)timegm(&t);
}
void rtc_split_time(uint32_t u, rtc_datetime_t* d) {
    time_t t = u; struct tm m; gmtime_r(&t, &m);
    *d = (rtc_datetime_t){ m.tm_year + 1900, m.tm_mon + 1, m.tm_mday, m.tm_hour, m.tm_min, m.tm_sec };
}
int main(int argc, char** argv) {
    int bad = 0;
    (void)argc;
    for (int i = 0; i < tz_count(); i++) {
        uint8_t f[256]; char s[80], tz[300], path[256];
        int n = tz_file(i, f, sizeof(f));
        tz_posix(i, s, sizeof(s));
        snprintf(path, sizeof(path), "%s/zone%d", argv[1], i);
        FILE* o = fopen(path, "wb"); fwrite(f, 1, n, o); fclose(o);
        snprintf(tz, sizeof(tz), ":%s", path);
        setenv("TZ", tz, 1); tzset();
        int wrong = 0;
        char name[16] = "";
        for (uint32_t u = 1767225600u; u < 1893456000u; u += 1800) {      /* 2026-2029, by half hours */
            time_t t = u; struct tm m; localtime_r(&t, &m);
            if (m.tm_gmtoff != tz_offset_at(i, u) || m.tm_isdst != tz_is_summer(i, u)) {
                if (!wrong++) printf("     %s at %u: %ld here, %d in tz.c\n", tz_get(i)->id, u, m.tm_gmtoff, tz_offset_at(i, u));
            }
            if (u == 1767225600u) snprintf(name, sizeof(name), "%s", m.tm_zone);
        }
        printf("  %s  %-32s %-8s %s\n", wrong ? "FAIL" : "ok  ", tz_get(i)->id, name, s);
        bad += !!wrong;
    }
    return bad != 0;
}
'''
with tempfile.TemporaryDirectory(dir=R / 'build' if (R / 'build').is_dir() else None) as d:
    d = Path(d)
    for n, s in STUBS.items(): (d / n).write_text(s)
    (d / 'main.c').write_text(MAIN)
    for n in ('tz.c', 'tz.h'): (d / n).write_text((R / 'kernel' / n).read_text())
    subprocess.run(['gcc', '-Wall', '-Wextra', '-Wno-format-truncation', '-fsanitize=address,undefined', '-I', d, d / 'main.c', d / 'tz.c', '-o', d / 't'], check=True)
    sys.exit(subprocess.run([d / 't', d]).returncode)

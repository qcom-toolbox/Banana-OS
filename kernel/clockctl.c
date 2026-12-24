/* SPDX-License-Identifier: GPL-3.0-or-later */
/* /proc/clock and /proc/timezones, read and written (clockctl.h) */
#include "clockctl.h"
#include "kstring.h"
#include "tz.h"
#include "../drivers/rtc.h"

void clockctl_clock(textbuf_t* tb) {
    int z = tz_current();
    const tz_zone_t* zz = tz_get(z);
    uint32_t utc = rtc_now_utc();
    char b[320];
    ksnprintf(b, sizeof(b), "utc: %u\nzone: %s\nplaces: %s\noffset: %d\nsummer: %d\nchip: %s", utc, zz ? zz->id : "UTC",
              zz ? zz->label : "UTC", tz_offset_at(z, utc), tz_is_summer(z, utc) ? 1 : 0, rtc_keeps_utc() ? "utc" : "local");
    tb_line(tb, b);
}

/* a zone a line: its name, its offset now in seconds, its places */
void clockctl_zones(textbuf_t* tb) {
    uint32_t utc = rtc_now_utc();
    char b[200];
    for (int i = 0; i < tz_count(); i++) {
        const tz_zone_t* z = tz_get(i);
        ksnprintf(b, sizeof(b), "%s\t%d\t%s", z->id, tz_offset_at(i, utc), z->label);
        tb_line(tb, b);
    }
}

int clockctl_write(const char* order) {
    if (!strncmp(order, "utc ", 4)) {
        uint32_t t = 0;
        uint64_t ns = 0;
        int n = k_parse_u32(order + 4, &t);
        const char* f = order + 4 + n;
        if (n && *f == '.') {                            /* (and a fraction: up to nine digits) */
            uint32_t unit = 100000000u;
            for (f++; *f >= '0' && *f <= '9' && unit; f++, unit /= 10) ns += (uint64_t)(*f - '0') * unit;
        }
        if (!n || *f) return -22;
        return rtc_set_utc_ns(t * 1000000000ull + ns) ? -34 : 0;
    }
    if (!strncmp(order, "zone ", 5)) {
        int z = tz_find(order + 5);
        if (z < 0) return -2;
        return tz_set(z) ? -5 : 0;
    }
    if (!strcmp(order, "chip utc") || !strcmp(order, "chip local")) {
        rtc_set_keeps_utc(!strcmp(order, "chip utc"));
        return 0;
    }
    return -22;
}

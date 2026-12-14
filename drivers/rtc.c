/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "rtc.h"
#include "timer.h"
#include "kstring.h"
#include "tz.h"
#include "settings.h"

#define CMOS_ADDR 0x70
#define CMOS_DATA 0x71

static inline void outb(uint16_t port, uint8_t v) {
    __asm__ volatile("outb %0,%1"::"a"(v),"Nd"(port));
}

static inline uint8_t inb(uint16_t port) {
    uint8_t v;
    __asm__ volatile("inb %1,%0":"=a"(v):"Nd"(port));
    return v;
}

static uint8_t cmos_read(uint8_t reg) {
    outb(CMOS_ADDR, reg);
    return inb(CMOS_DATA);
}

static int bcd_to_bin(int v) {
    return (v & 0x0F) + ((v >> 4) * 10);
}

static int rtc_read_raw(rtc_datetime_t* out, uint8_t* reg_b) {
    if (!out || !reg_b) return -1;

    out->second = cmos_read(0x00);
    out->minute = cmos_read(0x02);
    out->hour   = cmos_read(0x04);
    out->day    = cmos_read(0x07);
    out->month  = cmos_read(0x08);
    out->year   = cmos_read(0x09);
    *reg_b      = cmos_read(0x0B);
    return 0;
}

void rtc_init(void) {
    /* No setup needed for basic RTC reads. */
}

static int cmos_datetime(rtc_datetime_t* out) {
    if (!out) return -1;

    rtc_datetime_t a, b;
    uint8_t reg_b = 0;
    int guard = 10000;

    while (guard-- > 0) {
        unsigned spins=100000;
        while (cmos_read(0x0A) & 0x80) if(!--spins)return -1;
        rtc_read_raw(&a, &reg_b);
        spins=100000;
        while (cmos_read(0x0A) & 0x80) if(!--spins)return -1;
        rtc_read_raw(&b, &reg_b);

        if (a.second == b.second &&
            a.minute == b.minute &&
            a.hour   == b.hour &&
            a.day    == b.day &&
            a.month  == b.month &&
            a.year   == b.year) {
            break;
        }
    }
    if (guard <= 0) return -1;

    /* Convert from BCD if needed (reg B bit 2 = 1 means binary mode). */
    if ((reg_b & 0x04) == 0) {
        b.second = (uint8_t)bcd_to_bin(b.second);
        b.minute = (uint8_t)bcd_to_bin(b.minute);
        b.hour   = (uint8_t)(bcd_to_bin(b.hour & 0x7F) | (b.hour & 0x80));
        b.day    = (uint8_t)bcd_to_bin(b.day);
        b.month  = (uint8_t)bcd_to_bin(b.month);
        b.year   = (uint16_t)bcd_to_bin((int)b.year);
    }

    /* Convert 12h mode to 24h if needed (reg B bit 1 = 1 means 24h mode). */
    if ((reg_b & 0x02) == 0) {
        int pm = (b.hour & 0x80) ? 1 : 0;
        int h = b.hour & 0x7F;
        if (pm && h < 12) h += 12;
        if (!pm && h == 12) h = 0;
        b.hour = (uint8_t)h;
    } else {
        b.hour &= 0x7F;
    }

    b.year = (uint16_t)(2000u + (b.year % 100u)); /* best effort */
    *out = b;
    return 0;
}


/* ── Unix time (days from the civil date: H. Hinnant's algorithms) ── */

static int32_t days_from_civil(int y, int m, int d) {
    y -= m <= 2;
    int era = (y >= 0 ? y : y - 399) / 400;
    int yoe = y - era * 400;
    int doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

uint32_t rtc_make_time(int year, int month, int day, int hour, int minute, int second) {
    if (year < 1970 || month < 1 || month > 12 || day < 1 || day > 31) return 0;
    return (uint32_t)days_from_civil(year, month, day) * 86400u + (uint32_t)(hour * 3600 + minute * 60 + second);
}

void rtc_split_time(uint32_t t, rtc_datetime_t* out) {
    int32_t z = (int32_t)(t / 86400u) + 719468;
    uint32_t secs = t % 86400u;
    int era = (z >= 0 ? z : z - 146096) / 146097;
    int doe = z - era * 146097;
    int yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int y = yoe + era * 400;
    int doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    int mp = (5 * doy + 2) / 153;
    int d = doy - (153 * mp + 2) / 5 + 1;
    int m = mp + (mp < 10 ? 3 : -9);
    out->year = (uint16_t)(y + (m <= 2));
    out->month = (uint8_t)m;
    out->day = (uint8_t)d;
    out->hour = (uint8_t)(secs / 3600u);
    out->minute = (uint8_t)((secs / 60u) % 60u);
    out->second = (uint8_t)(secs % 60u);
}

/* ── the system's time ─────────────────────────────────────────────
 * The clock chip is read once, then counted with the timer (read again
 * every 10 minutes). What it holds - "raw" - is the local time (as Windows
 * keeps it: the default) or UTC (as Linux does: `date utc on`); the time
 * zone (kernel/tz.c) turns one into the other. */

static uint32_t base, base_ms;                         /* raw seconds at timer_ms() base_ms */
static int have, g_utc;

static uint8_t bin_to_bcd(int v) { return (uint8_t)(((v / 10) << 4) | (v % 10)); }

static void cmos_write(uint8_t reg, uint8_t v) {
    outb(CMOS_ADDR, reg);
    outb(CMOS_DATA, v);
}

/* base / base_ms change together: readers on other cores (rtc_now_utc_cached)
 * read them between two equal, even values of this */
static volatile uint32_t g_base_seq;

static uint32_t raw_now(void) {
    uint32_t ms = timer_ms();
    if (!have || ms - base_ms > 600000u) {
        rtc_datetime_t dt;
        if (cmos_datetime(&dt) == 0 && dt.year >= 1970) {
            uint32_t nb = rtc_make_time(dt.year, dt.month, dt.day, dt.hour, dt.minute, dt.second);
            __atomic_add_fetch(&g_base_seq, 1, __ATOMIC_ACQ_REL);
            base = nb;
            base_ms = ms;
            have = 1;
            __atomic_add_fetch(&g_base_seq, 1, __ATOMIC_ACQ_REL);
        } else if (!have) {
            return 0;
        }
    }
    return base + (ms - base_ms) / 1000u;
}

/* the chip set to raw (2000-2099): 0, -1 */
static int write_raw(uint32_t t) {
    if (t < 946684800u) return -1;
    rtc_datetime_t dt;
    rtc_split_time(t, &dt);
    if (dt.year > 2099) return -1;
    uint8_t reg_b = cmos_read(0x0B);
    int bin = reg_b & 0x04, h24 = reg_b & 0x02;
    int hour = dt.hour;
    uint8_t hv;
    if (h24) hv = bin ? (uint8_t)hour : bin_to_bcd(hour);
    else {
        int pm = hour >= 12, h12 = hour % 12 ? hour % 12 : 12;
        hv = (uint8_t)((bin ? h12 : bin_to_bcd(h12)) | (pm ? 0x80 : 0));
    }
#define V(x) (bin ? (uint8_t)(x) : bin_to_bcd(x))
    cmos_write(0x0B, (uint8_t)(reg_b | 0x80));           /* SET: the clock stops while it is written */
    cmos_write(0x00, V(dt.second));
    cmos_write(0x02, V(dt.minute));
    cmos_write(0x04, hv);
    cmos_write(0x07, V(dt.day));
    cmos_write(0x08, V(dt.month));
    cmos_write(0x09, V(dt.year % 100));
    cmos_write(0x0B, reg_b);
#undef V
    base = t;                                            /* counted from here */
    base_ms = timer_ms();
    have = 1;
    return 0;
}

uint32_t rtc_now_utc(void) {
    uint32_t r = raw_now();
    if (!r) return 0;
    return g_utc ? r : tz_to_utc(r);
}

/* the same from the cached reading only (any core: no CMOS access); 0 if
 * the boot core must read the clock first */
int rtc_now_utc_cached(uint32_t* out) {
    for (int tries = 0; tries < 4; tries++) {
        uint32_t s = __atomic_load_n(&g_base_seq, __ATOMIC_ACQUIRE);
        if (s & 1) continue;
        int h = have;
        uint32_t b = base, bm = base_ms;
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        if (__atomic_load_n(&g_base_seq, __ATOMIC_ACQUIRE) != s) continue;
        uint32_t ms = timer_ms();
        if (!h || ms - bm > 600000u) return 0;
        uint32_t r = b + (ms - bm) / 1000u;
        *out = g_utc ? r : tz_to_utc(r);
        return 1;
    }
    return 0;
}

uint32_t rtc_now(void) {
    uint32_t r = raw_now();
    if (!r) return 0;
    return g_utc ? tz_to_local(r) : r;
}

int rtc_read_hardware(rtc_datetime_t* out) { return cmos_datetime(out); }

int rtc_read_datetime(rtc_datetime_t* out) {
    uint32_t t = rtc_now();
    if (!out || !t) return -1;
    rtc_split_time(t, out);
    return 0;
}

int rtc_set_utc(uint32_t utc) {
    if (!utc) return -1;
    return write_raw(g_utc ? utc : tz_to_local(utc));
}

int rtc_set_time(uint32_t t) {
    return t ? rtc_set_utc(tz_to_utc(t)) : -1;
}

void rtc_zone_changed(uint32_t utc) {
    if (!g_utc) rtc_set_utc(utc);
}

int rtc_keeps_utc(void) { return g_utc; }

void rtc_set_keeps_utc(int on) {
    uint32_t utc = rtc_now_utc();
    g_utc = on != 0;
    settings_set("rtc_utc", g_utc ? "1" : "0");
    if (utc) rtc_set_utc(utc);                           /* (the same instant, kept the new way) */
}

void rtc_boot(void) {
    char v[8];
    if (settings_get("rtc_utc", v, sizeof(v))) g_utc = strcmp(v, "0") != 0;
}

void rtc_format(uint32_t t, char* out, int cap) {
    if (!t) { if (cap > 0) out[0] = 0; return; }
    rtc_datetime_t dt;
    rtc_split_time(t, &dt);
    ksnprintf(out, (size_t)cap, "%02u/%02u/%04u %02u:%02u", dt.day, dt.month, dt.year, dt.hour, dt.minute);
}

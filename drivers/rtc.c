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
 * UTC, in nanoseconds: the clock chip is read once, then counted with the
 * timer. What the chip holds - "raw", whole seconds - is the local time (as
 * Windows keeps it: the default) or UTC (as Linux does: `date utc on`); the
 * time zone (kernel/tz.c) turns one into the other.
 * Every 10 minutes it is compared with the chip. Where in its second the chip
 * is, nobody knows, nor where it was when it was set: up to two seconds apart
 * is the same time. Further behind, the time jumps ahead; further ahead (up to
 * 10 s: the timer runs a little fast), it runs slower for a while: it never
 * goes back. More is somebody who set the chip. */
#define SEC_NS   1000000000ull
#define LOOK_NS  (600ull * SEC_NS)
#define NEAR_NS  ((int64_t)(2 * SEC_NS))
#define SLOWER   256u                    /* slower by a 256th */

static uint64_t g_base;                  /* the time at timer_counter() 0 */
static uint64_t g_slew, g_slew_at;       /* so much too far ahead at timer_counter() g_slew_at */
static uint64_t g_looked;                /* ... when the chip was last read or written */
static int have, g_utc, g_off;           /* (g_off: the zone's offset then) */

/* they change together: readers, on other cores too, read them between two
 * equal, even values of this */
static volatile uint32_t g_base_seq;

static void set_time_ns(uint64_t utc_ns, uint64_t up, uint64_t slew) {
    uintptr_t f;
    __asm__ volatile("pushf; pop %0; cli" : "=r"(f) :: "memory");   /* (no task that reads it in between) */
    __atomic_add_fetch(&g_base_seq, 1, __ATOMIC_ACQ_REL);
    g_base = utc_ns - up;
    g_slew = slew;
    g_slew_at = up;
    have = 1;
    __atomic_add_fetch(&g_base_seq, 1, __ATOMIC_ACQ_REL);
    __asm__ volatile("push %0; popf" :: "r"(f) : "memory", "cc");
}

/* the time as counted: 1; 0: the chip has to be looked at first (any core) */
static int counted_at(uint64_t (*clock)(void), uint64_t* utc_ns, uint64_t* looked) {
    for (;;) {
        uint32_t s = __atomic_load_n(&g_base_seq, __ATOMIC_ACQUIRE);
        if (s & 1) { __asm__ volatile("pause"); continue; }
        int h = have;
        uint64_t base = g_base, slew = g_slew, at = g_slew_at, up = clock();
        *looked = g_looked;
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        if (__atomic_load_n(&g_base_seq, __ATOMIC_ACQUIRE) != s) continue;
        uint64_t less = up > at ? (up - at) / SLOWER : 0;
        *utc_ns = base + up - (less < slew ? less : slew);
        return h && (up <= *looked || up - *looked <= LOOK_NS);
    }
}
static int counted(uint64_t* utc_ns, uint64_t* looked) { return counted_at(timer_counter, utc_ns, looked); }

static uint8_t bin_to_bcd(int v) { return (uint8_t)(((v / 10) << 4) | (v % 10)); }

static void cmos_write(uint8_t reg, uint8_t v) {
    outb(CMOS_ADDR, reg);
    outb(CMOS_DATA, v);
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
    return 0;
}

/* the chip set to this time (UTC), as it keeps it */
static int write_chip(uint32_t utc) {
    if (write_raw(g_utc ? utc : tz_to_local(utc)) != 0) return -1;
    g_off = tz_offset_at(tz_current(), utc);
    g_looked = timer_counter();
    return 0;
}

/* what the chip says, in UTC. An hour that comes twice (summer time's end) is
 * the one the system is in */
static uint32_t chip_utc(uint32_t raw, uint32_t now) {
    if (g_utc) return raw;
    uint32_t near = raw - (uint32_t)tz_offset_at(tz_current(), now);
    return have && near - now + 7200u < 14400u ? near : tz_to_utc(raw);
}

/* (the boot core) the time compared with the chip's */
static void look_at_chip(void) {
    uint64_t now, looked;
    counted(&now, &looked);
    /* summer time began or ended: a chip that keeps the local time is an hour
     * off, not the system */
    if (have && !g_utc && tz_offset_at(tz_current(), (uint32_t)(now / SEC_NS)) != g_off && write_chip((uint32_t)(now / SEC_NS)) == 0) return;
    rtc_datetime_t dt;
    int ok = cmos_datetime(&dt) == 0 && dt.year >= 1970;
    uint64_t up = timer_counter();
    if (ok) {
        counted(&now, &looked);
        uint32_t utc = chip_utc(rtc_make_time(dt.year, dt.month, dt.day, dt.hour, dt.minute, dt.second), (uint32_t)(now / SEC_NS));
        uint64_t chip = utc * SEC_NS + SEC_NS / 2;        /* (the middle of its second) */
        int64_t ahead = have ? (int64_t)(now - chip) : -(int64_t)LOOK_NS;
        if (ahead > NEAR_NS && ahead < 5 * NEAR_NS) set_time_ns(now, up, (uint64_t)ahead);
        else if (ahead > NEAR_NS || ahead < -NEAR_NS) set_time_ns(chip, up, 0);
        g_off = tz_offset_at(tz_current(), utc);
    }
    g_looked = up;
}

uint64_t rtc_now_utc_ns(void) {
    uint64_t t, looked;
    if (counted(&t, &looked)) return t;
    look_at_chip();
    counted(&t, &looked);
    return have ? t : 0;
}

/* a file's date: some us behind at most, without a clock read (timer_counter_near) */
uint64_t rtc_now_utc_ns_near(void) {
    uint64_t t, looked;
    return counted_at(timer_counter_near, &t, &looked) ? t : rtc_now_utc_ns();
}

uint32_t rtc_now_utc(void) { return (uint32_t)(rtc_now_utc_ns() / SEC_NS); }

/* the same without looking at the chip (any core: no CMOS access); 0 if the
 * boot core must do that first */
int rtc_now_utc_ns_cached(uint64_t* out) {
    uint64_t looked;
    return counted_at(timer_counter_near, out, &looked);
}

int rtc_now_utc_cached(uint32_t* out) {
    uint64_t t;
    if (!rtc_now_utc_ns_cached(&t)) return 0;
    *out = (uint32_t)(t / SEC_NS);
    return 1;
}

uint32_t rtc_now(void) {
    uint32_t t = rtc_now_utc();
    return t ? tz_to_local(t) : 0;
}

int rtc_read_hardware(rtc_datetime_t* out) { return cmos_datetime(out); }

int rtc_read_datetime(rtc_datetime_t* out) {
    uint32_t t = rtc_now();
    if (!out || !t) return -1;
    rtc_split_time(t, out);
    return 0;
}

int rtc_set_utc_ns(uint64_t utc_ns) {
    uint64_t up = timer_counter(), s = utc_ns / SEC_NS;
    if (!s || s > 0xFFFFFFFFull || write_chip((uint32_t)s) != 0) return -1;
    set_time_ns(utc_ns, up, 0);
    return 0;
}

int rtc_set_utc(uint32_t utc) { return rtc_set_utc_ns(utc * SEC_NS); }

int rtc_set_time(uint32_t t) {
    return t ? rtc_set_utc(tz_to_utc(t)) : -1;
}

void rtc_zone_changed(uint32_t utc) {
    if (!g_utc) write_chip(utc);
}

int rtc_keeps_utc(void) { return g_utc; }

void rtc_set_keeps_utc(int on) {
    uint32_t utc = rtc_now_utc();
    g_utc = on != 0;
    settings_set("rtc_utc", g_utc ? "1" : "0");
    if (utc) write_chip(utc);                            /* (the same instant, kept the new way) */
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

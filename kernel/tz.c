/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "tz.h"
#include "rtc.h"
#include "kstring.h"
#include "settings.h"
#include "fs.h"

/* west to east; the first is UTC (the default: the clock read as it is) */
static const tz_zone_t ZONES[] = {
    { "UTC",                            "UTC (no time zone)",                     0,    TZR_NONE, "UTC", NULL },
    { "Pacific/Honolulu",               "Honolulu",                            -600,    TZR_NONE, "HST", NULL },
    { "America/Anchorage",              "Alaska",                              -540,    TZR_US, "AKST", "AKDT" },
    { "America/Los_Angeles",            "Los Angeles, Vancouver (Pacific)",    -480,    TZR_US, "PST", "PDT" },
    { "America/Phoenix",                "Arizona",                             -420,    TZR_NONE, "MST", NULL },
    { "America/Denver",                 "Denver, Calgary (Mountain)",          -420,    TZR_US, "MST", "MDT" },
    { "America/Chicago",                "Chicago, Winnipeg (Central)",         -360,    TZR_US, "CST", "CDT" },
    { "America/Mexico_City",            "Mexico City",                         -360,    TZR_NONE, "CST", NULL },
    { "America/New_York",               "New York, Toronto (Eastern)",         -300,    TZR_US, "EST", "EDT" },
    { "America/Bogota",                 "Bogota, Lima, Quito",                 -300,    TZR_NONE, NULL, NULL },
    { "America/Halifax",                "Halifax (Atlantic)",                  -240,    TZR_US, "AST", "ADT" },
    { "America/Caracas",                "Caracas, La Paz",                     -240,    TZR_NONE, NULL, NULL },
    { "America/Santiago",               "Santiago",                            -240,    TZR_CL, NULL, NULL },
    { "America/St_Johns",               "Newfoundland",                        -210,    TZR_US, "NST", "NDT" },
    { "America/Sao_Paulo",              "Sao Paulo, Rio de Janeiro",           -180,    TZR_NONE, NULL, NULL },
    { "America/Argentina/Buenos_Aires", "Buenos Aires, Montevideo",            -180,    TZR_NONE, NULL, NULL },
    { "Atlantic/Azores",                "Azores",                               -60,    TZR_EU, NULL, NULL },
    { "Atlantic/Reykjavik",             "Reykjavik, Dakar, Accra",                0,    TZR_NONE, "GMT", NULL },
    { "Europe/London",                  "London, Dublin, Lisbon",                 0,    TZR_EU, "GMT", "BST" },
    { "Africa/Lagos",                   "Lagos, Kinshasa, Algiers",              60,    TZR_NONE, "WAT", NULL },
    { "Africa/Casablanca",              "Casablanca",                            60,    TZR_NONE, NULL, NULL },
    { "Europe/Paris",                   "Paris, Brussels, Amsterdam",            60,    TZR_EU, "CET", "CEST" },
    { "Europe/Zurich",                  "Zurich, Geneva, Bern",                  60,    TZR_EU, "CET", "CEST" },
    { "Europe/Berlin",                  "Berlin, Vienna, Stockholm, Oslo",       60,    TZR_EU, "CET", "CEST" },
    { "Europe/Rome",                    "Rome, Madrid, Prague, Warsaw",          60,    TZR_EU, "CET", "CEST" },
    { "Africa/Johannesburg",            "Johannesburg, Harare",                 120,    TZR_NONE, "SAST", NULL },
    { "Africa/Cairo",                   "Cairo",                                120,    TZR_NONE, "EET", NULL },
    { "Europe/Athens",                  "Athens, Bucharest, Sofia",             120,    TZR_EU, "EET", "EEST" },
    { "Europe/Helsinki",                "Helsinki, Kyiv, Riga, Tallinn",        120,    TZR_EU, "EET", "EEST" },
    { "Europe/Istanbul",                "Istanbul",                             180,    TZR_NONE, NULL, NULL },
    { "Europe/Moscow",                  "Moscow, Minsk",                        180,    TZR_NONE, "MSK", NULL },
    { "Asia/Riyadh",                    "Riyadh, Baghdad, Kuwait",              180,    TZR_NONE, NULL, NULL },
    { "Africa/Nairobi",                 "Nairobi, Addis Ababa",                 180,    TZR_NONE, "EAT", NULL },
    { "Asia/Tehran",                    "Tehran",                               210,    TZR_NONE, NULL, NULL },
    { "Asia/Dubai",                     "Dubai, Abu Dhabi, Baku",               240,    TZR_NONE, NULL, NULL },
    { "Asia/Kabul",                     "Kabul",                                270,    TZR_NONE, NULL, NULL },
    { "Asia/Karachi",                   "Karachi, Tashkent",                    300,    TZR_NONE, "PKT", NULL },
    { "Asia/Kolkata",                   "India (Kolkata, Mumbai, Delhi)",       330,    TZR_NONE, "IST", NULL },
    { "Asia/Kathmandu",                 "Kathmandu",                            345,    TZR_NONE, NULL, NULL },
    { "Asia/Dhaka",                     "Dhaka, Almaty",                        360,    TZR_NONE, NULL, NULL },
    { "Asia/Yangon",                    "Yangon",                               390,    TZR_NONE, NULL, NULL },
    { "Asia/Bangkok",                   "Bangkok, Hanoi, Jakarta",              420,    TZR_NONE, NULL, NULL },
    { "Asia/Shanghai",                  "Beijing, Shanghai, Hong Kong",         480,    TZR_NONE, "CST", NULL },
    { "Asia/Singapore",                 "Singapore, Kuala Lumpur, Manila",      480,    TZR_NONE, NULL, NULL },
    { "Australia/Perth",                "Perth",                                480,    TZR_NONE, "AWST", NULL },
    { "Asia/Tokyo",                     "Tokyo, Seoul",                         540,    TZR_NONE, "JST", NULL },
    { "Australia/Darwin",               "Darwin",                               570,    TZR_NONE, "ACST", NULL },
    { "Australia/Adelaide",             "Adelaide",                             570,    TZR_AU, "ACST", "ACDT" },
    { "Australia/Brisbane",             "Brisbane",                             600,    TZR_NONE, "AEST", NULL },
    { "Australia/Sydney",               "Sydney, Melbourne, Canberra",          600,    TZR_AU, "AEST", "AEDT" },
    { "Pacific/Noumea",                 "Noumea, Solomon Islands",              660,    TZR_NONE, NULL, NULL },
    { "Pacific/Auckland",               "Auckland, Wellington",                 720,    TZR_NZ, "NZST", "NZDT" },
    { "Pacific/Fiji",                   "Fiji",                                 720,    TZR_NONE, NULL, NULL },
    { "Pacific/Tongatapu",              "Nuku'alofa",                           780,    TZR_NONE, NULL, NULL },
};
#define NZONES ((int)(sizeof(ZONES) / sizeof(ZONES[0])))

static int g_zone;

/* an offset in minutes as a TZ string has it: west is positive */
static int put_hm(char* out, int cap, int min) {
    const char* sign = min < 0 ? "-" : "";
    if (min < 0) min = -min;
    return min % 60 ? ksnprintf(out, (size_t)cap, "%s%d:%02d", sign, min / 60, min % 60) : ksnprintf(out, (size_t)cap, "%s%d", sign, min / 60);
}

/* a zone nobody has letters for is called by its offset: <+0545> */
static int put_name(char* out, int cap, const char* name, int min) {
    if (name) return ksnprintf(out, (size_t)cap, "%s", name);
    int m = min < 0 ? -min : min;
    return m % 60 ? ksnprintf(out, (size_t)cap, "<%c%02d%02d>", min < 0 ? '-' : '+', m / 60, m % 60) : ksnprintf(out, (size_t)cap, "<%c%02d>", min < 0 ? '-' : '+', m / 60);
}

int tz_posix(int i, char* out, int cap) {
    const tz_zone_t* z = tz_get(i);
    if (!z || cap < 64) return -1;
    int n = put_name(out, cap, z->std, z->std_min), h = z->std_min / 60;
    n += put_hm(out + n, cap - n, -z->std_min);
    if (z->rule == TZR_NONE) return n;
    n += put_name(out + n, cap - n, z->dst, z->std_min + 60);
    switch (z->rule) {                                   /* (summer() below, in TZ's words) */
    case TZR_EU: n += ksnprintf(out + n, (size_t)(cap - n), ",M3.5.0/%d,M10.5.0/%d", 1 + h, 2 + h); break;
    case TZR_US: n += ksnprintf(out + n, (size_t)(cap - n), ",M3.2.0,M11.1.0"); break;
    case TZR_AU: n += ksnprintf(out + n, (size_t)(cap - n), ",M10.1.0,M4.1.0/3"); break;
    case TZR_NZ: n += ksnprintf(out + n, (size_t)(cap - n), ",M9.5.0,M4.1.0/3"); break;
    case TZR_CL: n += ksnprintf(out + n, (size_t)(cap - n), ",M9.1.0/0,M4.1.0/0"); break;
    }
    return n;
}

/* wide: with 8-byte times, and a change (to the same time) at 1970: the C
 * libraries follow the rules at the end of the file after the last change */
static int put_block(uint8_t* f, int wide, int secs, const char* name, int len) {
    memset(f, 0, 64);
    memcpy(f, "TZif2", 5);
    f[35] = (uint8_t)wide;
    f[39] = 1;                                           /* one type of local time */
    f[43] = (uint8_t)(len + 1);
    uint8_t* t = f + 44 + wide * 9;
    for (int i = 0; i < 4; i++) t[i] = (uint8_t)((uint32_t)secs >> (24 - 8 * i));
    memcpy(t + 6, name, (size_t)len);
    t[6 + len] = 0;
    return (int)(t - f) + 7 + len;
}

int tz_file(int i, uint8_t* f, int cap) {
    char tz[80], *name = tz;
    int n = tz_posix(i, tz, sizeof(tz)), len = 0;
    if (n < 0 || cap < 256) return -1;
    if (*name == '<') for (name++; name[len] != '>';) len++;
    else while (name[len] >= 'A' && name[len] <= 'Z') len++;
    int secs = ZONES[i].std_min * 60, at = put_block(f, 0, secs, name, len);      /* (the block for old readers) */
    at += put_block(f + at, 1, secs, name, len);
    f[at++] = '\n';
    memcpy(f + at, tz, (size_t)n);
    f[at + n] = '\n';
    return at + n + 1;
}

static int same(const char* path, const void* want, int n) {
    static uint8_t have[256];
    int f = fs_find_file(path);
    return f >= 0 && fs_read(f, 0, have, sizeof(have)) == n && !memcmp(have, want, (size_t)n);
}

/* where Linux programs look: /etc/timezone, the zone's name (Java), and
 * /etc/localtime, its rules (C libraries). Written if they differ */
static void write_etc(void) {
    static uint8_t want[256];
    char line[48];
    int n = ksnprintf(line, sizeof(line), "%s\n", ZONES[g_zone].id);
    if (!same("/etc/timezone", line, n)) fs_write_path("/etc/timezone", line, (uint32_t)n);
    n = tz_file(g_zone, want, sizeof(want));
    if (!same("/etc/localtime", want, n)) fs_write_path("/etc/localtime", want, (uint32_t)n);
}

int tz_count(void) { return NZONES; }
const tz_zone_t* tz_get(int i) { return i >= 0 && i < NZONES ? &ZONES[i] : NULL; }

int tz_find(const char* id) {
    if (!id) return -1;
    for (int i = 0; i < NZONES; i++)
        if (!strcasecmp(ZONES[i].id, id)) return i;
    return -1;
}

/* ── summer time ─────────────────────────────────────────────────── */

static int leap(int y) { return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0; }
static int mdays(int y, int m) {
    static const uint8_t D[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    return D[m - 1] + (m == 2 && leap(y));
}

/* 00:00 of the n-th Sunday of the month (n = -1: the last), as seconds since
 * 1970 counted without a zone */
static uint32_t sunday(int y, int m, int n) {
    uint32_t first = rtc_make_time(y, m, 1, 0, 0, 0);
    int wd = (int)((first / 86400u + 4u) % 7u);          /* 0: Sunday (1970-01-01 was a Thursday) */
    int day = 1 + (7 - wd) % 7;
    if (n > 0) day += 7 * (n - 1);
    else while (day + 7 <= mdays(y, m)) day += 7;
    return first + (uint32_t)(day - 1) * 86400u;
}

static int summer(int rule, int std, uint32_t utc) {
    if (rule == TZR_NONE) return 0;
    rtc_datetime_t dt;
    rtc_split_time((uint32_t)((int64_t)utc + std), &dt);
    int y = dt.year;
    int64_t u = utc;
    switch (rule) {
    case TZR_EU:
        return u >= (int64_t)sunday(y, 3, -1) + 3600 && u < (int64_t)sunday(y, 10, -1) + 3600;
    case TZR_US:
        return u >= (int64_t)sunday(y, 3, 2) + 7200 - std && u < (int64_t)sunday(y, 11, 1) + 7200 - (std + 3600);
    case TZR_AU:                                             /* (summer at the turn of the year) */
        return !(u >= (int64_t)sunday(y, 4, 1) + 10800 - (std + 3600) && u < (int64_t)sunday(y, 10, 1) + 7200 - std);
    case TZR_NZ:
        return u < (int64_t)sunday(y, 4, 1) + 10800 - (std + 3600) || u >= (int64_t)sunday(y, 9, -1) + 7200 - std;
    case TZR_CL:
        return u < (int64_t)sunday(y, 4, 1) + 10800 || u >= (int64_t)sunday(y, 9, 1) + 14400;
    }
    return 0;
}

int tz_is_summer(int i, uint32_t utc) {
    const tz_zone_t* z = tz_get(i);
    return z ? summer(z->rule, z->std_min * 60, utc) : 0;
}

int tz_offset_at(int i, uint32_t utc) {
    const tz_zone_t* z = tz_get(i);
    if (!z) return 0;
    int std = z->std_min * 60;
    return std + (summer(z->rule, std, utc) ? 3600 : 0);
}

uint32_t tz_to_local(uint32_t utc) {
    return (uint32_t)((int64_t)utc + tz_offset_at(g_zone, utc));
}

uint32_t tz_to_utc(uint32_t local) {
    const tz_zone_t* z = tz_get(g_zone);
    int std = z ? z->std_min * 60 : 0;
    uint32_t w = (uint32_t)((int64_t)local - std);           /* read as winter time */
    if (z && z->rule != TZR_NONE) {
        uint32_t s = (uint32_t)((int64_t)local - std - 3600);
        if (tz_offset_at(g_zone, s) == std + 3600) return s; /* (in the hour repeated in autumn: summer's) */
    }
    return w;
}

void tz_format_offset(int secs, char* out, int cap) {
    int neg = secs < 0;
    if (neg) secs = -secs;
    ksnprintf(out, (size_t)cap, "UTC%c%02d:%02d", neg ? '-' : '+', secs / 3600, secs / 60 % 60);
}

/* ── the zone in use ─────────────────────────────────────────────── */

int tz_current(void) { return g_zone; }

int tz_use(int i) {
    int was = g_zone;
    if (i >= 0 && i < NZONES) g_zone = i;
    return was;
}

int tz_set(int i) {
    if (i < 0 || i >= NZONES) return -1;
    uint32_t utc = rtc_now_utc();
    g_zone = i;
    write_etc();
    settings_set("timezone", ZONES[i].id);          /* (saved to the disk with it) */
    if (utc) rtc_zone_changed(utc);                          /* (a clock that keeps local time: written again) */
    return 0;
}

void tz_boot(void) {
    char v[48];
    if (settings_get("timezone", v, sizeof(v))) {
        int i = tz_find(v);
        if (i >= 0) g_zone = i;
    }
    write_etc();
}

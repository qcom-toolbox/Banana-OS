/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "calpanel.h"
#include "i18n.h"
#include "theme.h"
#include "gfx.h"
#include "kbnav.h"
#include "kstring.h"

static const char* const MONTHS[12] = {
    "January", "February", "March", "April", "May", "June",
    "July", "August", "September", "October", "November", "December",
};
static const char* const DAYS[7] = { "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday", "Sunday" };

const char* cal_month_name(int month) { return month >= 1 && month <= 12 ? _(MONTHS[month - 1]) : ""; }
const char* cal_day_name(int wd) { return wd >= 0 && wd < 7 ? _(DAYS[wd]) : ""; }

static int leap(int y) { return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0; }

int cal_days_in_month(int year, int month) {
    static const uint8_t n[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    if (month < 1 || month > 12) return 30;
    return month == 2 && leap(year) ? 29 : n[month - 1];
}

/* Sakamoto's method: 0 Sunday, turned into 0 Monday */
int cal_weekday(int year, int month, int day) {
    static const int t[12] = { 0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4 };
    if (month < 3) year--;
    int w = (year + year / 4 - year / 100 + year / 400 + t[(month - 1) % 12] + day) % 7;
    return (w + 6) % 7;
}

#if !defined(BANANA_USER_WORKER) || defined(BANANA_DESKTOP)
/* ── the panel: apps/calpanel, a popup window in ring 3 ────────────────
 * The panel is an app of its own (apps/calpanel/panel.c), kept running as
 * the desktop's user; the desktop shows it above the clock and hands it the
 * pointer and the keys while it is open (popuphost.c). */
#include "popuphost.h"
#include "appwin.h"

static popuphost_t g_ph = { .kind = APPWIN_POPUP_CAL, .pkg = "calpanel", .esc_closes = 1 };

void cal_sync(void) { ph_sync(&g_ph); }
void cal_toggle(int right_x, int bar_y) { ph_toggle(&g_ph, right_x, bar_y - 6); }
void cal_close(void) { ph_close(&g_ph); }
int  cal_is_open(void) { return ph_is_open(&g_ph); }
int  cal_waits(void) { return g_ph.wait != 0; }
int  cal_contains(int mx, int my) { return ph_contains(&g_ph, mx, my); }
void cal_draw(void) { ph_draw(&g_ph); }
void cal_click(int mx, int my) { if (ph_contains(&g_ph, mx, my)) ph_click(&g_ph, mx, my); else ph_close(&g_ph); }
int  cal_key(int code) { ph_key(&g_ph, code); return 1; }
#endif

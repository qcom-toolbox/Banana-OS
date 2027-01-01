/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Settings (apps/settings): the desktop's settings window, out of the
 * kernel. Drawn as it was (gui/gfx.c through ../kport); what it shows
 * comes from /proc/sysconf and what it changes goes through the sysconf /
 * sysadm commands (sx.c, kernel/sysconf.c). */
#include <banana.h>
#include "sx.h"
#include "stapp.h"
#include "../net/firewall.h"
#include "i18n.h"
#include "theme.h"
#include "../net/ipv6.h"
#include "../net/wifi.h"
#include "settings.h"
#include "hostname.h"
#include "gfx.h"
#include "display.h"
#include "gpu.h"
#include "buildinfo.h"
#include "../shell/shell.h"
#include "kstring.h"
#include "kheap.h"
#include "timer.h"
#include "fs.h"
#include "winframe.h"
#include "config.h"
#include "audio.h"
#include "keyboard.h"
#include "osk.h"
#include "wallpaper.h"
#include "wallpaper_gallery.h"
#include "wallpaper_data.h"
#include "sysinfo.h"
#include "rtc.h"
#include "../net/net.h"
#include "../net/netconf.h"
#include "../net/httpd.h"
#include "../net/sshd.h"
#include "../net/rdpd.h"
#include "passwd.h"
#include "fsdisk.h"
#include "login.h"
#include "utf8.h"
#include "usb.h"
#include "touchpad.h"
#include "font.h"
#include "fb.h"
#include "filechooser.h"
#include "kbnav.h"
#include "serial.h"
#include "gui.h"
#include "image.h"
#include "pkg.h"
#include "repo.h"
#include "app.h"
#include "task.h"
#include "tz.h"
#include "acpi_sleep.h"
#include "laptop.h"
#include "users.h"
#include "elevate.h"
#include "gpu.h"

void shell_power(int reboot);

/*
 * The window: a sidebar (a search box, then the pages in groups), and the
 * page - its title and what it is for at the top, its settings, and a
 * footer (the last message; where the settings live, to edit them as text).
 * Search finds a page by its name or by what is on it ("dns", "volume",
 * "azerty"...): Ctrl+K or / goes there, typing anywhere starts it, Up / Down
 * choose, Enter opens, Esc clears.
 */
#define TITLE_H  20
#define SIDE_W   186
#define BODY_Y   (TITLE_H + 4)
#define ITEM_H   26
#define HEAD_H   54                          /* the page's title and description */
#define FOOT_H   26
#define SEARCH_Y (BODY_Y + 8)                /* the search box, in the sidebar */
#define SEARCH_H 28
#define NAV_Y    (SEARCH_Y + SEARCH_H + 8)   /* the pages, under it */

#define C_PANEL  TC(0x1D232C)
#define C_TITLE  TC(0x384562)
#define C_SIDE   TC(0x171B22)
#define C_TEXT   TC(0xE8EEF6)
#define C_DIM    TC(0x9AA6B6)
#define C_HEAD   TC(0xFFFFFF)
#define C_ACCENT TC(0x3A7BD5)
#define C_SEL    TC(0x283142)
#define C_LINE   TC(0x2A313C)
#define C_FIELD  TC(0x141920)

enum { PG_DISPLAY = 0, PG_THEMES, PG_FONTS, PG_SCREEN, PG_TASKBAR, PG_SOUND, PG_KEYBOARD, PG_LANGUAGE, PG_MOUSE, PG_NETWORK, PG_TIME, PG_STARTUP, PG_APPS, PG_ABOUT, PG_WIFI, PG_POWER, PG_UPDATE, PG_USERS, PG_FIREWALL, PG_PRINTERS, PG_COUNT };
static const char* const PAGE_NAMES[PG_COUNT] = { N_("Wallpaper"), N_("Themes"), N_("Fonts"), N_("Screen"), N_("Taskbar"), N_("Sound"), N_("Keyboard"), N_("Language"), N_("Mouse"), N_("Network"), N_("Date & time"), N_("Startup"), N_("Apps"), N_("About"), "Wi-Fi", N_("Power & USB-C"), N_("System update"), N_("Users"), N_("Firewall"), N_("Printers") };
/* what each page is for: the line under its title */
static const char* const PAGE_DESC[PG_COUNT] = {
    N_("The picture behind your desktop - a preset, or one of your own"),
    N_("Colours for the whole desktop, light or dark"),
    N_("The interface's typeface, the documents' and the text size"),
    N_("Resolution, and how the screen starts"),
    N_("What the taskbar shows"),
    N_("Output device and volume"),
    N_("The layout your keys type in"),
    N_("The language of the desktop"),
    N_("Pointer speed and touchpad gestures"),
    N_("Wired network, address and IPv6"),
    N_("Clock, date and time zone"),
    N_("What starts with the system, servers and your password"),
    N_("Installed apps: open, stop, update, remove"),
    N_("This computer, its name and its hardware"),
    N_("Wireless networks"),
    N_("Battery, brightness, sleep and USB-C"),
    N_("Check for and install a new Banana OS"),
    N_("Accounts, administrators and passwords"),
    N_("Who may connect here, and which programs may go out"),
    "",                                     /* (a window of its own: go_page) */
};

/* the sidebar: groups of pages (a group: -1 then its name's index) */
enum { GR_PERSONAL = 0, GR_SYSTEM, GR_DEVICES, GR_NETWORK, GR_ACCOUNTS, GR_COMPUTER, GR_COUNT };
static const char* const GROUP_NAMES[GR_COUNT] = { N_("Personalize"), N_("System"), N_("Devices"), N_("Network"), N_("Accounts & apps"), N_("This computer") };
static const uint32_t GROUP_COLORS[GR_COUNT] = { 0x00E0679Bu, 0x004C8DF6u, 0x0045B87Au, 0x0030B8C8u, 0x00E8A23Au, 0x008E9AAEu };
static const struct { int group; int page; } NAV[] = {
    { GR_PERSONAL, -1 }, { GR_PERSONAL, PG_DISPLAY }, { GR_PERSONAL, PG_THEMES }, { GR_PERSONAL, PG_FONTS }, { GR_PERSONAL, PG_TASKBAR },
    { GR_SYSTEM, -1 }, { GR_SYSTEM, PG_SCREEN }, { GR_SYSTEM, PG_SOUND }, { GR_SYSTEM, PG_POWER }, { GR_SYSTEM, PG_STARTUP },
    { GR_SYSTEM, PG_TIME }, { GR_SYSTEM, PG_LANGUAGE },
    { GR_DEVICES, -1 }, { GR_DEVICES, PG_KEYBOARD }, { GR_DEVICES, PG_MOUSE },
#ifdef __x86_64__
    { GR_DEVICES, PG_PRINTERS },
#endif
    { GR_NETWORK, -1 }, { GR_NETWORK, PG_NETWORK }, { GR_NETWORK, PG_WIFI }, { GR_NETWORK, PG_FIREWALL },
    { GR_ACCOUNTS, -1 }, { GR_ACCOUNTS, PG_USERS }, { GR_ACCOUNTS, PG_APPS },
    { GR_COMPUTER, -1 }, { GR_COMPUTER, PG_UPDATE }, { GR_COMPUTER, PG_ABOUT },
};
#define NAV_N (int)(sizeof(NAV) / sizeof(NAV[0]))
static int page_group(int page) {
    for (int i = 0; i < NAV_N; i++) if (NAV[i].page == page) return NAV[i].group;
    return GR_COMPUTER;
}

/* search: the words each page answers to (besides its name) */
static const struct { int page; const char* words; } SEARCH_WORDS[] = {
    { PG_DISPLAY,  "wallpaper background picture desktop image photo fill fit stretch center" },
    { PG_THEMES,   "theme dark light colour color accent mode task manager look" },
    { PG_FONTS,    "font typeface text size bigger smaller interface documents install ttf" },
    { PG_SCREEN,   "screen display resolution monitor boot splash gpu video size" },
    { PG_TASKBAR,  "taskbar bar icons titles desktops virtual workspaces" },
    { PG_SOUND,    "sound volume audio speaker mute output test" },
    { PG_KEYBOARD, "keyboard layout azerty qwerty qwertz keys typing on-screen touch" },
    { PG_LANGUAGE, "language translation locale francais deutsch espanol" },
    { PG_MOUSE,    "mouse pointer cursor speed touchpad trackpad tap scroll natural" },
    { PG_NETWORK,  "network ethernet ip address dhcp dns gateway subnet mask static ipv6 internet" },
    { PG_TIME,     "date time clock timezone zone ntp utc hour" },
    { PG_STARTUP,  "startup boot autostart ssh sshd httpd web server rdp remote password login autologin" },
    { PG_APPS,     "apps applications programs packages install uninstall update remove" },
    { PG_ABOUT,    "about computer pc name hostname hardware cpu memory ram version build" },
    { PG_WIFI,     "wifi wi-fi wireless wlan ssid hotspot" },
    { PG_POWER,    "power battery brightness backlight sleep suspend usb-c charging laptop" },
    { PG_UPDATE,   "update upgrade new version release download system" },
    { PG_USERS,    "users accounts administrator admin password doas su" },
    { PG_FIREWALL, "firewall security port block allow ping connections rules" },
#ifdef __x86_64__
    { PG_PRINTERS, "printer printers print paper airprint ipp" },
#endif
};
#define SEARCH_MAX 8
static char g_q[32];                        /* what is being searched */
static int  g_q_focus;                      /* the search box has the keyboard */
static int  g_q_sel;                        /* the result Enter opens */
static int  g_q_hits[PG_COUNT], g_q_n;

static void draw_users(void);
static int  users_key(char c);
/* the one logged in (users.h) */
static const char* me_name(void) { const user_t* u = session_user(); return u ? u->name : PASSWD_USER; }

#define KB_ROW 17                           /* Keyboard: a row of the layout list (two columns) */

static int        g_open;
static kbnav_t    g_nav;              /* keyboard focus: what the page drew */
static win_geom_t g_win = { .x = 100, .y = 40, .w = 780, .h = 548, .min_w = 680, .min_h = 500 };
static int        g_page;
static uint32_t   g_gen;
static char       g_status[200];
static int g_sleep_available;
static char g_pc_name[HOSTNAME_MAX + 1];
static int g_pc_focus, g_pc_dirty;
static void pc_submit(void) {
    int rc = hostname_set(g_pc_name);
    if (rc == -1) kstrlcpy(g_status, _("Use 1-63 letters, digits or hyphens; no hyphen at either end"), sizeof(g_status));
    else if (rc) kstrlcpy(g_status, _("Could not save the PC name"), sizeof(g_status));
    else {
        kstrlcpy(g_pc_name, hostname_get(), sizeof(g_pc_name));
        kstrlcpy(g_status, fsdisk_is_installed() ? _("PC name saved. New terminals use it.") : _("PC name changed for this live session."), sizeof(g_status));
        g_pc_focus = g_pc_dirty = 0;
    }
    g_gen++;
}
static int        g_muted, g_vol_before_mute = 80;
static int        g_dragging_vol, g_dragging_speed;
static uint32_t   g_tick_s;

static unsigned g_power_battery,g_power_port;
static int inside(int mx, int my, int x, int y, int w, int h) { return mx >= x && mx < x + w && my >= y && my < y + h; }

static void bevel(int x, int y, int w, int h, uint32_t base, uint32_t hi, uint32_t lo) {
    gfx_bevel(x, y, w, h, base, hi, lo);          /* flat and rounded (gfx.c) */
}

/* a button: a soft rounded pill, the accent when it is the choice in effect */
static void button(int x, int y, int w, const char* label, int on) {
    kbnav_add(&g_nav, x, y, w, 20);
    uint32_t base = on ? C_ACCENT : TC(0x2B323E);
    gfx_round_rect(x, y - 1, w, 22, 6, base);
    if (!on) gfx_round_rect_ex(x, y + 19, w, 2, 1, TC(0x232932), 256, 4 | 8);   /* (a hint of depth underneath) */
    int tw = gfx_text_width(label);
    gfx_draw_text(x + (w - tw) / 2, y + 6, label, on ? 0x00FFFFFFu : C_TEXT, base);
}

/* a button's width: at least w, and wide enough for its words */
static int bw(const char* label, int w) { int n = gfx_text_width(label) + 20; return n > w ? n : w; }

static int cx0(void), cy0(void), cw(void);
static void label(int x, int y, const char* s, uint32_t c) {
    if (y == cy0() && c == C_HEAD && (!strcmp(s, _(PAGE_NAMES[g_page])) || !strcmp(s, PAGE_NAMES[g_page])))
        return;                                  /* the page's own title: the header shows it */
    gfx_draw_text_clip(x, y, s, cx0() + cw() - x, c, C_PANEL);
}
static int  ipf_key(char c);
static int  fw_key(char c);

static void save_setting(const char* key, const char* value) { (void)key; (void)value; }   /* (the commands save it) */


/* ── layout of the content area ───────────────────────────────────── */

/* the pages start under the header, at cy0(); a page's own title line there is
 * not drawn (the header has it: label() below) */
static int cx0(void) { return g_win.x + SIDE_W + 22; }
static int cy0(void) { return g_win.y + BODY_Y + HEAD_H + 10; }
static int cw(void) { return g_win.w - SIDE_W - 36; }

/* The gallery pages within the content area; preset IDs stay stable. */
#define THUMB_W WP_THUMB_W
#define THUMB_H WP_THUMB_H
#define THUMB_GAP WP_THUMB_GAP
static int g_wp_page;
static wp_gallery_t gallery(void) {
    wp_gallery_t l=wp_gallery_layout(cw(),g_win.y+g_win.h-28-cy0(),
                                    wallpaper_preset_count(),wallpaper_recent_count());
    if(g_wp_page>=l.pages)g_wp_page=l.pages-1;
    if(g_wp_page<0)g_wp_page=0;
    return l;
}
static int gallery_first(void) { wp_gallery_t l=gallery();return g_wp_page*l.capacity; }
static int gallery_end(void) {
    wp_gallery_t l=gallery();int end=(g_wp_page+1)*l.capacity;
    return end<wallpaper_preset_count()?end:wallpaper_preset_count();
}
static void thumb_rect(int slot,int* x,int* y) {
    wp_gallery_t l=gallery();int local=slot-g_wp_page*l.capacity;
    *x=cx0()+(local%l.per_row)*(THUMB_W+THUMB_GAP);
    *y=cy0()+38+(local/l.per_row)*WP_THUMB_ROW;
}
static int pager_y(void) { wp_gallery_t l=gallery();return cy0()+38+l.rows*WP_THUMB_ROW; }
static int pics_y(void) { wp_gallery_t l=gallery();return pager_y()+l.pager_h+4; }
static void pic_rect(int i,int* x,int* y) { *x=cx0()+i*(THUMB_W+THUMB_GAP);*y=pics_y()+18; }
static int wp_buttons_y(void) { return pics_y()+18+(wallpaper_recent_count()?THUMB_H:18)+24; }
static int wp_visible(int y,int h) { return y>=cy0()&&y+h<=g_win.y+g_win.h-28; }

/* a w x h picture at (x, y), clipped to the screen */
static void blit(int x, int y, int w, int h, const uint32_t* px) {
    int stride, tw, th;
    uint32_t* t = fb_target(&stride, &tw, &th);
    if (!t || !px) return;
    for (int r = 0; r < h; r++) {
        int yy = y + r;
        if (yy < 0 || yy >= th) continue;
        int x0 = x < 0 ? -x : 0, x1 = x + w > tw ? tw - x : w;
        if (x0 < x1) memcpy(t + (uint32_t)yy * (uint32_t)stride + x + x0, px + r * w + x0, (uint32_t)(x1 - x0) * 4u);
    }
}

static const char* const MODE_NAMES[4] = { N_("Fill"), N_("Fit"), N_("Stretch"), N_("Center") };
static const image_mode_t MODES[4] = { IMAGE_FILL, IMAGE_FIT, IMAGE_STRETCH, IMAGE_CENTER };

/* Sound: the volume slider */
static void slider_rect(int* x, int* y, int* w) { *x = cx0(); *y = cy0() + 64; *w = cw() - 60; }

static void set_volume_at(int mx) {
    int x, y, w;
    slider_rect(&x, &y, &w);
    int v = (mx - x) * 100 / (w > 0 ? w : 1);
    if (v < 0) v = 0;
    if (v > 100) v = 100;
    audio_set_volume(v);
    g_muted = 0;
}

static void save_volume(void) {
    sx_volume_done();
}

/* ── pages ────────────────────────────────────────────────────────── */

static void draw_display(void) {
    int x = cx0(), y = cy0();
    char heading[64];ksnprintf(heading,sizeof(heading),"%s (%d)",_("Wallpaper"),wallpaper_preset_count());
    label(x,y,heading,C_HEAD);
    const char* file = wallpaper_current_file();
    char line[96];
    if (file && *file) {
        const char* b = strrchr(file, '/');
        ksnprintf(line, sizeof(line), "%s %s (%s)", _("Now: your picture"), b ? b + 1 : file, _(MODE_NAMES[wallpaper_current_mode() < 4 ? wallpaper_current_mode() : 0]));
        if (gfx_text_width(line) > cw()) line[cw() / 8] = 0;
    }
    else {
        const wallpaper_preset_t* p = wallpaper_preset(wallpaper_current_preset());
        ksnprintf(line, sizeof(line), "%s %s", _("Now:"), p ? p->name : "-");
    }
    label(x, y + 18, line, C_DIM);
    int cur = wallpaper_current_preset();
    for(int slot=gallery_first();slot<gallery_end();slot++) {
        int i=wallpaper_gallery_preset(slot),tx,ty;
        thumb_rect(slot,&tx,&ty);
        if (ty + THUMB_H + 20 > g_win.y + g_win.h - 28) break;
        const wallpaper_preset_t* p = wallpaper_preset(i);
        gfx_fill_rect(tx - 2, ty - 2, THUMB_W + 4, THUMB_H + 4, i == cur ? C_ACCENT : TC(0x10141C));
        kbnav_add(&g_nav, tx, ty, THUMB_W, THUMB_H);
        int pw_ = 0, ph_ = 0;
        const uint32_t* pp_ = p && p->pixels ? sx_thumb(i, &pw_, &ph_) : NULL;
        if (pp_) {
            /* a scaled-down copy of the picture (/proc/wpthumbs: half the size) */
            for (int yy = 0; yy < ph_; yy++)
                for (int xx = 0; xx < pw_; xx++) gfx_fill_rect(tx + xx * 2, ty + yy * 2, 2, 2, pp_[yy * pw_ + xx]);
        } else {
            gfx_fill_rect(tx, ty, THUMB_W, THUMB_H, p ? p->base : 0);
        }
        gfx_draw_text_clip(tx, ty + THUMB_H + 5, p ? p->name : "?", THUMB_W + 4, i == cur ? C_HEAD : C_DIM, C_PANEL);
    }

    wp_gallery_t layout=gallery();
    if(layout.pages>1&&wp_visible(pager_y(),20)){
        int py=pager_y();
        if(g_wp_page>0)button(x,py,80,_("Previous"),0);
        else label(x+8,py+6,_("Previous"),C_DIM);
        char page[40];ksnprintf(page,sizeof(page),"%d / %d",g_wp_page+1,layout.pages);
        label(x+cw()/2-20,py+6,page,C_DIM);
        if(g_wp_page+1<layout.pages)button(x+cw()-64,py,64,_("Next"),0);
        else label(x+cw()-56,py+6,_("Next"),C_DIM);
    }

    /* the user's pictures: those used lately */
    int py = pics_y();
    if(wp_visible(py,10))label(x,py,_("Your pictures"),C_HEAD);
    int nr=wallpaper_recent_count();
    if(!nr&&wp_visible(py+22,10))label(x,py+22,_("The pictures you choose show up here."),C_DIM);
    for (int i = 0; i < nr; i++) {
        int tx, ty;
        pic_rect(i, &tx, &ty);
        if(tx+THUMB_W>x+cw()||!wp_visible(ty,THUMB_H+18))break;
        int on = file && !strcmp(file, wallpaper_recent(i));
        gfx_fill_rect(tx - 2, ty - 2, THUMB_W + 4, THUMB_H + 4, on ? C_ACCENT : TC(0x10141C));
        kbnav_add(&g_nav, tx, ty + 14, THUMB_W, THUMB_H - 14);
        const uint32_t* th = wallpaper_recent_thumb(i, THUMB_W, THUMB_H);
        if (th) blit(tx, ty, THUMB_W, THUMB_H, th);
        else { gfx_fill_rect(tx, ty, THUMB_W, THUMB_H, TC(0x303740)); label(tx + 4, ty + 20, _("(missing)"), C_DIM); }
        /* remove it from the list: x in its corner */
        gfx_fill_rect(tx + THUMB_W - 12, ty, 12, 12, TC(0x202630));
        gfx_draw_text(tx + THUMB_W - 10, ty + 2, "x", C_TEXT, TC(0x202630));
        const char* b = strrchr(wallpaper_recent(i), '/');
        gfx_draw_text_clip(tx, ty + THUMB_H + 5, b ? b + 1 : wallpaper_recent(i), THUMB_W + 4, on ? C_HEAD : C_DIM, C_PANEL);
    }

    /* Browse..., and how a picture covers the screen */
    int by=wp_buttons_y();
    if(!wp_visible(by,20))return;
    button(x, by, bw(_("Browse..."), 96), _("Browse..."), 0);
    int pic = file && *file;
    by+=24;
    if(!wp_visible(by,20))return;
    label(x,by+6,_("Position:"),pic?C_TEXT:C_DIM);
    int step=(cw()-80)/4;
    for(int m=0;m<4;m++)
        button(x+80+m*step,by,64,_(MODE_NAMES[m]),pic&&wallpaper_current_mode()==MODES[m]);
}

/* ── Fonts: the text size, the installed fonts, which one the interface
 *    and the documents use ── */
#define FROW_H 34
static int g_font_top;                       /* the first row shown (the list scrolls) */
static int fonts_list_y(void) { return cy0() + 86; }
static int fonts_rows(void) { int r = (g_win.y + g_win.h - 64 - fonts_list_y()) / FROW_H; return r < 1 ? 1 : r; }
static int ui_col(void) { return cx0() + cw() - 190; }
static int doc_col(void) { return cx0() + cw() - 110; }

/* the rows: classic, DejaVu Sans Mono, DejaVu Sans, then the user's fonts */
static int font_rows_total(void) { return 3 + font_user_count(); }
static int row_face(int r) { return r == 0 ? -2 : r == 1 ? FONT_MONO : r == 2 ? FONT_SANS : font_user_face(r - 3); }

/* the round mark of a choice among several (no keyboard place: the caller's row has one) */
static void radio_mark(int x, int y, int on) {
    if (on) {                                   /* an accent disc, a white dot */
        gfx_round_rect(x - 1, y - 1, 16, 16, 8, C_ACCENT);
        gfx_round_rect(x + 4, y + 4, 6, 6, 3, 0x00FFFFFFu);
    } else {
        gfx_round_rect(x - 1, y - 1, 16, 16, 8, TC(0x5A6578));
        gfx_round_rect(x + 1, y + 1, 12, 12, 6, C_FIELD);
    }
}
static void radio(int x, int y, int on) {
    kbnav_add(&g_nav, x, y, 14, 14);
    radio_mark(x, y, on);
}

static void draw_fonts(void) {
    int x = cx0(), y = cy0();
    label(x, y, _("Text size"), C_HEAD);
    label(x + gfx_text_width(_("Text size")) + 12, y, _("(terminal windows, Notepad, desktop icon names)"), C_DIM);
    for (int s = 0; s < GFX_TEXT_SIZES; s++) button(x + s * 92, y + 18, 86, _(gfx_text_size_name(s)), sx_text_size() == s);

    label(x, y + 56, _("Fonts"), C_HEAD);
    label(ui_col() - 20, y + 56, _("Interface"), C_DIM);
    label(doc_col() - 4, y + 56, _("Documents"), C_DIM);
    int stride, tw, th;
    uint32_t* t = fb_target(&stride, &tw, &th);
    int ly = fonts_list_y(), n = font_rows_total(), rows = fonts_rows();
    if (g_font_top > n - rows) g_font_top = n - rows;
    if (g_font_top < 0) g_font_top = 0;
    for (int i = 0; i < rows && g_font_top + i < n; i++) {
        int r = g_font_top + i, face = row_face(r);
        int ry = ly + i * FROW_H;
        gfx_fill_rect(x, ry, cw(), FROW_H - 2, (i & 1) ? TC(0x222932) : TC(0x1F252E));
        const char* name = r == 0 ? _("Classic (8x8 pixels)") : r == 1 ? "DejaVu Sans Mono" : r == 2 ? "DejaVu Sans" : font_user_name(face);
        char nm[40];
        kstrlcpy(nm, name, sizeof(nm));
        if ((int)strlen(nm) > (ui_col() - x - 30) / 8) nm[(ui_col() - x - 30) / 8] = 0;
        gfx_draw_text(x + 6, ry + 4, nm, C_TEXT, (i & 1) ? TC(0x222932) : TC(0x1F252E));
        /* a sample in the font itself */
        if (face >= 0 && t) font_draw(t, stride, x, ry, ui_col() - 30, ry + FROW_H - 2, face, 15, x + 6, ry + 28,
                                      _("The quick brown fox 0123"), 24, TC(0xC8D4E4), 0);
        else if (face == -2) gfx_draw_text(x + 6, ry + 18, _("The quick brown fox 0123"), TC(0xC8D4E4), (i & 1) ? TC(0x222932) : TC(0x1F252E));
        int ui_on = face == -2 ? !sx_smooth_text() : sx_smooth_text() && sx_font_ui() == face;
        radio(ui_col(), ry + 9, ui_on);
        if (face != -2 && face != FONT_MONO) radio(doc_col() + 20, ry + 9, face == FONT_SANS ? sx_font_doc() < 0 : sx_font_doc() == face);
        if (r >= 3) button(x + cw() - 30, ry + 6, 26, "X", 0);       /* uninstall */
    }
    if (n > rows) label(x + cw() - 120, ly + rows * FROW_H + 2, _("(wheel: more)"), C_DIM);
    int by = g_win.y + g_win.h - 50;
    int iw = bw(_("Install font..."), 120);
    button(x, by, iw, _("Install font..."), 0);
    label(x + iw + 12, by + 6, _("a .ttf file (or right-click one in Files)"), C_DIM);
}


static int is_ttf(const char* n) {
    uint32_t l = (uint32_t)strlen(n);
    return l > 4 && (!strcmp(n + l - 4, ".ttf") || !strcmp(n + l - 4, ".TTF"));
}
static int is_picture(const char* n) { return wallpaper_is_image_name(n); }

static void font_chosen(const char* path) {
    char qp[300];
    ksnprintf(qp, sizeof(qp), strchr(path, '"') ? "'%s'" : "\"%s\"", path);
    sx_cmd(g_status, sizeof(g_status), "sysconf font install %s", qp);
    g_gen++;
}

static void picture_chosen(const char* path) {
    char err[80];
    if (wallpaper_set_file(path, IMAGE_FILL, err, sizeof(err)) == 0) {
        const char* b = strrchr(path, '/');
        ksnprintf(g_status, sizeof(g_status), _("Wallpaper: %s"), b ? b + 1 : path);
    } else ksnprintf(g_status, sizeof(g_status), _("Not a usable picture: %s"), err);
    g_gen++;
}

static void apply_text_change(void) {
    gui_text_changed();
    g_gen++;
}

static void click_fonts(int mx, int my) {
    int x = cx0(), y = cy0();
    for (int s = 0; s < GFX_TEXT_SIZES; s++)
        if (inside(mx, my, x + s * 92, y + 18, 86, 20)) {
            sx_cmd(NULL, 0, "sysconf font size %d", s);
            ksnprintf(g_status, sizeof(g_status), _("Text size: %s"), _(gfx_text_size_name(s)));
            apply_text_change();
            return;
        }
    int by = g_win.y + g_win.h - 50;
    if (inside(mx, my, x, by, bw(_("Install font..."), 120), 20)) {
        fc_open(_("Choose a font to install (.ttf)"), fs_home_join("/Downloads"), is_ttf, font_chosen);
        return;
    }
    int ly = fonts_list_y(), n = font_rows_total(), rows = fonts_rows();
    for (int i = 0; i < rows && g_font_top + i < n; i++) {
        int r = g_font_top + i, face = row_face(r);
        int ry = ly + i * FROW_H;
        if (!inside(mx, my, x, ry, cw(), FROW_H)) continue;
        if (r >= 3 && inside(mx, my, x + cw() - 30, ry + 6, 26, 20)) {
            char path[FS_PATH_LEN], nm[48];
            kstrlcpy(path, font_user_path(face), sizeof(path));
            kstrlcpy(nm, font_user_name(face), sizeof(nm));
            (void)path;
            sx_cmd(NULL, 0, "sysconf font remove %d", face);
            ksnprintf(g_status, sizeof(g_status), _("Removed %s"), nm);
            apply_text_change();
            return;
        }
        if (mx >= ui_col() - 6 && mx < ui_col() + 40) {
            if (face == -2) {
                sx_cmd(NULL, 0, "sysconf font ui classic");
            } else {
                sx_cmd(NULL, 0, "sysconf font ui %d", face);
            }
            ksnprintf(g_status, sizeof(g_status), _("Interface font: %s"), face == -2 ? _("classic") : face == FONT_MONO ? "DejaVu Sans Mono" : face == FONT_SANS ? "DejaVu Sans" : font_user_name(face));
            apply_text_change();
            return;
        }
        if (mx >= doc_col() && mx < doc_col() + 70 && face != -2 && face != FONT_MONO) {
            sx_cmd(NULL, 0, "sysconf font doc %d", face);
            ksnprintf(g_status, sizeof(g_status), _("Documents font: %s"), face == FONT_SANS ? "DejaVu Sans" : font_user_name(face));
            apply_text_change();
            return;
        }
        return;
    }
}

static void apps_wheel(int dz);
static int  g_fw_top, g_fw_focus;
void settings_wheel(int mx, int my, int dz) {
    (void)mx; (void)my;
    if (!g_open) return;
    if (fc_active()) { fc_wheel(dz); g_gen++; return; }
    if(g_page==PG_DISPLAY&&inside(mx,my,cx0(),cy0(),cw(),g_win.y+g_win.h-28-cy0())) {
        g_wp_page+=dz;gallery();g_gen++;
    }
    if (g_page == PG_FONTS) { g_font_top += dz; g_gen++; }
    if (g_page == PG_APPS) { apps_wheel(dz); g_gen++; }
    if (g_page == PG_FIREWALL) { g_fw_top += dz; g_gen++; }
}

static void draw_sound(void) {
    int x = cx0(), y = cy0();
    label(x, y, _("Sound"), C_HEAD);
    char line[96];
    ksnprintf(line, sizeof(line), _("Device: %s"), _(audio_device_name()));
    label(x, y + 18, line, C_DIM);
    int vol = audio_get_volume();
    ksnprintf(line, sizeof(line), g_muted ? _("Volume: %d%% (muted)") : _("Volume: %d%%"), vol);
    label(x, y + 44, line, C_TEXT);
    int sx, sy, sw;
    slider_rect(&sx, &sy, &sw);
    /* a thin track, the part set in the accent, a round knob */
    gfx_round_rect(sx, sy + 8, sw, 4, 2, TC(0x343C49));
    gfx_round_rect(sx, sy + 8, 4 + (sw - 4) * vol / 100, 4, 2, g_muted ? TC(0x606A78) : C_ACCENT);
    int kx = sx + (sw - 10) * vol / 100;
    gfx_round_rect(kx - 3, sy + 2, 16, 16, 8, 0x00F2F5FAu);
    gfx_round_rect(kx + 1, sy + 6, 8, 8, 4, g_muted ? TC(0x606A78) : C_ACCENT);
    button(sx + sw + 12, sy, 40, _("Max"), 0);
    button(x, sy + 36, 100, g_muted ? _("Unmute") : _("Mute"), g_muted);
    button(x + 112, sy + 36, 120, _("Test sound"), 0);
}

static void checkbox(int x, int y, int on);
static void check_mark(int x, int y, int on);

/* Mouse: the pointer speed, 1..10 on the same kind of slider */
static void speed_rect(int* x, int* y, int* w) { *x = cx0(); *y = cy0() + 64; *w = cw() - 60; }

static void set_speed_at(int mx) {
    int x, y, w;
    speed_rect(&x, &y, &w);
    int v = 1 + ((mx - x) * 9 + (w > 0 ? w : 1) / 2) / (w > 0 ? w : 1);
    mouse_set_speed(v);
}

static void save_speed(void) {
    sx_speed_done();
}

static void draw_mouse(void) {
    int x = cx0(), y = cy0();
    label(x, y, _("Mouse"), C_HEAD);
    label(x, y + 18, _("How far the pointer moves when you move the mouse:"), C_DIM);
    int sp = mouse_get_speed();
    char line[64];
    ksnprintf(line, sizeof(line), sp == 5 ? _("Pointer speed: %d (normal)") : sp < 5 ? _("Pointer speed: %d (slower)") : _("Pointer speed: %d (faster)"), sp);
    label(x, y + 44, line, C_TEXT);
    int sx, sy, sw;
    speed_rect(&sx, &sy, &sw);
    gfx_round_rect(sx, sy + 8, sw, 4, 2, TC(0x343C49));
    gfx_round_rect(sx, sy + 8, 4 + (sw - 4) * (sp - 1) / 9, 4, 2, C_ACCENT);
    for (int i = 0; i < 10; i++) gfx_round_rect(sx + 4 + (sw - 10) * i / 9, sy + 22, 2, 4, 1, TC(0x4A5466));
    int kx = sx + (sw - 10) * (sp - 1) / 9;
    gfx_round_rect(kx - 3, sy + 2, 16, 16, 8, 0x00F2F5FAu);
    gfx_round_rect(kx + 1, sy + 6, 8, 8, 4, C_ACCENT);
    label(sx, sy + 32, _("Slow"), C_DIM);
    label(sx + sw - 32, sy + 32, _("Fast"), C_DIM);
    button(x, sy + 56, 84, _("Slower"), 0);
    button(x + 92, sy + 56, 84, _("Faster"), 0);
    button(x + 184, sy + 56, 84, _("Normal"), sp == 5);

    label(x, sy + 100, _("Touchpad"), C_HEAD);
    checkbox(x, sy + 124, tp_tap_to_click);
    label(x + 24, sy + 127, _("Tap to click (two fingers: right click)"), C_TEXT);
    checkbox(x, sy + 150, tp_natural_scroll);
    label(x + 24, sy + 153, _("Natural scrolling (the page follows the fingers)"), C_TEXT);
    char tdesc[96];
    touchpad_describe(tdesc, sizeof(tdesc));
    label(x, sy + 182, _(tdesc + 3), C_DIM);       /* (without the " | ") */
}

static int kb_per_col(void) { return (keyboard_layout_count() + 1) / 2; }

/* Language: the desktop's (gui/i18n.c) */
static void draw_language(void) {
    int x = cx0(), y = cy0();
    label(x, y, _("Language"), C_HEAD);
    label(x, y + 18, _("The language of the desktop - menus, windows, Settings:"), C_DIM);
    for (int i = 0; i < i18n_count(); i++) {
        int ry = y + 44 + i * 26, on = i == i18n_current();
        kbnav_add(&g_nav, x, ry - 2, 260, 20);
        radio_mark(x, ry, on);
        label(x + 24, ry + 3, i18n_name(i), on ? C_HEAD : C_TEXT);
    }
    int ny = y + 44 + i18n_count() * 26 + 14;
    label(x, ny, _("Apps follow it when they are translated; the others stay in English."), C_DIM);
    label(x, ny + 16, _("Commands in the terminal stay in English."), C_DIM);
}

static void click_language(int mx, int my) {
    int x = cx0(), y = cy0();
    for (int i = 0; i < i18n_count(); i++)
        if (inside(mx, my, x, y + 44 + i * 26 - 4, 300, 24)) {
            sx_cmd(NULL, 0, "sysconf language %s", i18n_code(i));
            ksnprintf(g_status, sizeof(g_status), "%s: %s", _("Language"), i18n_name(i));
            return;
        }
}

static void draw_keyboard(void) {
    int x = cx0(), y = cy0();
    label(x, y, _("Keyboard layout"), C_HEAD);
    label(x, y + 18, _("Choose how the keys of your keyboard are read:"), C_DIM);
    const char* cur = keyboard_layout_name();
    int per = kb_per_col(), colw = cw() / 2;
    for (int i = 0; i < keyboard_layout_count(); i++) {
        int rx = x + (i / per) * colw, ry = y + 44 + (i % per) * KB_ROW;
        const char* what = NULL;
        const char* name = keyboard_layout_at(i, &what);
        int on = cur && strcmp(cur, name) == 0;
        kbnav_add(&g_nav, rx, ry - 2, colw - 8, KB_ROW);
        radio_mark(rx, ry, on);
        gfx_draw_text_clip(rx + 22, ry + 3, _(what), colw - 30, on ? C_HEAD : C_TEXT, C_PANEL);
    }
    label(x, y + 50 + per * KB_ROW, _("AltGr: the right Alt key (or Ctrl+Alt)."), C_DIM);
    label(x, y + 66 + per * KB_ROW, _("Win+Space: English (US) and back to this layout."), C_DIM);
    int oy = y + 88 + per * KB_ROW, on = osk_button();
    label(x, oy, _("On-screen keyboard"), C_HEAD);
    kbnav_add(&g_nav, x, oy + 16, 320, 18);
    check_mark(x, oy + 18, on);
    label(x + 24, oy + 21, _("Show its button on the taskbar"), on ? C_HEAD : C_TEXT);
    button(x + 340, oy + 14, 180, osk_shown() ? _("Hide the keyboard") : _("Show the keyboard"), 0);
}

/* Screen, on any PC: the sizes the firmware offers, set by the boot loader
 * (from the next start on an installed system) */
#define BM_COL_W 150
static int  g_restart_pending;
static int bm_cols(void) { int c = cw() / BM_COL_W; return c < 1 ? 1 : c; }
static void bm_rect(int i, int* x, int* y) {     /* i = 0: automatic, then the modes */
    *x = cx0() + (i % bm_cols()) * BM_COL_W;
    *y = cy0() + 64 + (i / bm_cols()) * 22;
}

static void draw_screen_boot(void) {
    int x = cx0(), y = cy0();
    label(x, y, _("Screen resolution"), C_HEAD);
    const fb_info_t* fi = sx_screen();
    char line[112], saved[24] = "";
    ksnprintf(line, sizeof(line), _("Now: %u x %u"), fi ? fi->width : 0, fi ? fi->height : 0);
    label(x, y + 18, line, C_DIM);
    display_mode_t modes[48];
    int n = display_boot_modes(modes, 48);
    if (!n) {
        label(x, y + 44, _("This display keeps the size it was started with: the boot loader"), C_DIM);
        label(x, y + 60, _("gave no list of sizes (started by another loader)."), C_DIM);
        return;
    }
    cfg_get(CFG_SETTINGS, "boot_resolution", saved, sizeof(saved));
    int installed = fsdisk_is_installed();
    label(x, y + 40, installed ? _("Choose a size; it is used from the next start:")
                               : _("The sizes this computer offers:"), C_TEXT);
    for (int i = 0; i <= n; i++) {
        int bx, by;
        bm_rect(i, &bx, &by);
        if (by + 20 > g_win.y + g_win.h - 60) break;
        char nm[32], val[24];
        if (i == 0) { kstrlcpy(nm, _("Automatic"), sizeof(nm)); kstrlcpy(val, "auto", sizeof(val)); }
        else {
            ksnprintf(val, sizeof(val), "%dx%d", modes[i - 1].w, modes[i - 1].h);
            int now = fi && modes[i - 1].w == (int)fi->width && modes[i - 1].h == (int)fi->height;
            ksnprintf(nm, sizeof(nm), "%d x %d%s", modes[i - 1].w, modes[i - 1].h, now ? " *" : "");
        }
        int on = installed && (saved[0] ? !strcmp(saved, val) : i == 0);
        radio(bx, by, on);
        label(bx + 22, by + 3, nm, on ? C_HEAD : C_TEXT);
    }
    int ry = g_win.y + g_win.h - 54;
    label(x, ry - 16, _("* the size now"), C_DIM);
    if (g_restart_pending) button(x, ry, 130, _("Restart now"), 1);
    else if (!installed) label(x, ry + 4, _("Banana Boot menu: Left / Right changes the screen size."), C_DIM);
}

static void click_screen_boot(int mx, int my) {
    display_mode_t modes[48];
    int n = display_boot_modes(modes, 48);
    int ry = g_win.y + g_win.h - 54;
    if (g_restart_pending && inside(mx, my, cx0(), ry, 130, 20)) { shell_power(1); return; }
    for (int i = 0; i <= n; i++) {
        int bx, by;
        bm_rect(i, &bx, &by);
        if (!inside(mx, my, bx, by - 3, BM_COL_W - 4, 20)) continue;
        int w = i ? modes[i - 1].w : 0, h = i ? modes[i - 1].h : 0;
        kstrlcpy(g_status, _("Saving the boot settings..."), sizeof(g_status));
        int rc = display_set_boot_mode(w, h);
        if (rc == 0) {
            if (i) ksnprintf(g_status, sizeof(g_status), _("%d x %d from the next start"), w, h);
            else kstrlcpy(g_status, _("Automatic size from the next start"), sizeof(g_status));
            g_restart_pending = 1;
        } else if (rc == -2) {
            kstrlcpy(g_status, _("Live CD: choose the size in the Banana Boot menu (Left / Right)"), sizeof(g_status));
        } else {
            kstrlcpy(g_status, _("Could not write the boot settings to the disk"), sizeof(g_status));
        }
        return;
    }
}

/* ── Themes: the desktop's colours (gui/theme.c) ── */
#define TCARD_W 132
#define TCARD_H 96
static int tcards_per_row(void) { int n = (cw() + 10) / (TCARD_W + 10); return n < 1 ? 1 : n; }
static void tcard_rect(int i, int* x, int* y) {
    int per = tcards_per_row();
    *x = cx0() + (i % per) * (TCARD_W + 10);
    *y = cy0() + 36 + (i / per) * (TCARD_H + 10);
}

/* a small window in the theme's own colours (not through TC: what it will look like) */
static void theme_preview(int x, int y, int w, int h, const theme_t* t) {
    const uint32_t* s = t->shade;
    gfx_fill_rect(x, y, w, h, s[TH_SHADOW]);
    gfx_fill_rect(x + 1, y + 1, w - 2, h - 2, s[TH_SURFACE]);
    gfx_fill_rect(x + 1, y + 1, w - 2, 12, s[TH_RAISED]);                 /* the title bar */
    gfx_fill_rect(x + 5, y + 5, 30, 3, s[TH_TEXT]);
    gfx_fill_rect(x + w - 10, y + 4, 6, 6, TC(0xC04040));
    gfx_fill_rect(x + 5, y + 17, w / 3, h - 30, s[TH_BASE]);             /* a list */
    for (int k = 0; k < 3; k++) gfx_fill_rect(x + 8, y + 21 + k * 7, w / 3 - 10, 2, k ? s[TH_DIM] : s[TH_TEXT]);
    gfx_fill_rect(x + w / 3 + 10, y + 19, w - w / 3 - 16, 2, s[TH_TEXT]);
    gfx_fill_rect(x + w / 3 + 10, y + 26, w - w / 3 - 30, 2, s[TH_DIM]);
    gfx_fill_rect(x + w / 3 + 10, y + h - 24, 34, 10, t->accent);         /* a button */
    gfx_fill_rect(x + 1, y + h - 9, w - 2, 8, s[TH_BASE]);                /* the taskbar */
    gfx_fill_rect(x + 4, y + h - 7, 4, 4, t->accent);
    gfx_fill_rect(x + 1, y + h - 10, w - 2, 1, s[TH_LINE]);
}

static void draw_themes(void) {
    int x = cx0(), y = cy0();
    label(x, y, _("Themes"), C_HEAD);
    int n = theme_count(), cur = theme_current();
    for (int i = 0; i < n; i++) {
        int tx, ty;
        tcard_rect(i, &tx, &ty);
        if (ty + TCARD_H > g_win.y + g_win.h - 60) break;
        const theme_t* t = theme_get(i);
        kbnav_add(&g_nav, tx, ty, TCARD_W, TCARD_H);
        theme_preview(tx, ty, TCARD_W, TCARD_H - 18, t);
        if (i == cur) {                             /* the one in use: an accent ring */
            gfx_round_frame(tx - 3, ty - 3, TCARD_W + 6, TCARD_H - 12, 6, C_ACCENT, C_ACCENT);
            theme_preview(tx, ty, TCARD_W, TCARD_H - 18, t);
        }
        char nm[20];
        kstrlcpy(nm, t->name, sizeof(nm));
        label(tx + (TCARD_W - gfx_text_width(nm)) / 2, ty + TCARD_H - 12, nm, i == cur ? C_HEAD : C_TEXT);
    }
    int by = g_win.y + g_win.h - 50;
    int iw = bw(_("Install theme..."), 128), sw = bw(_("Save a copy"), 128);
    button(x, by, iw, _("Install theme..."), 0);
    button(x + iw + 8, by, sw, _("Save a copy"), 0);
    label(x + iw + sw + 20, by + 6, _("make your own: sdk/themes"), C_DIM);
}

static int is_theme_file(const char* n) {
    int l = (int)strlen(n);
    return (l > 6 && !strcasecmp(n + l - 6, ".theme")) || (l > 7 && !strcasecmp(n + l - 7, ".btheme"));
}

static void theme_chosen(const char* path) {
    char err[96];
    int i = theme_install(path, err, sizeof(err));
    if (i < 0) { ksnprintf(g_status, sizeof(g_status), _("Theme: %s"), err); g_gen++; return; }
    theme_apply(i);
    ksnprintf(g_status, sizeof(g_status), _("Installed and applied: %s"), theme_get(i)->name);
    g_gen++;
}

static void click_themes(int mx, int my) {
    int n = theme_count();
    for (int i = 0; i < n; i++) {
        int tx, ty;
        tcard_rect(i, &tx, &ty);
        if (inside(mx, my, tx, ty, TCARD_W, TCARD_H)) {
            theme_apply(i);
            ksnprintf(g_status, sizeof(g_status), _("Theme: %s"), theme_get(i)->name);
            return;
        }
    }
    int x = cx0(), by = g_win.y + g_win.h - 50;
    int iw = bw(_("Install theme..."), 128), sw = bw(_("Save a copy"), 128);
    if (inside(mx, my, x, by, iw, 20)) {
        fc_open(_("Choose a theme to install (.theme, .btheme)"), fs_home_join("/Downloads"), is_theme_file, theme_chosen);
        return;
    }
    if (inside(mx, my, x + iw + 8, by, sw, 20)) {
        char path[96];
        const theme_t* t = theme_get(theme_current());
        ksnprintf(path, sizeof(path), "%s/Documents/%s.theme", fs_home_path(), t ? t->name : "my");
        for (char* p = path + 23; *p; p++) if (*p == ' ') *p = '-';
        fs_mkdir_p(fs_home_join("/Documents"));
        if (theme_export(theme_current(), NULL, path) == 0) ksnprintf(g_status, sizeof(g_status), _("Saved %s - edit it, then Install"), path);
        else ksnprintf(g_status, sizeof(g_status), _("Could not write %s"), path);
    }
}

/* Taskbar: how the windows' buttons look */
static const char* const TB_STYLES[3] = { N_("Icons and titles"), N_("Icons only"), N_("Titles only") };
static void draw_taskbar_page(void) {
    int x = cx0(), y = cy0();
    label(x, y, _("Taskbar buttons"), C_HEAD);
    label(x, y + 18, _("How the open windows show on the taskbar:"), C_DIM);
    int cur = gui_taskbar_style();
    for (int i = 0; i < 3; i++) {
        int ry = y + 44 + i * ITEM_H;
        kbnav_add(&g_nav, x, ry - 2, 260, 18);
        radio_mark(x, ry, i == cur);
        label(x + 24, ry + 3, _(TB_STYLES[i]), i == cur ? C_HEAD : C_TEXT);
        /* a small preview */
        int px = x + 200, py = ry - 2;
        gfx_fill_rect(px, py, 110, 18, TC(0x192026));
        if (i != 2) gfx_fill_rect(px + (i == 1 ? 10 : 4), py + 4, 10, 10, TC(0xD0A030));
        if (i != 1) gfx_fill_rect(px + (i == 2 ? 6 : 18), py + 8, 70, 2, TC(0xE8EEF6));
    }
    /* the virtual desktops' buttons */
    int dy = y + 44 + 3 * ITEM_H + 16, on = gui_taskbar_desks();
    kbnav_add(&g_nav, x, dy - 2, 300, 18);
    check_mark(x, dy, on);
    label(x + 24, dy + 3, _("Show the virtual desktop buttons (1 2 3 4)"), on ? C_HEAD : C_TEXT);
    label(x + 24, dy + 19, _("Hidden, Win+Ctrl+Left / Right still switch desktops"), C_DIM);
    int py = dy + 46;
    label(x, py, _("Pinned apps"), C_HEAD);
    label(x, py + 20, _("Right-click a window's taskbar button or an"), C_DIM);
    label(x, py + 36, _("app's desktop icon: Pin to taskbar."), C_DIM);
    label(x, py + 52, _("Right-click a pinned app to unpin it."), C_DIM);
}

/* Screen: the resolution */
static void draw_screen(void) {
    if (!display_can_change()) { draw_screen_boot(); return; }
    int x = cx0(), y = cy0();
    label(x, y, _("Screen resolution"), C_HEAD);
    const fb_info_t* fi = sx_screen();
    char line[96];
    ksnprintf(line, sizeof(line), _("Now: %u x %u"), fi ? fi->width : 0, fi ? fi->height : 0);
    label(x, y + 18, line, C_DIM);
    display_mode_t modes[16];
    int n = display_modes(modes, 16);
    for (int i = 0; i < n; i++) {
        int ry = y + 44 + i * ITEM_H;
        int on = fi && modes[i].w == (int)fi->width && modes[i].h == (int)fi->height;
        kbnav_add(&g_nav, x, ry - 2, 200, 18);
        char nm[32];
        ksnprintf(nm, sizeof(nm), "%d x %d", modes[i].w, modes[i].h);
        radio_mark(x, ry, on);
        label(x + 24, ry + 3, nm, on ? C_HEAD : C_TEXT);
    }
}

/* Startup: what starts at boot (/etc/rc.conf), and the SSH password */
#define SU_ROW_H 34
static char g_pw[2][64];
static int  g_pw_focus = -1;        /* the password field being typed in, or -1 */

static int rc_on(const char* name) { int port, run; return sx_svc(name, &port, &run); }
static uint16_t rc_port(const char* name, uint16_t def) { int port = 0, run; sx_svc(name, &port, &run); return port ? (uint16_t)port : def; }
/* the same keys `httpd boot on` / `sshd boot on` write (sysadm service) */
static void rc_set(const char* name, int on, uint16_t port) { (void)port; sx_svc_boot(name, on); }

static void check_mark(int x, int y, int on) {
    if (on) {                                   /* the accent, a white tick */
        gfx_round_rect(x - 1, y - 1, 16, 16, 4, C_ACCENT);
        int bx = x * 16, by = y * 16;
        gfx_line_aa16(bx + 3 * 16, by + 7 * 16 + 8, bx + 6 * 16, by + 10 * 16 + 8, 0x00FFFFFFu);
        gfx_line_aa16(bx + 3 * 16, by + 8 * 16, bx + 6 * 16, by + 11 * 16, 0x00FFFFFFu);
        gfx_line_aa16(bx + 6 * 16, by + 10 * 16 + 8, bx + 11 * 16, by + 3 * 16 + 8, 0x00FFFFFFu);
        gfx_line_aa16(bx + 6 * 16, by + 11 * 16, bx + 11 * 16 + 8, by + 4 * 16, 0x00FFFFFFu);
    } else {
        gfx_round_frame(x - 1, y - 1, 16, 16, 4, C_FIELD, TC(0x5A6578));
    }
}
static void checkbox(int x, int y, int on) {
    kbnav_add(&g_nav, x, y, 14, 14);
    check_mark(x, y, on);
}

#define SU_ROWS 5
#define SU_FX   96                               /* where the password fields begin */
static void su_rows(int y, int* ry) { for (int i = 0; i < SU_ROWS; i++) ry[i] = y + 44 + i * SU_ROW_H; }
static int  su_pw_y(int y) { return y + 44 + SU_ROWS * SU_ROW_H + 14; }

static void draw_startup(void) {
    int x = cx0(), y = cy0(), w = cw();
    label(x, y, _("Startup"), C_HEAD);
    label(x, y + 18, _("Started by themselves when Banana OS boots:"), C_DIM);
    int ry[SU_ROWS];
    su_rows(y, ry);
    char line[96];

    /* auto-login: the login screen's switch, the other way round */
    checkbox(x, ry[4], !login_required());
    label(x + 24, ry[4] + 3, passwd_is_set(me_name()) ? _("Log in automatically (no password asked at boot)")
                                                        : _("Log in automatically (always: no password is set)"), C_TEXT);

    checkbox(x, ry[0], rc_on("desktop"));
    label(x + 24, ry[0] + 3, _("Desktop (start the GUI instead of the text console)"), C_TEXT);

    checkbox(x, ry[1], rc_on("httpd"));
    ksnprintf(line, sizeof(line), _("Web server (httpd), port %u"), rc_port("httpd", 80));
    label(x + 24, ry[1] + 3, line, C_TEXT);
    label(x + w - 170, ry[1] + 3, httpd_running() ? _("running") : _("stopped"), httpd_running() ? TC(0x80E080) : C_DIM);
    button(x + w - 90, ry[1] - 3, 86, httpd_running() ? _("Stop") : _("Start now"), 0);

    checkbox(x, ry[2], rc_on("sshd"));
    ksnprintf(line, sizeof(line), _("SSH server (sshd), port %u"), rc_port("sshd", 22));
    label(x + 24, ry[2] + 3, line, C_TEXT);
    label(x + w - 170, ry[2] + 3, sshd_running() ? _("running") : _("stopped"), sshd_running() ? TC(0x80E080) : C_DIM);
    button(x + w - 90, ry[2] - 3, 86, sshd_running() ? _("Stop") : _("Start now"), 0);

    checkbox(x, ry[3], rc_on("rdpd"));
    ksnprintf(line, sizeof(line), _("Remote Desktop (rdpd), port %u"), rc_port("rdpd", 3389));
    label(x + 24, ry[3] + 3, line, C_TEXT);
    label(x + w - 170, ry[3] + 3, rdpd_running() ? _("running") : _("stopped"), rdpd_running() ? TC(0x80E080) : C_DIM);
    button(x + w - 90, ry[3] - 3, 86, rdpd_running() ? _("Stop") : _("Start now"), 0);

    /* the password */
    int py = su_pw_y(y);
    label(x, py, _("Your password (the login, administrator rights, SSH, RDP)"), C_HEAD);
    int set = passwd_is_set(me_name());
    label(x, py + 18, set ? _("A password is set.") : _("No password yet: the SSH server will not start without one."),
          set ? C_DIM : TC(0xFFC060));
    static const char* const NAMES[2] = { N_("New:"), N_("Again:") };
    for (int f = 0; f < 2; f++) {
        int fy = py + 42 + f * 26;
        label(x, fy + 4, _(NAMES[f]), C_TEXT);
        bevel(x + SU_FX, fy, 200, 20, TC(0x141920), TC(0x10141C), g_pw_focus == f ? C_ACCENT : TC(0x404B5C));
        int n = u8_cols(g_pw[f], (int)strlen(g_pw[f]));
        char stars[40];
        int k = 0;
        for (; k < n && k < 24; k++) stars[k] = '*';
        stars[k] = 0;
        gfx_draw_text(x + SU_FX + 6, fy + 6, stars, C_TEXT, TC(0x141920));
        if (g_pw_focus == f && (timer_ms() / 500) % 2 == 0) gfx_fill_rect(x + SU_FX + 6 + k * 8, fy + 4, 2, 12, C_TEXT);
    }
    button(x + SU_FX + 212, py + 42, 120, set ? _("Change") : _("Set password"), 0);

    label(x, py + 106, fsdisk_is_installed()
          ? _("Kept on the installed disk (saved automatically).")
          : _("Live session: run `install` to keep these after a reboot."), C_DIM);
}

static void su_submit_password(void) {
    if ((int)strlen(g_pw[0]) < PASSWD_MIN) {
        ksnprintf(g_status, sizeof(g_status), _("The password needs at least %d characters"), PASSWD_MIN);
    } else if (strcmp(g_pw[0], g_pw[1]) != 0) {
        kstrlcpy(g_status, _("The two passwords are not the same"), sizeof(g_status));
    } else if (passwd_is_set(me_name())) {
        kstrlcpy(g_status, _("Change it on the Users page (your current password is asked there)"), sizeof(g_status));
    } else if (sx_passwd_self("", g_pw[0], g_status, sizeof(g_status)) != 0) {
    } else {
        kstrlcpy(g_status, fsdisk_is_installed() ? _("Password saved") : _("Password saved (until reboot: not installed)"),
                 sizeof(g_status));
    }
    memset(g_pw, 0, sizeof(g_pw));
    g_pw_focus = -1;
}

static void click_startup(int mx, int my) {
    int x = cx0(), y = cy0(), w = cw();
    int ry[SU_ROWS];
    su_rows(y, ry);
    char err[96];
    err[0] = 0;
    /* Start / Stop now */
    if (inside(mx, my, x + w - 90, ry[1] - 3, 86, 20)) {
        if (httpd_running()) { httpd_stop(); kstrlcpy(g_status, _("Web server stopped"), sizeof(g_status)); }
        else if (httpd_start(rc_port("httpd", 80), err, sizeof(err)) == 0) kstrlcpy(g_status, _("Web server started"), sizeof(g_status));
        else ksnprintf(g_status, sizeof(g_status), "httpd: %s", err);
        return;
    }
    if (inside(mx, my, x + w - 90, ry[2] - 3, 86, 20)) {
        if (sshd_running()) { sshd_stop(); kstrlcpy(g_status, _("SSH server stopped"), sizeof(g_status)); }
        else if (sshd_start(rc_port("sshd", 22), err, sizeof(err)) == 0) kstrlcpy(g_status, _("SSH server started"), sizeof(g_status));
        else ksnprintf(g_status, sizeof(g_status), "sshd: %s", err);
        return;
    }
    if (inside(mx, my, x + w - 90, ry[3] - 3, 86, 20)) {
        if (rdpd_running()) { rdpd_stop(); kstrlcpy(g_status, _("Remote Desktop server stopped"), sizeof(g_status)); }
        else {
            kstrlcpy(g_status, _("Starting the Remote Desktop server (first start makes a key)..."), sizeof(g_status));
            if (rdpd_start(rc_port("rdpd", 3389), err, sizeof(err)) == 0) kstrlcpy(g_status, _("Remote Desktop server started"), sizeof(g_status));
            else ksnprintf(g_status, sizeof(g_status), "rdpd: %s", err);
        }
        return;
    }
    /* the boot switches */
    if (inside(mx, my, x, ry[0] - 4, w - 100, 24)) {
        int on = !rc_on("desktop");
        rc_set("desktop", on, 0);
        kstrlcpy(g_status, on ? _("The desktop starts at boot") : _("Boots to the text console"), sizeof(g_status));
        return;
    }
    if (inside(mx, my, x, ry[1] - 4, w - 180, 24)) {
        int on = !rc_on("httpd");
        rc_set("httpd", on, rc_port("httpd", 80));
        kstrlcpy(g_status, on ? _("The web server starts at boot") : _("The web server no longer starts at boot"), sizeof(g_status));
        return;
    }
    if (inside(mx, my, x, ry[2] - 4, w - 180, 24)) {
        int on = !rc_on("sshd");
        rc_set("sshd", on, rc_port("sshd", 22));
        kstrlcpy(g_status, !on ? _("The SSH server no longer starts at boot")
                 : users_any_password() ? _("The SSH server starts at boot")
                 : _("The SSH server starts at boot (set a password below)"), sizeof(g_status));
        return;
    }
    if (inside(mx, my, x, ry[3] - 4, w - 180, 24)) {
        int on = !rc_on("rdpd");
        rc_set("rdpd", on, rc_port("rdpd", 3389));
        kstrlcpy(g_status, !on ? _("The Remote Desktop server no longer starts at boot")
                 : passwd_is_set(me_name()) ? _("The Remote Desktop server starts at boot")
                 : _("The Remote Desktop server starts at boot (set a password below)"), sizeof(g_status));
        return;
    }
    if (inside(mx, my, x, ry[4] - 4, w - 100, 24)) {
        if (!passwd_is_set(me_name())) {
            kstrlcpy(g_status, _("No password is set: Banana OS always logs in by itself"), sizeof(g_status));
            return;
        }
        int ask = !login_enabled();
        login_set_enabled(ask);
        kstrlcpy(g_status, ask ? _("The password is asked at boot") : _("Logs in automatically at boot (the lock screen still asks)"),
                 sizeof(g_status));
        return;
    }
    /* the password fields and button */
    int py = su_pw_y(y);
    g_pw_focus = -1;
    for (int f = 0; f < 2; f++)
        if (inside(mx, my, x + SU_FX, py + 42 + f * 26, 200, 20)) { g_pw_focus = f; return; }
    if (inside(mx, my, x + SU_FX + 212, py + 42, 120, 20)) su_submit_password();
}

/* typing into the password fields */
static void draw_power(void) {
    int x=cx0(),y=cy0();char line[160];
    laptop_info_t p;laptop_get_info(&p);
    label(x,y,_("Power & USB-C"),C_HEAD);
    label(x,y+24,(p.runtime || p.battery_count || p.ac_present || p.brightness>=0 || p.lid>=0)?_("Firmware power services ready"):_("Firmware power information unavailable"),C_DIM);
    ksnprintf(line,sizeof(line),_("AC power: %s   Lid: %s"),!p.ac_present?_("not reported"):p.ac_online?_("connected"):_("disconnected"),
              p.lid<0?_("not reported"):p.lid?_("open"):_("closed"));
    label(x,y+44,line,C_TEXT);
    label(x,y+72,_("Battery"),C_HEAD);
    if(p.battery_count>1) button(x+cw()-110,y+68,110,_("Next battery"),0);
    if(!p.battery_count) label(x,y+96,_("No battery reported by the firmware."),C_DIM);
    else {
        laptop_battery_t* b=&p.batteries[g_power_battery%(unsigned)p.battery_count];
        if(!b->present) label(x,y+96,_("Battery absent"),C_DIM);
        else if(!b->valid) label(x,y+96,_("Battery telemetry unavailable"),C_DIM);
        else {
            ksnprintf(line,sizeof(line),"%d%% - %s%s%s%s",b->percent,b->state&2?_("Charging"):b->state&1?_("On battery"):_("Idle"),b->state&4?" (":"",b->state&4?_("Critical"):"",b->state&4?")":"");
            label(x,y+96,line,C_TEXT);
            ksnprintf(line,sizeof(line),"%s  |  %u / %u %s",b->model,b->remaining,b->full,b->unit?"mAh":"mWh");
            label(x,y+116,line,C_DIM);
            if(b->minutes>=0) {
                ksnprintf(line,sizeof(line),_("Estimated time remaining: %d h %d min"),b->minutes/60,b->minutes%60);
                label(x,y+136,line,C_DIM);
            }
        }
    }
    int current=gpu_backlight(-1);
    ksnprintf(line,sizeof(line),current>=0?_("Screen brightness: %d%%"):_("Screen brightness: unavailable"),current);
    label(x,y+172,line,C_HEAD);
    if(current>=0) {
        button(x,y+198,80,_("Dimmer"),0);button(x+90,y+198,80,_("Brighter"),0);
        if(p.brightness_pending) label(x+184,y+202,_("Applying..."),C_DIM);
    }
    label(x,y+246,_("USB-C Power Delivery"),C_HEAD);
    ucsi_t* u=&p.usbc;
    if(!u->ready) { label(x,y+272,_("No compatible USB-C firmware interface."),C_DIM);return; }
    if(u->num_ports>1) button(x+cw()-90,y+242,90,_("Next port"),0);
    unsigned port=g_power_port%u->num_ports;ucsi_port_t* c=&u->ports[port];
    if(!c->valid || u->failed) ksnprintf(line,sizeof(line),_("Port %u: status unavailable"),port+1);
    else if(!c->connected) ksnprintf(line,sizeof(line),_("Port %u: disconnected"),port+1);
    else ksnprintf(line,sizeof(line),_("Port %u: %s"),port+1,c->source?_("Supplying power"):_("Receiving power"));
    label(x,y+272,line,C_TEXT);
    if(c->valid && c->connected && !u->failed) {
        label(x,y+294,c->mode==3?_("USB Power Delivery active"):c->mode==4?_("Type-C current: 1.5 A"):c->mode==5?_("Type-C current: 3 A"):_("USB / Battery Charging power"),C_TEXT);
        if(c->contract_valid) {
            if(c->millivolts) ksnprintf(line,sizeof(line),_("Contract: %u.%02u W (%u mV, %u mA)"),c->milliwatts/1000,c->milliwatts%1000/10,c->millivolts,c->milliamps);
            else ksnprintf(line,sizeof(line),_("Contract: %u mW"),c->milliwatts);
            label(x,y+316,line,C_TEXT);
        } else if(c->mode==3) label(x,y+316,_("Contract details not reported"),C_DIM);
        label(x,y+338,c->charging==1?_("Battery charging normally"):c->charging==2?_("Slow charging"):c->charging==3?_("Trickle charging"):_("Battery not charging"),C_DIM);
    }
    if(u->last_error) {
        const char* reason=sx_usbc_error();
        ksnprintf(line,sizeof(line),_("Last USB-C error: %s"),reason);
        label(x,y+364,line,C_DIM);
    } else label(x,y+364,_("Power negotiation is managed by the controller."),C_DIM);
}

/* Wi-Fi uses the same station core as the CLI; passwords are masked,
 * held only while editing and wiped on submit/page change/close. */
static int g_wifi_index,g_wifi_page,g_wifi_ap=-1,g_wifi_focus;
static char g_wifi_password[65];
static wifi_radio_t* g_wifi_last;
static wifi_ap_t g_wifi_selected;
static void wifi_clear_password(void) {
    volatile char* p=g_wifi_password;
    for(unsigned i=0;i<sizeof(g_wifi_password);i++) p[i]=0;
    g_wifi_focus=0;
}
static wifi_radio_t* settings_use_radio(wifi_radio_t* r) {
    if(r!=g_wifi_last) {
        wifi_clear_password();g_wifi_ap=-1;g_wifi_page=0;g_wifi_last=r;
    }
    return r;
}
static wifi_radio_t* settings_radio(void) {
    if (g_wifi_index >= sx_radios()) g_wifi_index = 0;
    return settings_use_radio(sx_radio(g_wifi_index));
}
static void wifi_display_name(const wifi_ap_t* ap,char name[33]) {
    for(unsigned i=0;i<ap->ssid_len;i++) name[i]=ap->ssid[i]>=32 && ap->ssid[i]<127?(char)ap->ssid[i]:'?';
    name[ap->ssid_len]=0;
}
static void settings_wifi_connect(void) {
    wifi_radio_t* r=settings_radio();
    if(!r || g_wifi_ap<0 || g_wifi_ap>=r->nap) {
        kstrlcpy(g_status,_("Select a scanned network first"),sizeof(g_status));return;
    }
    wifi_ap_t ap=r->aps[g_wifi_ap];
    if(memcmp(ap.bssid,g_wifi_selected.bssid,6) || ap.ssid_len!=g_wifi_selected.ssid_len ||
       memcmp(ap.ssid,g_wifi_selected.ssid,ap.ssid_len)) {
        wifi_clear_password();g_wifi_ap=-1;
        kstrlcpy(g_status,_("Network changed; select it again"),sizeof(g_status));return;
    }
    int rc=sx_wifi_connect(r,&ap,g_wifi_password);
    wifi_clear_password();
    kstrlcpy(g_status,rc?_("Cannot join: disconnect first, check password/security, or scan again"):
             _("Joining the selected network..."),sizeof(g_status));
}
static int settings_wifi_key(char c) {
    if(g_page!=PG_WIFI || !g_wifi_focus) return 0;
    unsigned n=(unsigned)strlen(g_wifi_password);
    if(c=='\n') settings_wifi_connect();
    else if(c==27) wifi_clear_password();
    else if(c=='\t') { g_wifi_focus=0;g_nav.shown=1; }
    else if(c=='\b') { if(n) g_wifi_password[n-1]=0; }
    else if((unsigned char)c>=32 && (unsigned char)c<127 && n<64) {
        g_wifi_password[n]=c;g_wifi_password[n+1]=0;
    }
    g_gen++;return 1;
}
static void draw_wifi(void) {
    int x=cx0(),y=cy0();char line[96];
    label(x,y,_("Wi-Fi"),C_HEAD);
    wifi_radio_t* r=settings_radio();
    if(!r) {
        label(x,y+30,_("No supported Wi-Fi radio detected."),C_TEXT);
        label(x,y+58,_("Initial driver: MediaTek MT7601U (experimental)"),C_DIM);
        label(x,y+82,_("Other requested radio drivers are still pending."),C_DIM);
        label(x,y+110,_("Use lsusb and dmesg to inspect a plugged-in card."),C_DIM);
        return;
    }
    ksnprintf(line,sizeof(line),"%s: %s",r->nd.ifname,_(wifi_state_name(r)));label(x,y+26,line,C_TEXT);
    button(x,y+50,90,_("Scan"),0);
    button(x+96,y+50,110,_("Next radio"),0);
    button(x+212,y+50,110,_("Disconnect"),0);
    label(x,y+84,_("Network"),C_DIM);label(x+226,y+84,_("Security"),C_DIM);
    button(x+cw()-92,y+78,42,"<",0);button(x+cw()-46,y+78,42,">",0);
    int maxpage=r->nap?(r->nap-1)/7:0;if(g_wifi_page>maxpage) g_wifi_page=maxpage;
    for(int row=0;row<7;row++) {
        int index=g_wifi_page*7+row;if(index>=r->nap) break;
        wifi_ap_t* ap=&r->aps[index];int yy=y+108+row*24;
        uint32_t bg=index==g_wifi_ap?C_SEL:((row&1)?TC(0x242D3A):TC(0x1F252E));
        gfx_fill_rect(x,yy,cw()-4,22,bg);kbnav_add(&g_nav,x,yy,cw()-4,22);
        char name[33];wifi_display_name(ap,name);name[26]=0;
        gfx_draw_text(x+5,yy+7,name,C_TEXT,bg);
        gfx_draw_text(x+226,yy+7,ap->wpa2?"WPA2":ap->privacy?_("Unsupported"):_("Not secured"),C_DIM,bg);
        ksnprintf(line,sizeof(line),"%d dBm",ap->rssi);gfx_draw_text(x+cw()-76,yy+7,line,C_DIM,bg);
    }
    label(x,y+300,_("Password:"),C_TEXT);
    kbnav_add(&g_nav,x+100,y+296,300,20);
    bevel(x+100,y+296,300,20,TC(0x141920),TC(0x10141C),g_wifi_focus?C_ACCENT:TC(0x404B5C));
    char stars[37];unsigned n=(unsigned)strlen(g_wifi_password);if(n>36) n=36;
    memset(stars,'*',n);stars[n]=0;gfx_draw_text(x+106,y+302,stars,C_TEXT,TC(0x141920));
    if(g_wifi_focus && (timer_ms()/500)%2==0) gfx_fill_rect(x+106+n*8,y+300,2,12,C_TEXT);
    int open=g_wifi_ap>=0 && g_wifi_ap<r->nap && !r->aps[g_wifi_ap].privacy;
    button(x,y+330,180,open?_("Connect (open)"):_("Connect (WPA2)"),0);
    label(x,y+364,_("2.4 GHz channels 1-11; WPA2-CCMP or explicit open."),C_DIM);
    label(x,y+386,_("Connection priority: Settings > Network."),C_DIM);
}
static void click_wifi(int mx,int my) {
    int x=cx0(),y=cy0();wifi_radio_t* r=settings_radio();if(!r) return;
    g_wifi_focus=0;
    if(inside(mx,my,x,y+50,90,20)) {
        wifi_clear_password();g_wifi_ap=-1;g_wifi_page=0;
        kstrlcpy(g_status,wifi_scan(r)?_("Disconnect before scanning, or wait for the current operation"):_("Scanning nearby networks..."),sizeof(g_status));
    } else if(inside(mx,my,x+96,y+50,110,20)) {
        wifi_clear_password();g_wifi_ap=-1;g_wifi_page=0;g_wifi_index++;
        (void)settings_radio();
    } else if(inside(mx,my,x+212,y+50,110,20)) {
        wifi_clear_password();wifi_disconnect(r);
    } else if(inside(mx,my,x+cw()-92,y+78,42,20)) {
        if(g_wifi_page>0) g_wifi_page--;
    } else if(inside(mx,my,x+cw()-46,y+78,42,20)) {
        if((g_wifi_page+1)*7<r->nap) g_wifi_page++;
    } else if(inside(mx,my,x+100,y+296,300,20)) g_wifi_focus=1;
    else if(inside(mx,my,x,y+330,180,20)) settings_wifi_connect();
    else for(int row=0;row<7;row++) {
        int index=g_wifi_page*7+row;
        if(index<r->nap && inside(mx,my,x,y+108+row*24,cw()-4,22)) {
            wifi_clear_password();g_wifi_ap=index;g_wifi_selected=r->aps[index];g_wifi_focus=r->aps[index].privacy;break;
        }
    }
}

static int  search_key(char c);
static void search_focus(char first);

void settings_key(char c) {
    if (g_open && g_q_focus) { search_key(c); return; }     /* the search box has the keys */
    if (g_open && c == 11 && !fc_active()) { search_focus(0); return; }   /* Ctrl+K: search */
    if (settings_wifi_key(c)) return;
    if (!g_open) return;
    if (fc_active()) { fc_key(c); g_gen++; return; }
    if (g_page == PG_ABOUT && g_pc_focus) {
        int n = (int)strlen(g_pc_name);
        if (c == '\n') pc_submit();
        else if (c == 27) { kstrlcpy(g_pc_name, hostname_get(), sizeof(g_pc_name)); g_pc_focus = g_pc_dirty = 0; }
        else if (c == '\t') { g_pc_focus = 0; g_nav.shown = 1; g_nav.focus = PG_COUNT + (g_sleep_available ? 2 : 1); }
        else if (c == '\b') { if (n) { g_pc_name[n - 1] = 0; g_pc_dirty = 1; } }
        else if ((unsigned char)c >= 32 && (unsigned char)c < 127 && n < HOSTNAME_MAX) { g_pc_name[n] = c; g_pc_name[n + 1] = 0; g_pc_dirty = 1; }
        g_gen++;
        return;
    }
    if (users_key(c)) { g_gen++; return; }           /* the Users page's fields */
    if (ipf_key(c)) return;                          /* the manual address fields (Network) */
    if (fw_key(c)) return;                           /* a new rule (Firewall) */
    if (g_page != PG_STARTUP || g_pw_focus < 0) {
        if (c == 27) settings_close();              /* Esc closes, as in the other windows */
        else if (c == '/') search_focus(0);        /* /: search, as in many tools */
        else if ((unsigned char)c > 32 && (unsigned char)c < 127) search_focus(c);   /* typing: a search for it */
        return;
    }
    char* s = g_pw[g_pw_focus];
    int n = (int)strlen(s);
    if (c == '\n') { if (g_pw_focus == 0) g_pw_focus = 1; else su_submit_password(); }
    else if (c == '\t') g_pw_focus ^= 1;
    else if (c == 27) { memset(g_pw, 0, sizeof(g_pw)); g_pw_focus = -1; }
    else if (c == '\b') { if (n) u8_backspace(s, n); }
    else if ((unsigned char)c >= 32 && n < (int)sizeof(g_pw[0]) - 1) { s[n] = c; s[n + 1] = 0; }
    g_gen++;
}

/* Network: the card, how it gets its address - automatic (DHCP), or a
 * manual one typed here (IP address, subnet mask, gateway, DNS server: saved
 * in /etc/network.conf as `ifconfig` does) - and IPv6 */
static int  g_net_manual = -1;                   /* the form shown: -1 as the card is set up, 0 auto, 1 manual */
static int  g_ipf_focus = -1;                    /* the field being typed in */
static char g_ipf[4][16];                        /* IP address, subnet mask, gateway, DNS server */
static const char* const IPF_NAME[4] = { N_("IP address:"), N_("Subnet mask:"), N_("Gateway:"), N_("DNS server:") };
#define NET_FX   140                             /* where the fields begin */
static void net_line(int y, int f, const char* v) { label(cx0(), y, _(IPF_NAME[f]), C_TEXT); label(cx0() + NET_FX, y, v, C_TEXT); }
#define NET_LOW  (g_net_manual == 1 ? 250 : 220) /* IPv6's row */

/* the fields, filled from what the card has now */
static void ipf_fill(netif_t* nf) {
    ip4_t v[4] = { nf->ip, nf->netmask ? nf->netmask : IP4(255, 255, 255, 0), nf->gateway, nf->dns };
    for (int i = 0; i < 4; i++) {
        if (v[i] && (nf->configured || i == 1)) ip4_to_str(v[i], g_ipf[i]);
        else g_ipf[i][0] = 0;
    }
}

static void draw_network(void) {
    int x = cx0(), y = cy0();
    label(x, y, _("Network"), C_HEAD);
    label(x, y + 28, _("Priority:"), C_TEXT);
    int priority = netconf_priority();
    button(x + 110, y + 24, 80, _("Auto"), priority == NET_PRIORITY_AUTO);
    button(x + 196, y + 24, 110, _("Ethernet"), priority == NET_PRIORITY_ETHERNET);
    button(x + 312, y + 24, 100, _("Wi-Fi"), priority == NET_PRIORITY_WIFI);
    y += 32;
    netif_t* nf = net_if();
    char a[16], line[96];
    if (!nf || !nf->dev) {
        label(x, y + 24, _("No network card was found."), C_DIM);
        return;
    }
    if (g_net_manual < 0) { g_net_manual = !nf->dhcp; ipf_fill(nf); }
    ksnprintf(line, sizeof(line), _("Card: %s (%s)"), nf->dev->ifname, nf->dev->model ? nf->dev->model : nf->dev->name);
    label(x, y + 24, line, C_TEXT);
    /* A static address or an unexpired lease says nothing about the cable.
     * Drivers without a carrier callback cannot establish physical link. */
    int link = nf->dev->link_up ? nf->dev->link_up(nf->dev) != 0 : -1;
    ksnprintf(line, sizeof(line), _("Link: %s; IP: %s; cards: %d"),
              link < 0 ? _("unknown") : link ? _("up") : _("down"),
              nf->configured ? _("configured") : _("not configured"), net_device_count());
    label(x, y + 42, line, link == 1 && nf->configured ? TC(0x80E080) : TC(0xE0A060));
    if (nf->dhcp) ksnprintf(line, sizeof(line), _("Mode: DHCP (%s)"), _(dhcp_state_str()));
    else kstrlcpy(line, _("Mode: manual (static address)"), sizeof(line));
    label(x, y + 56, line, C_DIM);
    /* the address: automatic or manual */
    label(x, y + 78, _("Get an address:"), C_TEXT);
    button(x + NET_FX, y + 74, 150, _("Automatic (DHCP)"), g_net_manual == 0);
    button(x + NET_FX + 156, y + 74, 90, _("Manual"), g_net_manual == 1);
    if (g_net_manual == 0) {
        ip4_to_str(nf->ip, a);      net_line(y + 100, 0, nf->configured ? a : "-");
        ip4_to_str(nf->netmask, a); net_line(y + 116, 1, nf->configured ? a : "-");
        ip4_to_str(nf->gateway, a); net_line(y + 132, 2, nf->configured ? a : "-");
        ip4_to_str(nf->dns, a);     net_line(y + 148, 3, nf->configured ? a : "-");
        button(x, y + 176, 200, nf->dhcp ? _("Renew address (DHCP)") : _("Use automatic (DHCP)"), 0);
    } else {
        for (int f = 0; f < 4; f++) {
            int fy = y + 98 + f * 26;
            label(x, fy + 4, _(IPF_NAME[f]), C_TEXT);
            kbnav_add(&g_nav, x + NET_FX, fy, 160, 20);
            bevel(x + NET_FX, fy, 160, 20, TC(0x141920), TC(0x10141C), g_ipf_focus == f ? C_ACCENT : TC(0x404B5C));
            gfx_draw_text(x + NET_FX + 6, fy + 6, g_ipf[f], C_TEXT, TC(0x141920));
            if (g_ipf_focus == f && (timer_ms() / 500) % 2 == 0)
                gfx_fill_rect(x + NET_FX + 6 + gfx_text_width(g_ipf[f]), fy + 4, 2, 12, C_TEXT);
        }
        label(x + NET_FX + 170, y + 128, _("(gateway and DNS"), C_DIM);
        label(x + NET_FX + 170, y + 144, _(" may stay empty)"), C_DIM);
        button(x + NET_FX, y + 204, 100, _("Apply"), 1);
    }
    /* IPv6: off unless turned on here */
    int ly = y + NET_LOW;
    label(x, ly + 4, _("IPv6"), C_TEXT);
    button(x + 360, ly, 76, ipv6_enabled() ? _("On") : _("Off"), ipv6_enabled());
}

/* Apply: the manual address, at once and for the next boots */
static void ipf_apply(void) {
    netif_t* nf = net_if();
    ip4_t v[4] = { 0, 0, 0, 0 };
    for (int f = 0; f < 4; f++) {
        if (!g_ipf[f][0]) {
            if (f < 2) { ksnprintf(g_status, sizeof(g_status), "%s", f ? _("Type the subnet mask") : _("Type the IP address")); g_ipf_focus = f; return; }
            continue;
        }
        if (!str_to_ip4(g_ipf[f], &v[f])) {
            ksnprintf(g_status, sizeof(g_status), _("\"%s\" is not an address like 192.168.1.20"), g_ipf[f]);
            g_ipf_focus = f;
            return;
        }
    }
    if (!nf || !nf->dev) return;
    int disk = sx_net_static(v[0], v[1], v[2], v[3], g_status, sizeof(g_status));
    if (disk < 0) return;
    g_ipf_focus = -1;
    kstrlcpy(g_status, disk ? _("Address set, and kept for the next boots") : _("Address set (kept until the computer restarts)"), sizeof(g_status));
}

/* Firewall: on or off, its rules in order (each with a button that takes it out), the usual
 * ones a click each and any other typed as `firewall` takes it, and what was refused last */
#define FW_ROW 20
static char g_fw_text[120];
static const struct { const char* name; const char* order; int w; } FW_USUAL[] = {
    { "SSH", "limit in tcp 22", 50 }, { N_("Web server"), "allow in tcp 80", 96 }, { N_("Remote desktop"), "allow in tcp 3389", 128 },
};
static int fw_list_y(void) { return cy0() + 92; }
static int fw_rows(void) { int n = (g_win.y + g_win.h - FOOT_H - 170 - fw_list_y()) / FW_ROW; return n < 3 ? 3 : n; }
static void fw_clamp(const sx_fw_t* f) {
    if (g_fw_top > f->nrules - fw_rows()) g_fw_top = f->nrules - fw_rows();
    if (g_fw_top < 0) g_fw_top = 0;
}

static void draw_firewall(void) {
    int x = cx0(), y = cy0(), w = cw();
    const sx_fw_t* f = sx_firewall();
    label(x, y + 4, _("Firewall: refuses connections from outside"), C_TEXT);
    button(x + 360, y, 76, f->on ? _("On") : _("Off"), f->on);
    label(x, y + 32, _("Answer when others ping this computer"), C_TEXT);
    button(x + 360, y + 28, 76, f->ping ? _("On") : _("Off"), f->ping);

    int ly = fw_list_y(), rows = fw_rows();
    fw_clamp(f);
    label(x, ly - 18, _("Rules (the first that fits decides)"), C_DIM);
    bevel(x, ly - 2, w, rows * FW_ROW + 4, TC(0x141920), TC(0x10141C), TC(0x404B5C));
    if (!f->nrules) gfx_draw_text(x + 10, ly + 6, _("None: nobody can connect, programs can"), C_DIM, TC(0x141920));
    for (int r = 0; r < rows && g_fw_top + r < f->nrules; r++) {
        const char* t = f->rule[g_fw_top + r];
        gfx_draw_text_clip(x + 10, ly + r * FW_ROW + 6, t, w - 116, strncmp(t, "deny", 4) ? TC(0x80E080) : TC(0xE0A060), TC(0x141920));
        button(x + w - 92, ly + r * FW_ROW + 1, 84, _("Remove"), 0);
    }
    if (f->nrules > rows) {
        int th = rows * FW_ROW, kh = th * rows / f->nrules;
        gfx_fill_rect(x + w - 4, ly + (th - kh) * g_fw_top / (f->nrules - rows), 3, kh < 8 ? 8 : kh, TC(0x505D72));
    }

    int ay = ly + rows * FW_ROW + 14, bx = x + gfx_text_width(_("Let in:")) + 12;
    label(x, ay + 4, _("Let in:"), C_TEXT);
    for (int i = 0; i < (int)(sizeof(FW_USUAL) / sizeof(*FW_USUAL)); i++) { int fw = bw(_(FW_USUAL[i].name), FW_USUAL[i].w); button(bx, ay, fw, _(FW_USUAL[i].name), 0); bx += fw + 8; }
    kbnav_add(&g_nav, x, ay + 28, w - 96, 20);
    bevel(x, ay + 28, w - 96, 20, TC(0x141920), TC(0x10141C), g_fw_focus ? C_ACCENT : TC(0x404B5C));
    const char* s = g_fw_text;
    while (*s && gfx_text_width(s) > w - 116) s++;
    if (g_fw_text[0] || g_fw_focus) gfx_draw_text(x + 6, ay + 34, s, C_TEXT, TC(0x141920));
    else gfx_draw_text_clip(x + 6, ay + 34, "allow in tcp 5000-5010 from 192.168.1.0/24", w - 112, TC(0x6E7A8C), TC(0x141920));
    if (g_fw_focus && (timer_ms() / 500) % 2 == 0) gfx_fill_rect(x + 6 + gfx_text_width(s), ay + 32, 2, 12, C_TEXT);
    button(x + w - 88, ay + 28, 88, _("Add"), 1);

    label(x, ay + 60, f->nlog ? _("Refused last:") : _("Nothing was refused yet."), C_DIM);
    for (int i = 0; i < f->nlog && i < 4; i++) gfx_draw_text_clip(x, ay + 76 + i * 14, f->log[i], w, C_TEXT, C_PANEL);
}

static void fw_do(const char* order, const char* done) {
    char m[112];
    if (sx_fw_order(m, sizeof(m), order)) kstrlcpy(g_status, m, sizeof(g_status));
    else kstrlcpy(g_status, m[0] ? m : done, sizeof(g_status));
}

static void fw_add(void) {
    if (!g_fw_text[0]) { g_fw_focus = 1; return; }
    char m[112];
    if (sx_fw_order(m, sizeof(m), g_fw_text)) { kstrlcpy(g_status, m, sizeof(g_status)); g_fw_focus = 1; return; }
    kstrlcpy(g_status, _("Rule added"), sizeof(g_status));
    g_fw_text[0] = 0;
    g_fw_focus = 0;
}

static void click_firewall(int mx, int my) {
    int x = cx0(), y = cy0(), w = cw(), ly = fw_list_y(), rows = fw_rows(), ay = ly + rows * FW_ROW + 14, bx = x + gfx_text_width(_("Let in:")) + 12;
    const sx_fw_t* f = sx_firewall();
    g_fw_focus = 0;
    if (inside(mx, my, x + 360, y, 76, 20)) { fw_do(f->on ? "off" : "on", f->on ? _("Firewall off") : _("Firewall on")); return; }
    if (inside(mx, my, x + 360, y + 28, 76, 20)) { fw_do(f->ping ? "ping off" : "ping on", f->ping ? _("Pings are not answered") : _("Pings are answered")); return; }
    if (inside(mx, my, x + w - 92, ly, 84, rows * FW_ROW)) {
        int i = g_fw_top + (my - ly) / FW_ROW;
        if (i >= f->nrules) return;
        char o[176];                                  /* (by its words: the list may have changed meanwhile) */
        ksnprintf(o, sizeof(o), "delete %s", f->rule[i]);
        char* times = strstr(o, "  (");
        if (times) *times = 0;
        fw_do(o, _("Rule removed"));
        return;
    }
    for (int i = 0; i < (int)(sizeof(FW_USUAL) / sizeof(*FW_USUAL)); i++) {
        int fw = bw(_(FW_USUAL[i].name), FW_USUAL[i].w);
        if (inside(mx, my, bx, ay, fw, 20)) { fw_do(FW_USUAL[i].order, _("Rule added")); return; }
        bx += fw + 8;
    }
    if (inside(mx, my, x, ay + 28, w - 96, 20)) { g_fw_focus = 1; return; }
    if (inside(mx, my, x + w - 88, ay + 28, 88, 20)) fw_add();
}

static int fw_key(char c) {
    if (g_page != PG_FIREWALL || !g_fw_focus) return 0;
    int n = (int)strlen(g_fw_text);
    if (c == '\n') fw_add();
    else if (c == 27 || c == '\t') g_fw_focus = 0;
    else if (c == '\b') { if (n) g_fw_text[n - 1] = 0; }
    else if ((unsigned char)c >= 32 && (unsigned char)c < 127 && n < (int)sizeof(g_fw_text) - 1) { g_fw_text[n] = c; g_fw_text[n + 1] = 0; }
    g_gen++;
    return 1;
}

/* typing in the address fields: digits and dots, Tab / Enter to the next, Enter on the last applies */
static int ipf_key(char c) {
    if (g_page != PG_NETWORK || g_net_manual != 1 || g_ipf_focus < 0) return 0;
    char* s = g_ipf[g_ipf_focus];
    int n = (int)strlen(s);
    if (c == '\t') g_ipf_focus = (g_ipf_focus + 1) % 4;
    else if (c == '\n') { if (g_ipf_focus < 3) g_ipf_focus++; else ipf_apply(); }
    else if (c == 27) g_ipf_focus = -1;
    else if (c == '\b') { if (n) s[n - 1] = 0; }
    else if (((c >= '0' && c <= '9') || c == '.') && n < 15) { s[n] = c; s[n + 1] = 0; }
    g_gen++;
    return 1;
}

/* Date & time: the clock set by hand (- / + on each part), what the
 * computer's clock keeps, and the time zone (a list that scrolls) */
static const char* const MON[12] = { N_("January"), N_("February"), N_("March"), N_("April"), N_("May"), N_("June"), N_("July"),
                                     N_("August"), N_("September"), N_("October"), N_("November"), N_("December") };
#define TZ_ROW 18
static int g_tz_top = -1;                        /* the first zone shown (-1: the current one's page) */

static void step_rect(int row, int col, int* bx, int* by) { *bx = cx0() + 52 + col * 132; *by = cy0() + 96 + row * 26; }
static int  tz_list_y(void) { return cy0() + 200; }
static int  tz_rows(void) { int n = (g_win.y + g_win.h - 34 - tz_list_y()) / TZ_ROW; return n < 1 ? 1 : n; }

static void draw_time(void) {
    int x = cx0(), y = cy0();
    label(x, y, _("Date & time"), C_HEAD);
    rtc_datetime_t t;
    char line[128];
    uint32_t utc = rtc_now_utc();
    int ok = sx_read_datetime(&t) == 0 && t.month >= 1 && t.month <= 12;
    if (ok) {
        static const char* const WD[7] = { N_("Sunday"), N_("Monday"), N_("Tuesday"), N_("Wednesday"), N_("Thursday"), N_("Friday"), N_("Saturday") };
        ksnprintf(line, sizeof(line), "%02u:%02u:%02u", t.hour, t.minute, t.second);
        gfx_draw_text_scaled(x, y + 20, 2, line, C_HEAD, C_PANEL);   /* (the time, large) */
        ksnprintf(line, sizeof(line), "%s %u %s %u", _(WD[(rtc_now() / 86400u + 4u) % 7u]), t.day, _(MON[t.month - 1]), t.year);
        label(x, y + 52, line, C_TEXT);
    } else {
        label(x, y + 28, _("The clock could not be read."), C_DIM);
    }
    const tz_zone_t* z = tz_get(tz_current());
    char off[16];
    kstrlcpy(off, sx_tz_offset(tz_current()), sizeof(off));
    ksnprintf(line, sizeof(line), "%s - %s%s", z ? _(z->label) : "UTC", off, tz_is_summer(tz_current(), utc) ? _(", summer time") : "");
    label(x, y + 70, line, C_DIM);

    /* set by hand: each part - and + */
    if (ok) {
        char v[5][8];
        ksnprintf(v[0], 8, "%u", t.day);
        kstrlcpy(v[1], _(MON[t.month - 1]), 4);
        ksnprintf(v[2], 8, "%u", t.year);
        ksnprintf(v[3], 8, "%02u h", t.hour);
        ksnprintf(v[4], 8, "%02u min", t.minute);
        label(x, y + 102, _("Date"), C_TEXT);
        label(x, y + 128, _("Time"), C_TEXT);
        for (int k = 0; k < 5; k++) {
            int bx, by;
            step_rect(k / 3, k % 3, &bx, &by);
            button(bx, by, 22, "-", 0);
            label(bx + 30, by + 6, v[k], C_HEAD);
            button(bx + 92, by, 22, "+", 0);
        }
    }
    label(x, y + 158, _("The computer's clock keeps"), C_TEXT);
    button(x + 224, y + 154, 100, _("Local time"), !rtc_keeps_utc());
    button(x + 330, y + 154, 60, _("UTC"), rtc_keeps_utc());

    /* the time zone */
    label(x, y + 182, _("Time zone"), C_HEAD);
    int rows = tz_rows(), n = tz_count();
    if (g_tz_top < 0) g_tz_top = tz_current() - rows / 2;
    if (g_tz_top > n - rows) g_tz_top = n - rows;
    if (g_tz_top < 0) g_tz_top = 0;
    button(x + cw() - 52, y + 178, 24, "^", 0);
    button(x + cw() - 24, y + 178, 24, "v", 0);
    for (int r = 0; r < rows && g_tz_top + r < n; r++) {
        int i = g_tz_top + r, ry = tz_list_y() + r * TZ_ROW;
        const tz_zone_t* zz = tz_get(i);
        int on = i == tz_current();
        radio(x, ry, on);
        kstrlcpy(off, sx_tz_offset(i), sizeof(off));
        label(x + 22, ry + 3, off, on ? C_HEAD : C_DIM);
        label(x + 112, ry + 3, _(zz->label), on ? C_HEAD : C_TEXT);
    }
}

/* a part of the local time - or +: 0 day, 1 month, 2 year, 3 hour, 4 minute */
static void time_step(int part, int d) {
    uint32_t now = rtc_now();
    if (!now) return;
    rtc_datetime_t t;
    rtc_split_time(now, &t);
    int y = t.year, m = t.month, day = t.day;
    uint32_t nt = now;
    if (part == 0) nt = now + (uint32_t)(d * 86400);
    else if (part == 3) nt = now + (uint32_t)(d * 3600);
    else if (part == 4) nt = now + (uint32_t)(d * 60);
    else {
        if (part == 1) { m += d; if (m < 1) { m = 12; y--; } if (m > 12) { m = 1; y++; } }
        else y += d;
        static const uint8_t D[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
        int md = D[m - 1] + (m == 2 && ((y % 4 == 0 && y % 100 != 0) || y % 400 == 0));
        if (day > md) day = md;
        nt = rtc_make_time(y, m, day, t.hour, t.minute, t.second);
    }
    if (rtc_set_time(nt) != 0) { kstrlcpy(g_status, _("The clock holds 2000-2099 only"), sizeof(g_status)); return; }
    char s[40];
    rtc_format(nt, s, sizeof(s));
    ksnprintf(g_status, sizeof(g_status), _("Clock set: %s"), s);
}

static void click_time(int mx, int my) {
    int x = cx0(), y = cy0();
    for (int k = 0; k < 5; k++) {
        int bx, by;
        step_rect(k / 3, k % 3, &bx, &by);
        if (inside(mx, my, bx, by, 22, 20)) { time_step(k, -1); return; }
        if (inside(mx, my, bx + 92, by, 22, 20)) { time_step(k, 1); return; }
    }
    if (inside(mx, my, x + 224, y + 154, 100, 20) || inside(mx, my, x + 330, y + 154, 60, 20)) {
        int utc = mx >= x + 330;
        if (utc != rtc_keeps_utc()) rtc_set_keeps_utc(utc);
        kstrlcpy(g_status, utc ? _("The computer's clock keeps UTC (as Linux does)")
                               : _("The computer's clock keeps the local time (as Windows does)"), sizeof(g_status));
        return;
    }
    int rows = tz_rows();
    if (inside(mx, my, x + cw() - 52, y + 178, 24, 20)) { g_tz_top -= rows - 1; if (g_tz_top < 0) g_tz_top = 0; return; }
    if (inside(mx, my, x + cw() - 24, y + 178, 24, 20)) { g_tz_top += rows - 1; return; }   /* (kept in range when drawn) */
    for (int r = 0; r < rows && g_tz_top + r < tz_count(); r++) {
        int ry = tz_list_y() + r * TZ_ROW;
        if (inside(mx, my, x, ry - 2, cw(), TZ_ROW)) {
            int i = g_tz_top + r;
            tz_set(i);
            ksnprintf(g_status, sizeof(g_status), _("Time zone: %s"), tz_get(i)->label);
            return;
        }
    }
}

static void draw_about(void) {
    int x = cx0(), y = cy0();
    gfx_draw_text_scaled(x, y, 2, _("Banana OS 0.6"), C_HEAD, C_PANEL);
    if(g_sleep_available)button(x+cw()-90,y+28,90,_("Sleep"),0);
    const sysinfo_t* si = sysinfo_get();
    char line[112];
    label(x, y + 32, _("PC name"), C_HEAD);
    int fw = cw() - 100;
    kbnav_add(&g_nav, x, y + 52, fw, 22);
    bevel(x, y + 52, fw, 22, TC(0x141920), TC(0x10141C), g_pc_focus ? C_ACCENT : TC(0x404B5C));
    const char* value = g_pc_focus || g_pc_dirty ? g_pc_name : hostname_get();
    int n = (int)strlen(value), cols = (fw - 16) / 8;
    int first = n > cols ? n - cols : 0;
    gfx_draw_text(x + 6, y + 59, value + first, C_TEXT, TC(0x141920));
    if (g_pc_focus && (timer_ms() / 500) % 2 == 0) gfx_fill_rect(x + 6 + (n - first) * 8, y + 57, 2, 12, C_TEXT);
    button(x + fw + 10, y + 53, 90, _("Apply"), 1);
    label(x, y + 82, _("Letters, digits or hyphens. New terminals use the name."), C_DIM);
    int ly = y + 112;
#ifdef __x86_64__
    label(x, ly, _("64-bit (x86_64)"), C_TEXT);
#else
    label(x, ly, _("32-bit (i686)"), C_TEXT);
#endif
    ly += 18;
    if (si) {
        ksnprintf(line, sizeof(line), _("Firmware: %s"), si->uefi ? "UEFI" : "BIOS");
        label(x, ly, line, C_TEXT); ly += 18;
        ksnprintf(line, sizeof(line), _("Processor: %s"), si->cpu_brand[0] ? si->cpu_brand : si->cpu_vendor);
        if (gfx_text_width(line) > cw()) line[cw() / 8] = 0;
        label(x, ly, line, C_TEXT); ly += 18;
        ksnprintf(line, sizeof(line), _("Memory: %u MB"), si->mem_kb / 1024);
        label(x, ly, line, C_TEXT); ly += 18;
    }
    uint32_t cache = fs_evictable_bytes(), used = kheap_used_bytes();
    ksnprintf(line, sizeof(line), _("In use: %u of %u MB, and %u MB of files kept at hand"), (used > cache ? used - cache : 0) >> 20,
              kheap_total_bytes() >> 20, cache >> 20);
    label(x, ly, line, C_TEXT); ly += 18;
    ksnprintf(line, sizeof(line), _("Files: %u of %u, folders %u of %u"), fs_used_files(), fs_max_files(), fs_used_dirs(), fs_max_dirs());
    label(x, ly, line, C_TEXT); ly += 18;
    char res[64];
    const fb_info_t* fi = sx_screen();
    ksnprintf(res, sizeof(res), _("Screen: %ux%u"), fi ? fi->width : 0, fi ? fi->height : 0);
    label(x, ly, res, C_TEXT); ly += 18;
    gpu_t* gp = gpu_active();
    if (gp) {
        ksnprintf(line, sizeof(line), _("Graphics: %s (%s)"), gp->name, strcmp(gp->driver, "firmware") ? gp->driver : _("firmware screen"));
        if (gfx_text_width(line) > cw()) line[cw() / 8] = 0;
        label(x, ly, line, C_TEXT);
    }
    ly += 26;
    if (sysinfo_live_boot())
        label(x, ly, fsdisk_find_install(NULL)
              ? _("Running: the live CD (Banana OS is also installed here: 'update' updates it)")
              : _("Running: the live CD - changes are lost at shutdown ('install' to keep them)"), TC(0xFFB060));
    else if (fsdisk_is_installed()) {
        label(x, ly, _("Running: the installed system (changes are saved automatically)"), TC(0x80E080));
        uint64_t used, cap;
        fsdisk_space(&used, &cap);
        char d[96];
        ksnprintf(d, sizeof(d), _("Saved files: %u MB of %u MB"), (uint32_t)((used + 1048575u) >> 20), (uint32_t)(cap >> 20));
        label(x, ly + 18, d, C_TEXT);
    }
    else
        label(x, ly, _("Running: not installed - changes are lost at shutdown"), TC(0xFFB060));
}

/* ── System update: the installed system from the Internet (the newest
 * version, downloaded by a service of init's), from a Banana OS USB stick / CD,
 * or a Banana_OS.iso file (downloaded, or on a stick holding files) - the
 * live stick updates the install too. Only the system's boot area is
 * written, checked as it goes; the files, settings and password stay.
 * The new system starts at the next restart, which updates the apps. */

static char     g_up_where[120], g_up_build[48], g_up_msg[160];
static int      g_up_found = -1;                /* -1: not looked yet */
static int      g_up_busy;                      /* the kernel's update task: 1 comparing / writing, 2 copying the apps */
static int      g_up_result = 1;                /* 1 none yet, 2 already the same, else an FSDISK_ code */
static uint32_t g_up_msg_color;

/* what the kernel's update says (kernel/sysconf.c) */
static void up_sync(void) {
    g_up_found = sx_up_found();
    g_up_busy = sx_up_busy();
    g_up_result = sx_up_result();
    kstrlcpy(g_up_where, sx_up_where(), sizeof(g_up_where));
    kstrlcpy(g_up_build, sx_up_build(), sizeof(g_up_build));
}

static void up_scan(void) {
    sx_cmd(NULL, 0, "sysconf update scan");
    up_sync();
    g_up_msg[0] = 0;
    g_gen++;
}

static int is_iso(const char* n) {
    uint32_t l = (uint32_t)strlen(n);
    return l > 4 && (!strcmp(n + l - 4, ".iso") || !strcmp(n + l - 4, ".ISO"));
}
static void iso_chosen(const char* path) {
    char qp[300];
    ksnprintf(qp, sizeof(qp), strchr(path, '"') ? "'%s'" : "\"%s\"", path);
    if (sx_cmd(NULL, 0, "sysconf update file %s", qp)) {
        kstrlcpy(g_up_msg, _("That file is not a Banana OS ISO (Banana_OS.iso)."), sizeof(g_up_msg));
        g_up_msg_color = TC(0xFF8A80);
    } else g_up_msg[0] = 0;
    up_sync();
    g_gen++;
}

static void up_start(void) {
    if (g_up_busy || g_up_found != 1) return;
    char m[160];
    if (sx_cmd(m, sizeof(m), "sysadm update start")) { kstrlcpy(g_up_msg, m, sizeof(g_up_msg)); g_up_msg_color = TC(0xFF8A80); }
    else g_up_msg[0] = 0;
    up_sync();
    g_gen++;
}

static const char* up_result_text(int rc, uint32_t* color) {
    *color = TC(0xFF8A80);
    switch (rc) {
    case FSDISK_OK: *color = TC(0x80E080);
        return sysinfo_live_boot() ? _("Done, checked. Remove the stick, then restart.")
                                   : _("Done, checked. It starts at the next restart.");
    case 2: *color = TC(0x80E080); return _("Already this version - nothing to do.");
    case FSDISK_ERR_NO_INSTALL:  return _("Banana OS is not installed on a disk here.");
    case FSDISK_ERR_NO_SOURCE:   return _("The USB stick / ISO file is gone.");
    case FSDISK_ERR_ISO_TOO_BIG: return _("Too big for the disk's boot area: reinstall.");
    case FSDISK_ERR_BAD_SOURCE:  return _("It reads back damaged - nothing was written.");
    case FSDISK_ERR_NEEDS_LIVE:  return _("Old disk layout: update once from the live stick.");
#ifdef __x86_64__
    case FSDISK_ERR_WRONG_ARCH:  return _("That is the 32-bit image: use Banana_OS.iso.");
#else
    case FSDISK_ERR_WRONG_ARCH:  return _("That is a 64-bit image: use Banana_OS-32.iso.");
#endif
    case FSDISK_ERR_SOURCE_READ: return _("The stick stopped reading - nothing was written.");
    case FSDISK_ERR_TOO_SMALL: case FSDISK_ERR_FULL: return _("The disk is too small - nothing was changed.");
    default:                     return _("A disk error - your files are untouched; retry.");
    }
}

/* a text on up to rows lines of the page's width, cut between words; the lines used */
static int label_rows(int x, int y, int rows, const char* s, uint32_t color) {
    char l[120];
    int r = 0;
    while (*s && r < rows) {
        int n = 0, cut = 0;
        for (; s[n] && s[n] != '\n' && n < (int)sizeof(l) - 1; n++) {
            l[n] = s[n];
            l[n + 1] = 0;
            if (gfx_text_width(l) > cw()) break;
            if (s[n] == ' ') cut = n;
        }
        if (s[n] && s[n] != '\n') n = cut ? cut : n ? n : 1;
        memcpy(l, s, (uint32_t)n);
        l[n] = 0;
        label(x, y + 16 * r++, l, color);
        s += n;
        while (*s == ' ' || *s == '\n') s++;
    }
    return r;
}

static void progress_bar(int x, int y, int w, int pct) {
    char p[8];
    w -= 46;
    bevel(x, y, w, 18, TC(0x141920), TC(0x10141C), TC(0x404B5C));
    gfx_fill_rect(x + 2, y + 2, (w - 4) * (pct > 100 ? 100 : pct) / 100, 14, C_ACCENT);
    ksnprintf(p, sizeof(p), "%d%%", pct);
    label(x + w + 10, y + 5, p, C_HEAD);
}

/* what the page's buttons do now: the first one's, the second one's */
enum { UB_NONE, UB_LOOK, UB_GET, UB_STOP, UB_RESTART };
static int g_ub[2];
#define UP_NET_Y   74
#define UP_DISK_Y  204
#define UP_RESTART_W 190
static int g_un_active;                         /* something of the Internet's part changes by itself: drawn again */

#ifdef __x86_64__
/* the newest version on the Internet: `update --check`, then `update --online` as init's service */
static void draw_update_net(int x, int y, int installed) {
    char line[320];
    sx_net_up_t s;
    const sx_newest_t* n = sx_newest();
    if (n->got == -2 && !n->looking) sx_newest_look();          /* (the page was opened: that asks for it) */
    int on = sx_net_up(&s), pct = s.total > 0 ? (int)((int64_t)s.done * 100 / s.total) : 0;
    g_un_active = n->looking || s.running;
    label(x, y, _("On the Internet"), C_HEAD);
    y += 20;
    if (on && s.running) {
        int stop = 1;
        line[0] = 0;
        if (!strcmp(s.stage, "download")) ksnprintf(line, sizeof(line), _("Downloading build %d: %d of %d MB"), s.build, s.done, s.total);
        else if (!strcmp(s.stage, "verify")) ksnprintf(line, sizeof(line), "%s", _("Checking what was downloaded..."));
        else if (!strcmp(s.stage, "look")) ksnprintf(line, sizeof(line), "%s", _("Looking for a newer version..."));
        else if (!strcmp(s.stage, "apps")) {
            ksnprintf(line, sizeof(line), _("Copying its apps to the disk: %d of %d MB"), s.done, s.total);
            stop = 0;
        } else {
            ksnprintf(line, sizeof(line), "%s", strcmp(s.stage, "write") || s.total ? _("Comparing, then writing - do not switch off.")
                                                                                   : _("Preparing the disk - do not switch off."));
            stop = 0;
        }
        label(x, y, line, stop ? C_TEXT : TC(0xFFB060));
        if (s.total > 0) progress_bar(x, y + 18, cw(), pct);
        if (stop) { g_ub[0] = UB_STOP; button(x, y + 44, 150, _("Stop"), 0); }
        return;
    }
    if (on && !strcmp(s.stage, "done")) {
        ksnprintf(line, sizeof(line), _("Build %d is on the disk: it starts at the next restart."), s.build);
        label(x, y, line, TC(0x80E080));
        label(x, y + 16, _("Until then this system goes on running."), C_DIM);
        g_ub[0] = UB_RESTART;
        button(x, y + 44, UP_RESTART_W, _("Restart now"), 1);
        return;
    }
    g_ub[0] = UB_LOOK;
    button(x, y + 44, 150, n->looking ? _("Looking...") : _("Check now"), 0);
    if (n->looking) { label(x, y, _("Looking for a newer version..."), C_DIM); return; }
    int newer = n->got == 1;
    if (on && !strcmp(s.stage, "error")) label_rows(x, y, 2, s.text[0] ? s.text : _("It did not work."), TC(0xFF8A80));
    else if (on && !strcmp(s.stage, "stopped")) label_rows(x, y, 2, _("Stopped. The next time the download goes on from there."), C_TEXT);
    else if (newer) {
        ksnprintf(line, sizeof(line), _("Build %d (%s) is available: %d MB."), n->build, n->date, n->mb);
        label(x, y, line, TC(0x80E080));
        label(x, y + 16, installed && !sysinfo_live_boot() ? _("You can go on working while it is downloaded.")
                                                           : _("It is installed from its own stick or CD: this one is live."), C_DIM);
    } else if (n->got == 0) label(x, y, _("This is the newest version."), TC(0x80E080));
    else label_rows(x, y, 2, n->text[0] ? n->text : _("It did not work."), TC(0xFF8A80));
    if (newer && installed && !sysinfo_live_boot()) { g_ub[1] = UB_GET; button(x + 160, y + 44, 210, _("Download and install"), 1); }
    checkbox(x, y + 74, sx_update_daily());
    label(x + 24, y + 77, _("Look once a day, and say when there is a new version"), C_TEXT);
}
#endif

static void draw_update(void) {
    int x = cx0(), y = cy0();
    up_sync();
    if (g_up_found < 0) up_scan();
    char line[200];
    int installed = fsdisk_find_install(NULL);
    ksnprintf(line, sizeof(line), _("This system: build %s (commit %s)"), banana_build(), banana_commit());
    label(x, y + 22, line, C_TEXT);
    int copying = 0;
#ifdef __x86_64__
    int done, all;
    sx_net_up_t up;
    copying = !sysinfo_live_boot() && !g_up_busy && !(sx_net_up(&up) && up.running) && sx_copying(&done, &all);
    if (copying) {
        ksnprintf(line, sizeof(line), _("Its apps are being copied to the disk, once: %d of %d MB."), done, all);
        label(x, y + 40, line, C_DIM);
    }
#endif
    if (!copying) label(x, y + 40, sysinfo_live_boot() ? (installed ? _("Running the live stick / CD: it updates the install.")
                                                      : _("Running the live stick / CD: not installed here."))
                                         : _("Running the installed system."), C_DIM);
    g_ub[0] = g_ub[1] = UB_NONE;
#ifdef __x86_64__
    draw_update_net(x, y + UP_NET_Y, installed);
    g_un_active |= copying;
#endif

    y += UP_DISK_Y;
    label(x, y, _("From a USB stick, a CD or an ISO file"), C_HEAD);
    if (g_up_found == 1) {
        ksnprintf(line, sizeof(line), "%s", g_up_where);
        if (gfx_text_width(line) > cw()) line[cw() / 8] = 0;
        label(x, y + 20, line, C_TEXT);
        char num[24];
        int k = 0;
        for (; g_up_build[k] && g_up_build[k] != ' ' && k < (int)sizeof(num) - 1; k++) num[k] = g_up_build[k];
        num[k] = 0;
        if (!g_up_build[0]) ksnprintf(line, sizeof(line), "%s", _("Build: older (no number on it)"));
        else if (g_up_build[k] == ' ') ksnprintf(line, sizeof(line), _("Build %s (commit %s)"), num, g_up_build + k + 1);
        else ksnprintf(line, sizeof(line), _("Build %s"), num);
        label(x, y + 38, line, C_TEXT);
    } else {
        label(x, y + 20, _("No Banana OS USB stick, CD or ISO file found."), C_DIM);
        label(x, y + 38, _("Plug in the stick with the new version, or choose Banana_OS.iso."), C_DIM);
    }
    button(x, y + 60, 160, _("Look again"), 0);
    button(x + 170, y + 60, 180, _("Choose ISO file..."), 0);
    int can = g_up_found == 1 && installed && !g_up_busy;
    button(x + 360, y + 60, 170, g_up_busy ? _("Updating...") : _("Update now"), can);
    if (g_up_busy) {
        uint32_t done = 0, total = 0;
        fsdisk_progress(&done, &total);
        progress_bar(x, y + 88, cw(), total ? (int)((uint64_t)done * 100u / total) : 0);
        if (g_up_busy == 2) {
            ksnprintf(line, sizeof(line), _("Copying its apps to the disk: %d of %d MB"), (int)(done / 512u), (int)(total / 512u));
            label(x, y + 112, line, C_TEXT);
        } else label(x, y + 112, _("Comparing, then writing - do not switch off."), TC(0xFFB060));
    } else if (g_up_result != 1) {
        uint32_t c = 0;
        const char* t = up_result_text(g_up_result, &c);
        label(x, y + 92, t, c);
        if (g_up_result == FSDISK_OK && !sysinfo_live_boot()) button(x, y + 110, UP_RESTART_W, _("Restart now"), 1);
    } else if (g_up_msg[0]) {
        label(x, y + 92, g_up_msg, g_up_msg_color);
    }
    label(x, y + 140, _("Your files, settings and password are kept: only"), C_DIM);
    label(x, y + 156, _("the system is replaced, and checked as it is written."), C_DIM);
}

static void click_update(int mx, int my) {
    int x = cx0(), y = cy0() + UP_NET_Y + 20;
#ifdef __x86_64__
    int what = inside(mx, my, x, y + 44, g_ub[0] == UB_RESTART ? UP_RESTART_W : 150, 20) ? g_ub[0] : inside(mx, my, x + 160, y + 44, 210, 20) ? g_ub[1] : UB_NONE;
    char m[160];
    if (what == UB_LOOK) { sx_newest_look(); g_gen++; return; }
    if (what == UB_RESTART) { shell_power(1); return; }
    if (what == UB_GET || what == UB_STOP) {
        if (sx_cmd(m, sizeof(m), what == UB_GET ? "sysadm update online" : "sysadm update stop")) kstrlcpy(g_status, m, sizeof(g_status));
        g_gen++;
        return;
    }
    if (g_ub[0] == UB_LOOK && !sx_newest()->looking && inside(mx, my, x, y + 72, 420, 18)) {
        if (sx_cmd(m, sizeof(m), "sysadm update check %s", sx_update_daily() ? "off" : "on")) kstrlcpy(g_status, m, sizeof(g_status));
        g_gen++;
        return;
    }
#endif
    y = cy0() + UP_DISK_Y;
    if (inside(mx, my, x, y + 60, 160, 20)) { sx_cmd(NULL, 0, "sysconf update scan again"); up_sync(); g_up_msg[0] = 0; g_gen++; return; }
    if (inside(mx, my, x + 170, y + 60, 180, 20) && !g_up_busy) {
        fc_open(_("Choose the Banana OS ISO file (Banana_OS.iso)"), fs_home_join("/Downloads"), is_iso, iso_chosen);
        return;
    }
    if (inside(mx, my, x + 360, y + 60, 170, 20)) { up_start(); return; }
    if (g_up_result == FSDISK_OK && !g_up_busy && !sysinfo_live_boot() && inside(mx, my, x, y + 110, UP_RESTART_W, 20)) shell_power(1);
}

/* ── Apps: the installed apps, with Open, Stop, Update and Uninstall ─ */

#define APPS_MAX   64
#define APP_ROW_H  34
#define APP_INFO_H 104                           /* the selected app's details, under the list */

static pkg_info_t g_al[APPS_MAX];
static int        g_nal, g_al_top, g_al_confirm;
static char       g_al_newer[APPS_MAX][24];      /* a newer version the sources have, or "" */
static char       g_al_sel[PKG_NAME_MAX];        /* the selected app, by name (survives rescans) */
static uint32_t   g_al_scanned;
static char       g_al_job[PKG_NAME_MAX];        /* the app being updated (by the worker task) */
static volatile int g_al_busy;

static void apps_scan(void) {
    g_al_scanned = timer_ms() | 1;
    if (g_al_busy) return;                       /* (the package lists are being rewritten) */
    static sx_app_t a[APPS_MAX];
    int busy = 0, n = sx_apps(a, APPS_MAX, &busy);
    if (busy) return;
    g_nal = 0;
    for (int i = 0; i < n && g_nal < APPS_MAX; i++) {
        pkg_info_t* p = &g_al[g_nal];
        memset(p, 0, sizeof(*p));
        kstrlcpy(p->name, a[i].name, sizeof(p->name));
        kstrlcpy(p->title, a[i].title, sizeof(p->title));
        kstrlcpy(p->version, a[i].version, sizeof(p->version));
        kstrlcpy(p->type, a[i].type, sizeof(p->type));
        kstrlcpy(p->category, a[i].category, sizeof(p->category));
        kstrlcpy(p->author, a[i].author, sizeof(p->author));
        kstrlcpy(p->description, a[i].description, sizeof(p->description));
        p->files = a[i].files;
        p->bytes = a[i].bytes;
        kstrlcpy(g_al_newer[g_nal], a[i].newer, sizeof(g_al_newer[0]));
        g_nal++;
    }
    g_gen++;
}

static int apps_sel(void) {
    for (int i = 0; i < g_nal; i++) if (!strcmp(g_al[i].name, g_al_sel)) return i;
    return -1;
}

/* the running copies of an app (pkg_run names them after it) */
static int apps_running(const char* name, int* ids, int max) { return sx_app_running(name, ids, max); }

static void fmt_size(uint32_t b, char* out, int cap) {
    if (b < 1024) ksnprintf(out, (size_t)cap, "%u %s", b, _("B"));
    else if (b < 1024u * 1024) ksnprintf(out, (size_t)cap, "%u %s", (b + 1023) / 1024, _("KB"));
    else ksnprintf(out, (size_t)cap, "%u.%u %s", b >> 20, ((b & 0xFFFFF) * 10) >> 20, _("MB"));
}

static int al_list_y(void) { return cy0() + 40; }
static int al_info_y(void) { return g_win.y + g_win.h - 26 - APP_INFO_H; }
static int al_rows(void) { int r = (al_info_y() - 8 - al_list_y()) / APP_ROW_H; return r < 1 ? 1 : r; }

static void al_clamp(void) {
    int max = g_nal - al_rows();
    if (g_al_top > max) g_al_top = max;
    if (g_al_top < 0) g_al_top = 0;
}
static void apps_wheel(int dz) { g_al_top += dz; al_clamp(); }

/* the worker: updates run here, the window keeps drawing meanwhile */
static int apps_worker(void* arg) {
    (void)arg;
    char m[96], st[160];
    if (sx_cmd(m, sizeof(m), "sysadm app update %s", g_al_job) == 0) ksnprintf(st, sizeof(st), _("%s updated"), g_al_job);
    else ksnprintf(st, sizeof(st), "%s: %s", g_al_job, m);
    kstrlcpy(g_status, st, sizeof(g_status));
    g_al_job[0] = 0;
    g_al_busy = 0;
    g_al_scanned = 0;                            /* rescan, with the new version */
    g_gen++;
    return 0;
}

static void draw_apps(void) {
    int x = cx0(), y = cy0(), w = cw();
    if (!g_al_scanned) apps_scan();
    al_clamp();
    label(x, y, _("Apps"), C_HEAD);
    uint32_t total = 0;
    int updates = 0;
    for (int i = 0; i < g_nal; i++) { total += g_al[i].bytes; if (g_al_newer[i][0]) updates++; }
    char line[128], sz[24];
    fmt_size(total, sz, sizeof(sz));
    if (updates) ksnprintf(line, sizeof(line), tr_n(updates, "%d installed, %s - %d update", "%d installed, %s - %d updates"), g_nal, sz, updates);
    else ksnprintf(line, sizeof(line), _("%d installed, %s"), g_nal, sz);
    label(x, y + 18, g_nal ? line : _("No apps are installed: get some in the App Store."), C_DIM);
    button(x + w - 110, y + 10, 110, _("App Store"), 0);

    int ly = al_list_y(), rows = al_rows(), sel = apps_sel();
    bevel(x, ly - 2, w, rows * APP_ROW_H + 4, TC(0x141920), TC(0x10141C), TC(0x404B5C));
    for (int r = 0; r < rows && g_al_top + r < g_nal; r++) {
        int i = g_al_top + r, ry = ly + r * APP_ROW_H;
        const pkg_info_t* p = &g_al[i];
        uint32_t bg = i == sel ? C_SEL : TC(0x141920);
        gfx_fill_rect(x + 1, ry, w - 2, APP_ROW_H - 1, bg);
        kbnav_add(&g_nav, x + 1, ry, w - 2, APP_ROW_H - 1);
        if (i == sel) gfx_fill_rect(x + 1, ry, 3, APP_ROW_H - 1, C_ACCENT);
        gfx_draw_text(x + 10, ry + 5, p->title[0] ? p->title : p->name, i == sel ? C_HEAD : C_TEXT, bg);
        char about[160];
        ksnprintf(about, sizeof(about), "%s %s%s%s", p->name, p->version, p->category[0] ? " - " : "", p->category);
        ksnprintf(line, sizeof(line), repo_is_auto(p->name) ? _("%s - needed by another app") : "%s", about);

        int maxc = (w - 150) / 8;
        if (maxc > 0 && (int)strlen(line) > maxc) line[maxc] = 0;
        gfx_draw_text(x + 10, ry + 19, line, C_DIM, bg);
        fmt_size(p->bytes, sz, sizeof(sz));
        gfx_draw_text(x + w - 10 - gfx_text_width(sz), ry + 5, sz, C_DIM, bg);
        const char* tag = g_al_busy && !strcmp(g_al_job, p->name) ? _("updating...")
                        : apps_running(p->name, NULL, 0) ? _("running") : g_al_newer[i][0] ? _("update") : "";
        uint32_t tc = tag[0] && !strcmp(tag, _("running")) ? TC(0x80E080) : TC(0xFFC060);
        if (tag[0]) gfx_draw_text(x + w - 10 - gfx_text_width(tag), ry + 19, tag, tc, bg);
    }
    if (g_nal > rows) {                          /* where the list is scrolled to */
        int th = rows * APP_ROW_H, kh = th * rows / g_nal, ky = ly + (th - kh) * g_al_top / (g_nal - rows);
        gfx_fill_rect(x + w - 4, ky, 3, kh < 8 ? 8 : kh, TC(0x505D72));
    }

    /* the selected app */
    int iy = al_info_y();
    if (sel < 0) { if (g_nal) label(x, iy + 8, _("Select an app to open, update or uninstall it."), C_DIM); return; }
    const pkg_info_t* p = &g_al[sel];
    ksnprintf(line, sizeof(line), "%s %s", p->title[0] ? p->title : p->name, p->version);
    label(x, iy, line, C_HEAD);
    kstrlcpy(line, p->description[0] ? p->description : _("No description."), sizeof(line));
    if (gfx_text_width(line) > w) line[w / 8] = 0;
    label(x, iy + 18, line, C_TEXT);
    fmt_size(p->bytes, sz, sizeof(sz));
    ksnprintf(line, sizeof(line), !strcmp(p->type, "gui") ? _("Desktop app, %u files, %s") : _("Terminal app, %u files, %s"), p->files, sz);
    if (p->author[0]) ksnprintf(line + strlen(line), sizeof(line) - strlen(line), _(" - by %s"), p->author);
    if (gfx_text_width(line) > w) line[w / 8] = 0;
    label(x, iy + 34, line, C_DIM);
    int by = iy + 58, bx = x, running = apps_running(p->name, NULL, 0);
    button(bx, by, 80, _("Open"), 0); bx += 90;
    if (running) { button(bx, by, 80, _("Stop"), 0); bx += 90; }
    if (g_al_newer[sel][0] && !g_al_busy) {
        ksnprintf(line, sizeof(line), _("Update to %s"), g_al_newer[sel]);
        int bw = gfx_text_width(line) + 20;
        button(bx, by, bw, line, 1);
    }
    button(x + w - 170, by, 170, g_al_confirm ? _("Really uninstall?") : _("Uninstall"), g_al_confirm);
}

static void click_apps(int mx, int my) {
    int x = cx0(), y = cy0(), w = cw();
    int confirm = g_al_confirm;
    g_al_confirm = 0;
    char err[96];
    if (inside(mx, my, x + w - 110, y + 10, 110, 20)) {
        if (pkg_run("store", 0, NULL, 1, err, sizeof(err)) < 0) ksnprintf(g_status, sizeof(g_status), _("App Store: %s"), err);
        else kstrlcpy(g_status, _("Opening the App Store..."), sizeof(g_status));
        return;
    }
    int ly = al_list_y(), rows = al_rows();
    if (inside(mx, my, x, ly, w, rows * APP_ROW_H)) {
        int i = g_al_top + (my - ly) / APP_ROW_H;
        if (i < g_nal) kstrlcpy(g_al_sel, g_al[i].name, sizeof(g_al_sel));
        return;
    }
    int sel = apps_sel();
    if (sel < 0) return;
    const pkg_info_t* p = &g_al[sel];
    char title[48];
    kstrlcpy(title, p->title[0] ? p->title : p->name, sizeof(title));
    int by = al_info_y() + 58, bx = x;
    int ids[8], running = apps_running(p->name, ids, 8);
    if (inside(mx, my, bx, by, 80, 20)) {
        if (pkg_run(p->name, 0, NULL, 1, err, sizeof(err)) < 0) ksnprintf(g_status, sizeof(g_status), "%s: %s", title, err);
        else ksnprintf(g_status, sizeof(g_status), _("Opening %s..."), title);
        return;
    }
    bx += 90;
    if (running) {
        if (inside(mx, my, bx, by, 80, 20)) {
            for (int k = 0; k < running && k < 8; k++) app_kill(ids[k]);
            ksnprintf(g_status, sizeof(g_status), _("%s stopped"), title);
            return;
        }
        bx += 90;
    }
    if (g_al_newer[sel][0] && !g_al_busy) {
        char l[96];
        ksnprintf(l, sizeof(l), _("Update to %s"), g_al_newer[sel]);
        if (inside(mx, my, bx, by, gfx_text_width(l) + 20, 20)) {
            ksnprintf(g_status, sizeof(g_status), _("Updating %s to %s..."), title, g_al_newer[sel]);
            g_al_busy = 1;
            kstrlcpy(g_al_job, p->name, sizeof(g_al_job));
            if (banana_thread(apps_worker, NULL) < 0) { g_al_busy = 0; g_al_job[0] = 0; kstrlcpy(g_status, _("Could not start the update"), sizeof(g_status)); }
            return;
        }
    }
    if (inside(mx, my, x + w - 170, by, 170, 20)) {
        if (g_al_busy) { kstrlcpy(g_status, _("Wait for the update to finish"), sizeof(g_status)); return; }
        if (!confirm) { g_al_confirm = 1; ksnprintf(g_status, sizeof(g_status), _("Click again to uninstall %s"), title); return; }
        for (int k = 0; k < running && k < 8; k++) app_kill(ids[k]);
        char m[96], name[PKG_NAME_MAX];
        kstrlcpy(name, p->name, sizeof(name));
        if (repo_remove(name, m, sizeof(m)) == 0) {
            char gone[128];
            ksnprintf(gone, sizeof(gone), _("%s uninstalled"), title);
            ksnprintf(g_status, sizeof(g_status), fsdisk_is_installed() ? "%s" : _("%s (until reboot: live session)"), gone);
            g_al_sel[0] = 0;
        } else kstrlcpy(g_status, m, sizeof(g_status));
        apps_scan();
    }
}

/* Settings > Apps with this app selected (the launcher's Details) */
void settings_show_app(const char* name) {
    settings_open_page(PG_APPS);
    kstrlcpy(g_al_sel, name ? name : "", sizeof(g_al_sel));
    apps_scan();
    int i = apps_sel();
    if (i >= 0 && (i < g_al_top || i >= g_al_top + al_rows())) g_al_top = i - al_rows() / 2;
}

/* ── window ───────────────────────────────────────────────────────── */

static void draw_sidebar(void);
static void draw_header(void);
static void draw_footer(void);
static void draw_search_results(void);

void settings_draw(const fb_info_t* fi) {
    (void)fi;
    if (!g_open) return;
    int x = g_win.x, y = g_win.y, W = g_win.w, H = g_win.h;
    kbnav_begin(&g_nav);
    gfx_fill_rect(x, y + TITLE_H, W, H - TITLE_H, C_PANEL);

    draw_sidebar();
    draw_header();
    if (fc_active()) {
        fc_draw(cx0(), cy0() + 18, cw(), g_win.y + g_win.h - FOOT_H - 6 - cy0() - 18);
    } else {
        switch (g_page) {
        case PG_DISPLAY:  draw_display(); break;
        case PG_THEMES:   draw_themes(); break;
        case PG_FONTS:    draw_fonts(); break;
        case PG_SCREEN:   draw_screen(); break;
        case PG_TASKBAR:  draw_taskbar_page(); break;
        case PG_SOUND:    draw_sound(); break;
        case PG_KEYBOARD: draw_keyboard(); break;
        case PG_LANGUAGE: draw_language(); break;
        case PG_MOUSE:    draw_mouse(); break;
        case PG_NETWORK:  draw_network(); break;
        case PG_WIFI:     draw_wifi(); break;
        case PG_POWER:    draw_power(); break;
        case PG_TIME:     draw_time(); break;
        case PG_STARTUP:  draw_startup(); break;
        case PG_APPS:     draw_apps(); break;
        case PG_UPDATE:   draw_update(); break;
        case PG_USERS:    draw_users(); break;
        case PG_FIREWALL: draw_firewall(); break;
        default:          draw_about(); break;
        }
    }
    draw_footer();
    draw_search_results();                           /* (over the page) */
    kbnav_draw(&g_nav, TC(0xFFD34E));
}

/* the keyboard (kbnav.h codes): Tab / arrows move between the controls,
 * Enter / Space click; 0 if it is not for the focus (typing, Esc) */
int settings_navkey(int code) {
    if (g_open && g_q_focus) {                     /* the search results: Up / Down choose */
        if (code == KB_UP) { if (g_q_sel > 0) g_q_sel--; }
        else if (code == KB_DOWN) { if (g_q_sel < g_q_n - 1) g_q_sel++; }
        else return 0;                             /* (Enter, Esc, Tab: search_key) */
        g_gen++;
        return 1;
    }
    if (g_page == PG_WIFI && g_wifi_focus) return 0;
    if (!g_open) return 0;
    g_gen++;
    if (fc_active()) return fc_nav(code);
    if (g_page == PG_ABOUT && g_pc_focus) return 0;
    if (g_pw_focus >= 0) return 0;                 /* typing a password: Tab and Enter are its own */
    if (g_page == PG_NETWORK && g_net_manual == 1 && g_ipf_focus >= 0) return 0;   /* (the address fields: theirs too) */
    if (g_page == PG_FIREWALL && g_fw_focus) return 0;
    int cx, cy;
    int r = kbnav_key(&g_nav, code, &cx, &cy);
    if (r == 1) {
        int shown = g_nav.shown, focus = g_nav.focus;
        settings_click(cx, cy);
        g_nav.shown = shown;
        g_nav.focus = focus;
    }
    return r != 0;
}

/* ── Users: the accounts, and how the administrator prompt asks ───────
 * Everything here but one's own password is an administrator's: the
 * first such click asks (elevate.h - Yes / No, or a password), then the
 * page stays unlocked while it is shown. The same for the pages that
 * change the system (Network, Date & time, Startup, Apps, System update,
 * the PC's name). */
static int  g_unlocked = -1;                     /* the page an administrator allowed */
static int  g_replay_x, g_replay_y, g_replay_page = -1;
static int  g_u_sel;                             /* the user chosen in the list */
static int  g_u_focus = -1;                      /* 0 the new user's name, 1 current, 2 new, 3 again */
static int  g_u_admin;                           /* the new user: an administrator */
static char g_u_text[4][64];

static int page_needs_admin(int page) {
    return page == PG_NETWORK || page == PG_TIME || page == PG_STARTUP || page == PG_APPS || page == PG_UPDATE || page == PG_USERS || page == PG_FIREWALL;
}

static void unlocked_cb(void* ctx, int allowed) {
    (void)ctx;
    if (!allowed) { kstrlcpy(g_status, _("Not allowed: an administrator's permission is needed"), sizeof(g_status)); g_gen++; return; }
    if (g_replay_page != g_page) return;                  /* (another page meanwhile) */
    g_unlocked = g_page;
    int x = g_replay_x, y = g_replay_y;
    g_replay_page = -1;
    settings_click(x, y);                                  /* (what was clicked, now allowed) */
}

/* 1 if the click may change the system now; else the prompt is asked (and the click replayed once allowed) */
static int admin_ok(int mx, int my) { (void)mx; (void)my; return 1; }   /* (sysadm: the kernel asks for an administrator) */

#define U_ROW 22
static int u_people(const user_t** p) { return users_people(p, USERS_MAX); }

static void field(int x, int y, int w, const char* text, int secret, int focus) {
    bevel(x, y, w, 20, TC(0x141920), TC(0x10141C), focus ? C_ACCENT : TC(0x404B5C));
    char shown[40];
    int n = (int)strlen(text), k = 0;
    for (; k < n && k < (w - 12) / 8 && k < 38; k++) shown[k] = secret ? '*' : text[k];
    shown[k] = 0;
    gfx_draw_text(x + 6, y + 6, shown, C_TEXT, TC(0x141920));
    if (focus && (timer_ms() / 500) % 2 == 0) gfx_fill_rect(x + 6 + k * 8, y + 4, 2, 12, C_TEXT);
}

/* the password's fields, in a row before the Set button: where each begins (-1:
 * not asked; an own password asks the current one), as wide as the labels leave */
static const char* const U_PW[3] = { N_("Current:"), N_("New:"), N_("Again:") };
static int u_pw_fields(int current, int* fx) {
    int room = cw() - 88 - 8, n = current ? 3 : 2;
    for (int k = current ? 0 : 1; k < 3; k++) room -= gfx_text_width(_(U_PW[k])) + 6 + 8;
    int fw = room / n, x = cx0();
    if (fw > 130) fw = 130;
    for (int k = 0; k < 3; k++) {
        fx[k] = -1;
        if (!k && !current) continue;
        fx[k] = x + gfx_text_width(_(U_PW[k])) + 6;
        x = fx[k] + fw + 8;
    }
    return fw;
}

static void draw_users(void) {
    int x = cx0(), y = cy0(), w = cw();
    label(x, y, _("Users"), C_HEAD);
    const user_t* p[USERS_MAX];
    int n = u_people(p);
    if (g_u_sel >= n) g_u_sel = 0;
    for (int i = 0; i < n && i < 6; i++) {
        int ry = y + 22 + i * U_ROW;
        if (i == g_u_sel) gfx_fill_rect(x, ry - 3, w, U_ROW - 2, C_SEL);
        uint32_t bg = i == g_u_sel ? C_SEL : C_PANEL;
        gfx_draw_text_clip(x + 6, ry + 2, p[i]->name, 112, C_TEXT, bg);
        gfx_draw_text(x + 124, ry + 2, user_is_admin(p[i]->uid) ? _("Administrator") : _("Standard"), C_TEXT, bg);
        gfx_draw_text(x + 232, ry + 2, passwd_is_set(p[i]->name) ? _("password") : _("no password"), C_DIM, bg);
        if (p[i]->uid == session_uid()) gfx_draw_text(x + 380, ry + 2, _("(you)"), C_DIM, bg);
    }
    int by = y + 22 + 6 * U_ROW + 4;
    const user_t* u = n ? p[g_u_sel] : NULL;
    int self = u && u->uid == session_uid();
    if (u) {
        button(x, by, 172, user_is_admin(u->uid) ? _("Make standard") : _("Make administrator"), 0);
        if (!self) button(x + 180, by, 96, _("Remove"), 0);
        /* the password: one's own asks the current one */
        char t[80];
        ksnprintf(t, sizeof(t), self ? _("Your password") : _("%s's password"), u->name);
        label(x, by + 32, t, C_HEAD);
        int fy = by + 52, fx[3], fw = u_pw_fields(self && passwd_is_set(u->name), fx);
        for (int k = 0; k < 3; k++) {
            if (fx[k] < 0) continue;
            const char* l = _(U_PW[k]);
            label(fx[k] - 6 - gfx_text_width(l), fy + 6, l, C_DIM);
            field(fx[k], fy, fw, g_u_text[1 + k], 1, g_u_focus == 1 + k);
        }
        button(x + w - 88, fy, 88, _("Set"), 0);
    }
    /* a new user */
    int ay = by + 86;
    label(x, ay, _("Add a user"), C_HEAD);
    label(x, ay + 26, _("Name:"), C_DIM);
    field(x + 50, ay + 20, 150, g_u_text[0], 0, g_u_focus == 0);
    checkbox(x + 212, ay + 23, g_u_admin);
    label(x + 232, ay + 26, _("Administrator"), C_TEXT);
    button(x + w - 88, ay + 20, 88, _("Add"), 0);
    /* the administrator prompt */
    int py = ay + 58;
    label(x, py, _("Administrator prompt"), C_HEAD);
    checkbox(x, py + 22, elevate_gui_wants_password());
    label(x + 20, py + 25, _("Ask for the password (not only Yes / No) on the desktop"), C_TEXT);
    label(x, py + 50, _("Remember it for:"), C_DIM);
    static const int mins[5] = { 0, 1, 5, 15, 60 };
    static const char* const names[5] = { N_("Every time"), "1 min", "5 min", "15 min", "60 min" };
    int m = elevate_remember_minutes(), bx = x + 130;
    for (int i = 0; i < 5; i++) { int bw = i ? 62 : 90; button(bx, py + 46, bw, _(names[i]), m == mins[i]); bx += bw + 6; }
    label(x, py + 70, _("With no password set, an administrator is never asked."), C_DIM);
    checkbox(x, py + 88, home_redirect_enabled());
    label(x + 20, py + 91, _("Older apps: /home/banana is your own home"), C_TEXT);
}

static void u_clear(void) { memset(g_u_text, 0, sizeof(g_u_text)); g_u_focus = -1; }

static void u_set_password(const user_t* u) {
    int self = u->uid == session_uid();
    if ((int)strlen(g_u_text[2]) < PASSWD_MIN) ksnprintf(g_status, sizeof(g_status), _("The password needs at least %d characters"), PASSWD_MIN);
    else if (strcmp(g_u_text[2], g_u_text[3])) kstrlcpy(g_status, _("The two passwords are not the same"), sizeof(g_status));
    else if (self ? sx_passwd_self(g_u_text[1], g_u_text[2], g_status, sizeof(g_status))
                  : sx_passwd_user(u->name, g_u_text[2], g_status, sizeof(g_status))) { /* (g_status: why) */ }
    else ksnprintf(g_status, sizeof(g_status), _("The password of %s is set"), u->name);
    u_clear();
}

static void click_users(int mx, int my) {
    int x = cx0(), y = cy0(), w = cw();
    const user_t* p[USERS_MAX];
    int n = u_people(p);
    for (int i = 0; i < n && i < 6; i++)
        if (inside(mx, my, x, y + 19 + i * U_ROW, w, U_ROW - 2)) { if (g_u_sel != i) u_clear(); g_u_sel = i; return; }
    int by = y + 22 + 6 * U_ROW + 4;
    const user_t* u = n && g_u_sel < n ? p[g_u_sel] : NULL;
    int self = u && u->uid == session_uid();
    char err[96];
    if (u) {
        int fy = by + 52, fx[3], fw = u_pw_fields(self && passwd_is_set(u->name), fx);
        for (int k = 0; k < 3; k++) if (fx[k] >= 0 && inside(mx, my, fx[k], fy, fw, 20)) { g_u_focus = 1 + k; return; }
        if (inside(mx, my, x + w - 88, fy, 88, 20)) { if (self || admin_ok(mx, my)) u_set_password(u); return; }
        if (inside(mx, my, x, by, 172, 20)) {
            if (!admin_ok(mx, my)) return;
            if (user_set_admin(u->name, !user_is_admin(u->uid), err, sizeof(err)) == 0)
                ksnprintf(g_status, sizeof(g_status), user_is_admin(u->uid) ? _("%s is an administrator now") : _("%s is a standard user now"), u->name);
            else kstrlcpy(g_status, err, sizeof(g_status));
            return;
        }
        if (!self && inside(mx, my, x + 180, by, 96, 20)) {
            if (!admin_ok(mx, my)) return;
            char name[USER_NAME_MAX];
            kstrlcpy(name, u->name, sizeof(name));
            if (user_del(name, 0, err, sizeof(err)) == 0) { ksnprintf(g_status, sizeof(g_status), _("%s removed (its home folder is kept)"), name); g_u_sel = 0; }
            else kstrlcpy(g_status, err, sizeof(g_status));
            return;
        }
    }
    int ay = by + 86;
    if (inside(mx, my, x + 50, ay + 20, 150, 20)) { g_u_focus = 0; return; }
    if (inside(mx, my, x + 208, ay + 18, 120, 22)) { g_u_admin = !g_u_admin; return; }
    if (inside(mx, my, x + w - 88, ay + 20, 88, 20)) {
        if (!admin_ok(mx, my)) return;
        if (user_add(g_u_text[0], NULL, g_u_admin, err, sizeof(err)) == 0) {
            ksnprintf(g_status, sizeof(g_status), _("%s added - no password yet (choose it and set one)"), g_u_text[0]);
            const user_t* q[USERS_MAX];
            int m = u_people(q);
            for (int i = 0; i < m; i++) if (!strcmp(q[i]->name, g_u_text[0])) g_u_sel = i;
            u_clear();
            g_u_admin = 0;
        } else kstrlcpy(g_status, err, sizeof(g_status));
        return;
    }
    int py = ay + 58;
    if (inside(mx, my, x, py + 18, w, 22)) {
        if (!admin_ok(mx, my)) return;
        elevate_set_gui_password(!elevate_gui_wants_password());
        kstrlcpy(g_status, elevate_gui_wants_password() ? _("The desktop's prompt asks for the password") : _("The desktop's prompt asks Yes / No"), sizeof(g_status));
        return;
    }
    if (inside(mx, my, x, py + 84, w, 22)) {
        if (!admin_ok(mx, my)) return;
        home_redirect_set(!home_redirect_enabled());
        kstrlcpy(g_status, home_redirect_enabled() ? _("Older apps find the user's own home in /home/banana")
                                                   : _("Older apps get /home/banana as it is"), sizeof(g_status));
        return;
    }
    static const int mins[5] = { 0, 1, 5, 15, 60 };
    int bx = x + 130;
    for (int i = 0; i < 5; i++) {
        int bw = i ? 62 : 90;
        if (inside(mx, my, bx, py + 46, bw, 20)) {
            if (!admin_ok(mx, my)) return;
            elevate_set_remember_minutes(mins[i]);
            ksnprintf(g_status, sizeof(g_status), mins[i] ? tr_n(mins[i], "Remembered for %d minute", "Remembered for %d minutes") : _("Asked every time"), mins[i]);
            return;
        }
        bx += bw + 6;
    }
    g_u_focus = -1;
}

static int users_key(char c) {
    if (g_page != PG_USERS || g_u_focus < 0) return 0;
    char* t = g_u_text[g_u_focus];
    int n = (int)strlen(t);
    if (c == '\n') {
        if (g_u_focus == 0) { g_u_focus = -1; return 1; }
        if (g_u_focus < 3) { g_u_focus++; return 1; }
        const user_t* p[USERS_MAX];
        int m = u_people(p);
        if (g_u_sel < m) u_set_password(p[g_u_sel]);
        else kstrlcpy(g_status, _("Click Set (an administrator's permission is asked)"), sizeof(g_status));
        return 1;
    }
    if (c == 27) { u_clear(); return 1; }
    if (c == '\t') { g_u_focus = g_u_focus == 0 ? 0 : g_u_focus == 3 ? 1 : g_u_focus + 1; return 1; }
    if (c == '\b') { if (n) t[n - 1] = 0; return 1; }
    if ((unsigned char)c >= 32 && n < 62) {
        if (g_u_focus == 0 && !((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-')) {
            if (c >= 'A' && c <= 'Z') c = (char)(c + 32); else return 1;   /* (a user name: small letters) */
        }
        t[n] = c;
        t[n + 1] = 0;
    }
    return 1;
}

/* ── the window's frame around the pages: sidebar, header, footer, search ── */

/* the sidebar's rows: how tall a page's row and a group's heading are */
static void nav_metrics(int* item_h, int* hdr_h) {
    int avail = g_win.h - NAV_Y - 10, nh = GR_COUNT, np = NAV_N - GR_COUNT;
    int h = 22, it = (avail - nh * h) / np;
    if (it < 20) { h = 16; it = (avail - nh * h) / np; }
    if (it > 26) it = 26;
    if (it < 16) it = 16;
    *item_h = it;
    *hdr_h = h;
}

/* the sidebar row at (mx, my): its index in NAV, or -1 */
static int nav_at(int mx, int my) {
    int ih, hh, yy = g_win.y + NAV_Y;
    nav_metrics(&ih, &hh);
    if (mx < g_win.x + 6 || mx >= g_win.x + SIDE_W - 4) return -1;
    for (int i = 0; i < NAV_N; i++) {
        int h = NAV[i].page < 0 ? hh : ih;
        if (my >= yy && my < yy + h) return NAV[i].page < 0 ? -1 : i;
        yy += h;
    }
    return -1;
}

static int ci_has(const char* hay, const char* needle) {
    if (!needle[0]) return 1;
    for (; *hay; hay++) {
        const char* a = hay;
        const char* b = needle;
        while (*a && *b) {
            char ca = *a, cb = *b;
            if (ca >= 'A' && ca <= 'Z') ca += 32;
            if (cb >= 'A' && cb <= 'Z') cb += 32;
            if (ca != cb) break;
            a++; b++;
        }
        if (!*b) return 1;
    }
    return 0;
}

/* the pages the search finds: by name first (a page whose name matches
 * comes before one that only has the word on it) */
static void search_run(void) {
    g_q_n = 0;
    if (!g_q[0]) return;
    for (int pass = 0; pass < 2; pass++)
        for (int i = 0; i < NAV_N && g_q_n < SEARCH_MAX; i++) {
            int p = NAV[i].page;
            if (p < 0) continue;
            int by_name = ci_has(_(PAGE_NAMES[p]), g_q) || ci_has(PAGE_NAMES[p], g_q);
            int by_word = ci_has(PAGE_DESC[p], g_q);
            for (int k = 0; k < (int)(sizeof(SEARCH_WORDS) / sizeof(SEARCH_WORDS[0])); k++)
                if (SEARCH_WORDS[k].page == p && ci_has(SEARCH_WORDS[k].words, g_q)) by_word = 1;
            if ((pass == 0 && by_name) || (pass == 1 && !by_name && by_word)) g_q_hits[g_q_n++] = p;
        }
    if (g_q_sel >= g_q_n) g_q_sel = g_q_n ? g_q_n - 1 : 0;
}

static void go_page(int p) {
    if (p < 0 || p >= PG_COUNT) return;
    if (p == PG_PRINTERS) {                      /* (a program: apps/printgui) */
        char* av[1] = { (char*)"printgui" };
        char err[120] = "";
        if (pkg_run("printgui", 1, av, 1, err, sizeof(err)) < 0) ksnprintf(g_status, sizeof(g_status), "%s: %s", _("Printers"), err);
        g_gen++;
        return;
    }
    wifi_clear_password();
    g_page = p;
    g_pc_focus = 0;
    fc_close();
    g_unlocked = -1;
    g_replay_page = -1;
    u_clear();
    g_gen++;
}

/* the pages' fields stop taking the keys: the search box has them */
static void blur_fields(void) {
    g_pc_focus = 0;
    g_wifi_focus = 0;
    if (g_pw_focus >= 0) { memset(g_pw, 0, sizeof(g_pw)); g_pw_focus = -1; }
    g_ipf_focus = -1;
    g_u_focus = -1;
    g_fw_focus = 0;
}

static void search_focus(char first) {
    blur_fields();
    g_q_focus = 1;
    g_q_sel = 0;
    if (first) { g_q[0] = first; g_q[1] = 0; }
    search_run();
    g_gen++;
}

static void search_clear(void) { g_q[0] = 0; g_q_focus = 0; g_q_n = 0; g_q_sel = 0; g_gen++; }

static void search_open(int i) {
    if (i < 0 || i >= g_q_n) return;
    int p = g_q_hits[i];
    search_clear();
    go_page(p);
}

/* a key while the search box has the keyboard: 1 if it took it */
static int search_key(char c) {
    int n = (int)strlen(g_q);
    if (c == '\n') { if (g_q_n) search_open(g_q_sel); else g_q_focus = 0; }
    else if (c == 27) { if (g_q[0]) { g_q[0] = 0; search_run(); } else g_q_focus = 0; }
    else if (c == '\t') g_q_focus = 0;
    else if (c == '\b') { if (n) g_q[n - 1] = 0; search_run(); }
    else if ((unsigned char)c >= 32 && (unsigned char)c < 127 && n < (int)sizeof(g_q) - 1) { g_q[n] = c; g_q[n + 1] = 0; g_q_sel = 0; search_run(); }
    else return 0;
    g_gen++;
    return 1;
}

/* the search box */
static void search_rect(int* x, int* y, int* w, int* h) { *x = g_win.x + 10; *y = g_win.y + SEARCH_Y; *w = SIDE_W - 20; *h = SEARCH_H; }

/* the results, under it: a row each */
#define RES_ROW 40
#define RES_W   330
static int results_shown(void) { return g_q_focus && g_q[0]; }
static void results_rect(int* x, int* y, int* w, int* h) {
    int sx, sy, sw, sh;
    search_rect(&sx, &sy, &sw, &sh);
    *x = sx; *y = sy + sh + 4; *w = RES_W;
    *h = (g_q_n ? g_q_n : 1) * RES_ROW + 8;
}

static void draw_sidebar(void) {
    int x = g_win.x, y = g_win.y, H = g_win.h;
    int rr = g_win.maxed ? 0 : 7;
    gfx_round_rect_ex(x + 1, y + BODY_Y, SIDE_W, H - BODY_Y - 1, rr, C_SIDE, 256, 4);
    gfx_fill_rect(x + 1 + SIDE_W, y + BODY_Y, 1, H - BODY_Y - 1, C_LINE);

    /* the search box */
    int sx, sy, sw, sh;
    search_rect(&sx, &sy, &sw, &sh);
    gfx_round_frame(sx, sy, sw, sh, 7, C_FIELD, g_q_focus ? C_ACCENT : TC(0x2E3542));
    {   /* a magnifying glass */
        int gx = sx + 10, gy = sy + 8;
        gfx_round_frame(gx, gy, 10, 10, 5, C_FIELD, C_DIM);
        gfx_round_rect(gx + 2, gy + 2, 6, 6, 3, C_FIELD);
        gfx_line_aa16((gx + 8) * 16, (gy + 8) * 16, (gx + 12) * 16, (gy + 12) * 16, C_DIM);
        gfx_line_aa16((gx + 8) * 16 + 8, (gy + 8) * 16, (gx + 12) * 16 + 8, (gy + 12) * 16, C_DIM);
    }
    int tx = sx + 28, tw = sw - 36;
    if (g_q[0]) {
        const char* s = g_q;
        while (*s && gfx_text_width(s) > tw - 4) s++;
        gfx_draw_text(tx, sy + 10, s, C_TEXT, C_FIELD);
        if (g_q_focus && (timer_ms() / 500) % 2 == 0) gfx_fill_rect(tx + gfx_text_width(s) + 1, sy + 7, 1, 15, C_TEXT);
    } else {
        gfx_draw_text(tx, sy + 10, _("Search"), TC(0x6E7A8C), C_FIELD);
        if (g_q_focus) { if ((timer_ms() / 500) % 2 == 0) gfx_fill_rect(tx, sy + 7, 1, 15, C_TEXT); }
        else {
            const char* hint = _("Ctrl+K");
            int hw = gfx_text_width(hint);
            gfx_round_rect(sx + sw - hw - 14, sy + 6, hw + 8, sh - 12, 4, TC(0x232A35));
            gfx_draw_text(sx + sw - hw - 10, sy + 10, hint, TC(0x6E7A8C), TC(0x232A35));
        }
    }

    /* the pages, in their groups */
    int ih, hh, yy = y + NAV_Y;
    nav_metrics(&ih, &hh);
    for (int i = 0; i < NAV_N; i++) {
        int p = NAV[i].page;
        if (p < 0) {
            gfx_draw_text(x + 16, yy + hh - 12, _(GROUP_NAMES[NAV[i].group]), TC(0x6E7A8C), C_SIDE);
            yy += hh;
            continue;
        }
        int on = p == g_page;
        uint32_t bg = on ? C_SEL : C_SIDE;
        if (yy + ih <= y + H - 4) {
            if (on) {
                gfx_round_rect(x + 8, yy + 1, SIDE_W - 16, ih - 2, 6, bg);
                gfx_round_rect(x + 8, yy + ih / 2 - 6, 3, 12, 1, C_ACCENT);
            }
            gfx_round_rect(x + 18, yy + ih / 2 - 3, 7, 7, 3, GROUP_COLORS[NAV[i].group]);
            gfx_draw_text_clip(x + 32, yy + (ih - 8) / 2, _(PAGE_NAMES[p]), SIDE_W - 46, on ? C_HEAD : TC(0xC4CCD8), bg);
        }
        kbnav_add(&g_nav, x + 8, yy + 1, SIDE_W - 16, ih - 2);
        yy += ih;
    }
}

static void draw_header(void) {
    int x = cx0(), y = g_win.y + BODY_Y;
    int stride, tw, th;
    uint32_t* t = fb_target(&stride, &tw, &th);
    const char* title = _(PAGE_NAMES[g_page]);
    if (t && font_available(FONT_SANS_BOLD)) {
        font_draw(t, stride, x, y, x + cw(), y + HEAD_H, FONT_SANS_BOLD, 21, x, y + 30, title, (uint32_t)strlen(title), C_HEAD, 0);
    } else {
        gfx_draw_text_scaled(x, y + 12, 2, title, C_HEAD, C_PANEL);
    }
    gfx_draw_text_clip(x, y + 38, _(PAGE_DESC[g_page]), cw(), C_DIM, C_PANEL);
    /* where it is: its group, small, at the right */
    const char* gname = _(GROUP_NAMES[page_group(g_page)]);
    int gw = gfx_text_width(gname);
    gfx_round_rect(x + cw() - gw - 26, y + 14, gw + 26, 20, 10, TC(0x252C37));
    gfx_round_rect(x + cw() - gw - 17, y + 21, 7, 7, 3, GROUP_COLORS[page_group(g_page)]);
    gfx_draw_text(x + cw() - gw - 6, y + 20, gname, C_DIM, TC(0x252C37));
    gfx_fill_rect(x, y + HEAD_H - 2, cw(), 1, C_LINE);
}

/* the footer: the last message (or the keys), and the settings file */
#define FOOT_LINK _("Edit as text")
static void footer_link_rect(int* lx, int* ly, int* lw) {
    *lw = gfx_text_width(FOOT_LINK) + 16;
    *lx = g_win.x + g_win.w - 22 - *lw;
    *ly = g_win.y + g_win.h - FOOT_H + 3;
}
static void draw_footer(void) {
    int x = g_win.x + SIDE_W + 2, y = g_win.y + g_win.h - FOOT_H - 1, w = g_win.w - SIDE_W - 3;
    int rr = g_win.maxed ? 0 : 7;
    gfx_fill_rect(x, y, w, 1, C_LINE);
    gfx_round_rect_ex(x, y + 1, w, FOOT_H, rr, TC(0x1A1F27), 256, 8);
    int lx, ly, lw;
    footer_link_rect(&lx, &ly, &lw);
    const char* file = CFG_SETTINGS;
    int fw = gfx_text_width(file);
    gfx_draw_text(lx - fw - 8, y + 10, file, TC(0x6E7A8C), TC(0x1A1F27));
    gfx_round_rect(lx, ly, lw, FOOT_H - 8, 5, TC(0x252C37));
    gfx_draw_text(lx + 8, y + 10, FOOT_LINK, TC(0x8FB4E8), TC(0x252C37));
    int room = lx - fw - 24 - (x + 12);
    if (g_status[0]) gfx_draw_text_clip(x + 12, y + 10, g_status, room, C_TEXT, TC(0x1A1F27));
    else gfx_draw_text_clip(x + 12, y + 10, _("Ctrl+K search   Tab move   Esc close"), room, TC(0x6E7A8C), TC(0x1A1F27));
}

static void draw_search_results(void) {
    if (!results_shown()) return;
    int rx, ry, rw, rh;
    results_rect(&rx, &ry, &rw, &rh);
    gfx_soft_shadow(rx, ry, rw, rh, 10, 14, 4, 130);
    gfx_round_frame(rx, ry, rw, rh, 10, TC(0x222833), TC(0x3E4757));
    if (!g_q_n) {
        gfx_draw_text(rx + 14, ry + 18, _("No settings match"), C_DIM, TC(0x222833));
        return;
    }
    for (int i = 0; i < g_q_n; i++) {
        int p = g_q_hits[i], yy = ry + 4 + i * RES_ROW;
        uint32_t bg = i == g_q_sel ? TC(0x2F3846) : TC(0x222833);
        if (i == g_q_sel) gfx_round_rect(rx + 4, yy, rw - 8, RES_ROW - 2, 7, bg);
        gfx_round_rect(rx + 14, yy + 9, 7, 7, 3, GROUP_COLORS[page_group(p)]);
        gfx_draw_text(rx + 28, yy + 8, _(PAGE_NAMES[p]), C_HEAD, bg);
        gfx_draw_text_clip(rx + 28, yy + 23, _(PAGE_DESC[p]), rw - 44, C_DIM, bg);
        if (i == g_q_sel) gfx_draw_text(rx + rw - 22, yy + 15, ">", C_DIM, bg);
    }
}

/* a click on the frame (search, its results, the sidebar, the footer): 1 if it was one */
static int frame_click(int mx, int my) {
    if (results_shown()) {
        int rx, ry, rw, rh;
        results_rect(&rx, &ry, &rw, &rh);
        if (inside(mx, my, rx, ry, rw, rh)) {
            int i = (my - ry - 4) / RES_ROW;
            if (i >= 0 && i < g_q_n) search_open(i);
            return 1;
        }
    }
    int sx, sy, sw, sh;
    search_rect(&sx, &sy, &sw, &sh);
    if (inside(mx, my, sx, sy, sw, sh)) { search_focus(0); return 1; }
    if (g_q_focus) { g_q_focus = 0; if (!g_q[0]) g_q_n = 0; }
    int n = nav_at(mx, my);
    if (n >= 0) { go_page(NAV[n].page); return 1; }
    if (mx < g_win.x + SIDE_W + 2) return 1;           /* (the rest of the sidebar) */
    int lx, ly, lw;
    footer_link_rect(&lx, &ly, &lw);
    if (inside(mx, my, lx, ly, lw, FOOT_H - 8)) {
        if (!gui_open_notepad(CFG_SETTINGS)) kstrlcpy(g_status, _("Notepad could not open the settings file"), sizeof(g_status));
        return 1;
    }
    return 0;
}

void settings_click(int mx, int my) {
    if (!settings_contains(mx, my)) return;
    int lx = mx - g_win.x, ly = my - g_win.y;
    g_gen++;
    (void)ly;
    g_status[0] = 0;
    kbnav_mouse(&g_nav);

    /* the frame: search, the sidebar, the footer */
    if (frame_click(mx, my)) return;
    (void)lx;
    if (fc_active()) { fc_click(mx, my); return; }
    if (g_page == PG_USERS) { click_users(mx, my); g_gen++; return; }
    if (g_page == PG_FIREWALL) { click_firewall(mx, my); g_gen++; return; }
    /* a page that changes the system: an administrator's (asked once, then unlocked while it is shown) -
     * the password fields of Startup are one's own */
    if (page_needs_admin(g_page) && !(g_page == PG_STARTUP && my >= su_pw_y(cy0())) && !admin_ok(mx, my)) return;

    int x = cx0(), y = cy0();
    if(g_page==PG_POWER) {
        laptop_info_t p;laptop_get_info(&p);
        if(inside(mx,my,x+cw()-110,y+68,110,20) && p.battery_count>1) g_power_battery++;
        if(inside(mx,my,x+cw()-90,y+242,90,20) && p.usbc.num_ports>1) g_power_port++;
        int current=gpu_backlight(-1);
        if(current>=0 && inside(mx,my,x,y+198,80,20)) gpu_backlight_step(-10);
        if(current>=0 && inside(mx,my,x+90,y+198,80,20)) gpu_backlight_step(10);
        g_gen++;return;
    }
    if (g_page == PG_ABOUT) {
        int fw = cw() - 100;
        if (inside(mx, my, x, y + 52, fw, 22)) {
            if (!g_pc_dirty) kstrlcpy(g_pc_name, hostname_get(), sizeof(g_pc_name));
            g_pc_focus = 1;
            return;
        }
        if (inside(mx, my, x + fw + 10, y + 53, 90, 20)) {
            if (!g_pc_dirty) kstrlcpy(g_pc_name, hostname_get(), sizeof(g_pc_name));
            pc_submit();
            return;
        }
        g_pc_focus = 0;
    }
    if(g_page==PG_ABOUT && g_sleep_available && inside(mx,my,x+cw()-90,y+28,90,20)) {
        acpi_s3_suspend(0,g_status,sizeof(g_status));g_gen++;return;
    }
    if (g_page == PG_UPDATE) { click_update(mx, my); g_gen++; return; }
    if (g_page == PG_THEMES) { click_themes(mx, my); g_gen++; return; }
    if (g_page == PG_FONTS) { click_fonts(mx, my); return; }
    if(g_page==PG_DISPLAY) {
        wp_gallery_t l=gallery();
        if(l.pages>1&&wp_visible(pager_y(),20)){
            if(g_wp_page>0&&inside(mx,my,x,pager_y(),80,20)){g_wp_page--;g_gen++;return;}
            if(g_wp_page+1<l.pages&&inside(mx,my,x+cw()-64,pager_y(),64,20)){g_wp_page++;g_gen++;return;}
        }
        for (int i = 0; i < wallpaper_recent_count(); i++) {
            int tx, ty;
            pic_rect(i, &tx, &ty);
            if(tx+THUMB_W>x+cw()||!wp_visible(ty,THUMB_H+18))break;
            if (inside(mx, my, tx + THUMB_W - 12, ty, 12, 12)) { wallpaper_recent_remove(i); return; }
            if (inside(mx, my, tx, ty, THUMB_W, THUMB_H + 18)) { picture_chosen(wallpaper_recent(i)); return; }
        }
        int by = wp_buttons_y();
        if(wp_visible(by,20)&&inside(mx,my,x,by,bw(_("Browse..."),96),20)) {
            fc_open(_("Choose a picture for the wallpaper"), WALLPAPER_DIR, is_picture, picture_chosen);
            return;
        }
        for (int m = 0; m < 4; m++)
            if(wp_visible(by+24,20)&&inside(mx,my,x+80+m*((cw()-80)/4),by+24,64,20)) {
                char err[80];
                if (wallpaper_set_mode(MODES[m], err, sizeof(err)) == 0)
                    ksnprintf(g_status, sizeof(g_status), _("Position: %s"), _(MODE_NAMES[m]));
                else ksnprintf(g_status, sizeof(g_status), "%s", _("Choose a picture first (Browse...)"));
                return;
            }
        for(int slot=gallery_first();slot<gallery_end();slot++) {
            int i=wallpaper_gallery_preset(slot),tx,ty;
            thumb_rect(slot,&tx,&ty);
            if(wp_visible(ty,THUMB_H+20)&&inside(mx,my,tx,ty,THUMB_W,THUMB_H+18)) {
                wallpaper_set_preset(i);
                const wallpaper_preset_t* p = wallpaper_preset(i);
                ksnprintf(g_status, sizeof(g_status), _("Wallpaper: %s"), p ? p->name : "");
                return;
            }
        }
    } else if (g_page == PG_SOUND) {
        int sx, sy, sw;
        slider_rect(&sx, &sy, &sw);
        if (inside(mx, my, sx - 6, sy, sw + 12, 20)) { set_volume_at(mx); g_dragging_vol = 1; return; }
        if (inside(mx, my, sx + sw + 12, sy, 40, 20)) { audio_set_volume(100); g_muted = 0; save_volume(); return; }
        if (inside(mx, my, x, sy + 36, 100, 20)) {
            if (!g_muted) { g_vol_before_mute = audio_get_volume(); audio_set_volume(0); g_muted = 1; }
            else { audio_set_volume(g_vol_before_mute ? g_vol_before_mute : 80); g_muted = 0; }
            save_volume();
            return;
        }
        if (inside(mx, my, x + 112, sy + 36, 120, 20)) { audio_beep(880, 150); return; }
    } else if (g_page == PG_SCREEN && !display_can_change()) {
        click_screen_boot(mx, my);
    } else if (g_page == PG_SCREEN) {
        display_mode_t modes[16];
        int n = display_modes(modes, 16);
        for (int i = 0; i < n; i++) {
            int ry = y + 44 + i * ITEM_H;
            if (inside(mx, my, x, ry - 4, cw(), ITEM_H - 2)) {
                char v[32];
                ksnprintf(v, sizeof(v), "%dx%d", modes[i].w, modes[i].h);
                if (display_set_mode(modes[i].w, modes[i].h) == 0) {
                    save_setting("resolution", v);
                    ksnprintf(g_status, sizeof(g_status), _("Resolution: %d x %d"), modes[i].w, modes[i].h);
                } else {
                    ksnprintf(g_status, sizeof(g_status), _("%d x %d: this display cannot show it"), modes[i].w, modes[i].h);
                }
                return;
            }
        }
    } else if (g_page == PG_TASKBAR) {
        for (int i = 0; i < 3; i++)
            if (inside(mx, my, x, y + 44 + i * ITEM_H - 4, 280, ITEM_H - 2)) {
                gui_set_taskbar_style(i);
                ksnprintf(g_status, sizeof(g_status), _("Taskbar: %s"), _(TB_STYLES[i]));
                return;
            }
        if (inside(mx, my, x, y + 44 + 3 * ITEM_H + 12, 320, ITEM_H)) {
            gui_set_taskbar_desks(!gui_taskbar_desks());
            ksnprintf(g_status, sizeof(g_status), "%s", gui_taskbar_desks() ? _("Desktop buttons: shown") : _("Desktop buttons: hidden"));
            return;
        }
    } else if (g_page == PG_LANGUAGE) {
        click_language(mx, my);
    } else if (g_page == PG_KEYBOARD) {
        int per = kb_per_col(), colw = cw() / 2, oy = y + 88 + per * KB_ROW;
        if (inside(mx, my, x, oy + 14, 320, 22)) { osk_set_button(!osk_button()); return; }
        if (inside(mx, my, x + 340, oy + 14, 180, 20)) { osk_show(!osk_shown()); return; }
        for (int i = 0; i < keyboard_layout_count(); i++) {
            int rx = x + (i / per) * colw, ry = y + 44 + (i % per) * KB_ROW;
            if (inside(mx, my, rx, ry - 3, colw, KB_ROW)) {
                const char* what = NULL;
                const char* name = keyboard_layout_at(i, &what);
                if (keyboard_set_layout(name) == 0) {
                    save_setting("keyboard", name);
                    ksnprintf(g_status, sizeof(g_status), _("Keyboard layout: %s"), what);
                }
                return;
            }
        }
    } else if (g_page == PG_MOUSE) {
        int sx, sy, sw;
        speed_rect(&sx, &sy, &sw);
        int sp = mouse_get_speed();
        if (inside(mx, my, sx - 6, sy, sw + 12, 28)) { set_speed_at(mx); g_dragging_speed = 1; return; }
        if (inside(mx, my, x, sy + 56, 84, 20)) mouse_set_speed(sp - 1);
        else if (inside(mx, my, x + 92, sy + 56, 84, 20)) mouse_set_speed(sp + 1);
        else if (inside(mx, my, x + 184, sy + 56, 84, 20)) mouse_set_speed(5);
        else if (inside(mx, my, x, sy + 120, cw(), 22)) {
            tp_tap_to_click = !tp_tap_to_click;
            sx_cmd(NULL, 0, "sysconf mouse tap %d", tp_tap_to_click);
            ksnprintf(g_status, sizeof(g_status), "%s", tp_tap_to_click ? _("Tap to click: on") : _("Tap to click: off"));
            return;
        } else if (inside(mx, my, x, sy + 146, cw(), 22)) {
            tp_natural_scroll = !tp_natural_scroll;
            sx_cmd(NULL, 0, "sysconf mouse natural %d", tp_natural_scroll);
            ksnprintf(g_status, sizeof(g_status), "%s", tp_natural_scroll ? _("Natural scrolling: on") : _("Natural scrolling: off"));
            return;
        }
        else return;
        save_speed();
        ksnprintf(g_status, sizeof(g_status), _("Pointer speed: %d"), mouse_get_speed());
    } else if (g_page == PG_TIME) {
        click_time(mx, my);
    } else if (g_page == PG_APPS) {
        click_apps(mx, my);
    } else if (g_page == PG_STARTUP) {
        click_startup(mx, my);
    } else if (g_page == PG_WIFI) {
        click_wifi(mx,my);
    } else if (g_page == PG_NETWORK) {
        for (int priority = NET_PRIORITY_AUTO; priority <= NET_PRIORITY_WIFI; priority++) {
            const int bx[] = {110, 196, 312}, bw[] = {80, 110, 100};
            if (inside(mx, my, x + bx[priority], y + 24, bw[priority], 20)) {
                int disk = netconf_set_priority(priority);
                g_net_manual = 0; g_ipf_focus = -1;
                kstrlcpy(g_status, disk < 0 ? _("Priority applied; settings could not be saved") :
                         _("Priority applied (DHCP); disconnected links use a fallback"), sizeof(g_status));
                return;
            }
        }
        y += 32;
        netif_t* nf = net_if();
        if (!nf || !nf->dev) return;
        g_ipf_focus = -1;
        if (inside(mx, my, x + NET_FX, y + 74, 150, 20)) { g_net_manual = 0; return; }              /* Automatic */
        if (inside(mx, my, x + NET_FX + 156, y + 74, 90, 20)) {                                    /* Manual */
            if (g_net_manual != 1) { g_net_manual = 1; ipf_fill(nf); }
            g_ipf_focus = 0;
            return;
        }
        if (g_net_manual == 1) {
            for (int f = 0; f < 4; f++)
                if (inside(mx, my, x + NET_FX, y + 98 + f * 26, 160, 20)) { g_ipf_focus = f; return; }
            if (inside(mx, my, x + NET_FX, y + 204, 100, 20)) { ipf_apply(); return; }
        } else if (inside(mx, my, x, y + 176, 200, 20)) {                                         /* renew / back to DHCP */
            sx_cmd(NULL, 0, "sysadm net dhcp");
            kstrlcpy(g_status, _("Asking the network for an address..."), sizeof(g_status));
            return;
        }
        if (inside(mx, my, x + 360, y + NET_LOW, 76, 20)) {
            ipv6_enable(!ipv6_enabled());
            kstrlcpy(g_status, ipv6_enabled() ? _("IPv6 on") : _("IPv6 off"), sizeof(g_status));
            return;
        }
    }
}

void settings_mouse(int mx, int my, int left) {
    if (fc_active()) { if (fc_mouse(mx, my, left)) g_gen++; return; }
    if (g_dragging_vol) {
        if (left) { set_volume_at(mx); g_gen++; }
        else { g_dragging_vol = 0; save_volume(); g_gen++; }
        return;
    }
    if (g_dragging_speed) {
        if (left) { set_speed_at(mx); g_gen++; }
        else {
            g_dragging_speed = 0;
            save_speed();
            ksnprintf(g_status, sizeof(g_status), _("Pointer speed: %d"), mouse_get_speed());
            g_gen++;
        }
        return;
    }
    (void)left;
}

void settings_rclick(int mx, int my) { (void)mx; (void)my; }

void settings_show_status(const char* msg) { kstrlcpy(g_status, msg, sizeof(g_status)); g_gen++; }

void settings_open_page(int page) {
    settings_open();
    if (page >= 0 && page < PG_COUNT) g_page = page;
}

void settings_open(void) {
    wifi_clear_password();
    char reason[160];g_sleep_available=!acpi_s3_status(reason,sizeof(reason));
    g_open = 1;
    g_wp_page=0;
    g_pc_focus = g_pc_dirty = 0;
    kstrlcpy(g_pc_name, hostname_get(), sizeof(g_pc_name));
    g_status[0] = 0;
    g_gen++;
}

void settings_close(void) {
    wifi_clear_password();
    g_q[0] = 0; g_q_focus = 0; g_q_n = 0;
    g_unlocked = -1;
    g_replay_page = -1;
    u_clear();
    g_open = 0;
    g_pc_focus = 0;
    fc_close();
    memset(g_pw, 0, sizeof(g_pw));
    g_pw_focus = -1;
    g_win.dragging = g_win.resizing = 0;
    g_dragging_vol = g_dragging_speed = 0;
    g_gen++;
}

int settings_is_open(void) { return g_open; }
int settings_contains(int mx, int my) { return g_open && inside(mx, my, g_win.x, g_win.y, g_win.w, g_win.h); }

uint32_t settings_signature(void) {
    if (!g_open) return 0;
    /* the clock, uptime and network status change by themselves */
    if (g_page == PG_APPS && timer_ms() - g_al_scanned > 2000) apps_scan();     /* installed or removed meanwhile */
    if (g_page == PG_POWER || g_page == PG_WIFI || g_page == PG_TIME || g_page == PG_NETWORK || g_page == PG_FIREWALL || g_page == PG_ABOUT || g_page == PG_STARTUP || g_page == PG_APPS ||
        (g_page == PG_UPDATE && (g_up_busy || g_un_active))) {
        uint32_t s = timer_ms() / (g_page == PG_STARTUP || g_page == PG_ABOUT ? 500 : 1000);
        if (s != g_tick_s) { g_tick_s = s; g_gen++; }
    }
    return g_gen * 2654435761u ^ (uint32_t)((uint32_t)g_win.x << 16 | g_win.y) ^ (uint32_t)(g_win.w << 20 | g_win.h << 4) ^
           (uint32_t)g_page << 28 ^ (uint32_t)audio_get_volume() << 8 ^ (uint32_t)mouse_get_speed() << 15 ^ wallpaper_generation() ^ sx_generation() * 0x9E3779B9u ^
           (fc_active() ? fc_generation() * 40503u : 0) ^ (g_q_focus ? ((timer_ms() / 500) & 1) * 0x5BD1E995u : 0);
}


/* the window manager (gui/gui.c) moves, snaps and maximizes it through its geometry */
win_geom_t* settings_geom(void) { return &g_win; }

/* the window's size (the app's main.c): the frame's title bar is the desktop's */
void settings_size(int w, int h) {
    g_win.x = 0;
    g_win.y = -TITLE_H;
    g_win.w = w;
    g_win.h = h + TITLE_H;
    g_win.maxed = 1;                             /* (square corners: the frame has them) */
    g_gen++;
}

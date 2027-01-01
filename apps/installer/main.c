/* SPDX-License-Identifier: GPL-3.0-or-later */
/* installer: the live CD's "Install Banana OS" window (the desktop's
 * Install entry, `installer`). Was kernel/installer.c, drawn by the
 * kernel; the same pages here in ring 3. What it shows comes from
 * /proc/sysinstall, what it does goes through the `sysinstall` command
 * (kernel/sysinstall.c, which keeps the disk work): the disk list, the
 * install or update and its progress, the restart. The password goes in
 * a file only this user reads (the command wipes and deletes it). */
#include <banana.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include "kport.h"
#include "kbnav.h"
#include "gfx.h"
#include "i18n.h"
#include "utf8.h"

#define C_PANEL  0x001D232Cu
#define C_TEXT   0x00E8EEF6u
#define C_DIM    0x00AAB6C6u
#define C_HEAD   0x00FFFFFFu
#define C_ACCENT 0x003A7BD5u
#define C_WARN   0x00FFB060u
#define C_ERR    0x00FF8A80u
#define C_OK     0x0080E080u
#define C_FIELD  0x00141920u

#define PASSWD_MIN 4           /* (kernel/passwd.h) */
#define PROFILE_FULL  0
#define PROFILE_COUNT 3

enum { P_WELCOME, P_SETUP, P_APPS, P_CONFIRM, P_WORKING, P_DONE };
enum { M_INSTALL, M_UPDATE };

static const char* const LAYOUTS[] = { "EN (Default)", "fr_CH", "FR", "DE", "de_CH", "BEPO", "IT" };
#define NLAYOUTS 7
static const char* const LANG_KB[] = { "EN (Default)", "FR", "DE", "IT", "de_CH" };
static const char* const PROFILE_NAMES[PROFILE_COUNT] = { N_("Full"), N_("Standard"), N_("Minimal") };   /* (kernel/profiles.c) */
static int g_kb_picked;

static int      g_win, g_w = 580, g_h = 460, g_open = 1;
static uint32_t g_gen, g_tick;
static int      g_page, g_mode;
static char     g_status[160];

#define MAX_LIST 6
static int  g_nlist;
static int  g_list_banana[MAX_LIST], g_list_big[MAX_LIST], g_list_warn[MAX_LIST];
static char g_list_desc[MAX_LIST][96];
static char g_list_note[MAX_LIST][80];
static int  g_sel = -1, g_disks, g_has_install;
static char g_disk_desc[96];

static int  g_layout;
static char g_pw[2][64];
static int  g_focus = -1;
static int  g_desktop = 1, g_login = 1, g_httpd = 0, g_sshd = 0;
static int  g_profile = PROFILE_FULL;

/* the work, as /proc/sysinstall says */
static int      g_running, g_ran, g_result;
static uint32_t g_done, g_total;
static char     g_phase[96];
static char     g_result_msg[200];
static char     g_live_layout[24];
static int      g_pick = -1;
static uint32_t g_kgen = (uint32_t)-1;

/* ── /proc/sysinstall ── */

static char* read_all(const char* path) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return NULL;
    size_t cap = 8192, n = 0;
    char* b = malloc(cap);
    while (b) {
        if (n + 1024 > cap) { char* nb = realloc(b, cap *= 2); if (!nb) { free(b); b = NULL; break; } b = nb; }
        ssize_t r = read(fd, b + n, cap - n - 1);
        if (r <= 0) break;
        n += (size_t)r;
    }
    close(fd);
    if (b) b[n] = 0;
    return b;
}

static void field_copy(char* d, int cap, const char* s, const char* end) {
    int k = 0;
    while (s < end && k + 1 < cap) d[k++] = *s++;
    d[k] = 0;
}

/* reads it; 1 if the disk list changed (a scan) */
static int poll_state(void) {
    char* t = read_all("/proc/sysinstall");
    if (!t) return 0;
    int list_changed = 0;
    int nlist = 0;
    for (char* line = t; line && *line;) {
        char* nl = strchr(line, '\n');
        if (nl) *nl = 0;
        unsigned g;
        if (sscanf(line, "live %*d %u", &g) == 1) { if (g != g_kgen) list_changed = 1; g_kgen = g; }
        else if (!strncmp(line, "layout\t", 7)) snprintf(g_live_layout, sizeof(g_live_layout), "%s", line + 7);
        else if (!strncmp(line, "pick ", 5)) g_pick = atoi(line + 5);
        else if (!strncmp(line, "disk ", 5) && nlist < MAX_LIST) {
            int i, b, big, w;
            char* tab = strchr(line, '\t');
            if (tab && sscanf(line, "disk %d %d %d %d", &i, &b, &big, &w) == 4) {
                char* tab2 = strchr(tab + 1, '\t');
                if (list_changed) {
                    g_list_banana[nlist] = b; g_list_big[nlist] = big; g_list_warn[nlist] = w;
                    field_copy(g_list_desc[nlist], sizeof(g_list_desc[nlist]), tab + 1, tab2 ? tab2 : tab + 1 + strlen(tab + 1));
                    snprintf(g_list_note[nlist], sizeof(g_list_note[nlist]), "%s", tab2 ? tab2 + 1 : "");
                }
                nlist++;
            }
        } else if (!strncmp(line, "result\t", 7)) {
            snprintf(g_result_msg, sizeof(g_result_msg), "%s", line + 7);
        } else if (!strncmp(line, "state ", 6)) {
            int r, ran, res;
            unsigned d, tot;
            if (sscanf(line, "state %d %d %d %u %u", &r, &ran, &res, &d, &tot) == 5) {
                if (r != g_running || ran != g_ran || d != g_done) g_gen++;
                g_running = r; g_ran = ran; g_result = res; g_done = d; g_total = tot;
                char* tab = strchr(line, '\t');
                snprintf(g_phase, sizeof(g_phase), "%s", tab ? tab + 1 : "");
            }
        }
        line = nl ? nl + 1 : NULL;
    }
    if (list_changed) { g_nlist = nlist; g_gen++; }
    free(t);
    return list_changed;
}

/* a sysinstall command: 0 if it said ok, else its message in g_status */
static int cmd(const char* fmt, ...) {
    char line[256], out[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    out[0] = 0;
    kport_cmd_out(out, sizeof(out), "%s", line);
    out[strcspn(out, "\r\n")] = 0;
    if (!strncmp(out, "ok", 2)) return 0;
    const char* m = !strncmp(out, "sysinstall: ", 12) ? out + 12 : out[0] ? out : "the system did not answer";
    snprintf(g_status, sizeof(g_status), "%s", m);
    if (g_status[0] >= 'a' && g_status[0] <= 'z') g_status[0] -= 32;
    g_gen++;
    return -1;
}

/* ── small drawing helpers (as in Settings) ── */

/* the keyboard: every place a click does something, added as it is drawn
 * (the same rectangles click() tests) - Tab / arrows / Home / End move,
 * Enter or Space click (the kernel's window had none) */
static kbnav_t g_nav;
static void nav(int x, int y, int w, int h) { kbnav_add(&g_nav, x, y, w, h); }

static int inside(int mx, int my, int x, int y, int w, int h) { return mx >= x && mx < x + w && my >= y && my < y + h; }
static void bevel(int x, int y, int w, int h, uint32_t base, uint32_t hi, uint32_t lo) { gfx_bevel(x, y, w, h, base, hi, lo); }
static void label(int x, int y, const char* s, uint32_t c) { gfx_draw_text(x, y, s, c, C_PANEL); }
static int again_w(void) { int w = gfx_text_width(_("Look again")) + 20; return w > 110 ? w : 110; }
static void button(int x, int y, int w, const char* text, int primary, int enabled) {
    if (enabled) nav(x, y, w, 22);
    uint32_t base = !enabled ? 0x00262B33u : primary ? C_ACCENT : 0x00303740u;
    bevel(x, y, w, 22, base, primary ? 0x005A9BF5u : 0x00535D6Eu, 0x0015191Fu);
    int tw = gfx_text_width(text);
    gfx_draw_text(x + (w - tw) / 2, y + 7, text, enabled ? C_TEXT : 0x00687482u, base);
}
static void checkbox(int x, int y, int on, const char* text) {
    bevel(x, y, 14, 14, C_FIELD, 0x0010141Cu, 0x00404B5Cu);
    if (on) gfx_fill_rect(x + 3, y + 3, 8, 8, C_ACCENT);
    label(x + 22, y + 3, text, C_TEXT);
}
static void radio(int x, int y, int on, const char* text) {
    bevel(x, y, 14, 14, C_FIELD, 0x0010141Cu, 0x00404B5Cu);
    if (on) gfx_fill_rect(x + 4, y + 4, 6, 6, C_ACCENT);
    label(x + 22, y + 3, text, C_TEXT);
}

static int cx0(void) { return 20; }
static int cy0(void) { return 16; }
static int cw(void)  { return g_w - 40; }
static int btn_y(void) { return g_h - 44; }
static int btn_r(void) { return g_w - 20; }

/* ── the disk ── */

static void choose(int i) {
    g_sel = i;
    g_disks = 0;
    g_has_install = 0;
    g_disk_desc[0] = 0;
    if (i < 0 || i >= g_nlist) return;
    g_disks = 1;
    snprintf(g_disk_desc, sizeof(g_disk_desc), "%s", g_list_desc[i]);
    g_has_install = g_list_banana[i];
    g_mode = g_has_install ? M_UPDATE : M_INSTALL;
}

static int disk_big_enough(void) { return g_disks == 1 && g_sel >= 0 && g_list_big[g_sel]; }

static void look_for_disk(void) {
    cmd("sysinstall scan");
    poll_state();
    choose(g_pick < g_nlist ? g_pick : -1);
}

/* what went wrong (the kernel's words, /proc/sysinstall's result), NULL if it worked */
static const char* result_text(int rc) { (void)rc; return g_result_msg[0] ? g_result_msg : NULL; }

/* ── the work ── */

static void start_work(void) {
    g_status[0] = 0;
    if (g_mode == M_UPDATE) {
        if (cmd("sysinstall update %d", g_sel) == 0) g_page = P_WORKING;
    } else {
        char path[160] = "";
        if (g_pw[0][0]) {
            static unsigned seq;
            const char* home = getenv("HOME");
            snprintf(path, sizeof(path), "%s/.installer-%u-%u", home && *home ? home : "/tmp", (unsigned)__banana->ticks_ms(), ++seq);
            int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
            char buf[80];
            int n = snprintf(buf, sizeof(buf), "%s\n", g_pw[0]);
            int ok = fd >= 0 && write(fd, buf, (size_t)n) == n;
            memset(buf, 0, sizeof(buf));
            if (fd >= 0) close(fd);
            if (!ok) { unlink(path); snprintf(g_status, sizeof(g_status), "%s", _("Could not keep the password for the installer.")); return; }
        }
        int rc = cmd("sysinstall install %d \"%s\" %d %d %d %d %d%s%s", g_sel, LAYOUTS[g_layout], g_desktop, g_login && g_pw[0][0],
                     g_httpd, g_sshd, g_profile, path[0] ? " " : "", path);
        if (path[0]) unlink(path);           /* (gone already when it was read) */
        memset(g_pw, 0, sizeof(g_pw));
        if (rc == 0) g_page = P_WORKING;
    }
    poll_state();
    g_gen++;
}

/* ── pages (as kernel/installer.c drew them) ── */

#define ROW_H 36
static int list_y(void) { return cy0() + 100; }

static void draw_welcome(void) {
    int x = cx0(), y = cy0();
    gfx_draw_text_scaled(x, y, 2, _("Install Banana OS"), C_HEAD, C_PANEL);
    label(x, y + 30, _("Puts Banana OS on this computer's hard disk, so it starts"), C_DIM);
    label(x, y + 46, _("without the CD and keeps your files and settings."), C_DIM);
    label(x, y + 78, g_nlist > 1 ? _("Choose the disk to install on") : _("Disk"), C_HEAD);
    if (g_nlist == 0) {
        label(x, y + 100, _("No hard disk was found."), C_ERR);
        label(x, y + 118, _("Add a virtual hard disk (256 MB or more) to the VM, then look again."), C_DIM);
    } else {
        int ly = list_y();
        for (int i = 0; i < g_nlist; i++, ly += ROW_H) {
            if (i == g_sel) bevel(x - 6, ly - 4, cw() + 12, ROW_H - 2, 0x0026303Eu, 0x00303B4Cu, 0x001A2029u);
            nav(x - 6, ly - 4, cw() + 12, ROW_H - 2);
            radio(x, ly, i == g_sel, g_list_desc[i]);
            uint32_t c = g_list_banana[i] ? C_WARN : !g_list_big[i] ? C_ERR : g_list_warn[i] ? C_WARN : C_DIM;
            label(x + 24, ly + 18, _(g_list_note[i]), c);
        }
        ly += 6;
        if (g_sel < 0) {
            label(x, ly, _("Click the disk Banana OS goes on."), C_DIM);
        } else if (!disk_big_enough()) {
            label(x, ly, _("This disk is too small for Banana OS."), C_ERR);
        } else if (g_has_install) {
            label(x, ly, _("Update it with this CD and keep its files, settings and password,"), C_DIM);
            label(x, ly + 16, _("or erase the disk and install from scratch."), C_DIM);
        } else {
            label(x, ly, g_list_warn[g_sel] ? _("This disk will be ERASED - everything on it is lost.")
                                            : _("The disk will be erased and Banana OS installed on it."),
                  g_list_warn[g_sel] ? C_WARN : C_DIM);
            if (g_nlist > 1) label(x, ly + 16, _("The other disks are left as they are."), C_DIM);
        }
    }
    int by = btn_y(), br = btn_r();
    button(20, by, again_w(), _("Look again"), 0, 1);
    if (g_disks == 1 && disk_big_enough() && g_has_install) {
        button(br - 170, by, 170, _("Update (keep files)"), 1, 1);
        button(br - 350, by, 170, _("Erase and reinstall"), 0, 1);
    } else {
        button(br - 100, by, 100, _("Next"), 1, g_disks == 1 && disk_big_enough());
    }
}

#define SETUP_KB 76
static int setup_y_pw(void)   { return cy0() + 155 + SETUP_KB; }
static int setup_y_boot(void) { return cy0() + 205 + SETUP_KB; }
static const char* const PW_NAMES[2] = { N_("Password:"), N_("Again:") };
static int pw_dx(void) {
    int w = 90;
    for (int f = 0; f < 2; f++) {
        int tw = gfx_text_width(_(PW_NAMES[f])) + 12;
        if (tw > w) w = tw;
    }
    return w;
}

static void draw_setup(void) {
    int x = cx0(), y = cy0();
    label(x, y, _("Language"), C_HEAD);
    for (int i = 0; i < i18n_count(); i++) {
        nav(x + (i % 3) * 170, y + 18 + (i / 3) * 24, 160, 22);
        radio(x + (i % 3) * 170, y + 22 + (i / 3) * 24, i == i18n_current(), i18n_name(i));
    }
    y += SETUP_KB;
    label(x, y, _("Keyboard layout"), C_HEAD);
    for (int i = 0; i < NLAYOUTS; i++) {
        nav(x + (i % 3) * 170, y + 18 + (i / 3) * 24, 160, 22);
        radio(x + (i % 3) * 170, y + 22 + (i / 3) * 24, i == g_layout, LAYOUTS[i]);
    }
    int py = setup_y_pw();
    label(x, py - 60, _("Password"), C_HEAD);
    label(x, py - 42, _("For the login screen and SSH. Leave it empty for none."), C_DIM);
    for (int f = 0; f < 2; f++) {
        int fy = py - 18 + f * 26;
        label(x, fy + 4, _(PW_NAMES[f]), C_TEXT);
        nav(x + pw_dx(), fy, 220, 20);
        bevel(x + pw_dx(), fy, 220, 20, C_FIELD, 0x0010141Cu, g_focus == f ? C_ACCENT : 0x00404B5Cu);
        int n = u8_cols(g_pw[f], (int)strlen(g_pw[f]));
        char stars[32];
        int k = 0;
        for (; k < n && k < 26; k++) stars[k] = '*';
        stars[k] = 0;
        gfx_draw_text(x + pw_dx() + 6, fy + 6, stars, C_TEXT, C_FIELD);
        if (g_focus == f && (__banana->ticks_ms() / 500) % 2 == 0) gfx_fill_rect(x + pw_dx() + 6 + k * 8, fy + 4, 2, 12, C_TEXT);
    }
    int by = setup_y_boot();
    label(x, by, _("When the computer starts"), C_HEAD);
    for (int r = 0; r < 4; r++) nav(x, by + 18 + r * 24, cw(), 22);
    checkbox(x, by + 22, g_desktop, _("Start the desktop (not the text console)"));
    checkbox(x, by + 46, g_login && g_pw[0][0], _("Ask for the password (login screen)"));
    checkbox(x, by + 70, g_httpd, _("Start the web server (httpd, port 80)"));
    checkbox(x, by + 94, g_sshd, _("Start the SSH server (sshd, port 22 - needs a password)"));
    button(20, btn_y(), 100, _("Back"), 0, 1);
    button(btn_r() - 100, btn_y(), 100, _("Next"), 1, 1);
}

#define APPS_ROW 66
static const char* const PROFILE_LINES[PROFILE_COUNT][2] = {
    { N_("Every app: App Store, Media Player, Music, Photos, Writer,"), N_("Sheets, Amethyst Music, Banana Code and the example apps.") },
    { N_("The everyday apps: App Store, Media Player, Music, Photos, Writer,"), N_("Sheets. Amethyst Music, Banana Code, the examples: in the App Store.") },
    { N_("The App Store only - the lightest system."), N_("Every other app can be installed from the App Store.") },
};
static int apps_y(void) { return cy0() + 56; }

static void draw_apps(void) {
    int x = cx0(), y = cy0();
    label(x, y, _("Apps"), C_HEAD);
    label(x, y + 20, _("Which of the apps that come with Banana OS go on the disk?"), C_DIM);
    for (int p = 0; p < PROFILE_COUNT; p++) {
        int ry = apps_y() + p * APPS_ROW;
        if (p == g_profile) bevel(x - 6, ry - 6, cw() + 12, APPS_ROW - 8, 0x0026303Eu, 0x00303B4Cu, 0x001A2029u);
        nav(x - 6, ry - 6, cw() + 12, APPS_ROW - 8);
        radio(x, ry, p == g_profile, _(PROFILE_NAMES[p]));
        if (p == PROFILE_FULL) label(x + 24 + 9 * 8, ry + 3, _("(recommended)"), C_DIM);
        label(x + 24, ry + 22, _(PROFILE_LINES[p][0]), C_TEXT);
        label(x + 24, ry + 38, _(PROFILE_LINES[p][1]), C_DIM);
    }
    label(x, apps_y() + PROFILE_COUNT * APPS_ROW + 4, _("What is left out stays installable: App Store > Discover."), C_DIM);
    button(20, btn_y(), 100, _("Back"), 0, 1);
    button(btn_r() - 100, btn_y(), 100, _("Next"), 1, 1);
}

static void draw_confirm(void) {
    int x = cx0(), y = cy0();
    char line[128];
    if (g_mode == M_UPDATE) {
        label(x, y, _("Ready to update"), C_HEAD);
        label(x, y + 24, g_disk_desc, C_TEXT);
        label(x, y + 52, _("The system on the disk is replaced with this CD's."), C_DIM);
        label(x, y + 70, _("Your files, settings and password are kept."), C_OK);
    } else {
        label(x, y, _("Ready to install"), C_HEAD);
        label(x, y + 24, g_disk_desc, C_TEXT);
        snprintf(line, sizeof(line), _("Keyboard: %s"), LAYOUTS[g_layout]);
        label(x, y + 56, line, C_TEXT);
        label(x, y + 74, g_pw[0][0] ? _("Password: set") : _("Password: none"), C_TEXT);
        snprintf(line, sizeof(line), _("At startup: %s%s%s%s"), g_desktop ? _("desktop") : _("text console"),
                 (g_login && g_pw[0][0]) ? _(", login screen") : "", g_httpd ? _(", web server") : "", g_sshd ? _(", SSH server") : "");
        label(x, y + 92, line, C_TEXT);
        snprintf(line, sizeof(line), _("Apps: %s"), _(PROFILE_NAMES[g_profile]));
        label(x, y + 110, line, C_TEXT);
        label(x, y + 144, _("Everything on this disk will be erased."), C_ERR);
        if (g_sel >= 0 && g_list_warn[g_sel]) {
            snprintf(line, sizeof(line), _("On it now: %s"), _(g_list_note[g_sel]));
            label(x, y + 162, line, C_WARN);
        }
        if (g_nlist > 1) label(x, y + 184, _("The other disks are not touched."), C_DIM);
        if (g_profile != PROFILE_FULL) label(x, y + 206, _("The apps left out are removed from this live session too."), C_DIM);
    }
    button(20, btn_y(), 100, _("Back"), 0, 1);
    button(btn_r() - 120, btn_y(), 120, g_mode == M_UPDATE ? _("Update") : _("Install"), 1, 1);
}

static void draw_working(void) {
    int x = cx0(), y = cy0();
    label(x, y, g_mode == M_UPDATE ? _("Updating Banana OS") : _("Installing Banana OS"), C_HEAD);
    label(x, y + 24, _(g_phase), C_TEXT);
    int bw = cw();
    bevel(x, y + 56, bw, 18, C_FIELD, 0x0010141Cu, 0x00404B5Cu);
    int fill = g_total ? (int)((uint64_t)(bw - 2) * g_done / g_total) : 0;
    gfx_fill_rect(x + 1, y + 57, fill, 16, C_ACCENT);
    char pct[16];
    snprintf(pct, sizeof(pct), "%u%%", g_total ? (unsigned)((uint64_t)g_done * 100u / g_total) : 0u);
    label(x, y + 84, pct, C_DIM);
    label(x, y + 110, _("Please wait, and do not switch the computer off."), C_WARN);
}

static void draw_done(void) {
    int x = cx0(), y = cy0();
    const char* err = result_text(g_result);
    if (err) {
        label(x, y, g_mode == M_UPDATE ? _("The update failed") : _("The installation failed"), C_ERR);
        label(x, y + 24, err, C_TEXT);
        label(x, y + 48, _("Nothing else was changed; you can try again."), C_DIM);
        button(20, btn_y(), 100, _("Back"), 0, 1);
        button(btn_r() - 100, btn_y(), 100, _("Close"), 0, 1);
        return;
    }
    label(x, y, g_mode == M_UPDATE ? _("Banana OS is updated") : _("Banana OS is installed"), C_OK);
    label(x, y + 24, _("Remove the CD (or choose the hard disk in the boot menu)"), C_TEXT);
    label(x, y + 42, _("and restart the computer."), C_TEXT);
    button(btn_r() - 130, btn_y(), 130, _("Restart now"), 1, 1);
    button(btn_r() - 130 - 10 - 100, btn_y(), 100, _("Close"), 0, 1);
}

static void draw(void) {
    gfx_fill_rect(0, 0, g_w, g_h, C_PANEL);
    static int nav_page = -1;
    kbnav_begin(&g_nav);
    if (g_running) g_page = P_WORKING;
    else if (g_page == P_WORKING && g_ran) g_page = P_DONE;
    switch (g_page) {
    case P_WELCOME: draw_welcome(); break;
    case P_SETUP:   draw_setup(); break;
    case P_APPS:    draw_apps(); break;
    case P_CONFIRM: draw_confirm(); break;
    case P_WORKING: draw_working(); break;
    default:        draw_done(); break;
    }
    if (g_status[0]) gfx_draw_text(20, g_h - 66, g_status, C_ERR, C_PANEL);
    if (nav_page != g_page) { nav_page = g_page; g_nav.focus = 0; }     /* (a new page: its first place) */
    if (g_nav.focus >= g_nav.n) g_nav.focus = g_nav.n ? g_nav.n - 1 : 0;
    kbnav_draw(&g_nav, 0x00FFD34Eu);
}

static int setup_ok(void) {
    if (g_pw[0][0] || g_pw[1][0]) {
        if ((int)strlen(g_pw[0]) < PASSWD_MIN) { snprintf(g_status, sizeof(g_status), _("The password needs at least %d characters."), PASSWD_MIN); return 0; }
        if (strcmp(g_pw[0], g_pw[1]) != 0) { snprintf(g_status, sizeof(g_status), "%s", _("The two passwords are not the same.")); return 0; }
    }
    if (g_sshd && !g_pw[0][0]) { snprintf(g_status, sizeof(g_status), "%s", _("The SSH server needs a password.")); return 0; }
    return 1;
}

static void close_window(void) {
    if (g_running) { snprintf(g_status, sizeof(g_status), "%s", _("Please wait until it is finished.")); g_gen++; return; }
    memset(g_pw, 0, sizeof(g_pw));
    g_open = 0;
}

static void click(int mx, int my) {
    g_gen++;
    if (g_running) return;
    g_status[0] = 0;
    int x = cx0(), y = cy0(), by = btn_y(), br = btn_r(), bl = 20;
    switch (g_page) {
    case P_WELCOME:
        if (inside(mx, my, bl, by, again_w(), 22)) { look_for_disk(); return; }
        for (int i = 0; i < g_nlist; i++)
            if (inside(mx, my, x - 6, list_y() - 4 + i * ROW_H, cw() + 12, ROW_H - 2)) { choose(i); return; }
        if (g_disks == 1 && disk_big_enough() && g_has_install) {
            if (inside(mx, my, br - 170, by, 170, 22)) { g_mode = M_UPDATE; g_page = P_CONFIRM; return; }
            if (inside(mx, my, br - 350, by, 170, 22)) { g_mode = M_INSTALL; g_page = P_SETUP; return; }
        } else if (g_disks == 1 && disk_big_enough() && inside(mx, my, br - 100, by, 100, 22)) {
            g_mode = M_INSTALL;
            g_page = P_SETUP;
        }
        return;
    case P_SETUP: {
        for (int i = 0; i < i18n_count(); i++)
            if (inside(mx, my, x + (i % 3) * 170, y + 18 + (i / 3) * 24, 160, 22)) {
                i18n_set(i18n_code(i));                                 /* (this window at once) */
                kport_cmd("sysconf language %s", i18n_code(i));         /* (the desktop: the live session's language) */
                if (!g_kb_picked && i < (int)(sizeof(LANG_KB) / sizeof(LANG_KB[0])))
                    for (int k = 0; k < NLAYOUTS; k++) if (!strcmp(LAYOUTS[k], LANG_KB[i])) g_layout = k;
                return;
            }
        for (int i = 0; i < NLAYOUTS; i++)
            if (inside(mx, my, x + (i % 3) * 170, y + SETUP_KB + 18 + (i / 3) * 24, 160, 22)) { g_layout = i; g_kb_picked = 1; return; }
        int py = setup_y_pw();
        g_focus = -1;
        for (int f = 0; f < 2; f++)
            if (inside(mx, my, x + pw_dx(), py - 18 + f * 26, 220, 20)) { g_focus = f; return; }
        int bt = setup_y_boot();
        if (inside(mx, my, x, bt + 18, cw(), 22)) { g_desktop = !g_desktop; return; }
        if (inside(mx, my, x, bt + 42, cw(), 22)) {
            if (!g_pw[0][0]) snprintf(g_status, sizeof(g_status), "%s", _("Type a password first."));
            else g_login = !g_login;
            return;
        }
        if (inside(mx, my, x, bt + 66, cw(), 22)) { g_httpd = !g_httpd; return; }
        if (inside(mx, my, x, bt + 90, cw(), 22)) { g_sshd = !g_sshd; return; }
        if (inside(mx, my, bl, by, 100, 22)) { g_page = P_WELCOME; return; }
        if (inside(mx, my, br - 100, by, 100, 22) && setup_ok()) g_page = P_APPS;
        return;
    }
    case P_APPS:
        for (int p = 0; p < PROFILE_COUNT; p++)
            if (inside(mx, my, x - 6, apps_y() - 6 + p * APPS_ROW, cw() + 12, APPS_ROW - 8)) { g_profile = p; return; }
        if (inside(mx, my, bl, by, 100, 22)) { g_page = P_SETUP; return; }
        if (inside(mx, my, br - 100, by, 100, 22)) g_page = P_CONFIRM;
        return;
    case P_CONFIRM:
        if (inside(mx, my, bl, by, 100, 22)) { g_page = g_mode == M_UPDATE ? P_WELCOME : P_APPS; return; }
        if (inside(mx, my, br - 120, by, 120, 22)) start_work();
        return;
    case P_DONE:
        if (result_text(g_result)) {
            if (inside(mx, my, bl, by, 100, 22)) { look_for_disk(); g_page = P_WELCOME; return; }
            if (inside(mx, my, br - 100, by, 100, 22)) close_window();
        } else {
            if (inside(mx, my, br - 130, by, 130, 22)) cmd("sysinstall restart");
            if (inside(mx, my, br - 240, by, 100, 22)) close_window();
        }
        return;
    }
}

static int nav_code(int k) {
    switch (k) {
    case BANANA_KEY_UP: return KB_UP;
    case BANANA_KEY_DOWN: return KB_DOWN;
    case BANANA_KEY_LEFT: return KB_LEFT;
    case BANANA_KEY_RIGHT: return KB_RIGHT;
    case BANANA_KEY_HOME: return KB_HOME;
    case BANANA_KEY_END: return KB_END;
    case BANANA_KEY_PGUP: return KB_PGUP;
    case BANANA_KEY_PGDN: return KB_PGDN;
    case '\t': return (__banana->key_mods() & BANANA_MOD_SHIFT) ? KB_BACKTAB : KB_TAB;
    case '\r': case '\n': return KB_ENTER;
    case ' ': return KB_SPACE;
    default: return 0;
    }
}

static void key(int k) {
    if (g_running) return;
    if (k == 23) { close_window(); return; }                     /* Ctrl+W */
    if (g_page != P_SETUP || g_focus < 0) {
        if (k == 27) { close_window(); return; }
        int code = nav_code(k), cx, cy;
        if (code && kbnav_key(&g_nav, code, &cx, &cy) == 1) {
            int shown = g_nav.shown, focus = g_nav.focus;
            click(cx, cy);
            g_nav.shown = shown;
            g_nav.focus = focus;                         /* (a new page starts at its first place: draw) */
        }
        g_gen++;
        return;
    }
    char* s = g_pw[g_focus];
    int n = (int)strlen(s);
    if (k == '\n' || k == '\r' || k == '\t') {
        g_focus ^= 1;
        if (g_focus == 0) g_focus = -1;                  /* (past the second field: the keyboard moves on) */
        int code = KB_TAB, cx, cy;
        kbnav_key(&g_nav, code, &cx, &cy);
    }
    else if (k == 27) g_focus = -1;
    else if (k == '\b' || k == 127) { if (n) u8_backspace(s, n); }
    else if (k >= 32 && k < 256 && n < (int)sizeof(g_pw[0]) - 1) { s[n] = (char)k; s[n + 1] = 0; }
    g_gen++;
}

static void target(void) {
    __banana->win_size(g_win, &g_w, &g_h);
    kport_target(__banana->win_pixels(g_win), g_w, g_w, g_h);
    g_gen++;
}

int main(void) {
    kport_refresh();                                 /* (the theme, and the language: the title is in it) */
    g_win = __banana->win_open(_("Install Banana OS"), 580, 460);
    if (g_win < 0) { fputs("installer: the installer's window is part of the desktop (startx) - or use `install`\n", stderr); return 1; }
    __banana->win_set_resizable(g_win, 540, 440);
    target();
    gfx_init();
    poll_state();
    if (g_running) g_page = P_WORKING;               /* (one opened again while it works) */
    choose(g_pick < g_nlist ? g_pick : -1);
    for (int i = 0; i < NLAYOUTS; i++) if (!strcmp(g_live_layout, LAYOUTS[i])) g_layout = i;
    uint32_t shown = 0, refreshed = __banana->ticks_ms(), polled = refreshed;
    while (g_open) {
        banana_event_t ev;
        int any = 0;
        while (__banana->win_event(g_win, &ev)) {
            any = 1;
            switch (ev.type) {
            case BANANA_EV_CLOSE: close_window(); break;
            case BANANA_EV_RESIZE: target(); break;
            case BANANA_EV_MOUSE_DOWN: if (ev.button == 1) { kbnav_mouse(&g_nav); click(ev.x, ev.y); } break;
            case BANANA_EV_KEY: key(ev.key); break;
            }
        }
        uint32_t now = __banana->ticks_ms();
        if (now - refreshed >= 1000) { refreshed = now; if (kport_refresh()) { shown = 0; __banana->win_set_title(g_win, _("Install Banana OS")); } }
        if (now - polled >= (g_running ? 200u : 1000u)) {
            polled = now;
            if (poll_state() && !g_running && g_page == P_WELCOME) choose(g_pick < g_nlist ? g_pick : -1);
        }
        if (!g_open) break;
        uint32_t t = now / (g_running ? 200 : 500);
        if (t != g_tick && (g_running || (g_page == P_SETUP && g_focus >= 0))) { g_tick = t; g_gen++; }
        uint32_t sig = g_gen * 2654435761u ^ (uint32_t)g_page << 28;
        if (sig != shown || !shown) {
            draw();
            __banana->win_update(g_win);
            shown = sig ? sig : 1;
        } else if (!any) __banana->sleep_ms(30);
    }
    __banana->win_close(g_win);
    return 0;
}

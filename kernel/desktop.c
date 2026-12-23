/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The desktop is a program (apps/desktop): the system's half (desktop.h). */
#ifdef __x86_64__
#include "desktop.h"
#include "app.h"
#include "../gui/clipboard.h"
#include "crash.h"
#include "../gui/cursor.h"
#include "../gui/gui.h"
#include "../gui/login.h"
#include "../gui/notification.h"
#include "elevate.h"
#include "fb.h"
#include "fsdisk.h"
#include "gfx.h"
#include "i18n.h"
#include "keyboard.h"
#include "kstring.h"
#include "screendev.h"
#include "serial.h"
#include "settings.h"
#include "sysinfo.h"
#include "sysinstall.h"
#include "task.h"
#include "terminal.h"
#include "timer.h"
#include "tty.h"
#include "users.h"
#include "vcons.h"
#include "vmtools.h"
#include "winsrv.h"

static int g_on;                       /* the desktop is up */
static int g_pid = -1;                 /* its program's process, -1: to be started */
static int g_lock, g_switch, g_quit;   /* asked for, done by the console's task */
static int g_console = -1;             /* ... and that console shown then (Ctrl+Alt+F1...) */
static int g_locked;                   /* the lock screen is up */

/* ── the program ── */

/* the console's task, all the time: the program is there while the desktop
 * is on. One that ends again and again is not: the text console instead */
static void tend(void) {
    static uint32_t since;
    static int n;
    if (g_pid >= 0 && app_alive(g_pid)) return;
    if (g_pid >= 0) {
        g_pid = -1;
        uint32_t now = timer_ms();
        if (!n || now - since > 10000) { since = now; n = 0; }
        klog("desktop: its program ended%s\n", ++n < 3 ? " - started again" : "");
        if (n >= 3) {
            n = 0;
            gui_set_enabled(0);
            terminal_write_color("The desktop's program (/apps/desktop) ended three times in 10 seconds: this is the text console.\n"
                                 "dmesg says more; startx tries again.\n", VGA_COLOR_LIGHT_RED, VGA_COLOR_BLACK);
            return;
        }
    }
    if (screendev_opened()) return;    /* (the one before is still going) */
    char err[128] = "";
    g_pid = app_spawn_desktop(session_uid(), DESKTOP_APP_DIR "app-x86_64", err, sizeof(err));
    if (g_pid < 0) {
        klog("desktop: %s\n", err);
        gui_set_enabled(0);
        terminal_write_color("The desktop's program does not start: ", VGA_COLOR_LIGHT_RED, VGA_COLOR_BLACK);
        terminal_writeln(err);
    }
}

void desktop_lock(int pick_user) { if (pick_user) g_switch = 1; else g_lock = 1; }
void desktop_quit(int console) { g_quit = 1; g_console = console; }

/* the lock screen, or another user (gui/login.c: the system's own, with a
 * picture of its own) - the console's task stays in there until it is over */
static void locked(int pick) {
    int x, y;
    winsrv_release_mouse();
    vmtools_capture_pointer(0);
    g_locked = 1;
    screendev_away(1);
    if (pick) app_end_user(session_uid());     /* (the desktop's program with the rest: the next one's is started) */
    cursor_pos(&x, &y);
    if (pick) login_switch(&x, &y);
    else login_lock(&x, &y);
    cursor_set(x, y);
    keyboard_ctrl_alt_del_pending();           /* (a press while locked does nothing) */
    while (keyboard_take_fkey()) {}
    if (pick) for (uint32_t t0 = timer_ms(); g_pid >= 0 && app_alive(g_pid) && timer_ms() - t0 < 5000;) task_sleep_ms(10);
    if (pick) g_pid = -1;
    g_lock = g_switch = 0;                     /* (asked for again meanwhile: once is enough) */
    g_locked = 0;
    screendev_away(0);
}

void gui_init(void) { notify_init(); }

void gui_poll(void) {
    if (crash_in_progress()) { crash_stop_secondary(); return; }
    if (crash_preview_active()) { task_sleep_ms(10); return; }
    /* a service waiting has no screen or keys */
    if (app_cur_daemon()) { task_yield(); return; }
    terminal_flush();                  /* (every idle loop passes here: the console's text is painted) */
    timer_poll();
    task_yield();
    if (g_locked || crash_in_progress() || crash_preview_active()) return;
    /* (every time, desktop or not: a press while it is off must not linger) */
    if (keyboard_ctrl_alt_del_pending() && g_on) g_quit = 1;
    if (task_current_pid() != 0 || !g_on) return;
    if (g_quit) {
        int c = g_console;
        gui_set_enabled(0);
        if (c >= 0) vcons_switch(c);
        return;
    }
    if (g_switch) { g_switch = g_lock = 0; locked(1); }
    else if (g_lock) { g_lock = 0; locked(0); }
    tend();
}

void gui_cursor_tick(void) {
    if (!g_on || g_lock || g_switch || crash_preview_active() || crash_in_progress()) return;
    screendev_cursor_tick();
}

void gui_set_enabled(int enabled) {
    winsrv_release_mouse();
    vmtools_capture_pointer(0);
    if (!enabled) cursor_hide();
    while (keyboard_take_fkey()) {}          /* (pressed while the desktop was off) */
    int was = g_on;
    g_on = enabled ? 1 : 0;
    g_lock = g_switch = g_quit = 0;
    g_console = -1;
    /* the live USB stick / CD started while Banana OS is installed on a disk:
     * said plainly, once - its programs come from the stick, the installed
     * system's files, settings and network are not used (pulling the stick
     * out breaks the programs) */
    static int told_live;
    if (enabled && !told_live && sysinfo_live_boot() && fsdisk_find_install(NULL)) {
        told_live = 1;
        notify_post("desktop", _("Running the live USB stick / CD"),
                    _("Banana OS is installed on a disk here, but this PC started the live stick: its programs come "
                      "from the stick, and your installed files, settings and network are not used. To use the "
                      "installed system, remove the stick and restart (or choose the disk in the PC's boot menu)."), 0);
    }
    cursor_lost();                   /* no pointer on the screen until the desktop draws one */
    if (enabled) {
        if (!gfx_available()) { g_on = 0; return; }
        clipboard_hist_load();
        terminal_set_mode(TERMINAL_MODE_SUSPENDED);
        if (!was && task_current_pid() == 0) tend();
        return;
    }
    if (!was) return;
    /* off: the apps' windows are asked to close, the program ends */
    for (int i = 0; i < APPWIN_MAX; i++) {
        winsrv_info_t w;
        winsrv_info(i, &w);
        banana_event_t ev;
        memset(&ev, 0, sizeof(ev));
        ev.type = BANANA_EV_CLOSE;
        if (w.serial) winsrv_push(i, w.serial, &ev);
    }
    screendev_drop();
    if (g_pid >= 0) app_end_pid(g_pid);
    g_pid = -1;
    terminal_vt_set_active(0);
    terminal_set_mode(TERMINAL_MODE_FRAMEBUFFER);
    terminal_fb_set_scale(1); /* console stays small */
    terminal_clear();
}

int  gui_is_enabled(void) { return g_on; }
void gui_request_redraw(void) { screendev_repaint(); }
void gui_text_changed(void) { screendev_text_changed(); }
void gui_screen_changed(void) { screendev_new_screen(); }

/* who reads the keys: an SSH session's shell its own, a command run for a
 * program that program's; the console without a desktop; the desktop's
 * program with one (kernel/screendev.c) - no task here */
int gui_focused_vt(void) {
    if (login_is_locked()) return -100;
    int tt = tty_current();
    if (tt >= 0) return tty_vt(tt);
    if (keyboard_redirected()) return terminal_vt_get_active();
    return g_on ? -1 : 0;
}
int gui_handle_key(char c) { (void)c; return 0; }
int gui_handle_arrow(char c) { (void)c; return 0; }
int gui_close_terminal_by_vt(int vt) { (void)vt; return 0; }

/* ── what is asked of the desktop (gui/gui.h) ── */

static int tell(int wait, const char* what, const char* a, const char* b) {
    const char* w[3] = { what, a, b };
    return screendev_tell(wait, b ? 3 : a ? 2 : 1, w);
}
/* told, and that is all: 1; 0 without a desktop */
static int ask(const char* what, const char* a, const char* b) { return g_on && tell(0, what, a, b) == 0; }
static const char* num(int v, char out[12]) { ksnprintf(out, 12, "%d", v); return out; }

int gui_open_files(const char* path) { return ask("open_files", path ? path : "", NULL); }
int gui_open_files_at(const char* dir, const char* select) { return ask("open_files_at", dir ? dir : "", select ? select : ""); }
int gui_launch_file(const char* path) { return path && ask("launch_file", path, NULL); }
void gui_terminal_run(const char* cmd) { ask("terminal_run", cmd ? cmd : "", NULL); }
int gui_open_browser(const char* url) { return ask("open_browser", url ? url : "", NULL); }
int gui_open_browser_classic(const char* url) { return ask("open_browser_classic", url ? url : "", NULL); }
int gui_open_notepad(const char* path) { return ask("open_notepad", path ? path : "", NULL); }
int gui_open_apps(void) { return ask("open_apps", NULL, NULL); }
int gui_open_taskmgr(const char* what) { return ask("open_taskmgr", what ? what : "", NULL); }
int gui_open_devmgr(void) { return ask("open_devmgr", NULL, NULL); }
int gui_open_diskmgr(void) { return ask("open_diskmgr", NULL, NULL); }
int gui_open_settings(void) { return ask("open_settings", NULL, NULL); }
int gui_open_settings_page(int page) { char n[12]; return ask("open_settings_page", num(page, n), NULL); }
int gui_open_settings_app(const char* name) { return ask("open_settings_app", name ? name : "", NULL); }
int gui_open_installer(void) { return installer_available() && ask("open_installer", NULL, NULL); }

int gui_open_target(const char* target) { return target && g_on && tell(1, "open_target", target, NULL) == 1; }
int gui_desktop_shortcut(const char* name, const char* target) {
    return name && target && g_on ? tell(1, "desktop_shortcut", name, target) : -1;
}
int gui_desktop_action(const char* what) { return what && g_on ? tell(1, "desktop_action", what, NULL) : -1; }
int gui_show_path(const char* path) { return path && g_on ? tell(1, "show_path", path, NULL) : -1; }
int gui_pin_target(const char* target, int on) { return target && g_on ? tell(1, "pin_target", target, on ? "1" : "0") : -1; }
int gui_menu_info(char* out, int cap) { return screendev_menu(out, cap); }

void gui_drag_begin(const char (*paths)[FS_PATH_LEN], int n, int source) {
    const char* w[2 + 64];
    char s[12];
    if (n > 64) n = 64;
    if (n <= 0 || !g_on) return;
    w[0] = "drag_begin";
    w[1] = num(source, s);
    for (int i = 0; i < n; i++) w[2 + i] = paths[i];
    screendev_tell(0, 2 + n, w);
}

/* the taskbar (the settings are the program's to read when it starts) */
static int setting(const char* key, int dflt) {
    char v[8];
    return settings_get(key, v, sizeof(v)) && v[0] >= '0' && v[0] <= '9' ? v[0] - '0' : dflt;
}
void gui_set_taskbar_style(int style) {
    char n[12];
    if (style < 0 || style > 2) style = 0;
    settings_set("taskbar_style", num(style, n));
    ask("set_taskbar_style", n, NULL);
}
int gui_taskbar_style(void) { int s = setting("taskbar_style", 0); return s > 2 ? 0 : s; }
void gui_set_taskbar_desks(int on) {
    settings_set("taskbar_desks", on ? "1" : "0");
    ask("set_taskbar_desks", on ? "1" : "0", NULL);
}
int gui_taskbar_desks(void) { return setting("taskbar_desks", 1) != 0; }

int  gui_windows(gui_win_info_t* out, int max) { return g_on ? screendev_windows(out, max) : 0; }
int  gui_window_owner(int handle) { return screendev_window_owner(handle); }
void gui_window_close(int handle) { char n[12]; ask("window_close", num(handle, n), NULL); }
void gui_window_activate(int handle) { char n[12]; ask("window_activate", num(handle, n), NULL); }
#endif

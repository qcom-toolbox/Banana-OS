/* SPDX-License-Identifier: GPL-3.0-or-later */
/* desktop: the desktop - the taskbar, the icons, the windows' frames and
 * their order - in ring 3, as the user who is logged in. It is gui/gui.c,
 * gui/appwin.c and what they draw with, compiled as they are in the 32-bit
 * kernel; what they called there is ../kport's and shim.c's.
 *
 * The system (kernel/desktop.c) starts it, and starts it again if it ends;
 * /dev/screen (kernel/screendev.h) is where it sees the mouse, the keys and
 * the apps' windows, and the picture it draws into. */
#include <banana.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>
#include "kstring.h"
#include "gui.h"
#include "gfx.h"
#include "keyboard.h"
#include "../nettray/netshim.h"
#include "screenshot.h"
#include "timer.h"
#include "users.h"
#include "kport.h"
#include "desk.h"
#include "shim.h"

/* ── what the system asks for (gui.h's functions by their names) ── */

typedef struct { const char* name; int (*fn)(const char* a, const char* b); } ask_t;
static const char* some(const char* s) { return s && *s ? s : NULL; }

static int m_files(const char* a, const char* b) { (void)b; return gui_open_files(some(a)); }
static int m_files_at(const char* a, const char* b) { return gui_open_files_at(a, some(b)); }
static int m_launch(const char* a, const char* b) { (void)b; return gui_launch_file(a); }
static int m_terminal(const char* a, const char* b) { (void)b; gui_terminal_run(some(a)); return 1; }
static int m_browser(const char* a, const char* b) { (void)b; return gui_open_browser(some(a)); }
static int m_classic(const char* a, const char* b) { (void)b; return gui_open_browser_classic(some(a)); }
static int m_notepad(const char* a, const char* b) { (void)b; return gui_open_notepad(some(a)); }
static int m_apps(const char* a, const char* b) { (void)a; (void)b; return gui_open_apps(); }
static int m_taskmgr(const char* a, const char* b) { (void)b; return gui_open_taskmgr(some(a)); }
static int m_devmgr(const char* a, const char* b) { (void)a; (void)b; return gui_open_devmgr(); }
static int m_diskmgr(const char* a, const char* b) { (void)a; (void)b; return gui_open_diskmgr(); }
static int m_settings(const char* a, const char* b) { (void)a; (void)b; return gui_open_settings(); }
static int m_settings_page(const char* a, const char* b) { (void)b; return gui_open_settings_page(atoi(a)); }
static int m_settings_app(const char* a, const char* b) { (void)b; return gui_open_settings_app(some(a)); }
static int m_installer(const char* a, const char* b) { (void)a; (void)b; return gui_open_installer(); }
static int m_target(const char* a, const char* b) { (void)b; return gui_open_target(a); }
static int m_shortcut(const char* a, const char* b) { return gui_desktop_shortcut(a, b); }
static int m_action(const char* a, const char* b) { (void)b; return gui_desktop_action(a); }
static int m_show(const char* a, const char* b) { (void)b; return gui_show_path(a); }
static int m_pin(const char* a, const char* b) { return gui_pin_target(a, b[0] == '1'); }
static int m_style(const char* a, const char* b) { (void)b; gui_set_taskbar_style(atoi(a)); return 1; }
static int m_desks(const char* a, const char* b) { (void)b; gui_set_taskbar_desks(a[0] == '1'); return 1; }
static int m_close(const char* a, const char* b) { (void)b; gui_window_close(atoi(a)); return 1; }
static int m_activate(const char* a, const char* b) { (void)b; gui_window_activate(atoi(a)); return 1; }

static const ask_t ASKS[] = {
    { "open_files", m_files }, { "open_files_at", m_files_at }, { "launch_file", m_launch }, { "terminal_run", m_terminal },
    { "open_browser", m_browser }, { "open_browser_classic", m_classic }, { "open_notepad", m_notepad }, { "open_apps", m_apps },
    { "open_taskmgr", m_taskmgr }, { "open_devmgr", m_devmgr }, { "open_diskmgr", m_diskmgr }, { "open_settings", m_settings },
    { "open_settings_page", m_settings_page }, { "open_settings_app", m_settings_app }, { "open_installer", m_installer },
    { "open_target", m_target }, { "desktop_shortcut", m_shortcut }, { "desktop_action", m_action }, { "show_path", m_show },
    { "pin_target", m_pin }, { "set_taskbar_style", m_style }, { "set_taskbar_desks", m_desks },
    { "window_close", m_close }, { "window_activate", m_activate },
};

#define MSG_CAP ((64 + 2) * FS_PATH_LEN + 16)

static void drag(char* s) {                        /* SOURCE, then the paths */
    static char paths[64][FS_PATH_LEN];
    char* e = strchr(s, '\001');
    int source = atoi(s), n = 0;
    while (e && n < 64) {
        char* p = e + 1;
        e = strchr(p, '\001');
        if (e) *e = 0;
        kstrlcpy(paths[n++], p, FS_PATH_LEN);
    }
    if (n) gui_drag_begin((const char (*)[FS_PATH_LEN])paths, n, source);
}

static void tell(void);

static void messages(void) {
    static char buf[MSG_CAP];
    for (int k = 0; k < 64; k++) {
        sd_message_t m;
        memset(&m, 0, sizeof(m));
        m.buf = (uint64_t)(uintptr_t)buf;
        m.cap = sizeof(buf);
        if (shim_req(SD_MESSAGE, &m) < 0 || !m.len) return;
        char* a = strchr(buf, '\001');
        if (a) *a++ = 0;
        int rc = -1;
        if (!strcmp(buf, "drag_begin")) { if (a) drag(a); }
        else {
            char* b = a ? strchr(a, '\001') : NULL;
            if (b) *b++ = 0;
            for (unsigned i = 0; i < sizeof(ASKS) / sizeof(ASKS[0]); i++)
                if (!strcmp(buf, ASKS[i].name)) { rc = ASKS[i].fn(a ? a : "", b ? b : ""); break; }
        }
        if (m.wants) {
            sd_answer_t r = { m.id, rc };
            tell();                    /* (who asked may look at once: `deskctl unpin X; deskctl menu`) */
            shim_req(SD_ANSWER, &r);
        }
    }
}

/* ── what the system is told: the taskbar's windows, what the Start menu may offer ── */
static void tell(void) {
    static sd_windows_t now, said;
    static sd_menu_t menu, menu_said;
    static int told;
    memset(&now, 0, sizeof(now));
    now.n = gui_windows(now.w, SD_WINDOWS_MAX);
    for (int i = 0; i < now.n; i++) now.owner[i] = gui_window_owner(now.w[i].handle);
    if (!told || memcmp(&now, &said, sizeof(now))) { said = now; shim_req(SD_WINDOWS, &said); }
    memset(&menu, 0, sizeof(menu));
    gui_menu_info(menu.text, sizeof(menu.text));
    if (!told || strcmp(menu.text, menu_said.text)) { menu_said = menu; shim_req(SD_MENU, &menu_said); }
    told = 1;
}

/* ── a newer Banana OS? ──
 * `update --daily` (apps/setup), a process of its own, some time after the
 * start and then every hour: it asks the Internet once a day, unless
 * /etc/update.conf says no, and prints the number of a new version. */
extern char** environ;
static void new_version(void) {
    static pid_t pid;
    static int fd = -1, n;
    static uint32_t from, wait = 120000;
    static char b[16];
    uint32_t t = timer_ms();
    if (!from) from = t ? t : 1;
    if (!pid) {
        if (t - from < wait) return;
        from = t;
        wait = 3600000;
        int p[2];
        if (pipe2(p, O_CLOEXEC | O_NONBLOCK) != 0) return;
        static char* const argv[] = { "update", "--daily", NULL };
        posix_spawn_file_actions_t fa;
        posix_spawn_file_actions_init(&fa);
        posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDWR, 0);
        posix_spawn_file_actions_adddup2(&fa, p[1], 1);
        posix_spawn_file_actions_adddup2(&fa, 0, 2);
        if (posix_spawn(&pid, "/bin/update", &fa, NULL, argv, environ) != 0) pid = 0;
        posix_spawn_file_actions_destroy(&fa);
        close(p[1]);
        if (!pid) { close(p[0]); return; }
        fd = p[0];
        n = 0;
        return;
    }
    ssize_t r;
    while (n < (int)sizeof(b) - 1 && (r = read(fd, b + n, sizeof(b) - 1 - (size_t)n)) > 0) n += (int)r;
    if (waitpid(pid, NULL, WNOHANG) != pid) return;
    while (n < (int)sizeof(b) - 1 && (r = read(fd, b + n, sizeof(b) - 1 - (size_t)n)) > 0) n += (int)r;
    close(fd);
    pid = 0;
    b[n] = 0;
    if (atoi(b) > 0) gui_new_version(atoi(b));
}

/* no window has the keys: the desktop's own (the icons, the Start menu's
 * letters...), as the console's task gave them to it in the kernel */
static void keys(void) {
    while (gui_focused_vt() == 0) {
        char c = keyboard_try_getchar();
        if (!c) return;
        if (c != 27) { gui_handle_key(c); continue; }
        char c2 = keyboard_try_getchar();
        if (c2 == '[') {
            char c3 = keyboard_try_getchar();
            gui_handle_arrow(c3);
        } else {
            gui_handle_key(c);
            if (c2) gui_handle_key(c2);
        }
    }
}

int main(void) {
    signal(SIGPIPE, SIG_IGN);
    if (shim_open() != 0) {
        fprintf(stderr, "desktop: the system starts this (startx), once: %s\n", strerror(errno));
        return 1;
    }
    kport_refresh();
    netshim_refresh();
    if (shim_look(0) < 0) return 1;
    const user_t* u = session_user();
    if (u && u->home[0]) {
        char dir[FS_PATH_LEN];
        snprintf(dir, sizeof(dir), "%s/Pictures", u->home);
        screenshot_set_directory(dir);
    }
    gfx_init();
    gui_init();
    gui_set_enabled(1);

    uint32_t mapped = 0, repaint = L.repaint, theme = L.theme, lang = L.lang, font = L.font, net_at = timer_ms();
    int have = 0;
    for (;;) {
        uint32_t wait = L.away || !have ? 1000 : desk_wait();
        if (!have && !L.away) wait = 20;
        int rc = shim_look(wait);
        if (rc == -EINTR) continue;
        if (rc < 0) return 1;                      /* (the desktop is off) */
        if (L.theme != theme || L.lang != lang || L.font != font) {
            int text = L.font != font;
            theme = L.theme; lang = L.lang; font = L.font;
            kport_refresh();
            if (text) gui_text_changed();
            gui_request_redraw();
        }
        if (timer_ms() - net_at >= 1000) { net_at = timer_ms(); netshim_refresh(); }
        if (L.messages) messages();
        if (L.away) { have = 0; continue; }
        if (!have || L.screen != mapped) {
            if (shim_map() < 0) { have = 0; continue; }
            mapped = L.screen;
            have = 1;
            gui_screen_changed();
        }
        if (L.repaint != repaint) { repaint = L.repaint; gui_request_redraw(); }
        desk_frame();
        keys();
        tell();
        new_version();
    }
}

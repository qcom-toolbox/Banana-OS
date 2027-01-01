/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The desktop's program: what gui/ called in the kernel. It asks the system
 * through /dev/screen (kernel/screendev.h), or answers from the last look
 * at it. The files, the fonts and the drawing are ../kport's and
 * ../files/fsx.c's. */
#include <banana.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include "kstring.h"
#include "acpi_sleep.h"
#include "app.h"
#include "audio.h"
#include "clipboard.h"
#include "cursor.h"
#include "elevate.h"
#include "eprompt.h"
#include "fb.h"
#include "fileops.h"
#include "gui.h"
#include "keyboard.h"
#include "kport.h"
#include "login.h"
#include "passwd.h"
#include "serial.h"
#include "settings.h"
#include "shell.h"
#include "sysconf.h"
#include "sysinfo.h"
#include "sysinstall.h"
#include "task.h"
#include "terminal.h"
#include "theme.h"
#include "boottime.h"
#include "timer.h"
#include "tty.h"
#include "users.h"
#include "vcons.h"
#include "vmtools.h"
#include "wallpaper.h"
#include "../web/browser.h"
#include "../../sdk/include/banana_components.h"
#include "desk.h"
#include "shim.h"

int fx_count(const char* dir);                    /* ../files/fsx.h */
int fx_is_dir(const char* path);

sd_look_t L;
static int g_scr = -1;

int shim_open(void) {
    g_scr = open("/dev/screen", O_RDWR | O_CLOEXEC);
    return g_scr < 0 ? -1 : 0;
}
int shim_req(unsigned long req, void* arg) { return __banana->tty_ioctl(g_scr, req, arg); }

/* ── the last look ── */

#define KQ 256                                    /* what was typed, not read yet */
static uint8_t g_key[KQ], g_kmods[KQ];
static int     g_kr, g_kw, g_char_mods;
static int     g_fk[32], g_fr, g_fw;
static int     g_changed;                         /* a window, or who has the mouse: the system is told the focus again */

static void key_put(uint8_t c, int mods) {
    int n = (g_kw + 1) % KQ;
    if (n == g_kr) return;
    g_key[g_kw] = c;
    g_kmods[g_kw] = (uint8_t)mods;
    g_kw = n;
}

int shim_look(uint32_t ms) {
    static sd_look_t n;
    int dz = L.dz;                                /* (what gui/ has not read yet stays) */
    n.wait_ms = ms;
    int rc = shim_req(SD_LOOK, &n);
    if (rc < 0) return rc;
    if (n.captured != L.captured || n.serial != L.serial || memcmp(n.change, L.change, sizeof(L.change))) g_changed = 1;
    L = n;
    L.dz += dz;
    for (int i = 0; i < n.nkeys && i < SD_KEYS; i++) key_put(n.key[i], n.key_mods[i]);
    for (int i = 0; i < n.nfkeys && i < SD_FKEYS; i++)
        if ((g_fw + 1) % 32 != g_fr) { g_fk[g_fw] = n.fkey[i]; g_fw = (g_fw + 1) % 32; }
    return 0;
}

int shim_map(void) {
    static void*  old;
    static size_t len;
    sd_map_t m;
    memset(&m, 0, sizeof(m));
    int rc = shim_req(SD_MAP, &m);
    if (rc < 0) return rc;
    if (old) munmap(old, len);
    old = (void*)(uintptr_t)m.px;
    len = ((size_t)m.w * (size_t)m.h * 4u + 4095u) & ~(size_t)4095u;
    L.screen = m.screen;
    kport_target((uint32_t*)old, m.w, m.w, m.h);
    return 0;
}

/* ── the screen and the pointer ── */
static void show(int whole, int x, int y, int w, int h) {
    sd_show_t s = { L.screen, whole, x, y, w, h };
    if (shim_req(SD_SHOW, &s) < 0) gui_request_redraw();        /* (another picture, or the lock screen: drawn again then) */
}
void fb_present_damage(void) { show(1, 0, 0, 0, 0); }
void fb_present_rect(int x, int y, int w, int h) { show(0, x, y, w, h); }
void fb_set_backbuffer(uint32_t* b, uint32_t w, uint32_t h) { (void)b; (void)w; (void)h; }     /* (it draws there already) */
void fb_clear_backbuffer(void) {}
void fb_invalidate_damage(void) {}
const uint32_t* fb_shown(int* stride, int* w, int* h) { return fb_target(stride, w, h); }

void cursor_screen(int w, int h) { (void)w; (void)h; }
void cursor_feed(const mouse_state_t* m, int* x, int* y) { (void)m; *x = L.x; *y = L.y; }
void cursor_pos(int* x, int* y) { *x = L.x; *y = L.y; }
void cursor_follow(int x, int y, int shape) {                   /* (the system moves it: only what it looks like is said) */
    static int said = -2;
    (void)x; (void)y;
    if (shape == said) return;
    sd_pointer_t p = { shape };
    if (shim_req(SD_POINTER, &p) == 0) said = shape;
}
void cursor_draw(int x, int y, int shape) { cursor_follow(x, y, shape); }
void cursor_set(int x, int y) { (void)x; (void)y; }
void cursor_uncover(void) {}
void cursor_lost(void) {}
void cursor_image_lost(void) {}
void cursor_hide(void) {}

uint32_t wallpaper_generation(void) { return L.wallpaper; }
void wallpaper_render(uint32_t* dst, int w, int h, int stride) {
    sd_wallpaper_t r = { (uint64_t)(uintptr_t)dst, w, h, stride, 0 };
    shim_req(SD_WALLPAPER, &r);
}

/* ── the mouse and the keyboard ── */
mouse_state_t mouse_read(void) {
    mouse_state_t m;
    memset(&m, 0, sizeof(m));
    m.btn_left = L.buttons & 1;
    m.btn_right = L.buttons >> 1 & 1;
    m.btn_middle = L.buttons >> 2 & 1;
    m.dz = L.dz;
    L.dz = 0;
    return m;
}
mouse_state_t mouse_read_raw(void) { return mouse_read(); }
void vmtools_capture_pointer(int on) { (void)on; }

char keyboard_try_getchar(void) {
    if (g_kr == g_kw) return 0;
    char c = (char)g_key[g_kr];
    g_char_mods = g_kmods[g_kr];
    g_kr = (g_kr + 1) % KQ;
    return c;
}
int  keyboard_char_mods(void) { return g_char_mods; }
int  keyboard_mods(void) { return L.mods; }
uint32_t keyboard_last_press_ms(void) { return L.press_ms; }
void keyboard_inject(const char* s) { while (*s) key_put((uint8_t)*s++, 0); }
int  keyboard_take_fkey(void) {
    if (g_fr == g_fw) return 0;
    int k = g_fk[g_fr];
    g_fr = (g_fr + 1) % 32;
    return k;
}
int  keyboard_redirected(void) { return 0; }

/* ── orders ── */
static sd_order_t g_order;
int desk_order(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g_order.text, sizeof(g_order.text), fmt, ap);
    va_end(ap);
    g_order.answer[0] = 0;
    return shim_req(SD_ORDER, &g_order);
}
const char* keyboard_toggle_layout(void) {
    static char label[sizeof(g_order.answer)];
    desk_order("layout");
    kstrlcpy(label, g_order.answer, sizeof(label));
    return label;
}
void klog(const char* fmt, ...) {
    char b[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof(b), fmt, ap);
    va_end(ap);
    size_t n = strlen(b);
    while (n && b[n - 1] == '\n') b[--n] = 0;
    desk_order("log %s", b);
}
void shell_power(int restart) { desk_order(restart ? "restart" : "shutdown"); }
void shell_sleep(void) { desk_order("sleep"); }
uint32_t browser_request(const char* url) { desk_order("browser %s", url ? url : ""); return L.browser_seq + 1; }
uint32_t browser_request_seq(void) { return L.browser_seq; }
void sysconf_request(int page, const char* status, const char* app) {
    desk_order("sysconf %d\001%s\001%s", page, status && *status ? status : "-", app && *app ? app : "-");
}

/* ── facts: looked at again after a second ── */
static uint32_t g_facts_at;
static const sd_facts_t* facts(void) {
    static sd_facts_t f;
    uint32_t now = timer_ms();
    if (!g_facts_at || now - g_facts_at >= 1000) {
        if (shim_req(SD_FACTS, &f) == 0) g_facts_at = now | 1;
    }
    return &f;
}
int  installer_available(void) { return facts()->installer; }
int  sysinfo_live_boot(void) { return facts()->live; }
int  acpi_s3_status(char* reason, int cap) { if (cap > 0) reason[0] = 0; return facts()->sleep ? 0 : -1; }
int  users_people(const user_t** out, int max) {
    for (int i = 0; i < max; i++) out[i] = session_user();
    return facts()->people;
}
uint32_t session_uid(void) { return facts()->uid; }
const user_t* session_user(void) {
    static user_t u;
    const sd_facts_t* f = facts();
    kstrlcpy(u.name, f->user, sizeof(u.name));
    kstrlcpy(u.home, f->home, sizeof(u.home));
    u.uid = u.gid = f->uid;
    return u.name[0] ? &u : NULL;
}
int  passwd_is_set(const char* user) {           /* (asked of the session's user only, to lock: it may have been set just now) */
    (void)user;
    g_facts_at = 0;
    return facts()->password;
}
const char* shell_terminal_path(void) { return facts()->terminal; }
int  vcons_running(void) { return facts()->consoles; }

/* ── the settings: the taskbar's (the language comes with /proc/sysload) ── */
static sd_setting_t g_set;
void settings_set(const char* key, const char* value) {
    g_set.set = 1;
    kstrlcpy(g_set.key, key, sizeof(g_set.key));
    kstrlcpy(g_set.value, value, sizeof(g_set.value));
    shim_req(SD_SETTING, &g_set);
}
int settings_get(const char* key, char* out, int cap) {
    if (strncmp(key, "taskbar_", 8)) return 0;
    g_set.set = 0;
    kstrlcpy(g_set.key, key, sizeof(g_set.key));
    g_set.value[0] = 0;
    if (shim_req(SD_SETTING, &g_set) < 0 || !g_set.rc) return 0;
    kstrlcpy(out, g_set.value, (size_t)cap);
    return g_set.rc;
}

/* ── the sound, the clipboard's history, the notifications ── */
int audio_get_volume(void) { return L.volume; }

static sd_clip_t g_clip;
static int clip(int op, int i, int on) {
    g_clip.op = op; g_clip.i = i; g_clip.on = on; g_clip.rc = -1;
    return shim_req(SD_CLIP, &g_clip) < 0 ? -1 : g_clip.rc;
}
int clipboard_hist_count(void) { int n = clip(SDC_COUNT, 0, 0); return n < 0 ? 0 : n; }
int clipboard_hist_peek(int i, char* out, uint32_t cap, uint32_t* len, int* pinned) {
    int rc = clip(SDC_PEEK, i, 0);
    if (rc < 0) return rc;
    if (out && cap) kstrlcpy(out, g_clip.text, cap);
    if (len) *len = g_clip.len;
    if (pinned) *pinned = g_clip.pinned;
    return rc;
}
int clipboard_hist_use(int i) { return clip(SDC_USE, i, 0); }
int clipboard_hist_delete(int i) { return clip(SDC_DELETE, i, 0); }
int clipboard_hist_pin(int i, int on) { return clip(SDC_PIN, i, on); }
int clipboard_hist_clear(void) { return clip(SDC_CLEAR, 0, 0); }
uint32_t clipboard_hist_generation(void) { return L.clips; }

static notify_action_fn g_act;
static void* g_act_data;
static sd_note_t g_note;
static int note(int op, int i) {
    g_note.op = op; g_note.i = i; g_note.rc = 0;
    return shim_req(SD_NOTE, &g_note) < 0 ? 0 : g_note.rc;
}
void notify_init(void) {}
void notify_poll(void) {}
int  notify_has_active_toast(void) { return L.toast != 0; }
int  notify_get_active_toast(notify_item_t* out, uint32_t* remaining_ms) {
    if (!L.toast || !note(SDT_GET, 0)) return 0;
    *out = g_note.item;
    if (remaining_ms) *remaining_ms = g_note.remaining_ms;
    return 1;
}
void notify_dismiss_toast(void) { note(SDT_DISMISS, 0); L.toast = 0; }
void notify_set_action_callback(notify_action_fn cb, void* data) { g_act = cb; g_act_data = data; }
int  notify_trigger_action(uint32_t id) {
    int act = note(SDT_ACTION, (int)id);
    L.toast = 0;
    if (act >= 0 && g_act) g_act(act, g_act_data);
    return act;
}
int  notify_count(void) { return note(SDT_COUNT, 0); }
int  notify_peek(int i, notify_item_t* out) { int rc = note(SDT_PEEK, i); *out = g_note.item; return rc; }
int  notify_clear_history(void) { return note(SDT_CLEAR, 0); }
int  notify_post(const char* app, const char* title, const char* body, int action_id) {
    memset(&g_note.item, 0, sizeof(g_note.item));
    kstrlcpy(g_note.item.app, app ? app : "", sizeof(g_note.item.app));
    kstrlcpy(g_note.item.title, title ? title : "", sizeof(g_note.item.title));
    kstrlcpy(g_note.item.body, body ? body : "", sizeof(g_note.item.body));
    g_note.item.action_id = action_id;
    return note(SDT_POST, 0);
}

/* ── the apps ── */
int pkg_get(const char* name, pkg_info_t* out) {
    static sd_pkg_t p;
    kstrlcpy(p.name, name, sizeof(p.name));
    p.rc = -1;
    if (shim_req(SD_PKG, &p) < 0 || p.rc != 0) return -1;
    if (out) *out = p.info;
    return 0;
}
int pkg_list(pkg_info_t* out, int max) {
    sd_pkgs_t p = { (uint64_t)(uintptr_t)out, max, 0 };
    return shim_req(SD_PKGS, &p) < 0 ? 0 : p.n;
}
int pkg_is_desktop(const pkg_info_t* info) {
    return info && !banana_system_component(info->name) && !strcmp(info->type, "gui");
}
int pkg_run(const char* name, int argc, char** argv, int from_desktop, char* err, int ecap) {
    char* self[1] = { (char*)name };
    (void)from_desktop;
    if (argc <= 0) { argc = 1; argv = self; }
    return __banana->app_run(name, argc, argv, err, ecap);
}

static sd_win_t g_win;
static int win(int op, int id, uint32_t serial, int a, int b) {
    g_win.op = op; g_win.id = id; g_win.serial = serial; g_win.a = a; g_win.b = b; g_win.rc = 0;
    return shim_req(SD_WIN, &g_win) < 0 ? 0 : g_win.rc;
}
int app_kill(int owner) { return win(SDW_KILL, 0, 0, owner, 0); }
int app_uid(int id) { (void)id; return -1; }       /* (a user's popups end with their session) */

/* ── the apps' windows ── */
uint32_t winsrv_change(int id) { return L.change[id]; }
uint32_t winsrv_gen(int id) { return L.gen[id]; }
void winsrv_info(int id, winsrv_info_t* out) {
    static sd_info_t i;
    i.id = id;
    if (shim_req(SD_INFO, &i) < 0) memset(&i.i, 0, sizeof(i.i));
    *out = i.i;
    L.change[id] = out->change;                    /* (newer than the last look, maybe) */
}
void winsrv_looked(void) {
    static uint32_t said;
    if (L.serial == said) return;
    said = L.serial;
    win(SDW_LOOKED, 0, L.serial, 0, 0);
}
void winsrv_blit(int id, uint32_t serial, int x, int y, int w, int h, int clear) {
    sd_blit_t b = { id, serial, x, y, w, h, clear };
    shim_req(SD_BLIT, &b);
}
void winsrv_push(int id, uint32_t serial, const banana_event_t* ev) {
    sd_push_t p;
    memset(&p, 0, sizeof(p));
    p.id = id; p.serial = serial; p.ev = *ev;
    shim_req(SD_PUSH, &p);
}
void winsrv_resize(int id, uint32_t serial, int w, int h) { win(SDW_RESIZE, id, serial, w, h); }
void winsrv_stop(int id, uint32_t serial) { win(SDW_STOP, id, serial, 0, 0); }
int  winsrv_drop(int id, uint32_t serial, int x, int y, const char (*paths)[FS_PATH_LEN], int n) {
    sd_drop_t d = { id, serial, x, y, n, 0, (uint64_t)(uintptr_t)paths };
    return shim_req(SD_DROP, &d) < 0 ? 0 : d.rc;
}
void winsrv_focus(int id, int may_capture, int left) {           /* (called every pass: said when it is news) */
    static int i = -2, m, l;
    if (id == i && may_capture == m && left == l && !g_changed) return;
    g_changed = 0;
    i = id; m = may_capture; l = left;
    win(SDW_FOCUS, id, 0, may_capture, left);
}
int  winsrv_media_key(int key) { return win(SDW_MEDIA, 0, 0, key, 0); }
int  winsrv_raw_pump(void) { return 0; }           /* (the system's: those keys are not in the look) */
int  winsrv_captured(void) { return L.captured; }
int  winsrv_capture_pending(void) { return L.capture_pending; }
void winsrv_release_mouse(void) {
    if (L.captured < 0) return;
    win(SDW_RELEASE, 0, 0, 0, 0);
    L.captured = -1;
    g_changed = 1;
}
int  winsrv_capture_input(const mouse_state_t* m, int w, int h) { (void)m; (void)w; (void)h; return L.captured >= 0; }

/* ── files ── */
int trash_count(void) { int n = fx_count(TRASH_FILES); return n < 0 ? 0 : n; }
int fileops_is_dir(const char* path) { return fx_is_dir(path); }

/* ── what this program has none of: the administrator's question (the
 * system draws it over the picture), the lock screen, kernel terminals ── */
elevate_prompt_t* elevate_prompt(void) { static elevate_prompt_t none; return &none; }
int  elevate_prompt_focused(void) { return 0; }
void eprompt_draw(const fb_info_t* fi) { (void)fi; }
int  eprompt_click(int mx, int my) { (void)mx; (void)my; return 0; }
void eprompt_key(char c) { (void)c; }
/* (the on-screen keyboard too: the program has its button) */
int  osk_shown(void) { return L.osk & 1; }
int  osk_button(void) { return L.osk >> 1 & 1; }
void osk_show(int on) { if (!on != !osk_shown()) desk_order("osk"); }
void osk_place(const fb_info_t* fi, int bar) { (void)fi; (void)bar; }
void osk_draw(void) {}
int  osk_mouse(int x, int y, int down) { (void)x; (void)y; (void)down; return 0; }
int  osk_take_dirty(void) { return 0; }
int  login_is_locked(void) { return 0; }
int  tty_current(void) { return -1; }
int  tty_vt(int t) { (void)t; return 0; }
uint32_t timer_ticks(void) { return timer_ms() / 10u; }
void terminal_vt_get_buffer(int vt, const uint32_t** chars, const uint8_t** colors, int* w, int* h, int* stride) {
    (void)vt;
    *chars = NULL; *colors = NULL;
    *w = *h = *stride = 0;
}
void terminal_vt_get_cursor(int vt, size_t* row, size_t* col) { (void)vt; *row = *col = 0; }
void terminal_vt_set_size(int vt, int cols, int rows) { (void)vt; (void)cols; (void)rows; }
int  terminal_vt_get_active(void) { return 0; }
void terminal_vt_set_active(int vt) { (void)vt; }
uint32_t terminal_generation(void) { return 0; }
void terminal_putentryat(char c, uint8_t fg, uint8_t bg, size_t row, size_t col) { (void)c; (void)fg; (void)bg; (void)row; (void)col; }
void terminal_write_at(const char* s, uint8_t fg, uint8_t bg, size_t row, size_t col) { (void)s; (void)fg; (void)bg; (void)row; (void)col; }
void terminal_writeln(const char* s) { (void)s; }
void terminal_clear(void) {}
void theme_init(void) {}                           /* (loaded by the system, at SD_MAP) */
void wallpaper_load_config(void) {}
void clipboard_hist_load(void) {}
void boottime_mark(const char* what) { (void)what; }
int  task_is_background(void) { return 0; }
int  app_console_focused(void) { return 0; }
void terminal_set_reserved_bottom(size_t rows) { (void)rows; }

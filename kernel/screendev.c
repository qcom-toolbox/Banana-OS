/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The screen, as the desktop's program has it (screendev.h). */
#ifdef __x86_64__
#include "screendev.h"
#include "uaccess.h"
#include "acpi_sleep.h"
#include "app.h"
#include "audio.h"
#include "boottime.h"
#include "clipboard.h"

#include "serial.h"
#include "crash.h"
#include "desktop.h"
#include "../gui/cursor.h"
#include "../gui/eprompt.h"
#include "../gui/osk.h"
#include "../gui/appwin.h"
#include "../web/browser.h"
#include "elevate.h"
#include "fb.h"
#include "gpu.h"
#include "i18n.h"
#include "keyboard.h"
#include "kfile.h"
#include "kheap.h"

#include "kshm.h"
#include "kstring.h"
#include "passwd.h"
#include "settings.h"
#include "shell.h"
#include "sysconf.h"
#include "sysinfo.h"
#include "sysinstall.h"
#include "task.h"
#include "theme.h"
#include "timer.h"
#include "users.h"
#include "vcons.h"
#include "vmtools.h"
#include "wallpaper.h"

#define PIC_MAX_W 3840
#define PIC_MAX_H 2160

/* System calls run on the boot core, one at a time: nothing here is
 * interrupted but by a wait of its own - and by the timer interrupt, which
 * moves the pointer (cursor_tick). */
static int       g_opened;
static sd_look_t g_given, g_now;       /* what the program was told last; what there is */
static int       g_told;               /* (g_given is something) */

static int g_shape = CUR_ARROW;
static int g_swallow;                  /* the button held down went to the administrator's question */
static int g_left, g_was_captured;

/* ── the shared picture ── */
static kshm_t*   g_pic;                /* (its memory: one block, the back buffer) */
static uint32_t* g_px;
static int       g_pw, g_ph;
static uint32_t  g_screen = 1, g_repaint = 1, g_font = 1;
static volatile int g_away, g_showing;

static void pic_drop(void) {
    if (!g_pic) return;
    kshm_t* s = g_pic;
    fb_clear_backbuffer();
    g_pic = NULL;
    g_px = NULL;
    g_pw = g_ph = 0;
    kshm_put(s);                       /* (the program's mapping holds it until it lets go) */
}

static int pic_make(void) {
    const fb_info_t* fi = fb_info();
    if (!fi || !fi->width || !fi->height) return -19;
    int w = fi->width > PIC_MAX_W ? PIC_MAX_W : (int)fi->width, h = fi->height > PIC_MAX_H ? PIC_MAX_H : (int)fi->height;
    if (g_pic && w == g_pw && h == g_ph) return 0;
    pic_drop();
    for (;;) {
        size_t n = ((size_t)w * (size_t)h * 4u + 4095u) & ~(size_t)4095u;
        uint32_t* m = (uint32_t*)kmalloc_aligned(n, 4096);
        kshm_t* s = m ? kshm_wrap(m, n, kfree) : NULL;
        if (s) {
            memset(m, 0, n);
            g_pic = s; g_px = m; g_pw = w; g_ph = h;
            return 0;
        }
        kfree(m);
        if (w <= 800 && h <= 600) return -12;          /* not enough room: 800x600 (or less) at most */
        if (w > 800) w = 800;
        if (h > 600) h = 600;
    }
}

static long do_map(sd_map_t* m) {
    if (g_away) return -11;
    int rc = pic_make();
    if (rc) return rc;
    uintptr_t a = app_map_shared(g_pic, (uint64_t)g_pw * (uint64_t)g_ph * 4u);
    if (!a) return -12;
    /* the saved wallpaper; the themes, the one chosen */
    const fs_cred_t* c = fs_cred_swap(NULL);
    wallpaper_load_config();
    theme_init();
    fs_cred_swap(c);
    fb_set_backbuffer(g_px, (uint32_t)g_pw, (uint32_t)g_ph);
    cursor_screen((int)fb_info()->width, (int)fb_info()->height);
    m->px = a;
    m->w = g_pw;
    m->h = g_ph;
    m->screen = g_screen;
    return 0;
}

static long do_show(const sd_show_t* s) {
    static int shown;
    if (g_away || !g_px || s->screen != g_screen) return -11;
    g_showing = 1;
    int x, y, whole = s->whole;
    if (osk_shown()) {                                       /* the on-screen keyboard: over the picture where it was drawn again */
        int ox, oy, ow, oh;
        osk_place(fb_info(), APPWIN_BAR_H);
        osk_rect(&ox, &oy, &ow, &oh);
        if (whole || (s->x < ox + ow && s->x + s->w > ox && s->y < oy + oh && s->y + s->h > oy)) osk_draw();
    }
    if (elevate_prompt()->open) { eprompt_draw(fb_info()); whole = 1; }
    cursor_uncover();
    if (whole) fb_present_damage();
    else fb_present_part(s->x, s->y, s->w, s->h);
    cursor_pos(&x, &y);
    cursor_draw(x, y, winsrv_capture_pending() ? -1 : g_shape);
    g_showing = 0;
    if (!shown) { shown = 1; boottime_mark("the desktop's first frame"); }
    return 0;
}

static long do_blit(const sd_blit_t* b) {
    if (g_away || !g_px) return -11;
    int cw, ch;
    uintptr_t hold;                    /* (a frame copied on another core meanwhile: whole) */
    if (b->id < 0 || b->id >= APPWIN_MAX || b->w <= 0 || b->h <= 0 ||
        b->x < -32768 || b->x > 32767 || b->y < -32768 || b->y > 32767) return -22;
    const uint32_t* px = winsrv_lock(b->id, b->serial, &cw, &ch, &hold);
    if (!px) return -2;                /* (closed since the last look) */
    int n = b->w < cw ? b->w : cw, m = b->h < ch ? b->h : ch;
    int x0 = b->x < 0 ? -b->x : 0, x1 = n > g_pw - b->x ? g_pw - b->x : n;
    for (int y = b->y < 0 ? -b->y : 0; y < m && b->y + y < g_ph && x0 < x1; y++) {
        const uint32_t* s = px + (size_t)y * (size_t)cw;
        uint32_t* d = g_px + (long)(b->y + y) * g_pw + b->x;
        if (!b->clear) memcpy(d + x0, s + x0, (size_t)(x1 - x0) * 4u);
        else for (int x = x0; x < x1; x++) if (s[x] != BANANA_CLEAR) d[x] = s[x];
    }
    winsrv_unlock(b->id, hold);
    return 0;
}

/* ── the mouse and the keyboard ── */

/* (the timer interrupt leaves the pointer alone meanwhile) */
static void follow(int x, int y) {
    if (g_away || !g_px || g_showing) return;
    g_showing = 1;
    cursor_follow(x, y, g_shape);
    g_showing = 0;
}

void screendev_cursor_tick(void) {
    if (g_opened && g_px && !g_away && !g_showing && !winsrv_capture_pending()) cursor_tick();
}

/* the on-screen keyboard looks different: a key only (it alone is drawn again), or it came, went or moved */
static void osk_refresh(void) {
    static int was_x, was_y, was_w;
    int x, y, w, h, px, py;
    if (!osk_take_dirty()) return;
    osk_place(fb_info(), APPWIN_BAR_H);
    osk_rect(&x, &y, &w, &h);
    if (x != was_x || y != was_y || w != was_w || !w) { was_x = x; was_y = y; was_w = w; g_repaint++; return; }
    if (g_away || !g_px || g_showing || elevate_prompt()->open) { g_repaint++; return; }
    g_showing = 1;
    cursor_uncover();
    osk_draw();
    fb_present_part(x, y, w, h);
    cursor_pos(&px, &py);
    cursor_draw(px, py, winsrv_capture_pending() ? -1 : g_shape);
    g_showing = 0;
}

static void feed_mouse(sd_look_t* l) {
    const fb_info_t* fi = fb_info();
    int w = (int)fi->width, h = (int)fi->height;
    cursor_screen(w, h);
    /* (the timer interrupt moves the pointer too: interrupts off while it changes here) */
    uintptr_t fl;
    __asm__ volatile("pushf; pop %0; cli" : "=r"(fl) :: "memory");
    int captured = winsrv_captured() >= 0;
    if (captured != g_was_captured) { vmtools_capture_pointer(captured); g_repaint++; g_was_captured = captured; }
    mouse_state_t m = captured ? mouse_read_raw() : mouse_read();
    if (captured && winsrv_capture_input(&m, w, h)) m.dx = m.dy = m.abs = m.dz = 0;
    int x, y;
    cursor_feed(&m, &x, &y);
    if (fl & 0x200) __asm__ volatile("sti" ::: "memory");
    int left = m.btn_left != 0, press = left && !g_left;
    g_left = left;
    if (!left) g_swallow = 0;
    if (press && !captured && elevate_prompt()->open) {      /* the administrator's question first */
        if (eprompt_click(x, y)) g_swallow = 1;
        g_repaint++;
    }
    int keys = 0;                                            /* then the on-screen keyboard (a finger that rests on it: still a press) */
    if (!captured && !g_swallow) keys = osk_mouse(x, y, left || m.btn_right);
    osk_refresh();
    if (!captured) follow(x, y);
    l->x = x;
    l->y = y;
    l->dz += m.dz;
    l->buttons = (left && !g_swallow && !keys ? 1 : 0) | (m.btn_right && !keys ? 2 : 0) | (m.btn_middle ? 4 : 0);
}

static void feed_keys(sd_look_t* l) {
    winsrv_raw_pump();                 /* (a window that wants the keys raw: they are its) */
    int k;
    while (l->nfkeys < SD_FKEYS && (k = keyboard_take_fkey())) l->fkey[l->nfkeys++] = k;
    while (l->nkeys < SD_KEYS - 4) {
        char c = keyboard_desktop_getchar();
        if (!c) break;
        if (elevate_prompt_focused()) {                      /* the administrator's question, clicked into */
            if (c == 27) {
                char c2 = keyboard_desktop_getchar();
                if (c2 == '[') { char c3 = keyboard_desktop_getchar(); if (c3 >= '0' && c3 <= '9') keyboard_desktop_getchar(); continue; }
            }
            eprompt_key(c);
            g_repaint++;
            continue;
        }
        l->key[l->nkeys] = (uint8_t)c;
        l->key_mods[l->nkeys++] = (uint8_t)keyboard_char_mods();
    }
}

static int g_nmsg;

static void state(sd_look_t* l) {
    const fb_info_t* fi = fb_info();
    l->w = fi ? (int)fi->width : 0;
    l->h = fi ? (int)fi->height : 0;
    l->screen = g_screen;
    l->repaint = g_repaint;
    l->away = g_away;
    l->mods = keyboard_mods();
    l->press_ms = keyboard_last_press_ms();
    l->captured = winsrv_captured();
    l->capture_pending = winsrv_capture_pending();
    l->serial = winsrv_serial();
    for (int i = 0; i < APPWIN_MAX; i++) { l->change[i] = winsrv_change(i); l->gen[i] = winsrv_gen(i); }
    l->wallpaper = wallpaper_generation();
    l->theme = theme_generation();
    l->lang = i18n_generation();
    l->font = g_font;
    l->clips = clipboard_hist_generation();
    l->volume = audio_get_volume();
    notify_item_t n;
    l->toast = notify_get_active_toast(&n, NULL) ? n.id : 0;
    l->browser_seq = browser_request_seq();
    l->messages = g_nmsg;
    l->osk = osk_shown() | osk_button() << 1;
}

int screendev_look(sd_look_t* l) {
    uint32_t wait = l->wait_ms;
    sd_look_t* n = &g_now;
    n->dz = n->nkeys = n->nfkeys = 0;
    n->wait_ms = 0;
    if (!g_away && !crash_in_progress() && !crash_preview_active()) { feed_mouse(n); feed_keys(n); }
    state(n);
    int news = !g_told || n->dz || n->nkeys || n->nfkeys || memcmp(n, &g_given, __builtin_offsetof(sd_look_t, dz)) != 0;
    if (news) { g_given = *n; g_told = 1; }
    *l = *n;
    l->wait_ms = wait;
    return news;
}

/* ── what it asks for ── */

/* the words of an order: the first, and what is after it */
static int is(const char* t, const char* w, const char** rest) {
    size_t n = strlen(w);
    if (strncmp(t, w, n) || (t[n] && t[n] != ' ')) return 0;
    *rest = t[n] ? t + n + 1 : t + n;
    return 1;
}

static long do_order(sd_order_t* o) {
    const char* a;
    o->text[sizeof(o->text) - 1] = 0;
    o->answer[0] = 0;
    char* t = o->text;
    if (is(t, "lock", &a)) { desktop_lock(0); return 0; }
    if (is(t, "switch", &a)) { desktop_lock(1); return 0; }
    if (is(t, "quit", &a)) { desktop_quit(-1); return 0; }
    if (is(t, "restart", &a)) { shell_power(1); return 0; }          /* (saves the files first) */
    if (is(t, "shutdown", &a)) { shell_power(0); return 0; }
    if (is(t, "sleep", &a)) { shell_sleep(); g_repaint++; return 0; }
    if (is(t, "console", &a)) {
        if (!vcons_running() || a[0] < '0' || a[0] > '9' || a[1] || a[0] - '0' >= VCONS_SCREENS) return -22;
        desktop_quit(a[0] - '0');
        return 0;
    }
    if (is(t, "osk", &a)) { osk_show(!osk_shown()); return 0; }
    if (is(t, "layout", &a)) { kstrlcpy(o->answer, keyboard_toggle_layout(), sizeof(o->answer)); return 0; }
    if (is(t, "log", &a)) { klog("desktop: %s\n", a); return 0; }
    if (is(t, "browser", &a)) { browser_request(a); return 0; }
    if (is(t, "sysconf", &a)) {
        char* p[3] = { (char*)a, NULL, NULL };
        for (int i = 1; i < 3; i++) {
            char* e = strchr(p[i - 1], '\001');
            if (!e) return -22;
            *e = 0;
            p[i] = e + 1;
        }
        int neg = p[0][0] == '-';
        uint32_t page = 0;
        k_parse_u32(p[0] + neg, &page);
        sysconf_request(neg ? -(int)page : (int)page, strcmp(p[1], "-") ? p[1] : NULL, strcmp(p[2], "-") ? p[2] : NULL);
        return 0;
    }
    return -22;
}

static long do_facts(sd_facts_t* f) {
    char why[64];
    const user_t* u = session_user();
    const user_t* two[2];
    memset(f, 0, sizeof(*f));
    f->installer = installer_available() != 0;
    f->live = sysinfo_live_boot() != 0;
    f->sleep = acpi_s3_status(why, sizeof(why)) == 0;
    f->people = users_people(two, 2);
    f->password = u && passwd_is_set(u->name);
    f->consoles = vcons_running() != 0;
    f->uid = session_uid();
    kstrlcpy(f->user, u ? u->name : "", sizeof(f->user));
    kstrlcpy(f->home, u ? u->home : "", sizeof(f->home));
    kstrlcpy(f->terminal, shell_terminal_path(), sizeof(f->terminal));
    return 0;
}

static long do_clip(sd_clip_t* c) {
    switch (c->op) {
    case SDC_COUNT: c->rc = clipboard_hist_count(); return 0;
    case SDC_PEEK: {
        int pin = 0;
        c->rc = clipboard_hist_peek(c->i, c->text, sizeof(c->text), &c->len, &pin);
        c->pinned = pin;
        return 0;
    }
    case SDC_USE: c->rc = clipboard_hist_use(c->i); return 0;
    case SDC_DELETE: c->rc = clipboard_hist_delete(c->i); return 0;
    case SDC_PIN: c->rc = clipboard_hist_pin(c->i, c->on); return 0;
    case SDC_CLEAR: c->rc = clipboard_hist_clear(); return 0;
    }
    return -22;
}

static long do_note(sd_note_t* n) {
    n->rc = 0;
    switch (n->op) {
    case SDT_GET: n->rc = notify_get_active_toast(&n->item, &n->remaining_ms); return 0;
    case SDT_DISMISS: notify_dismiss_toast(); return 0;
    case SDT_ACTION: n->rc = notify_trigger_action((uint32_t)n->i); return 0;     /* (read; the program does it) */
    case SDT_COUNT: n->rc = notify_count(); return 0;
    case SDT_PEEK: n->rc = notify_peek(n->i, &n->item); return 0;
    case SDT_CLEAR: n->rc = notify_clear_history(); return 0;
    case SDT_POST:
        n->item.app[sizeof(n->item.app) - 1] = n->item.title[sizeof(n->item.title) - 1] = n->item.body[sizeof(n->item.body) - 1] = 0;
        n->rc = notify_post(n->item.app, n->item.title, n->item.body, n->item.action_id);
        return 0;
    }
    return -22;
}

static long do_win(sd_win_t* w) {
    w->rc = 0;
    if (w->op != SDW_LOOKED && w->op != SDW_RELEASE && w->op != SDW_MEDIA && w->op != SDW_FOCUS && w->op != SDW_KILL &&
        (w->id < 0 || w->id >= APPWIN_MAX)) return -22;
    switch (w->op) {
    case SDW_LOOKED: winsrv_looked_at(w->serial); return 0;
    case SDW_RESIZE: winsrv_resize(w->id, w->serial, w->a, w->b); return 0;
    case SDW_STOP: winsrv_stop(w->id, w->serial); return 0;
    case SDW_FOCUS: winsrv_focus(w->id >= 0 && w->id < APPWIN_MAX ? w->id : -1, w->a, w->b); return 0;
    case SDW_RELEASE: winsrv_release_mouse(); return 0;
    case SDW_MEDIA: w->rc = winsrv_media_key(w->a); return 0;
    case SDW_KILL:                     /* (the app of one of the windows there are) */
        w->rc = -1;
        for (int i = 0; i < APPWIN_MAX; i++) {
            winsrv_info_t in;
            winsrv_info(i, &in);
            if (in.serial && in.app_mem && in.owner == w->a) { w->rc = app_kill(w->a); break; }
        }
        return 0;
    }
    return -22;
}

/* ── what it tells ── */
static sd_windows_t* g_wins;
static char*         g_menu;

int screendev_windows(gui_win_info_t* out, int max) {
    int n = g_wins ? g_wins->n : 0;
    if (n > max) n = max;
    for (int i = 0; i < n; i++) out[i] = g_wins->w[i];
    return n;
}
int screendev_window_owner(int handle) {
    for (int i = 0; g_wins && i < g_wins->n; i++) if (g_wins->w[i].handle == handle) return g_wins->owner[i];
    return -1;
}
int screendev_menu(char* out, int cap) { return (int)kstrlcpy(out, g_menu ? g_menu : "", (size_t)cap); }

static long do_windows(const sd_windows_t* w) {
    if (w->n < 0 || w->n > SD_WINDOWS_MAX) return -22;
    if (!g_wins && !(g_wins = (sd_windows_t*)kmalloc(sizeof(*g_wins)))) return -12;
    *g_wins = *w;
    for (int i = 0; i < g_wins->n; i++) g_wins->w[i].title[sizeof(g_wins->w[i].title) - 1] = 0;
    return 0;
}
static long do_menu(const sd_menu_t* m) {
    if (!g_menu && !(g_menu = (char*)kmalloc(sizeof(m->text)))) return -12;
    memcpy(g_menu, m->text, sizeof(m->text));
    g_menu[sizeof(m->text) - 1] = 0;
    return 0;
}

/* ── messages ── */
typedef struct msg { struct msg* next; uint32_t id, len; int wait, done, rc; char text[]; } msg_t;
static msg_t*   g_msgs;                /* not read yet, the oldest first */
static msg_t*   g_asked;               /* read, their answers waited for */
static uint32_t g_msg_id;

int screendev_tell(int wait, int n, const char* const* words) {
    size_t len = 1;
    for (int i = 0; i < n; i++) len += strlen(words[i] ? words[i] : "") + 1;
    if (len > (64u + 2u) * FS_PATH_LEN || g_nmsg >= 64) return -1;
    msg_t* m = (msg_t*)kmalloc(sizeof(msg_t) + len);
    if (!m) return -1;
    memset(m, 0, sizeof(*m));
    char* o = m->text;
    for (int i = 0; i < n; i++) {
        size_t l = strlen(words[i] ? words[i] : "");
        if (i) *o++ = '\001';
        memcpy(o, words[i] ? words[i] : "", l);
        o += l;
    }
    *o = 0;
    m->len = (uint32_t)(o - m->text);
    m->id = ++g_msg_id;
    m->wait = wait;
    msg_t** at = &g_msgs;
    while (*at) at = &(*at)->next;
    *at = m;
    g_nmsg++;
    if (!wait) return 0;
    uint32_t t0 = timer_ms();
    while (!m->done && gui_is_enabled() && timer_ms() - t0 < 3000) task_sleep_ms(5);
    for (msg_t** p = &g_msgs; *p; p = &(*p)->next) if (*p == m) { *p = m->next; g_nmsg--; break; }
    for (msg_t** p = &g_asked; *p; p = &(*p)->next) if (*p == m) { *p = m->next; break; }
    int rc = m->done ? m->rc : -1;
    kfree(m);
    return rc;
}

static long do_message(sd_message_t* q) {
    msg_t* m = g_msgs;
    q->len = 0;
    if (!m) return 0;
    if (q->cap <= m->len || !app_user_ok((void*)(uintptr_t)q->buf, q->cap)) return -14;
    user_copy((void*)(uintptr_t)q->buf, m->text, m->len + 1);
    q->len = m->len;
    q->id = m->id;
    q->wants = m->wait;
    g_msgs = m->next;
    g_nmsg--;
    if (m->wait) { m->next = g_asked; g_asked = m; }
    else kfree(m);
    return 0;
}
static long do_answer(const sd_answer_t* a) {
    for (msg_t* m = g_asked; m; m = m->next) if (m->id == a->id) { m->rc = a->rc; m->done = 1; return 0; }
    return 0;                          /* (nobody waits any more) */
}

long screendev_request(unsigned long req, void* arg) {
    const fs_cred_t* c;
    switch (req) {
    case SD_MAP: return do_map((sd_map_t*)arg);
    case SD_SHOW: return do_show((const sd_show_t*)arg);
    case SD_POINTER: {
        int s = ((const sd_pointer_t*)arg)->shape, x, y;
        if (s < -1 || s > CUR_RESIZE) return -22;
        g_shape = s;
        cursor_pos(&x, &y);
        if (!winsrv_capture_pending()) follow(x, y);
        return 0;
    }
    case SD_WALLPAPER: {
        const sd_wallpaper_t* w = (const sd_wallpaper_t*)arg;
        if (w->w <= 0 || w->h <= 0 || w->w > PIC_MAX_W || w->h > PIC_MAX_H || w->stride < w->w || w->stride > PIC_MAX_W ||
            !app_user_ok((void*)(uintptr_t)w->px, (size_t)w->stride * (size_t)w->h * 4u)) return -14;
        sd_wallpaper_t k = *w;
        c = fs_cred_swap(NULL);        /* (the system's setting, wherever the picture is) */
        uintptr_t open = user_open();
        wallpaper_render((uint32_t*)(uintptr_t)k.px, k.w, k.h, k.stride);
        user_close(open);
        fs_cred_swap(c);
        return 0;
    }
    case SD_INFO: {
        sd_info_t* i = (sd_info_t*)arg;
        if (i->id < 0 || i->id >= APPWIN_MAX) return -22;
        winsrv_info(i->id, &i->i);
        return 0;
    }
    case SD_BLIT: return do_blit((const sd_blit_t*)arg);
    case SD_PUSH: { const sd_push_t* p = (const sd_push_t*)arg; winsrv_push(p->id, p->serial, &p->ev); return 0; }
    case SD_WIN: return do_win((sd_win_t*)arg);
    case SD_DROP: {
        sd_drop_t* d = (sd_drop_t*)arg;
        if (d->n <= 0 || d->n > 64 || !app_user_ok((void*)(uintptr_t)d->paths, (size_t)d->n * FS_PATH_LEN)) return -14;
        char (*k)[FS_PATH_LEN] = (char (*)[FS_PATH_LEN])kmalloc((size_t)d->n * FS_PATH_LEN);
        if (!k) return -12;
        user_copy(k, (const void*)(uintptr_t)d->paths, (size_t)d->n * FS_PATH_LEN);
        for (int i = 0; i < d->n; i++) k[i][FS_PATH_LEN - 1] = 0;
        d->rc = winsrv_drop(d->id, d->serial, d->x, d->y, (const char (*)[FS_PATH_LEN])k, d->n);
        kfree(k);
        return 0;
    }
    case SD_ORDER: {
        c = fs_cred_swap(NULL);
        long rc = do_order((sd_order_t*)arg);
        fs_cred_swap(c);
        return rc;
    }
    case SD_SETTING: {
        sd_setting_t* s = (sd_setting_t*)arg;
        s->key[sizeof(s->key) - 1] = 0;
        s->value[sizeof(s->value) - 1] = 0;
        if (strncmp(s->key, "taskbar_", 8)) return -1;
        c = fs_cred_swap(NULL);
        s->rc = 0;
        if (s->set) settings_set(s->key, s->value);
        else s->rc = settings_get(s->key, s->value, sizeof(s->value));
        fs_cred_swap(c);
        return 0;
    }
    case SD_FACTS: return do_facts((sd_facts_t*)arg);
    case SD_CLIP: {
        c = fs_cred_swap(NULL);        /* (/etc/clipboard-pinned) */
        long rc = do_clip((sd_clip_t*)arg);
        fs_cred_swap(c);
        return rc;
    }
    case SD_NOTE: return do_note((sd_note_t*)arg);
    case SD_PKG: {
        sd_pkg_t* p = (sd_pkg_t*)arg;
        p->name[sizeof(p->name) - 1] = 0;
        p->rc = pkg_get(p->name, &p->info);
        return 0;
    }
    case SD_PKGS: {
        sd_pkgs_t* p = (sd_pkgs_t*)arg;
        if (p->max <= 0 || p->max > 4096 || !app_user_ok((void*)(uintptr_t)p->out, (size_t)p->max * sizeof(pkg_info_t))) return -14;
        pkg_info_t* k = (pkg_info_t*)kmalloc((size_t)p->max * sizeof(pkg_info_t));
        if (!k) return -12;
        p->n = pkg_list(k, p->max);
        if (p->n > 0) user_copy((void*)(uintptr_t)p->out, k, (size_t)(p->n < p->max ? p->n : p->max) * sizeof(pkg_info_t));
        kfree(k);
        return 0;
    }
    case SD_WINDOWS: return do_windows((const sd_windows_t*)arg);
    case SD_MENU: return do_menu((const sd_menu_t*)arg);
    case SD_MESSAGE: return do_message((sd_message_t*)arg);
    case SD_ANSWER: return do_answer((const sd_answer_t*)arg);
    }
    return -25;
}

/* ── opening it, and what kernel/desktop.c does with it ── */

int screendev_open(void) {
    if (g_opened) return -16;
    if (!gui_is_enabled()) return -19;
    g_opened = 1;
    g_told = 0;
    g_left = 0;
    g_swallow = 0;
    g_was_captured = 0;
    g_shape = CUR_ARROW;
    g_repaint++;
    return 0;
}
void screendev_close(void) {
    g_opened = 0;
    winsrv_release_mouse();
    vmtools_capture_pointer(0);
    winsrv_focus(-1, 0, 0);
    if (g_wins) g_wins->n = 0;
}
int  screendev_opened(void) { return g_opened; }
void screendev_repaint(void) { g_repaint++; }
void screendev_text_changed(void) { g_font++; }
void screendev_new_screen(void) {
    g_screen++;
    g_repaint++;
    cursor_image_lost();
    cursor_lost();
}
void screendev_away(int on) {
    if (on) {
        g_away = 1;
        while (g_showing) task_yield();
    } else {
        g_away = 0;
        screendev_new_screen();
    }
}
int  screendev_is_away(void) { return g_away; }
void screendev_drop(void) {
    while (g_showing) task_yield();
    pic_drop();
    for (msg_t* m; (m = g_msgs) != NULL; ) {
        g_msgs = m->next;
        g_nmsg--;
        if (m->wait) { m->next = g_asked; g_asked = m; m->rc = -1; m->done = 1; }     /* (who waits frees it) */
        else kfree(m);
    }
    g_nmsg = 0;
}
#endif

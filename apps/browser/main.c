/* SPDX-License-Identifier: GPL-3.0-or-later */
/* browser [--classic] [--seq N] [ADDRESS]: Ladybird where it can run (below),
 * else the web browser's window - tabs, the address
 * bar and what it suggests, the toolbar, the downloads button, menus, the
 * status line - as it was in the kernel (web/browser.c, now its engine).
 * Each tab is a browser view of the engine (web_ctl BANANA_WEBCTL_OPEN): the
 * page is loaded, run and drawn there (pages in their own restricted
 * processes, as before); this app shows its picture and passes it the mouse
 * and the keys. The desktop's `browser ADDRESS` while it is open comes
 * through /proc/browserreq (a new tab). The downloads are this app's too:
 * the engine hands it the address (BANANA_WEBCTL_DLREQ), a thread of its own
 * streams it into ~/Downloads (http_save, as the user), and it makes the
 * about:downloads page (BANANA_WEBCTL_APPNAV / _HTML). */
#include <banana.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>
#include "i18n.h"
#include "kport.h"
#include "gfx.h"
#include "fb.h"
#include "ctxmenu.h"
#include "kbnav.h"
#include "filechooser.h"
#include "utf8.h"
#include "bhist.h"

#define TABS_Y    6
#define TAB_H     30
#define BAR_Y     (TABS_Y + TAB_H)      /* the toolbar's band, joined to the tab shown */
#define BAR_H     42
#define TOOL_Y    (BAR_Y + 5)
#define TOOL_H    32
#define VIEW_X    0
#define VIEW_Y    (BAR_Y + BAR_H + 1)
#define STATUS_H  20
#define SB_W      12                    /* scrollbar */
#define BTN_W     32                    /* back, forward, reload, home: round buttons */
#define ADDR_X    (8 + 4 * (BTN_W + 2) + 6)
#define ADDR_PAD  14                    /* the text's room inside the address field */
#define GO_W      30                    /* the Go arrow at its right end, while it has the keys */
#define TAB_W     220
#define DLBTN_W   32                    /* the downloads button, right of the address */

#define C_STRIP   0x00151A20u           /* behind the tabs */
#define C_BAR     0x00262D37u           /* the tab shown and the toolbar */
#define C_HOVER   0x00384150u
#define C_FIELD   0x00181D24u
#define C_FIELD_H 0x001E242Cu
#define C_RING    0x005B9BF0u
#define C_SEL     0x002C5A9Au
#define C_LINK    0x008AB4F8u
#define MAX_TABS  8
#define URLN      4096
#define HOME_URL  "about:home"

#define C_TITLE   0x00384562u
#define C_TEXT    0x00E8EEF6u
#define C_DIM     0x00AAB6C6u
#define C_ERR     0x00F08070u

typedef struct {
    int  v;                             /* its view (the engine's tab) */
    char title[128];
    char addr[URLN];                    /* where it is */
    banana_webstate_t st;
    int  was_loading;
    int  follow;                        /* the download its status line follows (its id) */
    char follow_msg[240];               /* what its status line last said of it */
} tab_t;

static int    g_win, W = 780, H = 560, g_focused = 1, g_quit;
static tab_t  g_t[MAX_TABS];
static int    g_n, g_cur;
static uint32_t g_gen = 1;              /* the window changed: drawn again */
static uint32_t g_seq;                  /* the last /proc/browserreq request taken */

/* the address bar: focused, its text being edited (g_edit) with a caret */
static int  g_addr_focus, g_addr_all, g_addr_cur, g_addr_view;
static char g_edit[URLN];
#define SUG_MAX 6
#define SUG_H   36
static int  g_sug[SUG_MAX], g_sug_n, g_sug_sel = -1;

/* the mouse over the page: a click, or a text selection (page coordinates) */
static int  g_press, g_selecting, g_px, g_py, g_sx, g_sy, g_sel_on;
static int  g_sb_drag, g_sb_drag_dy, g_mx, g_my;
static int  g_hover = -1;              /* what the mouse is over (hit()): drawn lighter */

static char g_alert[256];
static int  g_pick_on, g_pick_tab = -1;
static char g_pick_path[1024];
static int  g_pick_done;

/* downloads: this window's own (the engine hands it an address,
 * BANANA_WEBCTL_DLREQ; http_save streams it into the file on a thread) */
#define DL_MAX   40                     /* entries kept in the list */
#define DL_RUN   2                      /* downloads at once (more wait their turn) */
enum { DL_QUEUED, DL_RUNNING, DL_DONE, DL_FAILED, DL_CANCELLED };
typedef struct {
    int  used, id, state;
    unsigned long long got, total;      /* (what it ended with; running: prog's) */
    unsigned when;
    int  view;                          /* the tab that handed it (its cookies), -1 */
    int  fd, thread;
    volatile int finished;
    int  rc;
    banana_http_prog_t prog;
    char name[256], path[1024], url[URLN], err[128];
} dl_t;
static dl_t g_dl[DL_MAX];
static int  g_dl_next = 1, g_dl_new;
static unsigned g_dl_gen;              /* the list changed */

static int view_w(void) { return W - 2 * VIEW_X - SB_W; }
static int view_h(void) { int h = H - VIEW_Y - STATUS_H; return h < 16 ? 16 : h; }
static int addr_w(void) { return W - ADDR_X - 6 - DLBTN_W - 8; }
static tab_t* cur(void) { return g_n ? &g_t[g_cur] : NULL; }
static int inside(int mx, int my, int x, int y, int w, int h) { return mx >= x && mx < x + w && my >= y && my < y + h; }

static int ctl(tab_t* t, int op, const void* in, unsigned len, void* out, unsigned cap) {
    return __banana->web_ctl(t ? t->v : -1, op, in, len, out, cap);
}
static void ctl_str(tab_t* t, int op, const char* s) { ctl(t, op, s, (unsigned)strlen(s), NULL, 0); }

/* a message in a tab's status line */
static void status(tab_t* t, const char* msg, int err) {
    if (!t) return;
    char b[170];
    snprintf(b, sizeof(b), "%c%s", err ? '1' : '0', msg);
    ctl_str(t, BANANA_WEBCTL_STATUS, b);
    g_gen++;
}

static void refresh_state(tab_t* t) {
    ctl(t, BANANA_WEBCTL_STATE, NULL, 0, &t->st, sizeof(t->st));
}

/* a tab's title and address (the engine's titles have no accents: this window's own page is named here) */
static void page_info(tab_t* t) {
    __banana->web_info(t->v, t->title, sizeof(t->title), t->addr, sizeof(t->addr));
    if (!strncmp(t->addr, "about:downloads", 15)) snprintf(t->title, sizeof(t->title), "%s", _("Downloads"));
}

/* ── tabs ─────────────────────────────────────────────────────────── */

static void show(int i) {
    if (i < 0 || i >= g_n) return;
    for (int k = 0; k < g_n; k++) ctl_str(&g_t[k], BANANA_WEBCTL_SHOW, k == i ? "1" : "0");
    g_cur = i;
    g_addr_focus = 0;
    g_sug_n = 0;
    g_sel_on = 0;
    g_gen++;
}

static void new_tab(const char* url) {
    if (g_n == MAX_TABS) { status(cur(), _("Too many tabs (8 at most)"), 1); return; }
    int wh[2] = { view_w(), view_h() };
    int v = __banana->web_ctl(-1, BANANA_WEBCTL_OPEN, wh, sizeof(wh), NULL, 0);
    if (v < 0) { status(cur(), _("Cannot open a tab (the engine has no room)"), 1); return; }
    int at = g_n ? g_cur + 1 : 0;
    memmove(&g_t[at + 1], &g_t[at], sizeof(tab_t) * (size_t)(g_n - at));
    memset(&g_t[at], 0, sizeof(tab_t));
    g_t[at].v = v;
    snprintf(g_t[at].addr, sizeof(g_t[at].addr), "%s", url && *url ? url : HOME_URL);
    g_n++;
    __banana->web_load(v, url && *url ? url : HOME_URL);
    g_t[at].st.loading = 1;
    show(at);
}

static void close_tab(int i) {
    if (i < 0 || i >= g_n) return;
    __banana->web_close(g_t[i].v);
    if (g_pick_tab == i) { g_pick_on = 0; g_pick_tab = -1; fc_close(); }
    memmove(&g_t[i], &g_t[i + 1], sizeof(tab_t) * (size_t)(g_n - i - 1));
    g_n--;
    if (!g_n) { g_quit = 1; return; }               /* the last tab closes the window */
    show(g_cur >= g_n ? g_n - 1 : g_cur > i ? g_cur - 1 : g_cur);
}

static void go(tab_t* t, const char* url) {
    if (!t) { new_tab(url); return; }
    __banana->web_load(t->v, url);
    snprintf(t->addr, sizeof(t->addr), "%s", url);
    t->st.loading = 1;
    g_addr_focus = 0;
    g_sel_on = 0;
    g_gen++;
}

/* the downloads page: its tab, or a new one */
static void downloads_page(void) {
    int k = 0;
    for (; k < g_n; k++) if (!strcmp(g_t[k].addr, "about:downloads")) break;
    if (k < g_n) { show(k); go(&g_t[k], "about:downloads"); }
    else new_tab("about:downloads");
    g_dl_new = 0;
}

/* ── the address bar: a caret, and what it suggests (Chrome's omnibox) ── */

static void addr_suggest(void) {
    g_sug_n = g_addr_focus && g_edit[0] ? bh_match(g_edit, g_sug, SUG_MAX) : 0;
    g_sug_sel = -1;
}

static void addr_focus_all(tab_t* t) {
    g_addr_focus = 1;
    g_addr_all = 1;
    snprintf(g_edit, sizeof(g_edit), "%s", t ? t->addr : "");
    g_addr_cur = (int)strlen(g_edit);
    g_addr_view = 0;
    g_sug_n = 0;
    g_sug_sel = -1;
    g_gen++;
}

static void addr_go(tab_t* t) {
    char url[URLN];
    snprintf(url, sizeof(url), "%s", g_sug_sel >= 0 && g_sug_sel < g_sug_n ? bh_url(g_sug[g_sug_sel]) : g_edit);
    g_sug_n = 0;
    g_sug_sel = -1;
    go(t, url);
}

static void addr_insert(const char* s, int n) {
    if (g_addr_all) { g_edit[0] = 0; g_addr_cur = 0; g_addr_view = 0; g_addr_all = 0; }
    int len = (int)strlen(g_edit);
    if (g_addr_cur > len) g_addr_cur = len;
    if (len + n > (int)sizeof(g_edit) - 1) n = (int)sizeof(g_edit) - 1 - len;
    if (n <= 0) return;
    memmove(g_edit + g_addr_cur + n, g_edit + g_addr_cur, (size_t)(len - g_addr_cur + 1));
    memcpy(g_edit + g_addr_cur, s, (size_t)n);
    g_addr_cur += n;
}

/* Backspace (back) or Delete: the character before / after the caret */
static void addr_delete(int back) {
    int len = (int)strlen(g_edit);
    if (g_addr_all) { g_edit[0] = 0; g_addr_cur = g_addr_view = 0; g_addr_all = 0; return; }
    if (g_addr_cur > len) g_addr_cur = len;
    int a = back ? u8_prev(g_edit, g_addr_cur) : g_addr_cur;
    int b = back ? g_addr_cur : u8_next(g_edit, len, g_addr_cur);
    if (a == b) return;
    memmove(g_edit + a, g_edit + b, (size_t)(len - b + 1));
    g_addr_cur = a;
}

/* a typed character while the address bar has the keys */
static void addr_key(tab_t* t, char c) {
    if (c == 1) { g_addr_all = 1; g_gen++; return; }                       /* Ctrl+A */
    if (c == '\n') { addr_go(t); return; }
    if (c == 27) {                                                          /* Esc: the list, then the edit */
        if (g_sug_n) g_sug_n = 0;
        else g_addr_focus = 0;
        g_gen++;
        return;
    }
    if (c == '\b') addr_delete(1);
    else if ((unsigned char)c >= 32) addr_insert(&c, 1);
    else return;
    g_addr_all = 0;
    addr_suggest();
    g_gen++;
}

/* the arrows and Delete in the address bar */
static void addr_arrow(int k) {
    int len = (int)strlen(g_edit);
    if (g_addr_cur > len) g_addr_cur = len;
    if (k == BANANA_KEY_UP || k == BANANA_KEY_DOWN) {                       /* through the suggestions */
        if (!g_sug_n) return;
        if (k == BANANA_KEY_DOWN) g_sug_sel = g_sug_sel + 1 < g_sug_n ? g_sug_sel + 1 : g_sug_n - 1;
        else g_sug_sel = g_sug_sel >= 0 ? g_sug_sel - 1 : -1;
        g_gen++;
        return;
    }
    if (k == BANANA_KEY_DELETE) { addr_delete(0); addr_suggest(); }
    else if (k == BANANA_KEY_LEFT) g_addr_cur = g_addr_all ? 0 : u8_prev(g_edit, g_addr_cur);
    else if (k == BANANA_KEY_RIGHT) g_addr_cur = g_addr_all ? len : u8_next(g_edit, len, g_addr_cur);
    else if (k == BANANA_KEY_HOME) g_addr_cur = 0;
    else if (k == BANANA_KEY_END) g_addr_cur = len;
    else return;
    g_addr_all = 0;
    g_gen++;
}

/* ── the clipboard ─────────────────────────────────────────────────── */

static void copy_selection(tab_t* t) {
    if (!t) return;
    char* buf = malloc(65536);
    if (!buf) return;
    int n = ctl(t, BANANA_WEBCTL_COPY, NULL, 0, buf, 65536);
    if (n > 0) { __banana->clipboard_set(buf, (unsigned long)n); status(t, _("Copied"), 0); }
    free(buf);
}

static void paste(tab_t* t) {
    unsigned long n = 0;
    const char* clip = __banana->clipboard_get(&n);
    if (!clip || !n || !t) return;
    if (g_addr_focus) {
        for (unsigned long i = 0; i < n; i++)
            if ((unsigned char)clip[i] >= 32) addr_insert(clip + i, 1);
        g_addr_all = 0;
        addr_suggest();
        g_gen++;
        return;
    }
    char* s = malloc(n + 1);
    if (!s) return;
    memcpy(s, clip, n);
    s[n] = 0;
    ctl_str(t, BANANA_WEBCTL_PASTE, s);
    free(s);
}

/* ── keys for games: keydown / keyup as each key goes down and up ──
 * Typing repeats only the last key held; a game wants every key down at
 * once. While the page has scripts and no text field focused, it gets
 * these (with event.code) as well as the typed keys. */
typedef struct { int bk; unsigned char kc; const char* key; const char* code; } live_key_t;
static const live_key_t LIVE[] = {     /* key NULL: what the key types */
    {27,27,"Escape","Escape"}, {'1',49,0,"Digit1"}, {'2',50,0,"Digit2"}, {'3',51,0,"Digit3"},
    {'4',52,0,"Digit4"}, {'5',53,0,"Digit5"}, {'6',54,0,"Digit6"}, {'7',55,0,"Digit7"},
    {'8',56,0,"Digit8"}, {'9',57,0,"Digit9"}, {'0',48,0,"Digit0"}, {'-',189,0,"Minus"},
    {'=',187,0,"Equal"}, {'\b',8,"Backspace","Backspace"}, {'\t',9,"Tab","Tab"},
    {'q',81,0,"KeyQ"}, {'w',87,0,"KeyW"}, {'e',69,0,"KeyE"}, {'r',82,0,"KeyR"}, {'t',84,0,"KeyT"},
    {'y',89,0,"KeyY"}, {'u',85,0,"KeyU"}, {'i',73,0,"KeyI"}, {'o',79,0,"KeyO"}, {'p',80,0,"KeyP"},
    {'[',219,0,"BracketLeft"}, {']',221,0,"BracketRight"}, {'\n',13,"Enter","Enter"},
    {BANANA_KEY_CTRL,17,"Control","ControlLeft"},
    {'a',65,0,"KeyA"}, {'s',83,0,"KeyS"}, {'d',68,0,"KeyD"}, {'f',70,0,"KeyF"}, {'g',71,0,"KeyG"},
    {'h',72,0,"KeyH"}, {'j',74,0,"KeyJ"}, {'k',75,0,"KeyK"}, {'l',76,0,"KeyL"},
    {';',186,0,"Semicolon"}, {'\'',222,0,"Quote"}, {'`',192,0,"Backquote"},
    {BANANA_KEY_SHIFT,16,"Shift","ShiftLeft"}, {'\\',220,0,"Backslash"},
    {'z',90,0,"KeyZ"}, {'x',88,0,"KeyX"}, {'c',67,0,"KeyC"}, {'v',86,0,"KeyV"}, {'b',66,0,"KeyB"},
    {'n',78,0,"KeyN"}, {'m',77,0,"KeyM"}, {',',188,0,"Comma"}, {'.',190,0,"Period"},
    {'/',191,0,"Slash"}, {BANANA_KEY_ALT,18,"Alt","AltLeft"},
    {' ',32," ","Space"},
    {BANANA_KEY_F1,112,"F1","F1"}, {BANANA_KEY_F1+1,113,"F2","F2"}, {BANANA_KEY_F1+2,114,"F3","F3"},
    {BANANA_KEY_F1+3,115,"F4","F4"}, {BANANA_KEY_F1+4,116,"F5","F5"}, {BANANA_KEY_F1+5,117,"F6","F6"},
    {BANANA_KEY_F1+6,118,"F7","F7"}, {BANANA_KEY_F1+7,119,"F8","F8"}, {BANANA_KEY_F1+8,120,"F9","F9"},
    {BANANA_KEY_F1+9,121,"F10","F10"}, {BANANA_KEY_F1+10,122,"F11","F11"}, {BANANA_KEY_F1+11,123,"F12","F12"},
    {BANANA_KEY_HOME,36,"Home","Home"}, {BANANA_KEY_UP,38,"ArrowUp","ArrowUp"}, {BANANA_KEY_PGUP,33,"PageUp","PageUp"},
    {BANANA_KEY_LEFT,37,"ArrowLeft","ArrowLeft"}, {BANANA_KEY_RIGHT,39,"ArrowRight","ArrowRight"}, {BANANA_KEY_END,35,"End","End"},
    {BANANA_KEY_DOWN,40,"ArrowDown","ArrowDown"}, {BANANA_KEY_PGDN,34,"PageDown","PageDown"}, {BANANA_KEY_DELETE,46,"Delete","Delete"},
};
#define NLIVE ((int)(sizeof(LIVE) / sizeof(LIVE[0])))
static unsigned char g_live_down[NLIVE];
static int g_live_v = -1;                  /* the view they were told to */

static void live_send(tab_t* t, int i, int down) {
    banana_webkey_t k;
    memset(&k, 0, sizeof(k));
    int mods = __banana->key_mods();
    k.down = down;
    k.keycode = LIVE[i].kc;
    k.mods = mods & 7;
    if (LIVE[i].key) snprintf(k.key, sizeof(k.key), "%s", LIVE[i].key);
    else {
        int c = LIVE[i].bk;
        if ((mods & BANANA_MOD_SHIFT) && c >= 'a' && c <= 'z') c -= 32;
        k.key[0] = (char)c;
    }
    snprintf(k.code, sizeof(k.code), "%s", LIVE[i].code);
    ctl(t, BANANA_WEBCTL_KEY, &k, sizeof(k), NULL, 0);
}

static int live_on(tab_t* t) {
    return t && t->st.live && g_focused && !g_addr_focus && !g_alert[0] && !g_pick_on && !ctxmenu_is_open();
}

/* tells the page which keys went down or up since the last look */
static void live_keys(void) {
    tab_t* t = cur();
    if (!t) return;
    if (t->v != g_live_v) { memset(g_live_down, 0, sizeof(g_live_down)); g_live_v = t->v; }
    int on = live_on(t);
    for (int i = 0; i < NLIVE; i++) {
        int d = on && __banana->key_down(LIVE[i].bk);
        if (d == g_live_down[i]) continue;
        g_live_down[i] = (unsigned char)d;              /* (off: what was down goes up) */
        live_send(t, i, d);
    }
}

/* a typed key the look did not see go down (down and up between two looks) */
static void live_tap(int k) {
    tab_t* t = cur();
    if (!live_on(t)) return;
    if (k >= 'A' && k <= 'Z') k += 32;
    for (int i = 0; i < NLIVE; i++) {
        if (LIVE[i].bk != k || g_live_down[i]) continue;
        live_send(t, i, 1);
        if (!__banana->key_down(k)) live_send(t, i, 0);
        else g_live_down[i] = 1;
        return;
    }
}

/* ── the right-click menu ──────────────────────────────────────────── */

enum { BM_OPEN = 1, BM_NEWTAB, BM_SAVELINK, BM_COPYLINK, BM_BACK, BM_FWD, BM_RELOAD, BM_COPY, BM_PASTE,
       BM_SAVEPAGE, BM_SOURCE, BM_DOWNLOADS, BM_LINKDESK, BM_PAGEDESK };
static char g_menu_link[URLN];

/* "NAME" for a shortcut: the page's title or its host, without what a name cannot have */
static void shortcut_name(const char* url, const char* title, char* out, int cap) {
    if (title && title[0]) snprintf(out, (size_t)cap, "%s", title);
    else {
        const char* h = strstr(url, "://");
        h = h ? h + 3 : url;
        int n = 0;
        while (h[n] && h[n] != '/' && h[n] != '?' && h[n] != '#' && n < cap - 1) { out[n] = h[n]; n++; }
        out[n] = 0;
    }
    for (char* c = out; *c; c++) if ((unsigned char)*c < 32 || strchr("/\\:*?\"<>|'", *c)) *c = '_';
    if (strlen(out) > 28) out[28] = 0;
    if (!out[0]) snprintf(out, (size_t)cap, "%s", _("Web page"));
}

static void bmenu_cb(int id, void* arg) {
    (void)arg;
    tab_t* t = cur();
    char buf[URLN + 16];
    switch (id) {
    case BM_OPEN: go(t, g_menu_link); break;
    case BM_NEWTAB: new_tab(g_menu_link); break;
    case BM_SAVELINK: if (t) ctl_str(t, BANANA_WEBCTL_DOWNLOAD, g_menu_link); break;
    case BM_COPYLINK:
        __banana->clipboard_set(g_menu_link, (unsigned long)strlen(g_menu_link));
        status(t, _("Link copied"), 0);
        break;
    case BM_BACK: if (t) __banana->web_go(t->v, -1); break;
    case BM_FWD: if (t) __banana->web_go(t->v, 1); break;
    case BM_RELOAD: if (t) __banana->web_go(t->v, 0); break;
    case BM_COPY: copy_selection(t); break;
    case BM_PASTE: paste(t); break;
    case BM_SAVEPAGE: if (t) ctl_str(t, BANANA_WEBCTL_DOWNLOAD, t->addr); break;
    case BM_SOURCE: if (t) { snprintf(buf, sizeof(buf), "view-source:%s", t->addr); new_tab(buf); } break;
    case BM_DOWNLOADS: {
        const char* home = getenv("HOME");
        kport_cmd("deskctl open '%s/Downloads'", home && home[0] ? home : "/home/banana");
        break;
    }
    case BM_LINKDESK: case BM_PAGEDESK: {          /* a web shortcut on the desktop: the link, or this page */
        const char* url = id == BM_LINKDESK ? g_menu_link : t ? t->addr : "";
        char name[40];
        if (!url[0] || strchr(url, '\'') || strlen(url) > 200) break;
        shortcut_name(url, id == BM_PAGEDESK && t ? t->title : NULL, name, sizeof(name));
        if (kport_cmd("deskctl shortcut '%s' '%s'", name, url) == 0) status(t, _("A shortcut to it is on the desktop"), 0);
        break;
    }
    }
    g_gen++;
}

static void context_menu(int x, int y) {
    tab_t* t = cur();
    int link = 0;
    if (t && inside(x, y, VIEW_X, VIEW_Y, view_w(), view_h())) {
        int at[2] = { x - VIEW_X, y - VIEW_Y };
        link = ctl(t, BANANA_WEBCTL_LINK, at, sizeof(at), g_menu_link, sizeof(g_menu_link)) > 0;
    }
    if (!link) g_menu_link[0] = 0;
    unsigned long clip = 0;
    __banana->clipboard_get(&clip);
    ctx_item_t items[CTX_MAX_ITEMS];
    int n = 0;
    if (link) {
        items[n++] = (ctx_item_t){ "Open link", BM_OPEN, 0 };
        items[n++] = (ctx_item_t){ "Open link in new tab", BM_NEWTAB, 0 };
        items[n++] = (ctx_item_t){ "Save link as (download)", BM_SAVELINK, 0 };
        items[n++] = (ctx_item_t){ "Copy link address", BM_COPYLINK, 0 };
        items[n++] = (ctx_item_t){ "Create desktop shortcut", BM_LINKDESK, 0 };
        items[n++] = (ctx_item_t){ CTX_SEP, 0, 0 };
    }
    items[n++] = (ctx_item_t){ "Back", BM_BACK, !t || !t->st.can_back };
    items[n++] = (ctx_item_t){ "Forward", BM_FWD, !t || !t->st.can_fwd };
    items[n++] = (ctx_item_t){ "Reload", BM_RELOAD, 0 };
    items[n++] = (ctx_item_t){ CTX_SEP, 0, 0 };
    items[n++] = (ctx_item_t){ "Copy", BM_COPY, !g_sel_on };
    items[n++] = (ctx_item_t){ "Paste", BM_PASTE, clip == 0 };
    items[n++] = (ctx_item_t){ CTX_SEP, 0, 0 };
    items[n++] = (ctx_item_t){ "Save page as (download)", BM_SAVEPAGE, !t };
    items[n++] = (ctx_item_t){ "View page source", BM_SOURCE, !t };
    items[n++] = (ctx_item_t){ "Create desktop shortcut", BM_PAGEDESK, !t || strncasecmp(t->addr, "http", 4) != 0 };
    if (n < CTX_MAX_ITEMS) items[n++] = (ctx_item_t){ "Open Downloads folder", BM_DOWNLOADS, 0 };
    ctxmenu_open(x, y, items, n, bmenu_cb, NULL);
    g_gen++;
}

/* ── downloads: the list, the threads, about:downloads, the status line ── */

static void fmt_bytes(unsigned long long b, char* o, int cap) {
    if (b >= (1ull << 30)) snprintf(o, (size_t)cap, "%u.%u GB", (unsigned)(b >> 30), (unsigned)(((b >> 20) & 1023) * 10 / 1024));
    else if (b >= (10ull << 20)) snprintf(o, (size_t)cap, "%u MB", (unsigned)((b + (1u << 19)) >> 20));
    else if (b >= (1ull << 20)) snprintf(o, (size_t)cap, "%u.%u MB", (unsigned)(b >> 20), (unsigned)(((b >> 10) & 1023) * 10 / 1024));
    else if (b >= 1024) snprintf(o, (size_t)cap, "%u KB", (unsigned)((b + 512) >> 10));
    else snprintf(o, (size_t)cap, "%u B", (unsigned)b);
}

static const char* home_dir(void) {
    const char* h = getenv("HOME");
    return h && h[0] ? h : "/home/banana";
}

static int exists(const char* path) {
    banana_stat_t st;
    return __banana->stat(path, &st) == 0;
}

/* the list on the disk (~/.config/downloads): the finished ones, oldest first,
 * "state\tgot\ttotal\twhen\tpath\turl" a line */
static void dl_save(void) {
    char p[1100];
    snprintf(p, sizeof(p), "%s/.config", home_dir());
    __banana->mkdir(p);
    snprintf(p, sizeof(p), "%s/.config/downloads", home_dir());
    FILE* f = fopen(p, "w");
    if (!f) return;
    for (int id = 1; id < g_dl_next; id++)
        for (int k = 0; k < DL_MAX; k++) {
            dl_t* d = &g_dl[k];
            if (!d->used || d->id != id || d->state == DL_QUEUED || d->state == DL_RUNNING) continue;
            fprintf(f, "%d\t%llu\t%llu\t%u\t%s\t%s\n", d->state, d->got, d->total, d->when, d->path, d->url);
        }
    fclose(f);
}

static dl_t* dl_by_id(int id) {
    for (int k = 0; k < DL_MAX; k++) if (g_dl[k].used && g_dl[k].id == id) return &g_dl[k];
    return NULL;
}

static dl_t* dl_new(void) {
    dl_t* e = NULL;
    for (int k = 0; k < DL_MAX && !e; k++) if (!g_dl[k].used) e = &g_dl[k];
    if (!e) {                                            /* full: the oldest finished one goes */
        for (int k = 0; k < DL_MAX; k++) {
            dl_t* d = &g_dl[k];
            if (d->state != DL_QUEUED && d->state != DL_RUNNING && (!e || d->id < e->id)) e = d;
        }
        if (!e) return NULL;
    }
    memset(e, 0, sizeof(*e));
    e->used = 1;
    e->id = g_dl_next++;
    e->view = -1;
    e->fd = -1;
    return e;
}

static void dl_set_path(dl_t* d, const char* path) {
    snprintf(d->path, sizeof(d->path), "%s", path);
    const char* s = strrchr(path, '/');
    snprintf(d->name, sizeof(d->name), "%s", s ? s + 1 : path);
}

static void dl_load(void) {
    char p[1100];
    snprintf(p, sizeof(p), "%s/.config/downloads", home_dir());
    FILE* f = fopen(p, "r");
    if (!f) return;
    static char line[URLN + 1200];
    while (fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = 0;
        char* fld[6];
        int k = 0;
        for (char* s = line; k < 6; ) {
            fld[k++] = s;
            char* t = k < 6 ? strchr(s, '\t') : NULL;
            if (!t) break;
            *t = 0;
            s = t + 1;
        }
        if (k != 6) continue;
        dl_t* d = dl_new();
        if (!d) break;
        d->state = atoi(fld[0]);
        if (d->state != DL_DONE && d->state != DL_FAILED) d->state = DL_CANCELLED;
        d->got = strtoull(fld[1], NULL, 10);
        d->total = strtoull(fld[2], NULL, 10);
        d->when = (unsigned)strtoul(fld[3], NULL, 10);
        dl_set_path(d, fld[4]);
        snprintf(d->url, sizeof(d->url), "%s", fld[5]);
        if (d->state == DL_FAILED) snprintf(d->err, sizeof(d->err), "%s", _("Failed"));
    }
    fclose(f);
}

/* ~/Downloads/name, or "name (2).ext"... when it is taken (or about to be) */
static void dl_pick_path(const char* name, char* path, int cap) {
    char dir[1100];
    snprintf(dir, sizeof(dir), "%s/Downloads", home_dir());
    __banana->mkdir(dir);
    char base[256], ext[16] = "";
    snprintf(base, sizeof(base), "%s", name && name[0] ? name : "download");
    for (char* c = base; *c; c++) if (*c == '/') *c = '_';
    char* dot = strrchr(base, '.');
    if (dot && dot != base && strlen(dot) < sizeof(ext)) { snprintf(ext, sizeof(ext), "%s", dot); *dot = 0; }
    for (int n = 1; n < 1000; n++) {
        if (n == 1) snprintf(path, (size_t)cap, "%s/%s%s", dir, base, ext);
        else snprintf(path, (size_t)cap, "%s/%s (%d)%s", dir, base, n, ext);
        int taken = exists(path);
        for (int k = 0; k < DL_MAX && !taken; k++)
            if (g_dl[k].used && (g_dl[k].state == DL_QUEUED || g_dl[k].state == DL_RUNNING) && !strcmp(g_dl[k].path, path)) taken = 1;
        if (!taken) return;
    }
}

static int dl_thread(void* arg) {
    dl_t* d = (dl_t*)arg;
    banana_http_req_t rq;
    memset(&rq, 0, sizeof(rq));
    rq.url = d->url;
    rq.timeout_ms = 30000;
    d->rc = __banana->http_save(&rq, d->fd, &d->prog, d->view);
    __sync_synchronize();
    d->finished = 1;
    return 0;
}

static int dl_running(unsigned long long* got, unsigned long long* total) {
    int n = 0, unknown = 0;
    unsigned long long g = 0, t = 0;
    for (int k = 0; k < DL_MAX; k++) {
        dl_t* d = &g_dl[k];
        if (!d->used || (d->state != DL_RUNNING && d->state != DL_QUEUED)) continue;
        n++;
        g += d->state == DL_RUNNING ? d->prog.got : 0;
        unsigned long long tt = d->state == DL_RUNNING ? d->prog.total : 0;
        if (tt) t += tt; else unknown = 1;
    }
    if (got) *got = g;
    if (total) *total = unknown ? 0 : t;
    return n;
}

static int dl_start(const char* url, const char* name, int view) {
    dl_t* d = dl_new();
    if (!d) return -1;
    char path[1024];
    dl_pick_path(name, path, sizeof(path));
    dl_set_path(d, path);
    snprintf(d->url, sizeof(d->url), "%s", url);
    d->view = view;
    d->when = (unsigned)time(NULL);
    d->state = DL_QUEUED;
    g_dl_gen++;
    return d->id;
}

static void dl_retry(dl_t* d) {
    if (d->state == DL_QUEUED || d->state == DL_RUNNING) return;
    d->state = DL_QUEUED;
    d->err[0] = 0;
    d->got = d->total = 0;
    d->view = -1;                                        /* (no cookies: the tab's hand-over is gone) */
    d->when = (unsigned)time(NULL);
    g_dl_gen++;
}

static void dl_finish(dl_t* d) {
    __banana->thread_join(d->thread);
    __banana->close(d->fd);
    d->fd = -1;
    d->got = d->prog.got;
    if (d->rc == 0) {
        d->state = DL_DONE;
        d->total = d->got;
    } else {
        d->state = d->prog.cancel ? DL_CANCELLED : DL_FAILED;
        snprintf(d->err, sizeof(d->err), "%s", d->prog.err[0] ? d->prog.err : _("Network error"));
        __banana->remove(d->path);                       /* no half file left */
    }
    fprintf(stderr, "download: %s %s (%llu bytes)\n", d->name, d->state == DL_DONE ? "done" : d->state == DL_CANCELLED ? "cancelled" : d->err, d->got);
    dl_save();
    g_dl_gen++;
    /* told where it was started (if that tab is still there), else in the one shown */
    if (d->state == DL_CANCELLED) return;
    tab_t* where = cur();
    for (int k = 0; k < g_n; k++) if (g_t[k].follow == d->id) { where = &g_t[k]; where->follow = 0; where->follow_msg[0] = 0; }
    char msg[240], sz[24];
    if (d->state == DL_DONE) {
        fmt_bytes(d->got, sz, sizeof(sz));
        snprintf(msg, sizeof(msg), _("Downloaded %s (%s) - the arrow (or Ctrl+J) shows your downloads"), d->name, sz);
        g_dl_new = 1;
    } else snprintf(msg, sizeof(msg), _("Download failed: %s - %s"), d->name, d->err);
    status(where, msg, d->state != DL_DONE);
}

/* the threads: finished ones reaped, waiting ones started */
static void dl_pump(void) {
    int running = 0;
    for (int k = 0; k < DL_MAX; k++) {
        dl_t* d = &g_dl[k];
        if (!d->used || d->state != DL_RUNNING) continue;
        if (d->finished) dl_finish(d);
        else running++;
    }
    while (running < DL_RUN) {
        dl_t* job = NULL;
        for (int k = 0; k < DL_MAX; k++)                 /* the oldest waiting one */
            if (g_dl[k].used && g_dl[k].state == DL_QUEUED && (!job || g_dl[k].id < job->id)) job = &g_dl[k];
        if (!job) break;
        memset(&job->prog, 0, sizeof(job->prog));
        job->finished = 0;
        job->fd = __banana->open(job->path, BANANA_O_WRITE | BANANA_O_CREATE | BANANA_O_TRUNC);
        if (job->fd < 0) {
            job->state = DL_FAILED;
            snprintf(job->err, sizeof(job->err), "%s", _("Cannot create the file"));
            dl_save();
            g_dl_gen++;
            continue;
        }
        job->state = DL_RUNNING;
        job->thread = __banana->thread_create(dl_thread, job);
        if (job->thread < 0) {
            __banana->close(job->fd);
            __banana->remove(job->path);
            job->state = DL_FAILED;
            snprintf(job->err, sizeof(job->err), "%s", _("Cannot start its thread"));
            dl_save();
        } else running++;
        g_dl_gen++;
    }
}

/* ── about:downloads: the downloads, like Chrome's page (made here, shown
 * by the engine: BANANA_WEBCTL_APPNAV / _HTML) ── */

static const char DL_CSS[] =
    "body{margin:0;background:#f1f3f4;font-family:sans-serif;color:#202124}"
    ".bar{background:#fff;padding:14px 24px;border-bottom:1px solid #dadce0;display:flex;align-items:center}"
    ".bar h1{font-size:20px;font-weight:normal;margin:0;flex:1}"
    ".bar a,.acts a{color:#1a73e8;text-decoration:none}"
    ".list{max-width:680px;margin:24px auto;padding:0 16px}"
    ".card{background:#fff;border-radius:8px;box-shadow:0 1px 3px rgba(60,64,67,.3);padding:14px 16px;margin-bottom:12px;display:flex}"
    ".icon{width:40px;height:40px;margin-right:16px;background:#e8f0fe;border-radius:6px;text-align:center;line-height:40px;color:#1a73e8;font-weight:bold;font-size:12px}"
    ".main{flex:1;min-width:0}"
    ".name{font-weight:bold;color:#1a73e8;text-decoration:none}"
    ".gone{color:#80868b;text-decoration:line-through;font-weight:bold}"
    ".url{color:#5f6368;font-size:13px;margin:2px 0 6px;overflow:hidden;white-space:nowrap}"
    ".st{font-size:13px;color:#5f6368;margin-bottom:6px}"
    ".err{color:#d93025}"
    ".prog{height:4px;background:#e8eaed;border-radius:2px;margin:8px 0}"
    ".prog div{height:4px;background:#1a73e8;border-radius:2px}"
    ".acts a{margin-right:18px;font-size:14px}"
    ".x{color:#5f6368;text-decoration:none;font-size:16px;margin-left:12px}"
    ".empty{text-align:center;color:#5f6368;margin-top:90px}";

typedef struct { char* s; size_t n, cap; } sbuf_t;

static void sb_add(sbuf_t* b, const char* s, size_t n) {
    if (b->n + n + 1 > b->cap) {
        size_t nc = b->cap ? b->cap * 2 : 8192;
        while (nc < b->n + n + 1) nc *= 2;
        char* ns = (char*)realloc(b->s, nc);
        if (!ns) return;
        b->s = ns;
        b->cap = nc;
    }
    memcpy(b->s + b->n, s, n);
    b->n += n;
    b->s[b->n] = 0;
}
static void sb_str(sbuf_t* b, const char* s) { sb_add(b, s, strlen(s)); }
static void sb_esc(sbuf_t* b, const char* s) {
    for (; *s; s++) {
        if (*s == '<') sb_str(b, "&lt;");
        else if (*s == '>') sb_str(b, "&gt;");
        else if (*s == '&') sb_str(b, "&amp;");
        else if (*s == '"') sb_str(b, "&quot;");
        else sb_add(b, s, 1);
    }
}

static void downloads_html(sbuf_t* b) {
    char t[260], st[260], s1[24], s2[24], s3[24];
    sb_str(b, "about:downloads\n<html><head><meta charset=\"utf-8\"><title>");
    sb_str(b, _("Downloads"));
    sb_str(b, "</title><style>");
    sb_str(b, DL_CSS);
    const char* const bar[] = { "</style></head><body><div class=bar><h1>", _("Downloads"), "</h1><a href=\"about:downloads?folder=1\">", _("Open Downloads folder"),
                                "</a>&nbsp;&nbsp;&nbsp;<a href=\"about:downloads?clear=1\">", _("Clear all"), "</a></div><div class=list>" };
    for (int i = 0; i < 7; i++) sb_str(b, bar[i]);
    int n = 0, running = 0;
    for (int id = g_dl_next - 1; id > 0; id--) {        /* the newest first */
        dl_t* d = dl_by_id(id);
        if (!d) continue;
        n++;
        int live = d->state == DL_RUNNING || d->state == DL_QUEUED;
        running |= live;
        int gone = d->state == DL_DONE && !exists(d->path);
        unsigned long long got = d->state == DL_RUNNING ? d->prog.got : d->got;
        unsigned long long total = d->state == DL_RUNNING ? d->prog.total : d->total;
        unsigned rate = d->state == DL_RUNNING ? d->prog.rate : 0;
        const char* dot = strrchr(d->name, '.');          /* the file's kind, as Chrome's icon */
        char ext[6] = "FILE";
        if (dot && dot[1] && strlen(dot + 1) <= 4) { snprintf(ext, sizeof(ext), "%s", dot + 1); for (char* p = ext; *p; p++) if (*p >= 'a' && *p <= 'z') *p -= 32; }
        sb_str(b, "<div class=card><div class=icon>");
        sb_esc(b, ext);
        sb_str(b, "</div><div class=main>");
        if (d->state == DL_DONE && !gone) {
            snprintf(t, sizeof(t), "<a class=name href=\"about:downloads?open=%d\">", d->id);
            sb_str(b, t);
            sb_esc(b, d->name);
            sb_str(b, "</a>");
        } else {
            sb_str(b, gone || d->state == DL_CANCELLED || d->state == DL_FAILED ? "<span class=gone>" : "<span class=name>");
            sb_esc(b, d->name);
            sb_str(b, "</span>");
        }
        sb_str(b, "<div class=url>");
        sb_esc(b, d->url);
        sb_str(b, "</div>");
        if (d->state == DL_RUNNING) {
            fmt_bytes(got, s1, sizeof(s1));
            if (total) {
                fmt_bytes(total, s2, sizeof(s2));
                snprintf(t, sizeof(t), "<div class=prog><div style=\"width:%u%%\"></div></div>", (unsigned)(got * 100 / total));
                sb_str(b, t);
            }
            fmt_bytes(rate, s3, sizeof(s3));
            if (total && rate) {
                unsigned left = (unsigned)((total > got ? total - got : 0) / rate);
                char eta[32];
                if (left >= 3600) snprintf(eta, sizeof(eta), _("%u h %u min left"), left / 3600, left / 60 % 60);
                else if (left >= 60) snprintf(eta, sizeof(eta), _("%u min left"), (left + 30) / 60);
                else snprintf(eta, sizeof(eta), _("%u s left"), left);
                snprintf(st, sizeof(st), _("%s/s - %s of %s, %s"), s3, s1, s2, eta);
            } else if (total) snprintf(st, sizeof(st), _("%s of %s"), s1, s2);
            else snprintf(st, sizeof(st), rate ? "%s, %s/s" : "%s", s1, s3);
        } else if (d->state == DL_QUEUED) snprintf(st, sizeof(st), "%s", _("Waiting for another download to finish..."));
        else if (d->state == DL_DONE) {
            fmt_bytes(got, s1, sizeof(s1));
            snprintf(st, sizeof(st), "%s%s%s", s1, gone ? " - " : "", gone ? _("Deleted") : "");
        } else if (d->state == DL_FAILED) snprintf(st, sizeof(st), "%s - %s", _("Failed"), d->err);
        else snprintf(st, sizeof(st), "%s", _("Cancelled"));
        sb_str(b, d->state == DL_FAILED ? "<div class=\"st err\">" : "<div class=st>");
        sb_esc(b, st);
        sb_str(b, "</div><div class=acts>");
        if (live) snprintf(t, sizeof(t), "<a href=\"about:downloads?cancel=%d\">%s</a>", d->id, _("Cancel"));
        else if (d->state == DL_DONE && !gone) snprintf(t, sizeof(t), "<a href=\"about:downloads?show=%d\">%s</a>", d->id, _("Show in folder"));
        else snprintf(t, sizeof(t), "<a href=\"about:downloads?retry=%d\">%s</a>", d->id, _("Retry"));
        sb_str(b, t);
        sb_str(b, "</div></div>");
        if (!live) {
            snprintf(t, sizeof(t), "<a class=x href=\"about:downloads?remove=%d\" title=\"%s\">X</a>", d->id, _("Remove from list"));
            sb_str(b, t);
        }
        sb_str(b, "</div>");
    }
    if (!n) { sb_str(b, "<div class=empty>"); sb_str(b, _("Files you download appear here")); sb_str(b, "</div>"); }
    sb_str(b, "</div>");
    if (running) sb_str(b, "<script>setTimeout(function(){location.reload()},1000)</script>");
    sb_str(b, "</body></html>");
}

/* a button of about:downloads: "cancel=3", "open=3", "clear=1"... */
static void downloads_action(const char* q) {
    const char* eq = strchr(q, '=');
    dl_t* d = eq ? dl_by_id(atoi(eq + 1)) : NULL;
    if (!strncmp(q, "cancel=", 7) && d) {
        if (d->state == DL_QUEUED) { d->state = DL_CANCELLED; dl_save(); }
        else if (d->state == DL_RUNNING) d->prog.cancel = 1;   /* (its thread stops at the next piece) */
    } else if (!strncmp(q, "retry=", 6) && d) dl_retry(d);
    else if (!strncmp(q, "remove=", 7) && d && d->state != DL_QUEUED && d->state != DL_RUNNING) { d->used = 0; dl_save(); }
    else if (!strncmp(q, "clear=", 6)) {
        for (int k = 0; k < DL_MAX; k++)
            if (g_dl[k].used && g_dl[k].state != DL_QUEUED && g_dl[k].state != DL_RUNNING) g_dl[k].used = 0;
        dl_save();
    } else if (!strncmp(q, "folder=", 7)) {
        char dir[1100];
        snprintf(dir, sizeof(dir), "%s/Downloads", home_dir());
        __banana->mkdir(dir);
        kport_cmd("deskctl open '%s'", dir);
    } else if (!strncmp(q, "open=", 5) && d && d->state == DL_DONE && !strchr(d->path, '\'')) kport_cmd("deskctl open '%s'", d->path);
    else if (!strncmp(q, "show=", 5) && d && !strchr(d->path, '\'')) {
        char dir[1024];
        snprintf(dir, sizeof(dir), "%s", d->path);
        char* sl = strrchr(dir, '/');
        if (sl) *sl = 0;
        kport_cmd("deskctl open '%s'", dir);
    }
    g_dl_gen++;
}

/* what the tabs hand the window: downloads, about:downloads; the status line
 * of the tab that follows one */
static void watch_downloads(void) {
    for (int i = 0; i < g_n; i++) {
        tab_t* t = &g_t[i];
        static char buf[URLN + 300];
        if (t->st.dlreq && ctl(t, BANANA_WEBCTL_DLREQ, NULL, 0, buf, sizeof(buf)) >= 0) {
            t->st.dlreq = 0;
            char* url = strchr(buf, '\t');
            if (url) {
                *url++ = 0;
                int id = dl_start(url, buf, t->v);
                if (id < 0) status(t, _("Cannot start the download (too many at once)"), 1);
                else {
                    char msg[240];
                    snprintf(msg, sizeof(msg), _("Downloading %s - the arrow (or Ctrl+J) shows your downloads"), dl_by_id(id)->name);
                    status(t, msg, 0);
                    t->follow = id;
                    snprintf(t->follow_msg, sizeof(t->follow_msg), "%s", msg);
                    snprintf(t->st.status, sizeof(t->st.status), "%s", msg);
                }
            }
        }
        if (t->st.appnav && ctl(t, BANANA_WEBCTL_APPNAV, NULL, 0, buf, sizeof(buf)) >= 0) {
            t->st.appnav = 0;
            if (!strncmp(buf, "about:downloads?", 16)) downloads_action(buf + 16);
            dl_pump();
            sbuf_t b = { 0, 0, 0 };
            downloads_html(&b);
            if (b.s) ctl(t, BANANA_WEBCTL_HTML, b.s, (unsigned)b.n, NULL, 0);
            free(b.s);
            g_dl_new = 0;
        }
    }
    dl_pump();
    static unsigned last_tick;
    unsigned now = __banana->ticks_ms();
    if (now - last_tick < 250) return;
    last_tick = now;
    if (dl_running(NULL, NULL)) g_gen++;                 /* (the bar moves) */
    /* the status line follows the download it announced: how far it is */
    for (int i = 0; i < g_n; i++) {
        tab_t* ft = &g_t[i];
        dl_t* f = ft->follow ? dl_by_id(ft->follow) : NULL;
        if (!f || (f->state != DL_QUEUED && f->state != DL_RUNNING)) continue;
        if (strcmp(ft->st.status, ft->follow_msg)) { ft->follow = 0; continue; }   /* (the line says something else now) */
        char msg[240], got[24], tot[24], rate[24];
        unsigned long long g = f->prog.got, tt = f->prog.total;
        fmt_bytes(g, got, sizeof(got));
        if (f->state == DL_QUEUED) snprintf(msg, sizeof(msg), _("Waiting to download %s (another one runs) - Ctrl+J shows your downloads"), f->name);
        else if (tt) {
            fmt_bytes(tt, tot, sizeof(tot));
            fmt_bytes(f->prog.rate, rate, sizeof(rate));
            unsigned pct = (unsigned)(g * 100u / tt);
            if (f->prog.rate) snprintf(msg, sizeof(msg), _("Downloading %s - %s of %s (%u%%), %s/s - Ctrl+J shows your downloads"), f->name, got, tot, pct, rate);
            else snprintf(msg, sizeof(msg), _("Downloading %s - %s of %s (%u%%) - Ctrl+J shows your downloads"), f->name, got, tot, pct);
        } else snprintf(msg, sizeof(msg), _("Downloading %s - %s so far - Ctrl+J shows your downloads"), f->name, got);
        if (strcmp(msg, ft->follow_msg)) {
            status(ft, msg, 0);
            snprintf(ft->follow_msg, sizeof(ft->follow_msg), "%s", msg);
            snprintf(ft->st.status, sizeof(ft->st.status), "%s", msg);
        }
    }
}

/* ── drawing ───────────────────────────────────────────────────────── */

static void bevel(int x, int y, int w, int h, uint32_t base, uint32_t hi, uint32_t lo) { gfx_bevel(x, y, w, h, base, hi, lo); }

static void tool_button(int x, int y, int w, const char* label, int enabled) {
    uint32_t base = enabled ? 0x00353D4Au : 0x002A3039u;
    gfx_round_rect(x, y, w, 24, 6, base);
    int tw = gfx_text_width(label);
    gfx_draw_text(x + (w - tw) / 2, y + 8, label, enabled ? C_TEXT : 0x00707A88u, base);
}

/* what is where in the tabs and the toolbar: one place for drawing (the
 * hover) and for clicks */
enum { HV_BACK = 1, HV_FWD, HV_RELOAD, HV_HOME, HV_ADDR, HV_GO, HV_DL, HV_PLUS,
       HV_TAB = 100, HV_CLOSE = 200, HV_SUG = 300 };
static int tab_width(void);
static int btn_x(int i) { return 8 + i * (BTN_W + 2); }
static int dl_x(void) { return ADDR_X + addr_w() + 6; }
static int sug_y(void) { return TOOL_Y + TOOL_H + 4; }
static int hit(int lx, int ly) {
    if (ly >= TABS_Y && ly < TABS_Y + TAB_H) {
        int tw = tab_width(), i = (lx - 6) / tw;
        if (lx >= 6 && i < g_n) return (lx - 6 - i * tw >= tw - 30 ? HV_CLOSE : HV_TAB) + i;
        int px = 6 + g_n * tw + 2;
        if (lx >= px && lx < px + 28) return HV_PLUS;
        return -1;
    }
    if (ly >= TOOL_Y && ly < TOOL_Y + TOOL_H) {
        for (int i = 0; i < 4; i++) if (lx >= btn_x(i) && lx < btn_x(i) + BTN_W) return HV_BACK + i;
        int aw = addr_w();
        if (lx >= ADDR_X && lx < ADDR_X + aw) return g_addr_focus && lx >= ADDR_X + aw - GO_W ? HV_GO : HV_ADDR;
        if (lx >= dl_x() && lx < dl_x() + DLBTN_W) return HV_DL;
        return -1;
    }
    if (g_addr_focus && g_sug_n && lx >= ADDR_X && lx < ADDR_X + addr_w()) {
        int y0 = sug_y() + 4;
        if (ly >= y0 && ly < y0 + g_sug_n * SUG_H) return HV_SUG + (ly - y0) / SUG_H;
    }
    return -1;
}

/* a round button's hover: the colour under its icon */
static uint32_t round_hover(int x, int y, int w, int h, int id) {
    if (g_hover != id) return C_BAR;
    gfx_round_rect(x, y, w, h, h / 2, C_HOVER);
    return C_HOVER;
}

/* the downloads button: an arrow into a tray; blue with a bar under it
 * while downloads run, a dot when one finished since the page was looked at */
static void draw_dl_button(int x, int y0) {
    unsigned long long got, total;
    int run = dl_running(&got, &total);
    round_hover(x, y0, DLBTN_W, TOOL_H, HV_DL);
    int y = y0 + 6;
    uint32_t c = run ? 0x0068A8F0u : C_TEXT;
    int cx = x + DLBTN_W / 2;
    gfx_fill_rect(cx - 1, y + 3, 3, 6, c);
    for (int i = 0; i < 4; i++) gfx_fill_rect(cx - 4 + i, y + 9 + i, 9 - 2 * i, 1, c);
    gfx_fill_rect(cx - 6, y + 14, 2, 3, c);
    gfx_fill_rect(cx + 5, y + 14, 2, 3, c);
    gfx_fill_rect(cx - 6, y + 16, 13, 1, c);
    if (run) {
        int w = DLBTN_W - 10;
        gfx_fill_rect(x + 5, y0 + TOOL_H - 5, w, 2, 0x00202630u);
        if (total) gfx_fill_rect(x + 5, y0 + TOOL_H - 5, (int)((unsigned long long)w * (got > total ? total : got) / total), 2, 0x0068A8F0u);
        else gfx_fill_rect(x + 5 + (int)(__banana->ticks_ms() / 60 % (unsigned)(w - 8)), y0 + TOOL_H - 5, 8, 2, 0x0068A8F0u);
    } else if (g_dl_new) gfx_round_rect(x + DLBTN_W - 9, y0 + 5, 6, 6, 3, 0x0068A8F0u);
}

static void draw_clipped(int x, int y, const char* s, int max_chars, uint32_t fg, uint32_t bg, int tail) {
    char buf[160];
    int n = (int)strlen(s);
    if (max_chars > (int)sizeof(buf) - 1) max_chars = (int)sizeof(buf) - 1;
    if (max_chars < 1) return;
    if (n <= max_chars) { gfx_draw_text(x, y, s, fg, bg); return; }
    if (tail) {
        snprintf(buf, sizeof(buf), "%s", s + n - max_chars);
        buf[0] = '<';
    } else {
        memcpy(buf, s, (size_t)max_chars);
        buf[max_chars] = 0;
        buf[max_chars - 1] = '>';
    }
    gfx_draw_text(x, y, buf, fg, bg);
}

static void ic_arrow(int cx, int cy, int dir, uint32_t c) {
    gfx_fill_rect(cx - 5, cy - 1, 11, 2, c);
    int tip = cx + dir * 5;
    for (int i = 0; i < 5; i++) {
        int x = tip - dir * i - (dir > 0 ? 1 : 0);
        gfx_fill_rect(x, cy - 1 - i, 2, 2, c);
        gfx_fill_rect(x, cy - 1 + i, 2, 2, c);
    }
}
static void ic_reload(int cx, int cy, uint32_t c) {
    for (int dy = -6; dy <= 6; dy++)
        for (int dx = -6; dx <= 6; dx++) {
            int d2 = dx * dx + dy * dy;
            if (d2 < 20 || d2 > 38) continue;
            if (dx > 0 && dy < 0 && -dy > dx / 2) continue;
            gfx_fill_rect(cx + dx, cy + dy, 1, 1, c);
        }
    for (int i = 0; i < 4; i++) gfx_fill_rect(cx + 1 + i, cy - 9 + i, 1, 2 * (3 - i) + 1, c);
}
static void ic_stop(int cx, int cy, uint32_t c) {
    for (int i = -4; i <= 4; i++) { gfx_fill_rect(cx + i, cy + i, 2, 1, c); gfx_fill_rect(cx + i, cy - i, 2, 1, c); }
}
static void ic_home(int cx, int cy, uint32_t c, uint32_t bg) {
    for (int i = 0; i < 7; i++) gfx_fill_rect(cx - i, cy - 7 + i, 2 * i + 1, 1, c);
    gfx_fill_rect(cx - 5, cy, 11, 6, c);
    gfx_fill_rect(cx - 1, cy + 2, 3, 4, bg);
}
enum { IC_BACK, IC_FWD, IC_RELOAD, IC_STOP, IC_HOME };
static void icon_button(int x, int y, int w, int kind, int enabled, int id) {
    uint32_t c = enabled ? C_TEXT : 0x00626C7Au;
    uint32_t base = enabled ? round_hover(x, y, w, TOOL_H, id) : C_BAR;
    int cx = x + w / 2, cy = y + TOOL_H / 2;
    switch (kind) {
    case IC_BACK:   ic_arrow(cx, cy, -1, c); break;
    case IC_FWD:    ic_arrow(cx, cy, 1, c); break;
    case IC_RELOAD: ic_reload(cx, cy + 1, c); break;
    case IC_STOP:   ic_stop(cx - 1, cy, c); break;
    case IC_HOME:   ic_home(cx, cy + 1, c, base); break;
    }
}
static void ic_lock(int x, int y, uint32_t c, uint32_t bg) {
    gfx_fill_rect(x + 2, y, 5, 5, c);
    gfx_fill_rect(x + 3, y + 1, 3, 4, bg);
    gfx_fill_rect(x, y + 4, 9, 7, c);
}

/* the part of an address in its colour; how many columns it took */
static int addr_part(int x, int y, const char* s, int n, int maxc, uint32_t fg, uint32_t bg) {
    char buf[200];
    if (n <= 0 || maxc <= 0) return 0;
    int nb = u8_byte_at_col(s, n, maxc);
    if (nb > (int)sizeof(buf) - 1) nb = (int)sizeof(buf) - 1;
    memcpy(buf, s, (size_t)nb);
    buf[nb] = 0;
    gfx_draw_text(x, y, buf, fg, bg);
    return u8_width(buf, nb);
}

/* up to n bytes of s, as many as fit in max_w pixels: their width */
static int text_px(int x, int y, const char* s, int n, int max_w, uint32_t fg, uint32_t bg) {
    static char buf[URLN];
    if (n <= 0 || max_w <= 0) return 0;
    if (n > (int)sizeof(buf) - 1) n = (int)sizeof(buf) - 1;
    memcpy(buf, s, (size_t)n);
    buf[n] = 0;
    int nb = gfx_text_fit(buf, max_w);
    buf[nb] = 0;
    if (!nb) return 0;
    gfx_draw_text(x, y, buf, fg, bg);
    return gfx_text_width_n(buf, nb);
}

/* the byte of the address being edited nearest px pixels right of where
 * its shown part starts (a click there puts the caret before it) */
static int addr_byte_at(int px) {
    int len = (int)strlen(g_edit), i = g_addr_view;
    if (i > len) i = len;
    while (i < len) {
        int n = u8_next(g_edit, len, i);
        int w0 = gfx_text_width_n(g_edit + g_addr_view, i - g_addr_view);
        int w1 = gfx_text_width_n(g_edit + g_addr_view, n - g_addr_view);
        if (px < (w0 + w1) / 2) return i;
        i = n;
    }
    return len;
}

/* the address bar, a rounded field: focused (a blue ring), the text being
 * edited with its caret (all of it selected right after the click) and a Go
 * arrow; else the address as Chrome shows it - a padlock and no
 * "https://", the host light and the rest grey. Measured in pixels: the
 * interface font is proportional. */
static void draw_addr_bar(tab_t* t, int x0, int ty, int aw) {
    uint32_t abg = g_addr_focus ? C_FIELD : g_hover == HV_ADDR ? C_FIELD_H : C_FIELD;
    if (g_addr_focus) {
        gfx_round_rect(x0, ty, aw, TOOL_H, TOOL_H / 2, C_RING);
        gfx_round_rect(x0 + 2, ty + 2, aw - 4, TOOL_H - 4, TOOL_H / 2 - 2, abg);
    } else gfx_round_rect(x0, ty, aw, TOOL_H, TOOL_H / 2, abg);
    int y = ty + TOOL_H / 2 - 4;                 /* (text: an 8-pixel line, centred) */
    if (g_addr_focus) {
        const char* a = g_edit;
        int len = (int)strlen(a);
        int tx = x0 + ADDR_PAD, maxw = aw - ADDR_PAD - GO_W - 4;
        if (g_addr_cur > len) g_addr_cur = len;
        if (g_addr_view > g_addr_cur) g_addr_view = g_addr_cur;
        while (g_addr_view < g_addr_cur && gfx_text_width_n(a + g_addr_view, g_addr_cur - g_addr_view) > maxw - 2)
            g_addr_view = u8_next(a, len, g_addr_view);
        if (g_addr_all && len) {
            g_addr_view = 0;
            static char buf[URLN];
            snprintf(buf, sizeof(buf), "%s", a);
            int nb = gfx_text_fit(buf, maxw);
            int w = gfx_text_width_n(a, nb);
            gfx_round_rect(tx - 2, ty + 7, w + 4, TOOL_H - 14, 4, C_SEL);
            text_px(tx, y, a, len, maxw, 0x00FFFFFFu, C_SEL);
        } else {
            text_px(tx, y, a + g_addr_view, len - g_addr_view, maxw, C_TEXT, abg);
            gfx_fill_rect(tx + gfx_text_width_n(a + g_addr_view, g_addr_cur - g_addr_view), ty + 8, 1, TOOL_H - 16, C_RING);
        }
        /* Go */
        int gx = x0 + aw - GO_W - 2;
        uint32_t gb = abg;
        if (g_hover == HV_GO) { gfx_round_rect(gx, ty + 3, GO_W - 1, TOOL_H - 6, (TOOL_H - 6) / 2, C_HOVER); gb = C_HOVER; }
        (void)gb;
        ic_arrow(gx + GO_W / 2, ty + TOOL_H / 2, 1, C_TEXT);
        return;
    }
    const char* a = t ? t->addr : "";
    int tx = x0 + ADDR_PAD, end = x0 + aw - ADDR_PAD;
    if (!a[0]) { text_px(tx, y, _("Type an address"), 15, end - tx, C_DIM, abg); return; }
    const char* host = a;
    const char* sep = strstr(a, "://");
    if (!strncasecmp(a, "https://", 8)) {
        ic_lock(tx, ty + TOOL_H / 2 - 6, C_DIM, abg);
        tx += 17;
        host = a + 8;
    } else if (sep) host = sep + 3;
    if (host != a && strncasecmp(a, "https://", 8))
        tx += text_px(tx, y, a, (int)(host - a), end - tx, C_DIM, abg);
    int hn = 0;
    while (host[hn] && host[hn] != '/' && host[hn] != '?' && host[hn] != '#') hn++;
    tx += text_px(tx, y, host, hn, end - tx, C_TEXT, abg);
    text_px(tx, y, host + hn, (int)strlen(host + hn), end - tx, C_DIM, abg);
}

/* the suggestions under the address bar, a rounded panel: each a title and
 * an address; the one chosen with the keys, or under the mouse, lighter */
static void draw_suggestions(int x0, int y0, int aw) {
    if (!g_addr_focus || !g_sug_n) return;
    int h = g_sug_n * SUG_H + 8;
    gfx_soft_shadow(x0, y0, aw, h, 12, 10, 4, 110);
    gfx_round_rect(x0, y0, aw, h, 12, C_BAR);
    int maxw = aw - 48 - 12;
    for (int i = 0; i < g_sug_n; i++) {
        int ry = y0 + 4 + i * SUG_H;
        uint32_t bg = C_BAR;
        if (i == g_sug_sel || g_hover == HV_SUG + i) {
            bg = i == g_sug_sel ? 0x00334A6Au : C_HOVER;
            gfx_round_rect(x0 + 4, ry, aw - 8, SUG_H, 8, bg);
        }
        for (int dy = -5; dy <= 5; dy++) for (int dx = -5; dx <= 5; dx++) {
            int d2 = dx * dx + dy * dy;
            if ((d2 >= 18 && d2 <= 30) || (dx == 0 && d2 <= 30) || (dy == 0 && d2 <= 30))
                gfx_fill_rect(x0 + 22 + dx, ry + SUG_H / 2 + dy, 1, 1, C_DIM);
        }
        const char* title = bh_title(g_sug[i]);
        const char* url = bh_url(g_sug[i]);
        const char* shown = !strncasecmp(url, "https://", 8) ? url + 8 : url;
        const char* top = title[0] ? title : shown;
        text_px(x0 + 44, ry + 7, top, (int)strlen(top), maxw, C_TEXT, bg);
        text_px(x0 + 44, ry + 21, shown, (int)strlen(shown), maxw, C_LINK, bg);
    }
}

static void sb_geometry(tab_t* t, int* thumb_y, int* thumb_h) {
    int track = view_h();
    int ph = t ? t->st.page_h : 0;
    if (ph <= track) { *thumb_y = 0; *thumb_h = track; return; }
    int h = track * track / ph;
    if (h < 20) h = 20;
    int range = ph - track;
    *thumb_h = h;
    *thumb_y = (track - h) * (t->st.scroll > range ? range : t->st.scroll) / range;
}

static int tab_width(void) {
    int avail = W - 12 - 32;
    int w = g_n ? avail / g_n : TAB_W;
    return w > TAB_W ? TAB_W : w;
}

static void draw(void) {
    int stride, tw0, th0;
    uint32_t* px = fb_target(&stride, &tw0, &th0);
    if (!px) return;
    tab_t* t = cur();
    gfx_fill_rect(0, 0, W, BAR_Y, C_STRIP);

    /* tabs: the one shown joined to the toolbar, the others on the strip
     * (lighter under the mouse), a line between two of those */
    int tw = tab_width();
    for (int i = 0; i < g_n; i++) {
        int tx = 6 + i * tw, w = tw - 2;
        uint32_t bg = C_STRIP;
        if (i == g_cur) { bg = C_BAR; gfx_round_rect_ex(tx, TABS_Y, w, TAB_H, 9, C_BAR, 256, 3); }
        else if (g_hover == HV_TAB + i || g_hover == HV_CLOSE + i) { bg = 0x00262D38u; gfx_round_rect(tx + 2, TABS_Y + 3, w - 4, TAB_H - 6, 8, bg); }
        else if (i + 1 < g_n && i + 1 != g_cur) gfx_fill_rect(tx + w, TABS_Y + 9, 1, TAB_H - 16, 0x00343B47u);
        const char* label = g_t[i].st.loading ? _("Loading...") : g_t[i].title[0] ? g_t[i].title : _("New tab");
        int cy = TABS_Y + TAB_H / 2;
        gfx_draw_text_clip(tx + 12, cy - 4, label, w - 12 - 30, i == g_cur ? C_TEXT : C_DIM, bg);
        /* its close button: an x, in a circle under the mouse */
        int cx = tx + w - 15;
        if (g_hover == HV_CLOSE + i) gfx_round_rect(cx - 9, cy - 9, 18, 18, 9, C_HOVER);
        uint32_t xc = g_hover == HV_CLOSE + i ? C_TEXT : C_DIM;
        gfx_line_aa16((cx - 4) * 16, (cy - 4) * 16, (cx + 4) * 16, (cy + 4) * 16, xc);
        gfx_line_aa16((cx - 4) * 16, (cy + 4) * 16, (cx + 4) * 16, (cy - 4) * 16, xc);
    }
    int plus = 6 + g_n * tw + 2, pcy = TABS_Y + TAB_H / 2;
    if (g_hover == HV_PLUS) gfx_round_rect(plus, pcy - 13, 26, 26, 13, C_HOVER);
    gfx_fill_rect(plus + 7, pcy - 1, 12, 2, C_TEXT);
    gfx_fill_rect(plus + 12, pcy - 6, 2, 12, C_TEXT);

    /* the toolbar: back, forward, reload / stop, home, the address, downloads */
    gfx_fill_rect(0, BAR_Y, W, BAR_H, C_BAR);
    gfx_fill_rect(0, BAR_Y + BAR_H, W, 1, 0x00101418u);
    int ty = TOOL_Y;
    icon_button(btn_x(0), ty, BTN_W, IC_BACK, t && t->st.can_back, HV_BACK);
    icon_button(btn_x(1), ty, BTN_W, IC_FWD, t && t->st.can_fwd, HV_FWD);
    icon_button(btn_x(2), ty, BTN_W, t && t->st.loading ? IC_STOP : IC_RELOAD, 1, HV_RELOAD);
    icon_button(btn_x(3), ty, BTN_W, IC_HOME, 1, HV_HOME);
    int aw = addr_w();
    draw_addr_bar(t, ADDR_X, ty, aw);
    draw_dl_button(dl_x(), ty);

    /* the page: its picture (grey where it is not drawn yet, while resizing) */
    int vw = view_w(), vh = view_h();
    gfx_fill_rect(VIEW_X, VIEW_Y, vw, vh, 0x00E0E0E0u);
    if (t) __banana->web_draw(t->v, px, stride, VIEW_X, VIEW_Y, VIEW_X + vw, VIEW_Y + vh);
    int sx = VIEW_X + vw;
    gfx_fill_rect(sx, VIEW_Y, SB_W, vh, 0x001D232Cu);
    int th, tyy;
    sb_geometry(t, &tyy, &th);
    gfx_round_rect(sx + 3, VIEW_Y + tyy + 2, SB_W - 6, th - 4, (SB_W - 6) / 2, g_sb_drag ? 0x007A889Cu : 0x00596678u);

    /* status line */
    int sy = H - STATUS_H;
    gfx_fill_rect(0, sy, W, STATUS_H, C_STRIP);
    char done[48];
    unsigned ms;
    const char* said = t ? _(t->st.status) : "";     /* (the engine's words are English) */
    if (t && sscanf(t->st.status, "Done (%u ms)", &ms) == 1 && !strchr(t->st.status, '-')) { snprintf(done, sizeof(done), _("Done (%u ms)"), ms); said = done; }
    if (t) gfx_draw_text_clip(10, sy + STATUS_H / 2 - 4, said, W - 20, t->st.status_err ? C_ERR : C_DIM, C_STRIP);
    draw_suggestions(ADDR_X, sug_y(), aw);

    /* "Choose a file to upload" */
    if (g_pick_on && fc_active()) {
        int fw = W - 40 < 640 ? W - 40 : 640, fh = H - VIEW_Y - 40 < 420 ? H - VIEW_Y - 40 : 420;
        fc_draw((W - fw) / 2, VIEW_Y + 10, fw, fh);
    }

    /* alert() */
    if (g_alert[0]) {
        int aw2 = 420, lines = 1;
        for (const char* s = g_alert; *s; s++) lines += *s == '\n';
        if (lines > 8) lines = 8;
        int ah = 60 + lines * 12;
        int ax = (W - aw2) / 2, ay = 120;
        bevel(ax, ay, aw2, ah, 0x00262C36u, 0x00707C90u, 0x000C0F14u);
        gfx_fill_rect(ax + 3, ay + 3, aw2 - 6, 16, C_TITLE);
        gfx_draw_text(ax + 8, ay + 7, _("Message from the page"), 0x00FFFFFFu, C_TITLE);
        const char* s = g_alert;
        for (int l = 0; l < lines && *s; l++) {
            char line[64];
            int n = 0;
            while (*s && *s != '\n' && n < 50) line[n++] = *s++;
            line[n] = 0;
            while (*s && *s != '\n') s++;
            if (*s == '\n') s++;
            gfx_draw_text(ax + 12, ay + 28 + l * 12, line, C_TEXT, 0x00262C36u);
        }
        tool_button(ax + aw2 / 2 - 30, ay + ah - 26, 60, _("OK"), 1);
    }
    if (ctxmenu_is_open()) ctxmenu_draw();
}

/* ── the mouse ─────────────────────────────────────────────────────── */

static void click(int lx, int ly) {
    tab_t* t = cur();
    g_gen++;
    if (g_alert[0]) { g_alert[0] = 0; return; }
    if (g_pick_on && fc_active() && ly >= VIEW_Y) { fc_click(lx, ly); return; }
    int h = hit(lx, ly);
    if (ly >= TABS_Y && ly < TABS_Y + TAB_H) {
        if (h >= HV_CLOSE && h < HV_SUG) close_tab(h - HV_CLOSE);
        else if (h >= HV_TAB && h < HV_CLOSE) { if (h - HV_TAB != g_cur) show(h - HV_TAB); }
        else if (h == HV_PLUS) new_tab(NULL);
        return;
    }
    if (ly >= BAR_Y && ly < BAR_Y + BAR_H) {
        int was = g_addr_focus;
        g_addr_focus = 0;
        switch (h) {
        case HV_BACK:   if (t) __banana->web_go(t->v, -1); break;
        case HV_FWD:    if (t) __banana->web_go(t->v, 1); break;
        case HV_RELOAD: if (t) __banana->web_go(t->v, 0); break;
        case HV_HOME:   go(t, HOME_URL); break;
        case HV_ADDR:
            if (!t) break;
            if (!was) addr_focus_all(t);                 /* the first click takes it all (Chrome) */
            else {                                       /* the next ones put the caret there */
                g_addr_focus = 1;
                g_addr_all = 0;
                g_addr_cur = addr_byte_at(lx - ADDR_X - ADDR_PAD);
            }
            break;
        case HV_GO:     if (t) { if (!was) addr_focus_all(t); addr_go(t); } break;
        case HV_DL:     downloads_page(); break;
        }
        return;
    }
    /* a suggestion under the address bar */
    if (h >= HV_SUG && h < HV_SUG + g_sug_n && t) { g_sug_sel = h - HV_SUG; addr_go(t); return; }
    int vw = view_w(), vh = view_h();
    if (t && inside(lx, ly, VIEW_X + vw, VIEW_Y, SB_W, vh)) {
        int th, tyy;
        sb_geometry(t, &tyy, &th);
        int rel = ly - VIEW_Y;
        if (rel >= tyy && rel < tyy + th) { g_sb_drag = 1; g_sb_drag_dy = rel - tyy; }
        else __banana->web_scroll(t->v, rel < tyy ? -(vh - 40) : vh - 40);
        return;
    }
    if (t && inside(lx, ly, VIEW_X, VIEW_Y, vw, vh)) {
        /* a click, or the start of a text selection: decided when the button goes up */
        g_addr_focus = 0;
        g_press = 1;
        g_selecting = 0;
        g_px = lx - VIEW_X;
        g_py = ly - VIEW_Y + t->st.scroll;
        if (g_sel_on) {
            g_sel_on = 0;
            int sel[5] = { 0, 0, 0, 0, 0 };
            ctl(t, BANANA_WEBCTL_SELECT, sel, sizeof(sel), NULL, 0);
        }
    }
}

static void mouse(int lx, int ly, int left) {
    tab_t* t = cur();
    if (!left) {
        if (g_press && !g_selecting && t) {             /* a click on the page */
            banana_event_t e;
            memset(&e, 0, sizeof(e));
            e.button = 1;
            e.x = g_px;
            e.y = g_py - t->st.scroll;
            e.type = BANANA_EV_MOUSE_DOWN;
            __banana->web_event(t->v, &e);
            e.type = BANANA_EV_MOUSE_UP;
            __banana->web_event(t->v, &e);
        }
        g_press = 0;
        g_selecting = 0;
        g_sb_drag = 0;
        return;
    }
    if (g_sb_drag && t) {
        int th, tyy;
        sb_geometry(t, &tyy, &th);
        int track = view_h() - th;
        if (track > 0 && t->st.page_h > view_h()) {
            int pos = ly - VIEW_Y - g_sb_drag_dy;
            int ns = pos * (t->st.page_h - view_h()) / track;
            if (ns < 0) ns = 0;
            if (ns != t->st.scroll) { ctl(t, BANANA_WEBCTL_SCROLLTO, &ns, sizeof(ns), NULL, 0); t->st.scroll = ns; g_gen++; }
        }
        return;
    }
    if (g_press && t) {
        int x = lx - VIEW_X, y = ly - VIEW_Y;
        /* dragging past the top or bottom scrolls */
        if (y < 0 && t->st.scroll > 0) __banana->web_scroll(t->v, -16);
        if (y > view_h() && t->st.scroll < t->st.page_h - view_h()) __banana->web_scroll(t->v, 16);
        int px = x, py = y + t->st.scroll;
        if (!g_selecting && (px - g_px) * (px - g_px) + (py - g_py) * (py - g_py) > 16) g_selecting = 1;
        if (g_selecting && (px != g_sx || py != g_sy)) {
            g_sx = px;
            g_sy = py;
            g_sel_on = 1;
            int sel[5] = { 1, g_px, g_py, g_sx, g_sy };
            ctl(t, BANANA_WEBCTL_SELECT, sel, sizeof(sel), NULL, 0);
        }
    }
}

/* ── the keys ──────────────────────────────────────────────────────── */

static void pick_done(const char* path) {
    snprintf(g_pick_path, sizeof(g_pick_path), "%s", path);
    g_pick_done = 1;
}

static void key(int k) {
    tab_t* t = cur();
    int mods = __banana->key_mods();
    if (g_pick_on && fc_active()) {                /* the file chooser has the keys */
        int code = k == BANANA_KEY_UP ? KB_UP : k == BANANA_KEY_DOWN ? KB_DOWN : k == BANANA_KEY_LEFT ? KB_LEFT :
                   k == BANANA_KEY_RIGHT ? KB_RIGHT : k == BANANA_KEY_HOME ? KB_HOME : k == BANANA_KEY_END ? KB_END :
                   k == BANANA_KEY_PGUP ? KB_PGUP : k == BANANA_KEY_PGDN ? KB_PGDN : k == '\t' ? KB_TAB : 0;
        if (code) fc_nav(code);
        else if (k == '\r') fc_key('\n');
        else if (k == 127) fc_key('\b');
        else if (k > 0 && k < 256) fc_key((char)k);
        g_gen++;
        return;
    }
    if (ctxmenu_is_open()) {
        int code = k == BANANA_KEY_UP ? KB_UP : k == BANANA_KEY_DOWN ? KB_DOWN :
                   k == '\r' || k == '\n' ? KB_ENTER : k == 27 ? KB_ESC : 0;
        if (code) { ctxmenu_key(code); g_gen++; return; }
    }
    if (!t) return;
    if (k == BANANA_KEY_F1 + 4) { __banana->web_go(t->v, 0); return; }              /* F5 */
    if (k == 12) { addr_focus_all(t); return; }                                     /* Ctrl+L */
    if (k == 18) { __banana->web_go(t->v, 0); return; }                             /* Ctrl+R */
    if (k == 14) { new_tab(NULL); return; }                                         /* Ctrl+N: new tab */
    if (k == 10 && (mods & BANANA_MOD_CTRL)) { downloads_page(); return; }          /* Ctrl+J: the downloads */
    if (k == 23) { close_tab(g_cur); return; }                                      /* Ctrl+W */
    if (k == 22) { paste(t); return; }                                              /* Ctrl+V */
    if (k == 3) {                                                                   /* Ctrl+C */
        if (g_addr_focus) { __banana->clipboard_set(g_edit, (unsigned long)strlen(g_edit)); status(t, _("Address copied"), 0); }
        else copy_selection(t);
        return;
    }
    if (k == '\r') k = '\n';
    if (k == 127) k = '\b';
    if (g_alert[0]) {
        if (k == '\n' || k == 27 || k == ' ') { g_alert[0] = 0; g_gen++; }
        return;
    }
    if (g_addr_focus) {
        if (k >= 0x100) addr_arrow(k);
        else addr_key(t, (char)k);
        return;
    }
    live_tap(k);                                 /* (the keydown before the typing it caused) */
    banana_event_t e;
    memset(&e, 0, sizeof(e));
    e.type = BANANA_EV_KEY;
    e.key = k;
    __banana->web_event(t->v, &e);               /* typed into the page, else it scrolls (or Backspace: back) */
}

/* ── what the tabs and the desktop ask ─────────────────────────────── */

static void poll_tabs(void) {
    for (int i = 0; i < g_n; i++) {
        tab_t* t = &g_t[i];
        int f = __banana->web_poll(t->v);
        unsigned gen = t->st.gen;
        int was = t->st.loading;
        refresh_state(t);
        if (f & BANANA_WEB_TITLE) {
            page_info(t);
            g_gen++;
        }
        if (i == g_cur && ((f & BANANA_WEB_DIRTY) || t->st.gen != gen)) g_gen++;
        if (was && !t->st.loading) {             /* a page shown: what the address bar suggests later */
            page_info(t);
            if (!t->st.status_err) bh_visit(t->addr, t->title);
            g_gen++;
        }
        if (t->st.newtab) {                      /* target=_blank */
            char url[URLN];
            if (ctl(t, BANANA_WEBCTL_NEWTAB, NULL, 0, url, sizeof(url)) >= 0) new_tab(url);
            return;                              /* (the tabs moved) */
        }
        if (t->st.alert) {
            char a[256];
            if (ctl(t, BANANA_WEBCTL_ALERT, NULL, 0, a, sizeof(a)) >= 0 && i == g_cur) { snprintf(g_alert, sizeof(g_alert), "%s", a); g_gen++; }
        }
        if (t->st.pick && !g_pick_on && i == g_cur) {
            const char* home = getenv("HOME");
            g_pick_on = 1;
            g_pick_tab = i;
            g_pick_done = 0;
            fc_open(_("Choose a file to upload"), home && home[0] ? home : "/home/banana", NULL, pick_done);
            g_gen++;
        }
    }
    if (g_pick_on && (g_pick_done || !fc_active())) {   /* the file chosen (or not) */
        if (g_pick_tab >= 0 && g_pick_tab < g_n) ctl_str(&g_t[g_pick_tab], BANANA_WEBCTL_PICK, g_pick_done ? g_pick_path : "");
        if (g_pick_done) fc_close();
        g_pick_on = 0;
        g_pick_tab = -1;
        g_pick_done = 0;
        g_gen++;
    }
}

/* `browser ADDRESS` while this window is open: /proc/browserreq */
static void poll_requests(void) {
    FILE* f = fopen("/proc/browserreq", "r");
    if (!f) return;
    static char line[URLN + 32];
    while (fgets(line, sizeof(line), f)) {
        unsigned n;
        if (sscanf(line, "req %u", &n) != 1 || n <= g_seq) continue;
        g_seq = n;
        char* url = strchr(line, '\t');
        if (!url) continue;
        url++;
        url[strcspn(url, "\r\n")] = 0;
        if (url[0]) new_tab(url);
    }
    fclose(f);
}

static void target(void) {
    __banana->win_size(g_win, &W, &H);
    kport_target(__banana->win_pixels(g_win), W, W, H);
    for (int i = 0; i < g_n; i++) __banana->web_resize(g_t[i].v, view_w(), view_h());
    g_gen++;
}

/* Ladybird (ports/ladybird) is the system's browser where it can run: its
 * app is installed (/apps/ladybird - the image carries it), an
 * x86-64-v2 processor (2009 on: its JavaScript lexer uses SSE4.1) and 1 GB
 * of memory (its processes take ~600 MB). Elsewhere - and with `browser
 * --classic` - this window, on the kernel's engine. */
#define LADYBIRD_APP "/apps/ladybird/bin/ladybird"
static const char* ladybird_path(void) { return LADYBIRD_APP; }
/* NULL: Ladybird can run here; else why not (said to the user: the classic
 * browser opening instead of it was a mystery) */
static const char* ladybird_cannot_run(void) {
#if defined(__x86_64__)
    unsigned a = 1, b, c = 0, d;
    __asm__ volatile("cpuid" : "+a"(a), "=b"(b), "+c"(c), "=d"(d));
    /* SSE3, SSSE3, CMPXCHG16B, SSE4.1, SSE4.2, POPCNT: x86-64-v2 */
    const unsigned v2 = 1u << 0 | 1u << 9 | 1u << 13 | 1u << 19 | 1u << 20 | 1u << 23;
    if ((c & v2) != v2) return N_("this processor is older than Ladybird needs (x86-64-v2: SSE4.2, POPCNT)");
    if (access(ladybird_path(), X_OK) != 0)
        return "Ladybird is not installed (no " LADYBIRD_APP " - an image without it, or the app was removed: update from an image that has it)";
    long pages = sysconf(_SC_PHYS_PAGES);
    if (pages > 0 && (unsigned long long)pages * 4096ull < (900ull << 20)) return N_("Ladybird needs 1 GB of memory");
    return NULL;
#else
    return N_("Ladybird runs on the 64-bit system only");
#endif
}

int main(int argc, char** argv) {
    const char* url = NULL;
    int classic = getenv("BANANA_CLASSIC_BROWSER") != NULL;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--seq") && i + 1 < argc) g_seq = (unsigned)strtoul(argv[++i], NULL, 10);
        else if (!strcmp(argv[i], "--classic")) classic = 1;
        else url = argv[i];
    }
    if (!classic) {
        const char* why = ladybird_cannot_run();
        if (!why) {
            const char* lb = ladybird_path();
            char* av[] = { (char*)lb, "--disable-sandbox", (char*)url, NULL };
            execv(lb, av);
            why = N_("Ladybird did not start");
        }
        fprintf(stderr, "browser: %s - the classic browser instead\n", why);
#if defined(__x86_64__)
        kport_refresh();                 /* (the desktop's language) */
        kport_cmd("notify \"%s\" \"%s\"", _("The classic browser, not Ladybird"), _(why));
#endif
    }
    if (!BANANA_HAS(__banana, http_save)) { fputs("browser: this system's kernel has no browser tabs (web_ctl)\n", stderr); return 1; }
    g_win = __banana->win_open("Banana Browser", W, H);
    if (g_win < 0) { fputs("browser: the browser is part of the desktop - run `startx` first\n", stderr); return 1; }
    __banana->win_set_resizable(g_win, 360, 240);
    __banana->win_wheel(g_win);
    kport_refresh();
    gfx_init();
    target();
    dl_load();
    new_tab(url);
    if (!g_n) return 1;
    uint32_t shown = 0, refreshed = __banana->ticks_ms(), reqs = 0;
    char title[200] = "", tt[200];
    int left = 0;
    while (!g_quit) {
        banana_event_t ev;
        int any = 0;
        while (!g_quit && __banana->win_event(g_win, &ev)) {
            any = 1;
            switch (ev.type) {
            case BANANA_EV_CLOSE: g_quit = 1; break;
            case BANANA_EV_RESIZE: target(); break;
            case BANANA_EV_FOCUS: g_focused = ev.x; if (!ev.x) g_hover = -1; g_gen++; break;
            case BANANA_EV_MOUSE_DOWN:
                g_mx = ev.x; g_my = ev.y;
                if (ctxmenu_is_open() && ev.button == 1) { ctxmenu_click(ev.x, ev.y); g_gen++; break; }
                if (ev.button == 2) context_menu(ev.x, ev.y);
                else if (ev.button == 1) { left = 1; click(ev.x, ev.y); }
                break;
            case BANANA_EV_MOUSE_UP: g_mx = ev.x; g_my = ev.y; if (ev.button == 1) left = 0; mouse(ev.x, ev.y, left); break;
            case BANANA_EV_MOUSE_MOVE:
                g_mx = ev.x; g_my = ev.y;
                { int hv = hit(ev.x, ev.y); if (hv != g_hover) { g_hover = hv; g_gen++; } }
                if (ctxmenu_is_open()) { ctxmenu_hover(ev.x, ev.y); g_gen++; }
                mouse(ev.x, ev.y, left);
                break;
            case BANANA_EV_WHEEL:
                if (g_pick_on && fc_active()) { fc_wheel(ev.y); g_gen++; }
                else if (cur()) __banana->web_scroll(cur()->v, ev.y * 48);
                break;
            case BANANA_EV_KEY: key(ev.key); break;
            }
        }
        if (g_quit) break;
        live_keys();
        poll_tabs();
        watch_downloads();
        uint32_t now = __banana->ticks_ms();
        if (now - reqs >= 300) { reqs = now; poll_requests(); }
        if (now - refreshed >= 1000) {                /* the theme, the language */
            refreshed = now;
            if (kport_refresh()) g_gen++;
        }
        tab_t* t = cur();
        snprintf(tt, sizeof(tt), "%s - Banana Browser", t && t->title[0] ? t->title : _("New tab"));
        if (strcmp(tt, title)) { strcpy(title, tt); __banana->win_set_title(g_win, title); }
        uint32_t sig = g_gen * 2654435761u ^ ctxmenu_signature() ^ (g_pick_on ? fc_generation() * 977u : 0);
        if (sig != shown || !shown) {
            draw();
            __banana->win_update(g_win);
            shown = sig ? sig : 1;
        } else if (!any) __banana->sleep_ms(15);
    }
    for (int i = 0; i < g_n; i++) __banana->web_close(g_t[i].v);
    g_n = 0;
    __banana->win_close(g_win);
    /* downloads still running: they finish (or the waiting ones run), with
     * no window - as they did when they were the kernel's */
    while (dl_running(NULL, NULL)) {
        dl_pump();
        __banana->sleep_ms(200);
    }
    return 0;
}

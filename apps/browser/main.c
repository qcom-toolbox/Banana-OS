/* SPDX-License-Identifier: GPL-3.0-or-later */
/* browser [--seq N] [ADDRESS]: the web browser's window - tabs, the address
 * bar and what it suggests, the toolbar, the downloads button, menus, the
 * status line - as it was in the kernel (kernel/browser.c, now its engine).
 * Each tab is a browser view of the engine (web_ctl BANANA_WEBCTL_OPEN): the
 * page is loaded, run and drawn there (pages in their own restricted
 * processes, as before); this app shows its picture and passes it the mouse
 * and the keys. The desktop's `browser ADDRESS` while it is open comes
 * through /proc/browserreq (a new tab). */
#include <banana.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "kport.h"
#include "gfx.h"
#include "fb.h"
#include "ctxmenu.h"
#include "kbnav.h"
#include "filechooser.h"
#include "utf8.h"
#include "bhist.h"

#define TABS_Y    3
#define TAB_H     20
#define TOOL_Y    (TABS_Y + TAB_H + 2)
#define TOOL_H    22
#define VIEW_X    4
#define VIEW_Y    (TOOL_Y + TOOL_H + 4)
#define STATUS_H  16
#define SB_W      12                    /* scrollbar */
#define ADDR_X    124
#define TAB_W     150
#define DLBTN_W   30                    /* the downloads button, right of Go */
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
    char follow_msg[160];               /* what its status line last said of the download it follows */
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

static char g_alert[256];
static int  g_pick_on, g_pick_tab = -1;
static char g_pick_path[1024];
static int  g_pick_done;

/* downloads (web_ctl BANANA_WEBCTL_DOWNLOADS) */
static banana_webdls_t g_dls;
static int  g_dl_new, g_dl_announced = -1;
static unsigned g_dl_gen, g_dl_seen;

static int view_w(void) { return W - 2 * VIEW_X - SB_W; }
static int view_h(void) { int h = H - VIEW_Y - STATUS_H - 4; return h < 16 ? 16 : h; }
static int addr_w(void) { return W - ADDR_X - 52 - DLBTN_W - 4; }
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
    if (g_n == MAX_TABS) { status(cur(), "Too many tabs (8 at most)", 1); return; }
    int wh[2] = { view_w(), view_h() };
    int v = __banana->web_ctl(-1, BANANA_WEBCTL_OPEN, wh, sizeof(wh), NULL, 0);
    if (v < 0) { status(cur(), "Cannot open a tab (the engine has no room)", 1); return; }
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
    g_dl_seen = g_dls.gen;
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
    if (n > 0) { __banana->clipboard_set(buf, (unsigned long)n); status(t, "Copied", 0); }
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
    if (!out[0]) snprintf(out, (size_t)cap, "Web page");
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
        status(t, "Link copied", 0);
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
        if (kport_cmd("deskctl shortcut '%s' '%s'", name, url) == 0) status(t, "A shortcut to it is on the desktop", 0);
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

/* ── downloads: the button, and what the status line says of them ── */

static void fmt_bytes(unsigned b, char* o, int cap) {
    if (b >= (1u << 30)) snprintf(o, (size_t)cap, "%u.%u GB", b >> 30, ((b >> 20) & 1023) * 10 / 1024);
    else if (b >= (10u << 20)) snprintf(o, (size_t)cap, "%u MB", (b + (1u << 19)) >> 20);
    else if (b >= (1u << 20)) snprintf(o, (size_t)cap, "%u.%u MB", b >> 20, ((b >> 10) & 1023) * 10 / 1024);
    else if (b >= 1024) snprintf(o, (size_t)cap, "%u KB", (b + 512) >> 10);
    else snprintf(o, (size_t)cap, "%u B", b);
}

static void watch_downloads(void) {
    static unsigned last_tick;
    unsigned now = __banana->ticks_ms();
    if (now - last_tick < 250) return;
    last_tick = now;
    int follow = 0;
    tab_t* ft = NULL;
    for (int i = 0; i < g_n; i++) if (g_t[i].st.dl_follow) { follow = g_t[i].st.dl_follow; ft = &g_t[i]; }
    __banana->web_ctl(-1, BANANA_WEBCTL_DOWNLOADS, &follow, sizeof(follow), &g_dls, sizeof(g_dls));
    if (g_dl_announced < 0) g_dl_announced = g_dls.session_base - 1;   /* (earlier starts' list: nothing to tell) */
    if (g_dls.running) g_gen++;                       /* (the bar moves) */
    /* the status line follows the download it announced: how far it is */
    banana_webdl_t* f = &g_dls.follow;
    if (ft && f->id && (f->state == 0 || f->state == 1) && !strcmp(ft->st.status, ft->follow_msg[0] ? ft->follow_msg : ft->st.status)) {
        char msg[160], got[24], tot[24], rate[24];
        fmt_bytes(f->got, got, sizeof(got));
        if (f->state == 0) snprintf(msg, sizeof(msg), "Waiting to download %s (another one runs) - Ctrl+J shows your downloads", f->name);
        else if (f->total) {
            fmt_bytes(f->total, tot, sizeof(tot));
            fmt_bytes(f->rate, rate, sizeof(rate));
            if (f->rate) snprintf(msg, sizeof(msg), "Downloading %s - %s of %s (%u%%), %s/s - Ctrl+J shows your downloads", f->name, got, tot,
                                  (unsigned)((unsigned long long)f->got * 100u / f->total), rate);
            else snprintf(msg, sizeof(msg), "Downloading %s - %s of %s (%u%%) - Ctrl+J shows your downloads", f->name, got, tot,
                          (unsigned)((unsigned long long)f->got * 100u / f->total));
        } else snprintf(msg, sizeof(msg), "Downloading %s - %s so far - Ctrl+J shows your downloads", f->name, got);
        if (strcmp(msg, ft->follow_msg)) {
            status(ft, msg, 0);
            snprintf(ft->follow_msg, sizeof(ft->follow_msg), "%s", msg);
            snprintf(ft->st.status, sizeof(ft->st.status), "%s", msg);
        }
    }
    if (g_dls.gen == g_dl_gen) return;
    g_dl_gen = g_dls.gen;
    for (int i = 0; i < g_dls.n; i++) {
        banana_webdl_t* d = &g_dls.d[i];
        if (d->id <= g_dl_announced) break;
        if (d->state != 2 && d->state != 3) continue;
        g_dl_announced = d->id;
        char msg[200], sz[24];
        if (d->state == 2) {
            fmt_bytes(d->got, sz, sizeof(sz));
            snprintf(msg, sizeof(msg), "Downloaded %s (%s) - the arrow (or Ctrl+J) shows your downloads", d->name, sz);
            g_dl_new = 1;
        } else snprintf(msg, sizeof(msg), "Download failed: %s - %s", d->name, d->err);
        /* told where it was started (if that tab is still there), else in the one shown */
        tab_t* where = cur();
        for (int k = 0; k < g_n; k++) if (g_t[k].st.dl_follow == d->id) { where = &g_t[k]; where->follow_msg[0] = 0; }
        status(where, msg, d->state != 2);
        break;
    }
    g_gen++;
}

/* ── drawing ───────────────────────────────────────────────────────── */

static void bevel(int x, int y, int w, int h, uint32_t base, uint32_t hi, uint32_t lo) { gfx_bevel(x, y, w, h, base, hi, lo); }

static void tool_button(int x, int y, int w, const char* label, int enabled) {
    uint32_t base = enabled ? 0x00303740u : 0x00262B33u;
    bevel(x, y, w, TOOL_H - 2, base, 0x00535D6Eu, 0x0015191Fu);
    int tw = gfx_text_width(label);
    gfx_draw_text(x + (w - tw) / 2, y + 6, label, enabled ? C_TEXT : 0x00707A88u, base);
}

/* the downloads button: an arrow into a tray; blue with a bar under it
 * while downloads run, a dot when one finished since the page was looked at */
static void draw_dl_button(int x, int y) {
    int run = g_dls.running;
    tool_button(x, y, DLBTN_W, "", 1);
    uint32_t c = run ? 0x0068A8F0u : C_TEXT;
    int cx = x + DLBTN_W / 2;
    gfx_fill_rect(cx - 1, y + 3, 3, 6, c);
    for (int i = 0; i < 4; i++) gfx_fill_rect(cx - 4 + i, y + 9 + i, 9 - 2 * i, 1, c);
    gfx_fill_rect(cx - 6, y + 14, 2, 3, c);
    gfx_fill_rect(cx + 5, y + 14, 2, 3, c);
    gfx_fill_rect(cx - 6, y + 16, 13, 1, c);
    if (run) {
        int w = DLBTN_W - 6;
        unsigned got = g_dls.got, total = g_dls.total;
        gfx_fill_rect(x + 3, y + TOOL_H - 4, w, 2, 0x00202630u);
        if (total) gfx_fill_rect(x + 3, y + TOOL_H - 4, (int)((unsigned long long)w * (got > total ? total : got) / total), 2, 0x0068A8F0u);
        else gfx_fill_rect(x + 3 + (int)(__banana->ticks_ms() / 60 % (unsigned)(w - 8)), y + TOOL_H - 4, 8, 2, 0x0068A8F0u);
    } else if (g_dl_new) gfx_fill_rect(x + DLBTN_W - 8, y + 3, 4, 4, 0x0068A8F0u);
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
static void icon_button(int x, int y, int w, int kind, int enabled) {
    uint32_t base = enabled ? 0x00303740u : 0x00262B33u, c = enabled ? C_TEXT : 0x00707A88u;
    tool_button(x, y, w, "", enabled);
    int cx = x + w / 2, cy = y + (TOOL_H - 2) / 2;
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

/* the address bar: focused, the text being edited with its caret (all of
 * it selected right after the click); else the address as Chrome shows
 * it - a padlock and no "https://", the host dark and the rest grey */
static void draw_addr_bar(tab_t* t, int x0, int ty, int aw) {
    uint32_t abg = g_addr_focus ? 0x00FFFFFFu : 0x00E8EAEDu;
    gfx_fill_rect(x0 + 1, ty, aw - 2, TOOL_H - 2, abg);
    gfx_fill_rect(x0, ty + 1, aw, TOOL_H - 4, abg);
    if (g_addr_focus) {
        gfx_fill_rect(x0 + 1, ty, aw - 2, 1, 0x001A73E8u);
        gfx_fill_rect(x0 + 1, ty + TOOL_H - 3, aw - 2, 1, 0x001A73E8u);
        gfx_fill_rect(x0, ty + 1, 1, TOOL_H - 4, 0x001A73E8u);
        gfx_fill_rect(x0 + aw - 1, ty + 1, 1, TOOL_H - 4, 0x001A73E8u);
        const char* a = g_edit;
        int len = (int)strlen(a);
        int maxc = (aw - 12) / 8;
        if (g_addr_cur > len) g_addr_cur = len;
        if (g_addr_view > g_addr_cur) g_addr_view = g_addr_cur;
        while (u8_width(a + g_addr_view, g_addr_cur - g_addr_view) > maxc - 1) g_addr_view = u8_next(a, len, g_addr_view);
        int from = g_addr_all ? 0 : g_addr_view;
        if (g_addr_all && len) {
            int cols = u8_width(a, u8_byte_at_col(a, len, maxc));
            gfx_fill_rect(x0 + 4, ty + 4, cols * 8 + 2, 12, 0x00B4D5FEu);
            addr_part(x0 + 5, ty + 6, a, len, maxc, 0x00101010u, 0x00B4D5FEu);
        } else {
            addr_part(x0 + 5, ty + 6, a + from, len - from, maxc, 0x00101010u, abg);
            gfx_fill_rect(x0 + 5 + gfx_text_width_n(a + g_addr_view, g_addr_cur - g_addr_view), ty + 4, 1, 12, 0x00202020u);
        }
        return;
    }
    const char* a = t ? t->addr : "";
    int tx = x0 + 6;
    const char* host = a;
    const char* sep = strstr(a, "://");
    if (!strncasecmp(a, "https://", 8)) {
        ic_lock(tx, ty + 4, 0x005F6368u, abg);
        tx += 15;
        host = a + 8;
    } else if (sep) host = sep + 3;
    int maxc = (x0 + aw - 6 - tx) / 8, col = 0;
    if (host != a && strncasecmp(a, "https://", 8))
        col += addr_part(tx, ty + 6, a, (int)(host - a), maxc, 0x005F6368u, abg);
    int hn = 0;
    while (host[hn] && host[hn] != '/' && host[hn] != '?' && host[hn] != '#') hn++;
    col += addr_part(tx + col * 8, ty + 6, host, hn, maxc - col, 0x00202124u, abg);
    addr_part(tx + col * 8, ty + 6, host + hn, (int)strlen(host + hn), maxc - col, 0x005F6368u, abg);
}

/* the suggestions under the address bar: each a title and an address */
static void draw_suggestions(int x0, int y0, int aw) {
    if (!g_addr_focus || !g_sug_n) return;
    int h = g_sug_n * SUG_H + 4;
    gfx_fill_rect(x0 + 3, y0 + 3, aw, h, 0x00101318u);
    gfx_fill_rect(x0, y0, aw, h, 0x00FFFFFFu);
    gfx_fill_rect(x0, y0 + h - 1, aw, 1, 0x00C0C4CCu);
    int maxc = (aw - 40) / 8;
    for (int i = 0; i < g_sug_n; i++) {
        int ry = y0 + 2 + i * SUG_H;
        uint32_t bg = i == g_sug_sel ? 0x00E8F0FEu : 0x00FFFFFFu;
        gfx_fill_rect(x0 + 1, ry, aw - 2, SUG_H, bg);
        for (int dy = -5; dy <= 5; dy++) for (int dx = -5; dx <= 5; dx++) {
            int d2 = dx * dx + dy * dy;
            if ((d2 >= 18 && d2 <= 30) || (dx == 0 && d2 <= 30) || (dy == 0 && d2 <= 30))
                gfx_fill_rect(x0 + 16 + dx, ry + SUG_H / 2 + dy, 1, 1, 0x005F6368u);
        }
        const char* title = bh_title(g_sug[i]);
        const char* url = bh_url(g_sug[i]);
        const char* shown = !strncasecmp(url, "https://", 8) ? url + 8 : url;
        const char* top = title[0] ? title : shown;
        addr_part(x0 + 32, ry + 4, top, (int)strlen(top), maxc, 0x00202124u, bg);
        addr_part(x0 + 32, ry + 19, shown, (int)strlen(shown), maxc, 0x001A73E8u, bg);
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
    int avail = W - 8 - 28;
    int w = g_n ? avail / g_n : TAB_W;
    return w > TAB_W ? TAB_W : w;
}

static void draw(void) {
    int stride, tw0, th0;
    uint32_t* px = fb_target(&stride, &tw0, &th0);
    if (!px) return;
    tab_t* t = cur();
    gfx_fill_rect(0, 0, W, H, 0x001D232Cu);

    /* tabs */
    int tw = tab_width();
    for (int i = 0; i < g_n; i++) {
        int tx = 4 + i * tw;
        uint32_t bg = i == g_cur ? 0x00F2F2F2u : 0x003A4250u;
        uint32_t fg = i == g_cur ? 0x00101010u : C_TEXT;
        bevel(tx, TABS_Y, tw - 2, TAB_H, bg, 0x00808A9Au, 0x00202630u);
        const char* label = g_t[i].st.loading ? "Loading..." : g_t[i].title[0] ? g_t[i].title : "New tab";
        draw_clipped(tx + 5, TABS_Y + 6, label, (tw - 26) / 8, fg, bg, 0);
        gfx_draw_text(tx + tw - 13, TABS_Y + 6, "x", i == g_cur ? 0x00804040u : 0x00C08080u, bg);
    }
    int plus = 4 + g_n * tw;
    bevel(plus, TABS_Y, 22, TAB_H, 0x00303740u, 0x00535D6Eu, 0x0015191Fu);
    gfx_draw_text(plus + 7, TABS_Y + 6, "+", C_TEXT, 0x00303740u);

    /* toolbar: < > R Hm [address] Go */
    int ty = TOOL_Y;
    icon_button(4, ty, 26, IC_BACK, t && t->st.can_back);
    icon_button(32, ty, 26, IC_FWD, t && t->st.can_fwd);
    icon_button(60, ty, 26, t && t->st.loading ? IC_STOP : IC_RELOAD, 1);
    icon_button(88, ty, 32, IC_HOME, 1);
    int aw = addr_w();
    draw_addr_bar(t, ADDR_X, ty, aw);
    icon_button(ADDR_X + aw + 4, ty, 40, IC_FWD, 1);      /* Go */
    draw_dl_button(ADDR_X + aw + 48, ty);

    /* the page: its picture (grey where it is not drawn yet, while resizing) */
    int vw = view_w(), vh = view_h();
    gfx_fill_rect(VIEW_X, VIEW_Y, vw, vh, 0x00E0E0E0u);
    if (t) __banana->web_draw(t->v, px, stride, VIEW_X, VIEW_Y, VIEW_X + vw, VIEW_Y + vh);
    int sx = VIEW_X + vw;
    gfx_fill_rect(sx, VIEW_Y, SB_W, vh, 0x002A3038u);
    int th, tyy;
    sb_geometry(t, &tyy, &th);
    bevel(sx + 1, VIEW_Y + tyy, SB_W - 2, th, 0x00596678u, 0x007A889Cu, 0x00303844u);

    /* status bar */
    int sy = H - STATUS_H - 2;
    gfx_fill_rect(3, sy, W - 6, STATUS_H, 0x00161B22u);
    if (t) draw_clipped(8, sy + 4, t->st.status, (W - 30) / 8, t->st.status_err ? C_ERR : C_DIM, 0x00161B22u, 0);
    draw_suggestions(ADDR_X, ty + TOOL_H, aw);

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
        gfx_draw_text(ax + 8, ay + 7, "Message from the page", 0x00FFFFFFu, C_TITLE);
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
        tool_button(ax + aw2 / 2 - 30, ay + ah - 26, 60, "OK", 1);
    }
    if (ctxmenu_is_open()) ctxmenu_draw();
}

/* ── the mouse ─────────────────────────────────────────────────────── */

static void click(int lx, int ly) {
    tab_t* t = cur();
    g_gen++;
    if (g_alert[0]) { g_alert[0] = 0; return; }
    if (g_pick_on && fc_active() && ly >= VIEW_Y) { fc_click(lx, ly); return; }
    if (ly >= TABS_Y && ly < TABS_Y + TAB_H) {
        int tw = tab_width();
        int i = (lx - 4) / tw;
        if (lx >= 4 && i < g_n) {
            if (lx - 4 - i * tw >= tw - 16) { close_tab(i); return; }
            if (i != g_cur) show(i);
            return;
        }
        if (lx >= 4 + g_n * tw && lx < 4 + g_n * tw + 22) new_tab(NULL);
        return;
    }
    if (ly >= TOOL_Y && ly < TOOL_Y + TOOL_H) {
        int was = g_addr_focus;
        g_addr_focus = 0;
        int aw = addr_w();
        if (lx >= 4 && lx < 30) { if (t) __banana->web_go(t->v, -1); }
        else if (lx >= 32 && lx < 58) { if (t) __banana->web_go(t->v, 1); }
        else if (lx >= 60 && lx < 86) { if (t) __banana->web_go(t->v, 0); }
        else if (lx >= 88 && lx < 120) go(t, HOME_URL);
        else if (lx >= ADDR_X && lx < ADDR_X + aw && t) {
            if (!was) addr_focus_all(t);                 /* the first click takes it all (Chrome) */
            else {                                       /* the next ones put the caret there */
                int len = (int)strlen(g_edit), col = (lx - ADDR_X - 5 + 4) / 8;
                g_addr_focus = 1;
                g_addr_all = 0;
                if (g_addr_view > len) g_addr_view = len;
                g_addr_cur = g_addr_view + u8_byte_at_col(g_edit + g_addr_view, len - g_addr_view, col < 0 ? 0 : col);
            }
        }
        else if (lx >= ADDR_X + aw + 48 && lx < ADDR_X + aw + 48 + DLBTN_W) downloads_page();
        else if (lx >= ADDR_X + aw + 4 && lx < ADDR_X + aw + 44 && t) { if (!was) addr_focus_all(t); addr_go(t); }
        return;
    }
    /* a suggestion under the address bar */
    if (g_addr_focus && g_sug_n && t && lx >= ADDR_X && lx < ADDR_X + addr_w() &&
        ly >= TOOL_Y + TOOL_H && ly < TOOL_Y + TOOL_H + 2 + g_sug_n * SUG_H) {
        int i = (ly - TOOL_Y - TOOL_H - 2) / SUG_H;
        if (i >= 0 && i < g_sug_n) { g_sug_sel = i; addr_go(t); }
        return;
    }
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
        if (g_addr_focus) { __banana->clipboard_set(g_edit, (unsigned long)strlen(g_edit)); status(t, "Address copied", 0); }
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
            __banana->web_info(t->v, t->title, sizeof(t->title), t->addr, sizeof(t->addr));
            g_gen++;
        }
        if (i == g_cur && ((f & BANANA_WEB_DIRTY) || t->st.gen != gen)) g_gen++;
        if (was && !t->st.loading) {             /* a page shown: what the address bar suggests later */
            __banana->web_info(t->v, t->title, sizeof(t->title), t->addr, sizeof(t->addr));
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
            fc_open("Choose a file to upload", home && home[0] ? home : "/home/banana", NULL, pick_done);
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

int main(int argc, char** argv) {
    const char* url = NULL;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--seq") && i + 1 < argc) g_seq = (unsigned)strtoul(argv[++i], NULL, 10);
        else url = argv[i];
    }
    if (!BANANA_HAS(__banana, web_ctl)) { fputs("browser: this system's kernel has no browser tabs (web_ctl)\n", stderr); return 1; }
    g_win = __banana->win_open("Banana Browser", W, H);
    if (g_win < 0) { fputs("browser: the browser is part of the desktop - run `startx` first\n", stderr); return 1; }
    __banana->win_set_resizable(g_win, 360, 240);
    __banana->win_wheel(g_win);
    kport_refresh();
    gfx_init();
    target();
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
            case BANANA_EV_FOCUS: g_focused = ev.x; g_gen++; break;
            case BANANA_EV_MOUSE_DOWN:
                g_mx = ev.x; g_my = ev.y;
                if (ctxmenu_is_open() && ev.button == 1) { ctxmenu_click(ev.x, ev.y); g_gen++; break; }
                if (ev.button == 2) context_menu(ev.x, ev.y);
                else if (ev.button == 1) { left = 1; click(ev.x, ev.y); }
                break;
            case BANANA_EV_MOUSE_UP: g_mx = ev.x; g_my = ev.y; if (ev.button == 1) left = 0; mouse(ev.x, ev.y, left); break;
            case BANANA_EV_MOUSE_MOVE:
                g_mx = ev.x; g_my = ev.y;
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
        snprintf(tt, sizeof(tt), "%s - Banana Browser", t && t->title[0] ? t->title : "New tab");
        if (strcmp(tt, title)) { strcpy(title, tt); __banana->win_set_title(g_win, title); }
        uint32_t sig = g_gen * 2654435761u ^ ctxmenu_signature() ^ (g_pick_on ? fc_generation() * 977u : 0);
        if (sig != shown || !shown) {
            draw();
            __banana->win_update(g_win);
            shown = sig ? sig : 1;
        } else if (!any) __banana->sleep_ms(15);
    }
    for (int i = 0; i < g_n; i++) __banana->web_close(g_t[i].v);
    __banana->win_close(g_win);
    return 0;
}

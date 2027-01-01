/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * Files: the file explorer, laid out like Windows 7's Explorer.
 *
 *   [<][>]  Computer > home > banana            [Search banana    ]
 *   Organize ▾   New folder   Open in terminal         Details | Icons
 *   +-----------------+-----------------------------------------------+
 *   | * Favorites     | Name                 Type          Size       |
 *   |    Downloads    | [] Documents         File folder              |
 *   |    banana       | [] photo.png         PNG image     1.2 MB     |
 *   | # Libraries     |                                               |
 *   |    Documents... |                                               |
 *   | = Computer      |                                               |
 *   |    Local Disk   |                                               |
 *   +-----------------+-----------------------------------------------+
 *   | [icon]  photo.png                                               |
 *   |         PNG image   1.2 MB                                      |
 *   +-----------------------------------------------------------------+
 *
 * Back / forward history, a breadcrumb address bar (click a part to go
 * there, click beside it to type a path), search in the folder, Details
 * (sortable columns) or Large icons, a navigation pane and a details pane
 * with a picture's thumbnail. Right-click menus, copy / cut / paste,
 * rename (F2), delete, new folder, apps (.bpk) install, media open in
 * their app, pictures open in Photos, fonts install, USB sticks eject.
 *
 * An app of its own (it was kernel/explorer.c): the files are the user's
 * who runs it, through the C library (fsx.c); what the desktop does for it
 * - a drag, the clipboard shared with the desktop's icons, a terminal, a
 * shortcut - is the deskctl command, and what the user's rights refuse is
 * done again by fileop once an administrator allows it.
 */
#include <banana.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include "explorer.h"
#include "kport.h"
#include "fsx.h"
#include "i18n.h"
#include "theme.h"
#include "keyboard.h"
#include "utf8.h"
#include "gfx.h"
#include "fb.h"
#include "kstring.h"
#include "kheap.h"
#include "ctxmenu.h"
#include "timer.h"
#include "nameorder.h"
#include "../kport/toprinter.h"
#include "fileicons.h"

#define HOME      fs_home_path()
#define TITLE_H   20
#define NAVBAR_Y  22                 /* back / forward, address, search */
#define NAVBAR_H  30
#define CMD_Y     (NAVBAR_Y + NAVBAR_H)
#define CMD_H     26
#define BODY_Y    (CMD_Y + CMD_H)
#define DET_H     62                 /* the details pane at the bottom */
#define PANE_W    170                /* the navigation pane */
#define SB_W      15
#define HDR_H     22                 /* the column headers (Details) */
#define ROW_H     20
#define CELL_W    96                 /* Large icons */
#define CELL_H    86
#define MAX_ITEMS 2048
#define THUMB     52

/* light and flat (it was Windows 7 blue gradients) */
#define C_FRAME    TC(0x1D232C)               /* (the frame is the dark windows' one) */
#define C_TITLE    TC(0x384562)
#define C_NAVBAR   TCL(0xF3F4F6)
#define C_NAVBAR2  TCL(0xF3F4F6)
#define C_CMD      TCL(0xFBFBFC)
#define C_CMD2     TCL(0xFBFBFC)
#define C_LINE     TCL(0xE3E5E9)
#define C_WHITE    TCL(0xFFFFFF)
#define C_PANE     TCL(0xF6F7F9)
#define C_TEXT     TCL(0x1E1E1E)
#define C_DIM      TCL(0x5B6B7F)
#define C_NAVTEXT  TCL(0x1E1E1E)
#define C_HOVER    gfx_mix(C_WHITE, C_TEXT, 14)
#define C_HOVER_B  C_HOVER
#define C_SEL      gfx_mix(C_WHITE, C_ACCENT, 70)
#define C_SEL_B    gfx_mix(C_WHITE, C_ACCENT, 120)
#define C_BOX_B    TCL(0xC9CED6)
#define C_ACCENT   TC(0x3A7BD5)
#define C_WARN     gfx_mix(0xD9534F, C_TEXT, 70)
#define C_DET      TCL(0xF6F7F9)

typedef fx_entry_t item_t;            /* (its name, size and dates, read with the folder) */

static int      g_open;
/* the app's window is the old one without its title bar and frame: those
 * are off its edges (explorer_resize) */
static win_geom_t g_win = { .x = -3, .y = -NAVBAR_Y, .w = 760 + 6, .h = 500 + NAVBAR_Y + 3, .min_w = 560, .min_h = 330, .maxed = 1 };
#define g_x g_win.x
#define g_y g_win.y
#define WIN_W g_win.w
#define WIN_H g_win.h
static char     g_path[FS_PATH_LEN] = "/home/banana";   /* (the home, until it is opened: go(HOME)) */
static item_t   g_items[MAX_ITEMS];
static int      g_count;
static int      g_scroll;               /* first visible row (Details) / row of cells (Icons) */
static int      g_sel = -1, g_hover = -1;
/* more than one selected: g_mark (Ctrl / Shift + click, a box dragged
 * over them, Ctrl+A); g_sel is the focused one, always selected */
static uint8_t  g_mark[MAX_ITEMS];
static int      g_anchor = -1;          /* Shift+click selects from here */
/* the mouse: pressed on an item (it may become a drag), or a selection box */
static int      g_press = -1, g_press_x, g_press_y, g_press_collapse;
static int      g_band, g_band_x0, g_band_y0, g_band_x1, g_band_y1;
static int      g_sb_held;              /* the scroll bar's thumb, held there (1: its top) */
static int      g_drop_row = -1, g_drop_place = -1;   /* where a drag would land (drawn) */
static int      g_confirm_delete;
static uint32_t g_last_click_ms;
static int      g_last_click_row = -1;
static char     g_status[240];
static int      g_status_warn;
static uint32_t g_gen;                  /* bumped on every state change */

static int      g_view_icons;           /* 0 Details, 1 Large icons */
static int      g_show_hidden;          /* names starting with a dot */
static int      g_sort = 0, g_sort_desc;  /* 0 name, 1 date modified, 2 type, 3 size */

/* history */
#define HIST 24
static char     g_back[HIST][FS_PATH_LEN], g_fwd[HIST][FS_PATH_LEN];
static int      g_nback, g_nfwd;

/* the address bar being typed in, the search box */
static int      g_addr_edit;
static char     g_addr[FS_PATH_LEN];
static int      g_search_focus;
static char     g_search[48];

/* hover: the navigation pane row, the toolbar control under the pointer */
static int      g_hover_nav = -1, g_hover_tool = -1;

/* picture thumbnail for the details pane */
static uint32_t* g_thumb;
static char     g_thumb_for[FS_PATH_LEN];

/* what this window dragged (the desktop carries it; a drop back here
 * does not go into one of them) */
static char     g_dragged[64][FS_PATH_LEN];
static int      g_ndragged;
/* went to a folder (explorer_launch: a window is wanted) */
static int      g_went;
static int      g_renaming;             /* (defined further down) */

static void select_name(const char* name);
static void extract_zip(const char* path, const char* name, int here);
static void ensure_visible(void);
static int thumb(int* y, int* h);

/* ── helpers ──────────────────────────────────────────────────────── */

static int inside(int mx, int my, int x, int y, int w, int h) {
    return mx >= x && mx < x + w && my >= y && my < y + h;
}

static void frame(int x, int y, int w, int h, uint32_t fill, uint32_t border) {
    if (w >= 16 && h >= 14) { gfx_round_frame(x, y, w, h, 4, fill, border); return; }
    gfx_fill_rect(x, y, w, h, border);
    gfx_fill_rect(x + 1, y + 1, w - 2, h - 2, fill);
}

/* a vertical two-colour gradient (bands of 2 pixels) */
static void gradient(int x, int y, int w, int h, uint32_t top, uint32_t bot) {
    for (int i = 0; i < h; i += 2) {
        uint32_t c = 0;
        for (int s = 0; s < 24; s += 8) {
            int a = (int)((top >> s) & 255), b = (int)((bot >> s) & 255);
            c |= (uint32_t)(a + (b - a) * i / (h > 1 ? h - 1 : 1)) << s;
        }
        gfx_fill_rect(x, y + i, w, i + 2 <= h ? 2 : 1, c);
    }
}

/* text in the width of `max` characters of 8 pixels, ".." when cut */
static void draw_clip(int x, int y, const char* s, int max, uint32_t fg, uint32_t bg) { gfx_draw_text_clip(x, y, s, max * 8, fg, bg); }

static void human_size(uint32_t n, char* out, int cap) {
    if (n < 1024) ksnprintf(out, (size_t)cap, "%u %s", n, tr_n((int)n, "byte", "bytes"));
    else if (n < 1024 * 1024) ksnprintf(out, (size_t)cap, "%u %s", (n + 1023) / 1024, _("KB"));
    else ksnprintf(out, (size_t)cap, "%u.%u %s", n >> 20, ((n >> 10) & 1023) * 10 / 1024, _("MB"));
}

static const char* item_name(const item_t* it) { return it->name; }
static uint32_t item_mtime(const item_t* it) { return it->mtime; }
static uint32_t item_ctime(const item_t* it) { return it->ctime; }
static uint32_t item_size(const item_t* it) { return it->is_dir ? 0 : it->size; }

static void child_path(const char* name, char* out, int cap) {
    if (strcmp(g_path, "/") == 0) ksnprintf(out, (size_t)cap, "/%s", name);
    else ksnprintf(out, (size_t)cap, "%s/%s", g_path, name);
}

static const char* base_name(const char* path) {
    if (strcmp(path, "/") == 0) return _("Local Disk (/)");
    const char* s = strrchr(path, '/');
    return s && s[1] ? s + 1 : path;
}

/* "1 file", "12 files": in the language; four may be in use at once */
static const char* count(int n, const char* one, const char* many) {
    static char b[4][40];
    static int k;
    k = (k + 1) & 3;
    ksnprintf(b[k], sizeof(b[k]), tr_n(n, one, many), n);
    return b[k];
}
#define ITEMS(n)   count(n, "%d item", "%d items")
#define FILES(n)   count(n, "%d file", "%d files")
#define FOLDERS(n) count(n, "%d folder", "%d folders")

static void set_status_c(const char* s, int warn) {
    kstrlcpy(g_status, s, sizeof(g_status));
    g_status_warn = warn;
    g_gen++;
}
static void set_status(const char* s) { set_status_c(s, 0); }

static void drop_thumb(void) {
    kfree(g_thumb);
    g_thumb = NULL;
    g_thumb_for[0] = 0;
}

static int has_ext(const char* name, const char* ext) {
    const char* dot = strrchr(name, '.');
    return dot && strcasecmp(dot, ext) == 0;
}

static int is_image_file(const item_t* it) {
    return !it->is_dir && wallpaper_is_image_name(it->name);
}

/* case-insensitive "contains" */
static int matches(const char* name, const char* q) {
    if (!q[0]) return 1;
    size_t n = strlen(q);
    for (const char* p = name; *p; p++) if (strncasecmp(p, q, n) == 0) return 1;
    return 0;
}

static void type_of(const item_t* it, char* buf, int cap) {
    if (it->is_dir) { kstrlcpy(buf, _("File folder"), (size_t)cap); return; }
    char t[40];
    fileicon_type_name(item_name(it), t, sizeof(t));
    const char* s = _(t);
    size_t n = strlen(t);
    if (s == t && n > 5 && !strcmp(t + n - 5, " File")) {     /* "ABC File" */
        t[n - 5] = 0;
        ksnprintf(buf, (size_t)cap, _("%s File"), t);
    } else kstrlcpy(buf, s, (size_t)cap);
}

static fileicon_t icon_of(const item_t* it) {
    return it->is_dir ? FI_FOLDER : fileicon_for_name(item_name(it));
}

/* ── the folder's contents ───────────────────────────────────────── */

static int before(const item_t* a, const item_t* b) {
    if (a->is_dir != b->is_dir) return a->is_dir;            /* folders first, always */
    int c = 0;
    if (g_sort == 1) {
        uint32_t ma = item_mtime(a), mb = item_mtime(b);
        c = ma < mb ? -1 : ma > mb ? 1 : 0;
    } else if (g_sort == 2) {
        char ta[40], tb[40];
        type_of(a, ta, sizeof(ta));
        type_of(b, tb, sizeof(tb));
        c = strcasecmp(ta, tb);
    } else if (g_sort == 3) {
        uint32_t sa = item_size(a), sb = item_size(b);
        c = sa < sb ? -1 : sa > sb ? 1 : 0;
    }
    if (!c) c = name_order(item_name(a), item_name(b));
    return g_sort_desc ? c > 0 : c < 0;
}

static int content_rows(void);
static int per_row(void);

static int max_scroll(void) {
    int lines = g_view_icons ? (g_count + per_row() - 1) / per_row() : g_count;
    int m = lines - content_rows();
    return m > 0 ? m : 0;
}

static void clamp_scroll(void) {
    if (g_scroll > max_scroll()) g_scroll = max_scroll();
    if (g_scroll < 0) g_scroll = 0;
}

static int order(const void* a, const void* b) { return before((const item_t*)a, (const item_t*)b) ? -1 : before((const item_t*)b, (const item_t*)a) ? 1 : 0; }

#define SCAN_MAX 2048
static void scan(void) {
    static item_t all[SCAN_MAX];
    int n = fx_list(g_path, all, SCAN_MAX);
    if (n < 0) {                        /* folder vanished: go home */
        kstrlcpy(g_path, HOME, sizeof(g_path));
        n = fx_list(g_path, all, SCAN_MAX);
        if (n < 0) { kstrlcpy(g_path, "/", sizeof(g_path)); n = fx_list(g_path, all, SCAN_MAX); }
        if (n < 0) n = 0;
    }
    g_count = 0;
    /* names starting with a dot are hidden (settings, the Recycle Bin's
     * folder), like Windows' hidden files - unless Organize shows them;
     * folders first, then files */
    for (int pass = 1; pass >= 0; pass--)
        for (int i = 0; i < n && g_count < MAX_ITEMS; i++) {
            const item_t* it = &all[i];
            if (it->is_dir != pass) continue;
            if (item_name(it)[0] == '.' && !g_show_hidden) continue;
            if (matches(item_name(it), g_search)) g_items[g_count++] = *it;
        }
    qsort(g_items, (size_t)g_count, sizeof(g_items[0]), order);
    if (g_sel >= g_count) g_sel = -1;
    if (g_hover >= g_count) g_hover = -1;
    memset(g_mark, 0, sizeof(g_mark));
    clamp_scroll();
}

static int is_marked(int i) { return i >= 0 && i < g_count && (g_mark[i] || i == g_sel); }
static int nmarked(void) { int n = 0; for (int i = 0; i < g_count; i++) n += is_marked(i); return n; }
static void mark_only(int i) { memset(g_mark, 0, sizeof(g_mark)); g_sel = i; g_anchor = i; }

/* the selected items' paths (up to max) */
static int marked_paths(char (*out)[FS_PATH_LEN], int max) {
    int n = 0;
    for (int i = 0; i < g_count && n < max; i++)
        if (is_marked(i)) {
            if (!strcmp(g_path, "/")) ksnprintf(out[n], FS_PATH_LEN, "/%s", item_name(&g_items[i]));
            else ksnprintf(out[n], FS_PATH_LEN, "%s/%s", g_path, item_name(&g_items[i]));
            n++;
        }
    return n;
}

/* to path; `record`: the folder left goes into the back history */
static int  g_thispc;                     /* This PC is shown (g_path stays "/"): further down */
static int  g_npc;                        /* its drives */
static void thispc_enter(void);
static void thispc_click(int mx, int my);
static void draw_thispc(void);

static void go_to(const char* path, int record) {
    g_thispc = 0;
    if (record && strcmp(path, g_path) != 0) {
        if (g_nback == HIST) { memmove(g_back[0], g_back[1], sizeof(g_back[0]) * (HIST - 1)); g_nback--; }
        kstrlcpy(g_back[g_nback++], g_path, FS_PATH_LEN);
        g_nfwd = 0;
    }
    kstrlcpy(g_path, path, sizeof(g_path));
    g_sel = -1;
    g_hover = -1;
    g_scroll = 0;
    g_confirm_delete = 0;
    g_status[0] = '\0';
    g_search[0] = 0;
    g_search_focus = 0;
    g_addr_edit = 0;
    drop_thumb();
    scan();
    g_gen++;
    g_went++;
}
static void go(const char* path) { go_to(path, 1); }

static void go_back(void) {
    if (!g_nback) return;
    if (g_nfwd < HIST) kstrlcpy(g_fwd[g_nfwd++], g_path, FS_PATH_LEN);
    char p[FS_PATH_LEN];
    kstrlcpy(p, g_back[--g_nback], sizeof(p));
    go_to(p, 0);
}

static void go_forward(void) {
    if (!g_nfwd) return;
    if (g_nback < HIST) kstrlcpy(g_back[g_nback++], g_path, FS_PATH_LEN);
    char p[FS_PATH_LEN];
    kstrlcpy(p, g_fwd[--g_nfwd], sizeof(p));
    go_to(p, 0);
}

static void go_up(void) {
    if (strcmp(g_path, "/") == 0) { if (!g_thispc) thispc_enter(); return; }
    char p[FS_PATH_LEN];
    kstrlcpy(p, g_path, sizeof(p));
    char* slash = strrchr(p, '/');
    if (slash == p) p[1] = '\0';
    else if (slash) *slash = '\0';
    go(p);
}

/* a library folder in the home folder, made the first time it is opened */
static void go_library(const char* name) {
    char p[FS_PATH_LEN];
    ksnprintf(p, sizeof(p), "%s/%s", HOME, name);
    if (!fx_is_dir(p)) fx_mkdir(p);
    go(p);
}

/* ── public API ───────────────────────────────────────────────────── */

void explorer_open(const char* path) {
    g_open = 1;
    if (path && !strcmp(path, "::thispc")) { if (!g_path[0]) kstrlcpy(g_path, HOME, sizeof(g_path)); thispc_enter(); return; }
    go_to(path && path[0] ? path : HOME, g_path[0] && path && path[0]);
}

void explorer_select(const char* name) {
    scan();
    g_sel = -1;
    select_name(name);
    ensure_visible();
    g_gen++;
}

void explorer_close(void) {
    g_open = 0;
    drop_thumb();
    g_gen++;
}

int explorer_is_open(void) { return g_open; }

int explorer_contains(int mx, int my) {
    return g_open && inside(mx, my, g_x, g_y, WIN_W, WIN_H);
}

uint32_t explorer_signature(void) {
    if (!g_open) return 0;
    /* (files changed by a terminal meanwhile: explorer_refresh, from main.c) */
    return g_gen * 2654435761u ^ (uint32_t)(g_win.w << 20 | g_win.h << 8) ^ i18n_generation() * 97u ^
           (uint32_t)(timer_ms() / 500) * (uint32_t)(g_search_focus || g_addr_edit || g_renaming >= 0);   /* (the caret blinks) */
}

/* ── actions ──────────────────────────────────────────────────────── */

static void select_name(const char* name) {
    for (int i = 0; i < g_count; i++) if (strcmp(item_name(&g_items[i]), name) == 0) g_sel = i;
}

/* ── what the rights refused: asked of an administrator, then done again ──
 * Only the refused steps are kept (a paste that did half its items does
 * not copy the other half twice; a refused copy left nothing behind, a
 * move that copied but could not delete its source only deletes it). */
enum { RT_MKDIR, RT_MKFILE, RT_TRASH, RT_DELETE, RT_RENAME, RT_XFER, RT_DELSRC, RT_INSTALL };
typedef struct { int kind, copy; char a[FS_PATH_LEN], b[FS_PATH_LEN]; } rt_step_t;
#define RT_MAX 16
static rt_step_t g_rt[RT_MAX];
static int g_rt_n, g_rt_asking;
static char g_rt_msg[240];                 /* the command's own words (fileop, an install's) */
/* the asking runs in a thread of its own (the desktop asks; this window
 * keeps drawing): its result, then explorer_poll() finishes */
static volatile int g_rt_finished;
static int g_rt_thread;
static char g_rt_list[64];

static void rt_add(int kind, const char* a, const char* b, int copy) {
    if (g_rt_asking || g_rt_n >= RT_MAX) return;
    rt_step_t* t = &g_rt[g_rt_n++];
    t->kind = kind; t->copy = copy;
    kstrlcpy(t->a, a, sizeof(t->a));
    kstrlcpy(t->b, b ? b : "", sizeof(t->b));
}
/* a refused fileops paste item (fileops_on_fail) */
static void rt_paste_failed(const char* src, const char* dstdir, int copy, int stage, int perm) {
    if (!perm) return;
    if (stage == 1) rt_add(RT_DELSRC, src, NULL, 0);
    else rt_add(RT_XFER, src, dstdir, copy);
}

/* the thread: the steps as `fileop LIST` (the desktop asks an administrator
 * - kernel/elevate.c - then does them with the system's rights), or an app
 * installed (the app API asks the same) */
static int rt_thread(void* arg) {
    (void)arg;
    g_rt_msg[0] = 0;
    if (g_rt_n == 1 && g_rt[0].kind == RT_INSTALL) {
        int rc = __banana->pkg_install(g_rt[0].a, g_rt_msg, sizeof(g_rt_msg));
        if (rc == 0 && !g_rt_msg[0]) kstrlcpy(g_rt_msg, "installed", sizeof(g_rt_msg));
        g_rt[0].copy = rc == 0;                              /* (its result) */
    } else kport_cmd_out(g_rt_msg, sizeof(g_rt_msg), "fileop %s", g_rt_list);
    g_rt_finished = 1;
    return 0;
}

static void rt_done(void) {
    int n = g_rt_n, done = 0, total = 0;
    char msg[240];
    unlink(g_rt_list);
    g_rt_asking = 0;
    g_rt_n = 0;
    drop_thumb();
    scan();
    char* nl = strchr(g_rt_msg, '\n');
    if (n == 1 && g_rt[0].kind == RT_INSTALL) {           /* the package manager's own words */
        if (nl) *nl = 0;
        if (g_rt[0].copy) kstrlcpy(msg, g_rt_msg, sizeof(msg));
        else ksnprintf(msg, sizeof(msg), _("Not installed: %s"), g_rt_msg);
        set_status_c(msg, !g_rt[0].copy);
        return;
    }
    const char* d = strstr(g_rt_msg, "done ");
    if (!d || sscanf(d, "done %d of %d", &done, &total) != 2) {   /* (refused: no "done") */
        set_status_c(_("Not allowed: an administrator's permission is needed"), 1);
        return;
    }
    if (done == total) ksnprintf(msg, sizeof(msg), _("Done as administrator (%s)"), ITEMS(n));
    else ksnprintf(msg, sizeof(msg), _("%d of %d could not be done, even as administrator"), total - done, total);
    set_status_c(msg, done < total);
}

/* main.c, each turn: an administrator's answer came */
void explorer_poll(void) {
    if (!g_rt_finished) return;
    g_rt_finished = 0;
    if (g_rt_thread > 0) __banana->thread_join(g_rt_thread);
    g_rt_thread = 0;
    rt_done();
}

/* after an action: ask for what was refused (1 if it asks) */
static int rt_ask(const char* what) {
    (void)what;                                  /* (fileop's own words: kernel/elevate.c) */
    if (!g_rt_n || g_rt_asking) return 0;
    static const char* const KIND[] = { "mkdir", "mkfile", "trash", "delete", "rename", "", "delsrc" };
    static char lines[RT_MAX][2 * FS_PATH_LEN + 16];
    const char* ptrs[RT_MAX];
    for (int i = 0; i < g_rt_n; i++) {
        const rt_step_t* t = &g_rt[i];
        if (t->kind == RT_INSTALL) ksnprintf(lines[i], sizeof(lines[i]), "install %s", t->a);
        else if (t->kind == RT_XFER) ksnprintf(lines[i], sizeof(lines[i]), "%s %s\t%s", t->copy ? "copy" : "move", t->a, t->b);
        else if (t->kind == RT_RENAME) ksnprintf(lines[i], sizeof(lines[i]), "rename %s\t%s", t->a, t->b);
        else ksnprintf(lines[i], sizeof(lines[i]), "%s %s", KIND[t->kind], t->a);
        ptrs[i] = lines[i];
    }
    if (!(g_rt_n == 1 && g_rt[0].kind == RT_INSTALL) &&
        fx_write_list(g_rt_list, sizeof(g_rt_list), "ops", ptrs, g_rt_n) < 0) {
        g_rt_n = 0;
        set_status_c(_("Permission denied"), 1);
        return 1;
    }
    g_rt_asking = 1;
    g_rt_finished = 0;
    /* (an install was not refused: the system asks an administrator only if
     * the user is not one - no error to show before its answer) */
    if (g_rt_n == 1 && g_rt[0].kind == RT_INSTALL) set_status(_("Installing..."));
    else set_status_c(_("Permission denied - asking an administrator..."), 1);
    g_rt_thread = __banana->thread_create(rt_thread, NULL);
    if (g_rt_thread <= 0) rt_thread(NULL);              /* (no thread: here, the window waits) */
    return 1;
}

static void new_folder(void) {
    char name[FS_NAME_LEN], path[FS_PATH_LEN];
    g_search[0] = 0;
    for (int n = 1; n < 100; n++) {
        if (n == 1) kstrlcpy(name, _("New folder"), sizeof(name));
        else ksnprintf(name, sizeof(name), "%s (%d)", _("New folder"), n);
        child_path(name, path, sizeof(path));
        if (fx_exists(path)) continue;
        if (fx_mkdir(path) < 0) {
            if (fx_perm_error()) { rt_add(RT_MKDIR, path, NULL, 0); rt_ask("create a folder here"); return; }
            set_status_c(_("Could not create the folder"), 1);
            return;
        }
        scan();
        select_name(name);
        extern void explorer_start_rename(void);
        explorer_start_rename();            /* type its name right away, like Windows */
        return;
    }
}

static void delete_for_good(void);

/* Delete: to the Recycle Bin (Shift+Delete, the Recycle Bin itself and USB
 * sticks: for good, after asking) */
static void delete_selected(void) {
    if (g_sel < 0 && !nmarked()) return;
    int forever = (keyboard_mods() & 1) || in_trash(g_path) || !strcmp(g_path, TRASH_FILES) || fileops_on_usb(g_path);
    if (forever) { delete_for_good(); return; }
    static char paths[64][FS_PATH_LEN];
    int n = marked_paths(paths, 64), done = 0;
    char msg[240];
    for (int i = 0; i < n; i++) {
        if (trash_put(paths[i]) == 0) done++;
        else if (fx_perm_error() || fileops_failed_perm()) rt_add(RT_TRASH, paths[i], NULL, 0);
    }
    drop_thumb();
    g_sel = -1;
    scan();
    if (done < n && rt_ask("delete files that belong to the system")) return;
    if (done == 1 && n == 1) ksnprintf(msg, sizeof(msg), _("\"%s\" is in the Recycle Bin"), fileops_base(paths[0]));
    else ksnprintf(msg, sizeof(msg), _("Moved to the Recycle Bin: %s%s"), ITEMS(done), done < n ? _(" (some could not be)") : "");
    set_status_c(msg, done < n);
}

static void delete_for_good(void) {
    if (nmarked() > 1) {
        static char paths[64][FS_PATH_LEN];
        int n = marked_paths(paths, 64);
        char msg[240];
        if (!g_confirm_delete) {
            g_confirm_delete = 1;
            ksnprintf(msg, sizeof(msg), _("Delete these %d items for good? Press Delete again (Esc: no)"), n);
            set_status_c(msg, 1);
            return;
        }
        g_confirm_delete = 0;
        for (int i = 0; i < n; i++)
            if (fileops_delete(paths[i]) != 0 && fx_perm_error()) rt_add(RT_DELETE, paths[i], NULL, 0);
        drop_thumb();
        g_sel = -1;
        scan();
        if (rt_ask("delete files that belong to the system")) return;
        ksnprintf(msg, sizeof(msg), _("Deleted %d items"), n);
        set_status(msg);
        return;
    }
    char name[FS_NAME_LEN], path[FS_PATH_LEN], msg[240];
    kstrlcpy(name, item_name(&g_items[g_sel]), sizeof(name));
    child_path(name, path, sizeof(path));
    if (!g_confirm_delete) {
        g_confirm_delete = 1;
        ksnprintf(msg, sizeof(msg), g_items[g_sel].is_dir ? _("Delete \"%s\" and all it contains for good? Press Delete again (Esc: no)")
                                                       : _("Delete \"%s\" for good? Press Delete again (Esc: no)"), name);
        set_status_c(msg, 1);
        return;
    }
    g_confirm_delete = 0;
    if (fileops_delete(path) != 0 && fx_perm_error()) rt_add(RT_DELETE, path, NULL, 0);
    drop_thumb();
    g_sel = -1;
    scan();
    if (rt_ask("delete a file that belongs to the system")) return;
    ksnprintf(msg, sizeof(msg), _("Deleted \"%s\""), name);
    set_status(msg);
}

/* a system command run for path: what it printed (its first line), "" if
 * nothing - the commands here print only when something went wrong */
static const char* cmd_said(const char* cmd, const char* path, const char* after) {
    static char out[160];
    char q[FS_PATH_LEN + 4];
    ksnprintf(q, sizeof(q), strchr(path, '"') ? "'%s'" : "\"%s\"", path);
    out[0] = 0;
    kport_cmd_out(out, sizeof(out), "%s %s%s%s", cmd, q, after ? " " : "", after ? after : "");
    out[strcspn(out, "\r\n")] = 0;
    return out;
}

/* /apps and /usr are the system's: the app API installs it, after an
 * administrator's yes (asked by the desktop - in the thread of rt_ask) */
static void install_package(const char* path) {
    set_status(_("Installing..."));
    rt_add(RT_INSTALL, path, NULL, 0);
    if (!rt_ask("install an app")) set_status_c(_("Not installed: busy"), 1);
}

static void play_sound(const char* path) {
    char msg[240];
    const char* e = cmd_said("play", path, NULL);
    if (!e[0]) { ksnprintf(msg, sizeof(msg), _("Playing %s"), strrchr(path, '/') + 1); set_status(msg); }
    else { ksnprintf(msg, sizeof(msg), _("Cannot play it: %s"), e); set_status_c(msg, 1); }
}

/* videos open in the Media Player, songs in Music (or the Media Player) */
static int ext_in(const char* name, const char* const* list) {
    const char* dot = strrchr(name, '.');
    if (!dot) return 0;
    for (int i = 0; list[i]; i++) if (strcasecmp(dot + 1, list[i]) == 0) return 1;
    return 0;
}
static const char* const VIDEO_EXT[] = { "mp4", "m4v", "mkv", "webm", "avi", "mov", "mpg", "mpeg", "ts", "m2ts", "ogv", "flv", "wmv", "asf", "3gp", NULL };
static const char* const AUDIO_EXT[] = { "mp3", "m4a", "aac", "flac", "ogg", "oga", "opus", "wma", "ac3", "wav", NULL };
static int is_video(const char* name) { return ext_in(name, VIDEO_EXT); }
static int is_audio(const char* name) { return ext_in(name, AUDIO_EXT); }

static const char* media_app(const char* name) {
    if (is_audio(name) && fx_app_installed("music")) return "music";
    if ((is_video(name) || is_audio(name)) && fx_app_installed("mediaplayer")) return "mediaplayer";
    return NULL;
}

static int open_media(const char* path, const char* name) {
    const char* app = media_app(name);
    if (!app) return 0;
    char err[96], msg[240];
    if (fx_app_run(app, path, err, sizeof(err)) < 0) { ksnprintf(msg, sizeof(msg), _("Cannot play it: %s"), err); set_status_c(msg, 1); }
    else { ksnprintf(msg, sizeof(msg), _("Playing %s"), name); set_status(msg); }
    return 1;
}

static void set_wallpaper(const char* path, const char* name) {
    char msg[240];
    set_status(_("Setting the wallpaper..."));
    const char* e = cmd_said("wallpaper", path, "fill");
    if (!e[0] || strstr(e, "allpaper:") == e + 1) { ksnprintf(msg, sizeof(msg), _("Wallpaper: %s"), name); set_status(msg); }
    else { ksnprintf(msg, sizeof(msg), _("Not a usable picture: %s"), e); set_status_c(msg, 1); }
}

/* pictures open in Photos (else the Browser shows them) */
static void open_picture(const char* path, const char* name) {
    if (fx_app_installed("photos")) {
        char err[96], msg[240];
        if (fx_app_run("photos", path, err, sizeof(err)) >= 0) { ksnprintf(msg, sizeof(msg), _("Opened %s"), name); set_status(msg); return; }
    }
    fx_cmd_path("browser", path, NULL);
}

/* Banana Code (the built-in editor app): a folder or a file. Programs open
 * in it: F5 runs them there (apps/code/run.sh) */
static const char* const PROGRAM_EXT[] = { "c", "cc", "cpp", "cxx", "cs", "go", "java", "lua", "pl", "py", "rs", "sh", NULL };
static int is_program(const char* name) { return ext_in(name, PROGRAM_EXT); }
static int has_code(void) { return fx_app_installed("code"); }
static void open_in_code(const char* path) {
    char err[96], msg[240];
    if (fx_app_run("code", path, err, sizeof(err)) < 0) { ksnprintf(msg, sizeof(msg), "Banana Code: %s", err); set_status_c(msg, 1); }
}

/* tables open in Sheets, documents in Writer (else as text) */
static const char* const TABLE_EXT[] = { "csv", "tsv", "xlsm", "xlsx", NULL };
static const char* const LETTER_EXT[] = { "docm", "docx", NULL };
static const char* office_app(const char* name) {
    const char* app = ext_in(name, TABLE_EXT) ? "sheets" : ext_in(name, LETTER_EXT) ? "writer" : NULL;
    return app && fx_app_installed(app) ? app : NULL;
}
static void open_office(const char* app, const char* path) {
    char err[96], msg[240];
    if (fx_app_run(app, path, err, sizeof(err)) < 0) { ksnprintf(msg, sizeof(msg), "%s: %s", app, err); set_status_c(msg, 1); }
}

static int is_font_name(const char* name) { return has_ext(name, ".ttf") || has_ext(name, ".TTF"); }

static void install_font(const char* path) {
    const char* m = cmd_said("deskctl font", path, NULL);
    set_status_c(m[0] ? m : "Font installed", strstr(m, "not") || strstr(m, "cannot") || strstr(m, "usage") || strstr(m, "only"));
}

static void open_item(int i) {
    if (i < 0 || i >= g_count) return;
    const item_t* it = &g_items[i];
    char path[FS_PATH_LEN];
    child_path(item_name(it), path, sizeof(path));
    if (it->is_dir) { go(path); return; }
    if (shortcut_is(item_name(it))) {                /* a shortcut: what it points to (the desktop opens it) */
        if (cmd_said("deskctl open", path, NULL)[0])
            set_status_c(_("This shortcut points to something that is not there any more"), 1);
        return;
    }
    if (has_ext(item_name(it), ".bpk")) { install_package(path); return; }
    if (zip_is_zip_name(item_name(it))) { extract_zip(path, item_name(it), 0); return; }
    if (open_media(path, item_name(it))) return;
    if (has_ext(item_name(it), ".wav")) { play_sound(path); return; }
    if (is_video(item_name(it))) { set_status_c(_("Install the Media Player app to play videos"), 1); return; }
    if (has_ext(item_name(it), ".html") || has_ext(item_name(it), ".htm") || has_ext(item_name(it), ".svg")) {
        fx_cmd_path("browser", path, NULL);
        return;
    }
    if (is_image_file(it)) { open_picture(path, item_name(it)); return; }
    if (is_font_name(item_name(it))) { install_font(path); return; }
    if (is_program(item_name(it)) && has_code()) { open_in_code(path); return; }
    if (office_app(item_name(it))) { open_office(office_app(item_name(it)), path); return; }
    fx_cmd_path("notepad", path, NULL);          /* text: the desktop's Notepad */
}

/* what the printing window makes pages of: PDFs, pictures, texts */
static const char* const PAPER_EXT[] = { "pdf", "txt", "text", "md", "log", "csv", "ini", "conf", NULL };
static int printable(const item_t* it) { return !it->is_dir && (is_image_file(it) || ext_in(item_name(it), PAPER_EXT) || is_program(item_name(it))) && print_there(); }
static void print_path(const char* path) {
    char err[96], msg[240];
    if (print_start(NULL, path, 0, err, sizeof(err))) { ksnprintf(msg, sizeof(msg), "%s: %s", _("Could not print"), err); set_status_c(msg, 1); }
}

static void terminal_at(const char* path) {
    fx_cmd_path("deskctl terminal", path, NULL);
}

/* ── copy / cut / paste, rename ───────────────────────────────────── */

static char g_clip[FS_PATH_LEN];      /* a file or folder copied (or cut) in Files */
static int  g_clip_cut;
static int  g_renaming = -1;          /* item being renamed */
static char g_rename[FS_NAME_LEN];

static void clip_selected(int cut) {
    static char paths[CLIP_MAX][FS_PATH_LEN];
    int n = marked_paths(paths, CLIP_MAX);
    if (!n) return;
    const char* ptrs[CLIP_MAX];
    for (int i = 0; i < n; i++) ptrs[i] = paths[i];
    fileops_clip_set(ptrs, n, cut);
    g_clip[0] = 0;
    char msg[240];
    if (n == 1) ksnprintf(msg, sizeof(msg), cut ? _("Cut \"%s\" - paste it in another folder (Ctrl+V)") : _("Copied \"%s\" - paste it in another folder (Ctrl+V)"), fileops_base(paths[0]));
    else ksnprintf(msg, sizeof(msg), cut ? _("Cut %d items - paste them in another folder (Ctrl+V)") : _("Copied %d items - paste them in another folder (Ctrl+V)"), n);
    set_status(msg);
}

static void paste_here(void) {
    if (fileops_clip_count()) {
        char msg[240];
        set_status(_("Copying..."));
        fileops_on_fail(rt_paste_failed);
        fileops_paste(g_path, msg, sizeof(msg));
        fileops_on_fail(NULL);
        scan();
        set_status(msg);
        rt_ask("put files in a folder that belongs to the system");
        return;
    }
    if (!g_clip[0]) return;
    const char* base = strrchr(g_clip, '/');
    base = base ? base + 1 : g_clip;
    char dst[FS_PATH_LEN], msg[240];
    child_path(base, dst, sizeof(dst));
    for (int n = 2; (fx_exists(dst)) && n < 100; n++) {
        char nm[FS_NAME_LEN];
        ksnprintf(nm, sizeof(nm), "%s (%d)", base, n);
        child_path(nm, dst, sizeof(dst));
    }
    char err[64];
    set_status(g_clip_cut ? _("Moving...") : _("Copying..."));
    int ok = fileops_transfer(g_clip, g_path, !g_clip_cut, dst, sizeof(dst), err, sizeof(err)) == 0;
    if (ok) ksnprintf(msg, sizeof(msg), g_clip_cut ? _("Moved \"%s\"") : _("Pasted \"%s\""), base);
    else {
        ksnprintf(msg, sizeof(msg), g_clip_cut ? _("Could not move \"%s\": %s") : _("Could not copy \"%s\": %s"), base, _(err));
        if (fileops_failed_perm()) rt_paste_failed(g_clip, g_path, !g_clip_cut, fileops_failed_stage(), 1);
    }
    if (ok && g_clip_cut) g_clip[0] = 0;
    scan();
    if (ok) select_name(fileops_base(dst));
    set_status_c(msg, !ok);
    rt_ask("put files in a folder that belongs to the system");
}

static void new_text_file(void) {
    char name[FS_NAME_LEN], path[FS_PATH_LEN];
    g_search[0] = 0;
    for (int n = 1; n < 100; n++) {
        if (n == 1) ksnprintf(name, sizeof(name), "%s.txt", _("New Text Document"));
        else ksnprintf(name, sizeof(name), "%s (%d).txt", _("New Text Document"), n);
        child_path(name, path, sizeof(path));
        if (fx_exists(path)) continue;
        if (fx_write_empty(path) < 0) {
            if (fx_perm_error()) { rt_add(RT_MKFILE, path, NULL, 0); rt_ask("create a file here"); return; }
            set_status_c(_("Could not create the file"), 1);
            return;
        }
        scan();
        select_name(name);
        extern void explorer_start_rename(void);
        explorer_start_rename();
        return;
    }
}

void explorer_start_rename(void) {
    if (g_sel < 0) return;
    g_renaming = g_sel;
    kstrlcpy(g_rename, item_name(&g_items[g_sel]), sizeof(g_rename));
    set_status(_("Type the new name - Enter: rename, Esc: cancel"));
}

static void finish_rename(void) {
    int i = g_renaming;
    g_renaming = -1;
    if (i < 0 || i >= g_count || !g_rename[0] || strchr(g_rename, '/')) { set_status(_("Not renamed")); return; }
    char from[FS_PATH_LEN], to[FS_PATH_LEN], msg[240];
    child_path(item_name(&g_items[i]), from, sizeof(from));
    child_path(g_rename, to, sizeof(to));
    if (strcmp(from, to) == 0) { set_status(""); return; }
    if (fx_exists(to)) { set_status_c(_("That name is taken"), 1); return; }
    int bad = fx_rename(from, to) < 0;
    if (bad && fx_perm_error()) { rt_add(RT_RENAME, from, to, 0); rt_ask("rename a file that belongs to the system"); return; }
    if (bad) kstrlcpy(msg, fx_io_error() ? _("Could not rename it (volume error)") : _("Could not rename it"), sizeof(msg));
    else ksnprintf(msg, sizeof(msg), _("Renamed to \"%s\""), g_rename);
    scan();
    select_name(g_rename);
    set_status_c(msg, bad);
}

/* the drive mounted as mnt (/proc/volumes): 1, or 0 */
static int vol_of(int mnt, fx_vol_t* out) {
    static fx_vol_t v[FS_MAX_MOUNTS + 1];
    int n = fx_volumes(v, FS_MAX_MOUNTS + 1);         /* (read now: the sizes) */
    for (int i = 0; i < n; i++) if (v[i].mnt == mnt) { *out = v[i]; return 1; }
    return 0;
}

static void eject_here(void) {
    int mnt = fx_path_mount(g_path);
    fx_vol_t v;
    if (!mnt || !vol_of(mnt, &v)) return;
    char msg[240];
    go(HOME);
    const char* e = cmd_said("umount", v.point, NULL);
    if (e[0] && fx_path_mount(v.point) == mnt) { ksnprintf(msg, sizeof(msg), _("Not ejected: %s"), e); set_status_c(msg, 1); return; }
    ksnprintf(msg, sizeof(msg), _("%s ejected - the drive can be removed"), v.point);
    set_status(msg);
}

/* a drive's size: "62 MB", "1.5 GB", "931 GB" */
static void drive_size(uint64_t b, char* out, int cap) {
    static const char* const U[] = { "B", "KB", "MB", "GB", "TB" };
    int u = 0;
    uint64_t frac = 0;
    while (b >= 1024 && u < 4) { frac = (b % 1024) * 10 / 1024; b /= 1024; u++; }
    if (u && b < 10) ksnprintf(out, (size_t)cap, "%u.%u %s", (uint32_t)b, (uint32_t)frac, _(U[u]));
    else ksnprintf(out, (size_t)cap, "%u %s", (uint32_t)b, _(U[u]));
}

static void properties(void) {
    char msg[240], size[24], type[64];
    if (g_sel < 0) {
        int nd = 0, nf = 0;
        uint32_t bytes = 0;
        for (int i = 0; i < g_count; i++) { if (g_items[i].is_dir) nd++; else { nf++; bytes += item_size(&g_items[i]); } }
        human_size(bytes, size, sizeof(size));
        int mnt = fx_path_mount(g_path);
        fx_vol_t v;
        if (mnt && vol_of(mnt, &v) && !strcmp(v.point, g_path) && v.total_kb) {
            /* a drive: what it holds, its filesystem, size and free space */
            char tot[24], fr[24];
            drive_size((uint64_t)v.total_kb << 10, tot, sizeof(tot));
            drive_size((uint64_t)v.free_kb << 10, fr, sizeof(fr));
            ksnprintf(msg, sizeof(msg), _("%s: %s, %s free of %s"), v.label, v.fs, fr, tot);
        } else {
            ksnprintf(msg, sizeof(msg), "%s: %s, %s, %s", g_path, FOLDERS(nd), FILES(nf), size);
        }
    } else {
        const item_t* it = &g_items[g_sel];
        type_of(it, type, sizeof(type));
        char path[FS_PATH_LEN];
        child_path(item_name(it), path, sizeof(path));
        if (it->is_dir) {
            int n = fx_count(path);
            if (n < 0) n = 0;
            ksnprintf(msg, sizeof(msg), "%s: %s, %s", item_name(it), type, ITEMS(n));
        } else {
            int mnt = fx_path_mount(path);
            fx_vol_t v;
            int on = mnt && vol_of(mnt, &v);
            human_size(it->size, size, sizeof(size));
            char b[32] = "", at[FS_PATH_LEN + 16] = "";
            if (it->size >= 1024) ksnprintf(b, sizeof(b), " (%u %s)", it->size, _("bytes"));
            if (on) ksnprintf(at, sizeof(at), _(", on %s"), v.point);
            ksnprintf(msg, sizeof(msg), "%s: %s, %s%s%s", it->name, type, size, b, at);
        }
    }
    set_status(msg);
}

/* ── ZIP archives (the zip and unzip commands, as this user) ─────── */

/* a name in this folder that is not taken: "name", "name (2)"... + ext */
static void free_name(const char* stem, const char* ext, char* path, int cap) {
    char nm[FS_NAME_LEN];
    for (int n = 1; n < 1000; n++) {
        if (n == 1) ksnprintf(nm, sizeof(nm), "%s%s", stem, ext);
        else ksnprintf(nm, sizeof(nm), "%s (%d)%s", stem, n, ext);
        child_path(nm, path, cap);
        if (!fx_exists(path)) return;
    }
}

/* "photos.zip" -> "photos", "notes.txt" -> "notes" (a folder keeps its whole name) */
static void stem_of(const char* name, int is_dir, char* out, int cap) {
    kstrlcpy(out, name, (size_t)cap);
    char* dot = is_dir ? NULL : strrchr(out, '.');
    if (dot && dot != out) *dot = 0;
}

/* here: into this folder; else into a new folder named after the archive, opened after */
/* a path for a command line, in quotes */
static void quote(const char* p, char* out, int cap) { ksnprintf(out, (size_t)cap, strchr(p, '"') ? "'%s'" : "\"%s\"", p); }

/* the line of out that starts with key ("unzip: "), NULL */
static const char* line_of(const char* out, const char* key) {
    for (const char* l = out; l && *l; ) {
        if (!strncmp(l, key, strlen(key))) return l;
        l = strchr(l, '\n');
        if (l) l++;
    }
    return NULL;
}

#ifdef __x86_64__
/* what Info-ZIP's unzip says, line by line */
typedef struct { int files, dirs, bad; char why[100]; } unzip_t;
static void unzip_said(void* ctx, const char* s) {
    unzip_t* u = (unzip_t*)ctx;
    const char* w = s;
    while (*w == ' ') w++;
    if (!strncmp(w, "inflating: ", 11) || !strncmp(w, "extracting: ", 12) || !strncmp(w, "linking: ", 9)) u->files++;
    else if (!strncmp(w, "creating: ", 10)) u->dirs++;
    else if (!strncmp(w, "skipping: ", 10)) u->bad++;
    if (strstr(s, "End-of-central-directory") || strstr(s, "zipfile directory")) kstrlcpy(u->why, _("not a ZIP file"), sizeof(u->why));
    else if (strstr(s, "unable to get password") || strstr(s, "incorrect password")) kstrlcpy(u->why, _("it has a password"), sizeof(u->why));
    else if (!u->why[0] && (strstr(s, "error:") || strstr(s, "cannot create") || strstr(s, "write error"))) kstrlcpy(u->why, w, sizeof(u->why));
}
static void unzip_name(void* ctx, const char* s) { if (*s && s[strlen(s) - 1] != '/') ++*(int*)ctx; }

static void extract_zip(const char* path, const char* name, int here) {
    char dest[FS_PATH_LEN], stem[FS_NAME_LEN], msg[240];
    if (here) kstrlcpy(dest, g_path, sizeof(dest));
    else { stem_of(name, 0, stem, sizeof(stem)); free_name(stem, "", dest, sizeof(dest)); }
    set_status(_("Extracting..."));
    int held = 0;
    char* const list[] = { "unzip", "-Z", "-1", (char*)path, NULL };
    kport_run(list, NULL, unzip_name, &held);
    /* -n: what is there stays; -P: a protected archive is not asked about
     * (a password that starts with - is none to unzip: an error, for every archive) */
    unzip_t u = { 0 };
    char* const argv[] = { "unzip", "-n", "-P", "none", (char*)path, "-d", dest, NULL };
    int st = kport_run(argv, NULL, unzip_said, &u);
    if (st < 0 || (st > 1 && !u.files && !u.dirs)) {
        if (!here && fx_is_dir(dest) && fx_count(dest) == 0) fileops_delete(dest);
        scan();
        ksnprintf(msg, sizeof(msg), _("Could not extract \"%s\": %s"), name, u.why[0] ? u.why : st < 0 ? _("unzip did not start") : _("unzip failed"));
        set_status_c(msg, 1);
        return;
    }
    if (here) scan();
    else go(dest);
    int n = u.files, left = held > n ? held - n : 0;
    if (left)
        ksnprintf(msg, sizeof(msg), _("Extracted: %s. Not extracted: %s (%s)"), FILES(n), FILES(left), u.why[0] ? u.why : _("already there"));
    else
        ksnprintf(msg, sizeof(msg), _("Extracted from \"%s\": %s, %s"), name, FILES(n), FOLDERS(u.dirs));
    set_status_c(msg, st > 1);
}
#else
static void extract_zip(const char* path, const char* name, int here) {
    char dest[FS_PATH_LEN], stem[FS_NAME_LEN], msg[240], qz[FS_PATH_LEN + 4], qd[FS_PATH_LEN + 4];
    static char out[4096];
    if (here) kstrlcpy(dest, g_path, sizeof(dest));
    else { stem_of(name, 0, stem, sizeof(stem)); free_name(stem, "", dest, sizeof(dest)); }
    set_status(_("Extracting..."));
    quote(path, qz, sizeof(qz));
    quote(dest, qd, sizeof(qd));
    out[0] = 0;
    kport_cmd_out(out, sizeof(out), "unzip -q %s -d %s", qz, qd);
    int files = 0, dirs = 0, skipped = 0, failed = 0;
    const char* sum = line_of(out, "unzip: ");
    if (!sum || sscanf(sum, "unzip: %d file%*[^,], %d folder", &files, &dirs) != 2) {
        if (!here && fx_is_dir(dest) && fx_count(dest) == 0) fileops_delete(dest);
        scan();
        char e[100] = "";
        if (sum) { kstrlcpy(e, sum + 7, sizeof(e)); e[strcspn(e, "\n")] = 0; }
        ksnprintf(msg, sizeof(msg), _("Could not extract \"%s\": %s"), name, e[0] ? e : _("not a ZIP file"));
        set_status_c(msg, 1);
        return;
    }
    const char* sk = strstr(sum, " - ");
    if (sk) sscanf(sk, " - %d skipped%*[^,], %d failed", &skipped, &failed);
    if (here) scan();
    else go(dest);
    int n = files;
    if (failed || skipped)
        ksnprintf(msg, sizeof(msg), _("Extracted: %s. Not extracted: %s (%s)"), FILES(n), FILES(skipped + failed), failed ? _("unzip failed") : _("already there"));
    else
        ksnprintf(msg, sizeof(msg), _("Extracted from \"%s\": %s, %s"), name, FILES(n), FOLDERS(dirs));
    set_status_c(msg, failed != 0);
}
#endif

/* the selected items into a new archive here, named after the one right-clicked */
#ifdef __x86_64__
static void zip_said(void* ctx, const char* s) {
    if (strstr(s, "zip error:")) kstrlcpy((char*)ctx, strstr(s, "zip error:") + 11, 100);
}
static void zip_totals(void* ctx, const char* s) {
    unsigned long long* v = (unsigned long long*)ctx;
    sscanf(s, "%llu file%*[^,], %llu bytes uncompressed, %llu", &v[0], &v[1], &v[2]);
}

static void compress_selected(void) {
    static char names[64][FS_PATH_LEN];
    char* argv[70];
    int n = marked_paths(names, 64);
    if (!n || g_sel < 0) return;
    char stem[FS_NAME_LEN], zp[FS_PATH_LEN], msg[240], why[100] = "";
    stem_of(item_name(&g_items[g_sel]), g_items[g_sel].is_dir, stem, sizeof(stem));
    free_name(stem, ".zip", zp, sizeof(zp));
    int k = 0;
    argv[k++] = "zip"; argv[k++] = "-r"; argv[k++] = "-q"; argv[k++] = zp;
    for (int i = 0; i < n; i++) {                              /* "./name": from this folder, whatever it starts with */
        char* s = strrchr(names[i], '/');
        if (s == names[i]) { memmove(s + 1, s, strlen(s) + 1); s++; }
        s[-1] = '.';
        argv[k++] = s - 1;
    }
    argv[k] = NULL;
    set_status(_("Compressing..."));
    int st = kport_run(argv, g_path, zip_said, why);
    scan();
    unsigned long long tot[3] = { 0 };
    char* const list[] = { "unzip", "-Z", "-t", zp, NULL };
    if (st == 0 || st == 18) kport_run(list, NULL, zip_totals, tot);      /* (18: a file could not be read, the others are in) */
    if (!tot[0]) {
        ksnprintf(msg, sizeof(msg), _("Could not make the ZIP file: %s"), why[0] ? why : _("the zip command failed"));
        set_status_c(msg, 1);
        return;
    }
    const char* zn = strrchr(zp, '/') + 1;
    select_name(zn);
    char a[24], b[24];
    human_size(tot[1], a, sizeof(a));
    human_size(tot[2], b, sizeof(b));
    ksnprintf(msg, sizeof(msg), _("Made \"%s\": %s, %s -> %s%s"), zn, ITEMS((int)tot[0]), a, b, st ? _(" - some could not be read") : "");
    set_status_c(msg, st != 0);
}
#else
static void compress_selected(void) {
    static char paths[64][FS_PATH_LEN];
    int n = marked_paths(paths, 64);
    if (!n || g_sel < 0) return;
    char stem[FS_NAME_LEN], zp[FS_PATH_LEN], msg[240];
    stem_of(item_name(&g_items[g_sel]), g_items[g_sel].is_dir, stem, sizeof(stem));
    free_name(stem, ".zip", zp, sizeof(zp));
    /* zip ARCHIVE FILE...: up to 30 at once, on a line the shell takes (1 KiB) */
    static char line[1024];
    int o = ksnprintf(line, sizeof(line), "zip -q ");
    char q[FS_PATH_LEN + 4];
    quote(zp, q, sizeof(q));
    o += ksnprintf(line + o, sizeof(line) - (size_t)o, "%s", q);
    for (int i = 0; i < n; i++) {
        quote(paths[i], q, sizeof(q));
        if (i >= 30 || o + 1 + (int)strlen(q) >= (int)sizeof(line) - 1) {
            set_status_c(_("Too many items for one ZIP file - select fewer"), 1);
            return;
        }
        o += ksnprintf(line + o, sizeof(line) - (size_t)o, " %s", q);
    }
    set_status(_("Compressing..."));
    static char out[1024];
    out[0] = 0;
    kport_cmd_out(out, sizeof(out), "%s", line);
    scan();
    unsigned files = 0, dirs = 0, bytes = 0, zbytes = 0;
    const char* sum = line_of(out, "zip: ");
    const char* dash = sum ? strstr(sum, " - ") : NULL;
    if (!dash || sscanf(dash, " - %u file%*[^,], %u folder%*[^,], %u -> %u", &files, &dirs, &bytes, &zbytes) != 4) {
        char e[100] = "";
        if (sum) { kstrlcpy(e, sum + 5, sizeof(e)); e[strcspn(e, "\n")] = 0; }
        ksnprintf(msg, sizeof(msg), _("Could not make the ZIP file: %s"), e[0] ? e : _("the zip command failed"));
        set_status_c(msg, 1);
        return;
    }
    const char* zn = strrchr(zp, '/') + 1;
    select_name(zn);
    char a[24], b[24];
    human_size(bytes, a, sizeof(a));
    human_size(zbytes, b, sizeof(b));
    ksnprintf(msg, sizeof(msg), _("Made \"%s\": %s, %s -> %s%s"), zn, FILES((int)files), a, b, "");
    set_status(msg);
}
#endif

/* ── menus ────────────────────────────────────────────────────────── */

enum { M_OPEN = 1, M_EDIT, M_INSTALL, M_PLAY, M_WALLPAPER, M_COPY, M_CUT, M_PASTE, M_RENAME, M_DELETE,
       M_NEWFOLDER, M_NEWFILE, M_TERMINAL, M_REFRESH, M_USB, M_EJECT, M_PROPS, M_CLOSE, M_VIEW_DETAILS, M_VIEW_ICONS,
       M_SELECT_NONE, M_BROWSER, M_FONT, M_CODE, M_RESTORE, M_EMPTY_TRASH, M_DELETE_FOREVER, M_SELECT_ALL, M_HIDDEN,
       M_EXTRACT, M_EXTRACT_HERE, M_ZIP, M_SHORTCUT, M_PRINT };

static void menu_cb(int id, void* arg) {
    (void)arg;
    char path[FS_PATH_LEN];
    if (g_sel >= 0 && g_sel < g_count) child_path(item_name(&g_items[g_sel]), path, sizeof(path));
    else path[0] = 0;
    g_gen++;
    if (id != M_DELETE && id != M_EMPTY_TRASH && id != M_DELETE_FOREVER) g_confirm_delete = 0;
    switch (id) {
    case M_OPEN: if (g_sel >= 0) open_item(g_sel); break;
    case M_EDIT: if (path[0]) fx_cmd_path("notepad", path, NULL); break;
    case M_BROWSER: if (path[0]) fx_cmd_path("browser", path, NULL); break;
    case M_INSTALL: if (path[0]) install_package(path); break;
    case M_PLAY: if (path[0] && g_sel >= 0 && !open_media(path, item_name(&g_items[g_sel]))) play_sound(path); break;
    case M_WALLPAPER: if (path[0]) set_wallpaper(path, item_name(&g_items[g_sel])); break;
    case M_FONT: if (path[0]) install_font(path); break;
    case M_CODE: if (path[0]) open_in_code(path); break;
    case M_PRINT: if (path[0]) print_path(path); break;
    case M_EXTRACT: if (path[0]) extract_zip(path, item_name(&g_items[g_sel]), 0); break;
    case M_EXTRACT_HERE: if (path[0]) extract_zip(path, item_name(&g_items[g_sel]), 1); break;
    case M_ZIP: compress_selected(); break;
    case M_COPY: clip_selected(0); break;
    case M_CUT: clip_selected(1); break;
    case M_PASTE: paste_here(); break;
    case M_RENAME: explorer_start_rename(); break;
    case M_DELETE: g_confirm_delete = 1; delete_selected(); break;
    case M_NEWFOLDER: new_folder(); break;
    case M_NEWFILE: new_text_file(); break;
    case M_TERMINAL: terminal_at(g_sel >= 0 && g_items[g_sel].is_dir ? path : g_path); break;
    case M_REFRESH: scan(); set_status(_("Refreshed")); break;
    case M_USB: go("/mnt/usb"); break;
    case M_EJECT: eject_here(); break;
    case M_PROPS: properties(); break;
    case M_SHORTCUT:                              /* a shortcut to it on the desktop */
        if (g_sel >= 0 && g_sel < g_count) {
            char qn[FS_NAME_LEN + 4], qp[FS_PATH_LEN + 4], out[96] = "";
            quote(item_name(&g_items[g_sel]), qn, sizeof(qn));
            quote(path, qp, sizeof(qp));
            kport_cmd_out(out, sizeof(out), "deskctl shortcut %s %s", qn, qp);
            if (!out[0]) set_status(_("A shortcut is on the desktop"));
            else set_status_c(_("No shortcut made"), 1);
        }
        break;
    case M_CLOSE: explorer_close(); break;
    case M_VIEW_DETAILS: g_view_icons = 0; g_scroll = 0; break;
    case M_VIEW_ICONS: g_view_icons = 1; g_scroll = 0; break;
    case M_SELECT_NONE: g_sel = -1; memset(g_mark, 0, sizeof(g_mark)); break;
    case M_HIDDEN: g_show_hidden = !g_show_hidden; scan(); set_status(g_show_hidden ? _("Hidden items are shown") : _("Hidden items are hidden")); break;
    case M_SELECT_ALL: for (int i = 0; i < g_count; i++) g_mark[i] = 1; if (g_sel < 0 && g_count) g_sel = 0; break;
    case M_DELETE_FOREVER: g_confirm_delete = 1; delete_for_good(); break;
    case M_RESTORE: {
        static char paths[64][FS_PATH_LEN];
        int n = marked_paths(paths, 64), done = 0;
        for (int i = 0; i < n; i++) if (trash_restore(paths[i]) == 0) done++;
        g_sel = -1;
        scan();
        char msg[240];
        ksnprintf(msg, sizeof(msg), _("Restored where it was: %s"), ITEMS(done));
        set_status(msg);
        break;
    }
    case M_EMPTY_TRASH: {
        if (!g_confirm_delete) { g_confirm_delete = 2; set_status_c(_("Empty the Recycle Bin for good? Choose it again to confirm"), 1); break; }
        g_confirm_delete = 0;
        int n = trash_empty();
        g_sel = -1;
        scan();
        char msg[240];
        ksnprintf(msg, sizeof(msg), _("Emptied the Recycle Bin (%s)"), ITEMS(n));
        set_status(msg);
        break;
    }
    }
}

static void item_menu(int mx, int my, int row) {
    ctx_item_t items[CTX_MAX_ITEMS];
    int n = 0;
    g_renaming = -1;
    int trash_view = !strcmp(g_path, TRASH_FILES);
    if (trash_view) {
        if (row >= 0) {
            if (!is_marked(row)) mark_only(row); else g_sel = row;
            items[n++] = (ctx_item_t){ _("Restore"), M_RESTORE, 0 };
            items[n++] = (ctx_item_t){ CTX_SEP, 0, 0 };
            items[n++] = (ctx_item_t){ _("Delete for good"), M_DELETE_FOREVER, 0 };
            items[n++] = (ctx_item_t){ _("Properties"), M_PROPS, 0 };
        } else {
            items[n++] = (ctx_item_t){ _("Empty Recycle Bin"), M_EMPTY_TRASH, g_count == 0 };
            items[n++] = (ctx_item_t){ "Select all\tCtrl+A", M_SELECT_ALL, g_count == 0 };
            items[n++] = (ctx_item_t){ "Refresh\tF5", M_REFRESH, 0 };
        }
        g_gen++;
        ctxmenu_open(mx, my, items, n, menu_cb, NULL);
        return;
    }
    if (row >= 0 && nmarked() > 1 && is_marked(row)) {     /* several: what applies to them all */
        g_sel = row;
        char t[40];
        ksnprintf(t, sizeof(t), _("%d items selected"), nmarked());
        items[n++] = (ctx_item_t){ t, 0, 1 };
        items[n++] = (ctx_item_t){ CTX_SEP, 0, 0 };
        items[n++] = (ctx_item_t){ "Cut\tCtrl+X", M_CUT, 0 };
        items[n++] = (ctx_item_t){ "Copy\tCtrl+C", M_COPY, 0 };
        items[n++] = (ctx_item_t){ _("Compress to ZIP file"), M_ZIP, 0 };
        items[n++] = (ctx_item_t){ CTX_SEP, 0, 0 };
        items[n++] = (ctx_item_t){ "Delete\tDel", M_DELETE, 0 };
        g_gen++;
        ctxmenu_open(mx, my, items, n, menu_cb, NULL);
        return;
    }
    if (row >= 0) {
        mark_only(row);
        g_confirm_delete = 0;
        const item_t* it = &g_items[row];
        const char* name = item_name(it);
        items[n++] = (ctx_item_t){ _("Open"), M_OPEN, 0 };
        if (!it->is_dir) {
            if (has_ext(name, ".bpk")) items[n++] = (ctx_item_t){ _("Install app"), M_INSTALL, 0 };
            if (zip_is_zip_name(name)) {
                items[n++] = (ctx_item_t){ _("Extract to a folder"), M_EXTRACT, 0 };
                items[n++] = (ctx_item_t){ _("Extract here"), M_EXTRACT_HERE, 0 };
            }
            if (has_ext(name, ".wav") || media_app(name)) items[n++] = (ctx_item_t){ _("Play"), M_PLAY, 0 };
            if (is_image_file(it)) items[n++] = (ctx_item_t){ _("Set as desktop background"), M_WALLPAPER, 0 };
            if (is_font_name(name)) items[n++] = (ctx_item_t){ _("Install font"), M_FONT, 0 };
            if (has_ext(name, ".html") || has_ext(name, ".htm") || has_ext(name, ".svg") || is_image_file(it))
                items[n++] = (ctx_item_t){ _("Open in Browser"), M_BROWSER, 0 };
            if (printable(it)) items[n++] = (ctx_item_t){ _("Print..."), M_PRINT, 0 };
            items[n++] = (ctx_item_t){ _("Edit in Notepad"), M_EDIT, 0 };
            if (has_code()) items[n++] = (ctx_item_t){ _("Open in Banana Code"), M_CODE, 0 };
        } else {
            items[n++] = (ctx_item_t){ _("Open in a terminal"), M_TERMINAL, 0 };
            if (has_code()) items[n++] = (ctx_item_t){ _("Open in Banana Code"), M_CODE, 0 };
        }
        items[n++] = (ctx_item_t){ CTX_SEP, 0, 0 };
        items[n++] = (ctx_item_t){ "Cut\tCtrl+X", M_CUT, 0 };
        items[n++] = (ctx_item_t){ "Copy\tCtrl+C", M_COPY, 0 };
        if (!(!it->is_dir && zip_is_zip_name(name))) items[n++] = (ctx_item_t){ _("Compress to ZIP file"), M_ZIP, 0 };
        items[n++] = (ctx_item_t){ CTX_SEP, 0, 0 };
        items[n++] = (ctx_item_t){ "Delete\tDel", M_DELETE, 0 };
        items[n++] = (ctx_item_t){ "Rename\tF2", M_RENAME, 0 };
        items[n++] = (ctx_item_t){ _("Create shortcut on desktop"), M_SHORTCUT, 0 };
        items[n++] = (ctx_item_t){ CTX_SEP, 0, 0 };
        items[n++] = (ctx_item_t){ _("Properties"), M_PROPS, 0 };
    } else {
        g_sel = -1;
        items[n++] = (ctx_item_t){ _(g_view_icons ? "View: Details" : "View: Large icons"), g_view_icons ? M_VIEW_DETAILS : M_VIEW_ICONS, 0 };
        items[n++] = (ctx_item_t){ "Refresh\tF5", M_REFRESH, 0 };
        items[n++] = (ctx_item_t){ CTX_SEP, 0, 0 };
        items[n++] = (ctx_item_t){ "Paste\tCtrl+V", M_PASTE, g_clip[0] == 0 && fileops_clip_count() == 0 };
        items[n++] = (ctx_item_t){ "Select all\tCtrl+A", M_SELECT_ALL, g_count == 0 };
        items[n++] = (ctx_item_t){ CTX_SEP, 0, 0 };
        items[n++] = (ctx_item_t){ _("New folder"), M_NEWFOLDER, 0 };
        items[n++] = (ctx_item_t){ _("New text document"), M_NEWFILE, 0 };
        items[n++] = (ctx_item_t){ _("Open a terminal here"), M_TERMINAL, 0 };
        items[n++] = (ctx_item_t){ CTX_SEP, 0, 0 };
        if (fx_path_mount(g_path)) items[n++] = (ctx_item_t){ _("Eject this drive"), M_EJECT, 0 };
        items[n++] = (ctx_item_t){ _("Properties"), M_PROPS, 0 };
    }
    g_gen++;
    ctxmenu_open(mx, my, items, n, menu_cb, NULL);
}

static void organize_menu(int mx, int my) {
    ctx_item_t items[CTX_MAX_ITEMS];
    int n = 0, none = g_sel < 0;
    items[n++] = (ctx_item_t){ "Cut\tCtrl+X", M_CUT, none };
    items[n++] = (ctx_item_t){ "Copy\tCtrl+C", M_COPY, none };
    items[n++] = (ctx_item_t){ "Paste\tCtrl+V", M_PASTE, g_clip[0] == 0 };
    items[n++] = (ctx_item_t){ CTX_SEP, 0, 0 };
    items[n++] = (ctx_item_t){ "Select all\tCtrl+A", M_SELECT_ALL, g_count == 0 };
    items[n++] = (ctx_item_t){ _("Select none"), M_SELECT_NONE, none };
    items[n++] = (ctx_item_t){ CTX_SEP, 0, 0 };
    items[n++] = (ctx_item_t){ "Delete\tDel", M_DELETE, none };
    items[n++] = (ctx_item_t){ "Rename\tF2", M_RENAME, none };
    items[n++] = (ctx_item_t){ _("New text document"), M_NEWFILE, 0 };
    items[n++] = (ctx_item_t){ CTX_SEP, 0, 0 };
    items[n++] = (ctx_item_t){ _("Properties"), M_PROPS, 0 };
    items[n++] = (ctx_item_t){ "Refresh\tF5", M_REFRESH, 0 };
    items[n++] = (ctx_item_t){ CTX_SEP, 0, 0 };
    items[n++] = (ctx_item_t){ "Hidden items", M_HIDDEN, g_show_hidden ? CTX_CHECK : 0 };
    items[n++] = (ctx_item_t){ CTX_SEP, 0, 0 };
    items[n++] = (ctx_item_t){ _("Close"), M_CLOSE, 0 };
    ctxmenu_open(mx, my, items, n, menu_cb, NULL);
}

/* ── geometry ─────────────────────────────────────────────────────── */

static int body_h(void) { return WIN_H - BODY_Y - DET_H - 3; }
static int content_x(void) { return PANE_W + 4; }          /* relative to the window */
static int content_w(void) { return WIN_W - content_x() - 3; }
static int list_top(void) { return BODY_Y + (g_view_icons ? 4 : HDR_H); }
static int content_rows(void) {
    int h = body_h() - (g_view_icons ? 4 : HDR_H);
    int r = h / (g_view_icons ? CELL_H : ROW_H);
    return r < 1 ? 1 : r;
}
static int per_row(void) {
    int n = (content_w() - SB_W - 8) / CELL_W;
    return n < 1 ? 1 : n;
}

/* Details columns: name, date modified, type, size (x offsets from the
 * content's left); the date goes first when the window is narrow (-1) */
static void columns(int* date_x, int* type_x, int* size_x) {
    int w = content_w() - SB_W;
    int dw = gfx_text_width("28/08/2028 08:58"), hw = gfx_text_width(_("Date modified")) + 18;
    *size_x = w - 86;
    *type_x = *size_x - 150;
    if (*type_x < 160) *type_x = 160;
    *date_x = *type_x - (dw > hw ? dw : hw) - 18;
    if (*date_x < 170) *date_x = -1;
}

/* the item under (mx, my): index, -1 empty space in the list, -2 outside it */
static int item_at(int mx, int my) {
    int lx = mx - g_x, ly = my - g_y;
    int cx = content_x(), cw = content_w() - SB_W;
    if (lx < cx || lx >= cx + cw || ly < list_top() || ly >= BODY_Y + body_h()) return -2;
    if (!g_view_icons) {
        int row = (ly - list_top()) / ROW_H + g_scroll;
        return row < g_count ? row : -1;
    }
    int col = (lx - cx - 6) / CELL_W, r = (ly - list_top()) / CELL_H + g_scroll;
    if (col < 0 || col >= per_row()) return -1;
    int i = r * per_row() + col;
    return i < g_count ? i : -1;
}

/* the navigation pane's places: the fixed ones, and under Computer every
 * mounted drive - each partition of each disk, stick and card - with its
 * label, rebuilt whenever something is mounted or unmounted */
typedef struct { const char* label; fileicon_t icon; const char* path; int head; } place_t;
static const place_t BASE_PLACES[] = {
    { "Favorites", FI_FAVORITES, NULL, 1 },
    { "Downloads", FI_DOWNLOADS, "~/Downloads", 0 },
    { "~", FI_HOME, "~", 0 },
    { "Libraries", FI_LIBRARY, NULL, 1 },
    { "Documents", FI_DOCUMENTS, "~/Documents", 0 },
    { "Music", FI_MUSIC, "~/Music", 0 },
    { "Pictures", FI_PICTURES, "~/Pictures", 0 },
    { "Videos", FI_VIDEOS, "~/Videos", 0 },
    { "This PC", FI_COMPUTER, "/", 1 },
    { "Local Disk (/)", FI_DISK, "/", 0 },
    { "Recycle Bin", FI_TRASH, "~/.Trash/files", 1 },
};
#define NBASE (int)(sizeof(BASE_PLACES) / sizeof(BASE_PLACES[0]))
#define NAV_ROW 22

static place_t g_places[NBASE + FS_MAX_MOUNTS];
static char    g_drive_label[FS_MAX_MOUNTS][48];
static char    g_drive_path[FS_MAX_MOUNTS][FS_PATH_LEN];
static int     g_nplaces;
#define PLACES  g_places
#define NPLACES g_nplaces

/* the drives (/proc/volumes: [0] the system's; each label "DATA (sata2)" -
 * the kernel's fs/filesinfo.c), read when the files or mounts change */
static fx_vol_t g_vols[FS_MAX_MOUNTS + 1];
static int      g_nvols;
static void vols_reload(void) { g_nvols = fx_volumes(g_vols, FS_MAX_MOUNTS + 1); }

static char g_place_path[NBASE][FS_PATH_LEN];   /* (the home's places: the logged-in user's) */
static char g_home_label[40];

static void build_places(void) {
    int n = 0, nd = 0;
    for (int i = 0; i < NBASE; i++) {
        g_places[n++] = BASE_PLACES[i];
        g_places[n - 1].label = _(BASE_PLACES[i].label);
        if (BASE_PLACES[i].path && BASE_PLACES[i].path[0] == '~') {
            ksnprintf(g_place_path[i], FS_PATH_LEN, "%s%s", fs_home_path(), BASE_PLACES[i].path + 1);
            g_places[n - 1].path = g_place_path[i];
        }
        if (!strcmp(BASE_PLACES[i].label, "~")) {       /* the home: its user's name */
            const char* h = strrchr(fs_home_path(), '/');
            kstrlcpy(g_home_label, h && h[1] ? h + 1 : "home", sizeof(g_home_label));
            g_places[n - 1].label = g_home_label;
        }
        if (BASE_PLACES[i].icon != FI_DISK) continue;
        /* the drives, after Local Disk */
        for (int m = 0; m < g_nvols && nd < FS_MAX_MOUNTS; m++) {
            if (!g_vols[m].mnt) continue;
            kstrlcpy(g_drive_label[nd], g_vols[m].label, sizeof(g_drive_label[nd]));
            kstrlcpy(g_drive_path[nd], g_vols[m].point, sizeof(g_drive_path[nd]));
            g_places[n++] = (place_t){ g_drive_label[nd], g_vols[m].usb ? FI_USB : FI_DISK, g_drive_path[nd], 0 };
            nd++;
        }
    }
    g_nplaces = n;
}

static int place_visible(int i) {
    return i >= 0 && i < g_nplaces;
}

/* the pane scrolls (the wheel over it) when the drives do not fit */
static int g_nav_scroll;

static int places_height(void) {
    int y = 6;
    for (int k = 0; k < g_nplaces; k++) y += NAV_ROW + (k + 1 < g_nplaces && PLACES[k + 1].head ? 8 : 0);
    return y + 6;
}

static void clamp_nav_scroll(void) {
    int max = places_height() - body_h();
    if (g_nav_scroll > max) g_nav_scroll = max;
    if (g_nav_scroll < 0) g_nav_scroll = 0;
}

/* the y (relative to the window) of place i, -1 if hidden or scrolled away */
static int place_y(int i) {
    int y = BODY_Y + 6 - g_nav_scroll;
    for (int k = 0; k < i; k++) {
        if (!place_visible(k)) continue;
        y += NAV_ROW + (k + 1 < g_nplaces && PLACES[k + 1].head ? 8 : 0);
    }
    return place_visible(i) && y >= BODY_Y ? y : -1;
}

static int place_at(int mx, int my) {
    build_places();
    int lx = mx - g_x, ly = my - g_y;
    if (lx < 2 || lx >= PANE_W || ly < BODY_Y || ly >= BODY_Y + body_h()) return -1;
    for (int i = 0; i < NPLACES; i++) {
        int y = place_y(i);
        if (y >= 0 && ly >= y && ly < y + NAV_ROW && PLACES[i].path) return i;
    }
    return -1;
}

static void open_place(int i) {
    const place_t* p = &PLACES[i];
    if (!p->path) return;
    if (p->icon == FI_COMPUTER) { thispc_enter(); return; }   /* Computer: This PC, the drives */
    if (!strcmp(p->path, TRASH_FILES)) { fx_mkdir_p(TRASH_FILES); fx_mkdir_p(TRASH_INFO); go(TRASH_FILES); return; }
    if (strncmp(p->path, HOME, strlen(HOME)) == 0 && p->path[strlen(HOME)] == '/') go_library(p->path + strlen(HOME) + 1);
    else go(p->path);
}

/* the toolbar's controls (relative x, y, w, h) */
enum { T_BACK = 0, T_FWD, T_UP, T_ADDR, T_SEARCH, T_ORGANIZE, T_NEWFOLDER, T_TERMINAL, T_DETAILS, T_ICONS, T_COUNT,
       T_CRUMB = 32 /* (under the pointer: a part of the path) */ };
static void tool_rect(int t, int* x, int* y, int* w, int* h) {
    int sw = WIN_W < 640 ? 150 : 190;
    *y = NAVBAR_Y + 4;
    *h = 22;
    switch (t) {
    case T_BACK:      *x = 8;  *w = 24; break;
    case T_FWD:       *x = 34; *w = 24; break;
    case T_UP:        *x = 60; *w = 24; break;
    case T_ADDR:      *x = 90; *w = WIN_W - 90 - sw - 14; break;
    case T_SEARCH:    *x = WIN_W - sw - 8; *w = sw; break;
    default: {                                            /* the commands: as wide as their words */
        int o = gfx_text_width(_("Organize")) + 32, n = gfx_text_width(_("New folder")) + 20, d = gfx_text_width(_("Details")) + 20, i = gfx_text_width(_("Icons")) + 20;
        *y = CMD_Y + 2;
        *w = t == T_ORGANIZE ? o : t == T_NEWFOLDER ? n : t == T_TERMINAL ? gfx_text_width(_("Open in terminal")) + 20 : t == T_DETAILS ? d : i;
        *x = t == T_ORGANIZE ? 6 : t == T_NEWFOLDER ? 10 + o : t == T_TERMINAL ? 14 + o + n : t == T_DETAILS ? WIN_W - 12 - i - d : WIN_W - 8 - i;
    }
    }
}
static int tool_shown(int t) {                            /* (the terminal's goes first when the window is narrow) */
    int x, y, w, h, dx;
    if (t != T_TERMINAL) return 1;
    tool_rect(T_DETAILS, &dx, &y, &w, &h);
    tool_rect(T_TERMINAL, &x, &y, &w, &h);
    return x + w < dx - 8;
}
static int tool_at(int mx, int my) {
    for (int t = 0; t < T_COUNT; t++) {
        int x, y, w, h;
        tool_rect(t, &x, &y, &w, &h);
        if (tool_shown(t) && inside(mx, my, g_x + x, g_y + y, w, h)) return t;
    }
    return -1;
}

/* breadcrumb parts of the address bar: their path prefixes and x ranges */
#define CRUMBS 12
static struct { int x0, x1; char path[FS_PATH_LEN]; char label[40]; } g_crumb[CRUMBS];
static int g_ncrumb;

static void build_crumbs(int x_start, int x_end) {
    g_ncrumb = 0;
    /* "Computer", then each folder */
    char acc[FS_PATH_LEN] = "";
    const char* p = g_path;
    kstrlcpy(g_crumb[0].path, "/", FS_PATH_LEN);
    kstrlcpy(g_crumb[0].label, _("This PC"), sizeof(g_crumb[0].label));
    g_ncrumb = 1;
    if (!strcmp(g_path, TRASH_FILES)) {
        kstrlcpy(g_crumb[1].path, TRASH_FILES, FS_PATH_LEN);
        kstrlcpy(g_crumb[1].label, _("Recycle Bin"), sizeof(g_crumb[0].label));
        g_ncrumb = 2;
        p = "";
    }
    while (*p && g_ncrumb < CRUMBS) {
        while (*p == '/') p++;
        if (!*p) break;
        const char* e = strchr(p, '/');
        int n = e ? (int)(e - p) : (int)strlen(p);
        char part[FS_NAME_LEN];
        if (n >= (int)sizeof(part)) n = (int)sizeof(part) - 1;
        memcpy(part, p, (size_t)n);
        part[n] = 0;
        size_t l = strlen(acc);
        ksnprintf(acc + l, sizeof(acc) - l, "/%s", part);
        kstrlcpy(g_crumb[g_ncrumb].path, acc, FS_PATH_LEN);
        kstrlcpy(g_crumb[g_ncrumb].label, part, sizeof(g_crumb[0].label));
        g_ncrumb++;
        p += n;
    }
    /* widths (from the right: the start is dropped when it does not fit) */
    int first = 0;
    for (;;) {
        int w = 0;
        for (int i = first; i < g_ncrumb; i++) w += gfx_text_width(g_crumb[i].label) + 22;
        if (x_start + w <= x_end || first == g_ncrumb - 1) break;
        first++;
    }
    int x = x_start;
    for (int i = 0; i < g_ncrumb; i++) {
        if (i < first) { g_crumb[i].x0 = g_crumb[i].x1 = -1; continue; }
        g_crumb[i].x0 = x;
        x += gfx_text_width(g_crumb[i].label) + 8;
        g_crumb[i].x1 = x;
        x += 14;
    }
}

/* ── keys ─────────────────────────────────────────────────────────── */

static void ensure_visible(void) {
    if (g_sel < 0) return;
    int line = g_view_icons ? g_sel / per_row() : g_sel;
    if (line < g_scroll) g_scroll = line;
    if (line >= g_scroll + content_rows()) g_scroll = line - content_rows() + 1;
    clamp_scroll();
}

static void move_sel(int d) {
    if (!g_count) return;
    memset(g_mark, 0, sizeof(g_mark));
    if (g_sel < 0) g_sel = 0;
    else g_sel += d;
    if (g_sel < 0) g_sel = 0;
    if (g_sel >= g_count) g_sel = g_count - 1;
    g_confirm_delete = 0;
    g_status[0] = 0;
    ensure_visible();
}

static void text_edit(char* buf, int cap, char c) {
    size_t n = strlen(buf);
    if (c == '\b') { if (n) u8_backspace(buf, (int)n); }
    else if ((unsigned char)c >= 32 && (int)n < cap - 1) { buf[n] = c; buf[n + 1] = 0; }
}

void explorer_key(char c) {
    static int esc;
    g_gen++;
    if (g_renaming >= 0) {
        if (c == '\n') finish_rename();
        else if (c == 27) { g_renaming = -1; set_status(_("Not renamed")); }
        else if (c != '/') text_edit(g_rename, FS_NAME_LEN, c);
        return;
    }
    if (g_addr_edit) {
        if (c == '\n') {
            g_addr_edit = 0;
            char p[FS_PATH_LEN];
            if (g_addr[0] == '~') ksnprintf(p, sizeof(p), "%s%s", HOME, g_addr + 1);
            else kstrlcpy(p, g_addr, sizeof(p));
            size_t n = strlen(p);
            while (n > 1 && p[n - 1] == '/') p[--n] = 0;
            if (fx_is_dir(p) || strcmp(p, "/") == 0) go(p);
            else {
                char msg[240];
                ksnprintf(msg, sizeof(msg), _("Cannot find \"%s\" - check the spelling"), g_addr);
                set_status_c(msg, 1);
            }
        } else if (c == 27) g_addr_edit = 0;
        else text_edit(g_addr, sizeof(g_addr), c);
        return;
    }
    if (g_search_focus) {
        if (c == 27) { g_search[0] = 0; g_search_focus = 0; scan(); }
        else if (c == '\n') { g_search_focus = 0; if (g_count == 1) open_item(0); }
        else if (c == '\t') g_search_focus = 0;
        else { text_edit(g_search, sizeof(g_search), c); g_sel = -1; g_scroll = 0; scan(); if (g_count) g_sel = 0; }
        return;
    }
    if (esc == 1) {
        esc = c == '[' ? 2 : 0;
        if (esc) return;
        g_confirm_delete = 0;               /* a lone Esc */
        g_status[0] = 0;
        if (nmarked() > 1) mark_only(g_sel);
    } else if (esc == 2) {
        esc = 0;
        int step = g_view_icons ? per_row() : 1;
        if (c == 'A') move_sel(-step);
        else if (c == 'B') move_sel(step);
        else if (c == 'C' && g_view_icons) move_sel(1);
        else if (c == 'D' && g_view_icons) move_sel(-1);
        else if (c == 'H') { g_sel = g_count ? 0 : -1; ensure_visible(); }
        else if (c == 'F') { g_sel = g_count - 1; ensure_visible(); }
        else if (c == 'P' && (g_sel >= 0 || nmarked())) delete_selected();          /* Delete */
        return;
    }
    switch (c) {
    case 27: esc = 1; return;
    case '\n': if (g_sel >= 0) open_item(g_sel); return;
    case '\b': if (g_nback) go_back(); else go_up(); return;
    case 1: for (int i = 0; i < g_count; i++) g_mark[i] = 1; if (g_sel < 0 && g_count) g_sel = 0; return;   /* Ctrl+A */
    case 3: clip_selected(0); return;            /* Ctrl+C */
    case 24: clip_selected(1); return;           /* Ctrl+X */
    case 22: paste_here(); return;               /* Ctrl+V */
    case 18: explorer_start_rename(); return;    /* Ctrl+R: rename */
    case 14: new_folder(); return;               /* Ctrl+N */
    case 23: explorer_close(); return;           /* Ctrl+W */
    case 6: g_search_focus = 1; return;          /* Ctrl+F */
    case 12: g_addr_edit = 1; kstrlcpy(g_addr, g_path, sizeof(g_addr)); return;   /* Ctrl+L */
    }
    /* a letter: the next item whose name starts with it (like Windows) */
    if ((unsigned char)c > 32 && (unsigned char)c < 127) {
        for (int k = 1; k <= g_count; k++) {
            int i = (g_sel + k + g_count) % g_count;
            char a = item_name(&g_items[i])[0], b = c;
            if (a >= 'A' && a <= 'Z') a = (char)(a + 32);
            if (b >= 'A' && b <= 'Z') b = (char)(b + 32);
            if (a == b) { g_sel = i; ensure_visible(); break; }
        }
    }
}

void explorer_fkey(int k) {
    if (k == KEYF_F1 + 1) explorer_start_rename();                       /* F2 */
    else if (k == KEYF_F1 + 2) g_search_focus = 1;                      /* F3 */
    else if (k == KEYF_F1 + 3) { g_addr_edit = 1; kstrlcpy(g_addr, g_path, sizeof(g_addr)); }   /* F4 */
    else if (k == KEYF_F1 + 4) { scan(); set_status(_("Refreshed")); }     /* F5 */
    g_gen++;
}

void explorer_wheel(int mx, int my, int dz) {
    if (mx - g_x < PANE_W && my - g_y >= BODY_Y) {          /* over the navigation pane: it scrolls */
        build_places();
        g_nav_scroll += dz * NAV_ROW;
        clamp_nav_scroll();
        g_gen++;
        return;
    }
    g_scroll += dz * (g_view_icons ? 1 : 3);
    clamp_scroll();
    g_gen++;
}

/* ── mouse ────────────────────────────────────────────────────────── */

/* the Menu key / Shift+F10: the selected item's menu, at the item */
void explorer_menu_key(void) {
    if (!g_open) return;
    int x = g_x + content_x() + 60, y = g_y + list_top() + 8;
    if (g_sel >= 0 && !g_view_icons) {
        int r = g_sel - g_scroll;
        if (r >= 0) y = g_y + list_top() + r * ROW_H + ROW_H / 2;
    }
    item_menu(x, y, g_sel);
}

void explorer_rclick(int mx, int my) {
    if (!explorer_contains(mx, my)) return;
    int row = item_at(mx, my);
    if (row == -2) {
        int pl = place_at(mx, my);
        if (pl >= 0) { open_place(pl); row = -1; }
        else if (my - g_y < BODY_Y) return;
        else row = g_sel;
    }
    item_menu(mx, my, row);
}

void explorer_click(int mx, int my) {
    if (!explorer_contains(mx, my)) return;
    int lx = mx - g_x, ly = my - g_y;
    g_gen++;
    g_ndragged = 0;                     /* (a new press: what was dragged is let go) */
    if (g_renaming >= 0) finish_rename();

    int t = tool_at(mx, my);
    if (t >= 0) {
        if (t != T_SEARCH) g_search_focus = 0;
        if (t != T_ADDR) g_addr_edit = 0;
        g_confirm_delete = 0;
        int x, y, w, h;
        tool_rect(t, &x, &y, &w, &h);
        switch (t) {
        case T_BACK: go_back(); break;
        case T_FWD: go_forward(); break;
        case T_ADDR:
            if (!g_addr_edit) {
                for (int i = 0; i < g_ncrumb; i++)
                    if (g_crumb[i].x0 >= 0 && lx >= g_crumb[i].x0 && lx < g_crumb[i].x1) { if (i == 0) thispc_enter(); else go(g_crumb[i].path); return; }
                g_addr_edit = 1;                  /* beside the parts: type a path */
                kstrlcpy(g_addr, g_path, sizeof(g_addr));
            }
            break;
        case T_SEARCH: g_search_focus = 1; break;
        case T_ORGANIZE: organize_menu(g_x + x, g_y + y + h); break;
        case T_NEWFOLDER: new_folder(); break;
        case T_TERMINAL: terminal_at(g_path); break;
        case T_UP: go_up(); break;
        case T_DETAILS: g_view_icons = 0; g_scroll = 0; ensure_visible(); break;
        case T_ICONS: g_view_icons = 1; g_scroll = 0; ensure_visible(); break;
        }
        return;
    }
    g_search_focus = 0;
    g_addr_edit = 0;

    /* navigation pane */
    int pl = place_at(mx, my);
    if (pl >= 0) { g_confirm_delete = 0; open_place(pl); return; }

    /* This PC: its drives */
    if (g_thispc) { if (lx >= content_x()) thispc_click(mx, my); return; }

    /* column headers: sort */
    int cx = content_x();
    if (!g_view_icons && ly >= BODY_Y && ly < BODY_Y + HDR_H && lx >= cx && lx < cx + content_w() - SB_W) {
        int date_x, type_x, size_x;
        columns(&date_x, &type_x, &size_x);
        int rx = lx - cx;
        int col = (date_x >= 0 && rx >= date_x && rx < type_x) ? 1 : rx < type_x ? 0 : rx < size_x ? 2 : 3;
        if (g_sort == col) g_sort_desc = !g_sort_desc;
        else { g_sort = col; g_sort_desc = 0; }
        char keep[FS_NAME_LEN] = "";
        if (g_sel >= 0) kstrlcpy(keep, item_name(&g_items[g_sel]), sizeof(keep));
        scan();
        for (int i = 0; i < g_count; i++) if (keep[0] && !strcmp(item_name(&g_items[i]), keep)) g_sel = i;
        return;
    }

    /* the scroll bar: its thumb is dragged, beside it a page */
    int ty, th;
    if (lx >= cx + content_w() - SB_W && ly >= list_top() && ly < BODY_Y + body_h()) {
        if (!thumb(&ty, &th)) return;
        if (ly >= ty && ly < ty + th) { g_sb_held = ly - ty + 1; return; }
        g_scroll += ly < ty ? 1 - content_rows() : content_rows() - 1;
        clamp_scroll();
        return;
    }

    /* the items */
    int row = item_at(mx, my);
    int mods = keyboard_mods();
    if (row == -1) {
        /* the empty part: a selection box starts (Ctrl: added to the selection) */
        if (!(mods & 2)) { g_sel = -1; memset(g_mark, 0, sizeof(g_mark)); }
        g_confirm_delete = 0;
        g_status[0] = 0;
        g_band = 1;
        g_band_x0 = g_band_x1 = mx;
        g_band_y0 = g_band_y1 = my;
        return;
    }
    if (row >= 0) {
        uint32_t now = timer_ms();
        int dbl = row == g_last_click_row && now - g_last_click_ms < 500 && !(mods & 3);
        g_last_click_row = row;
        g_last_click_ms = now;
        g_confirm_delete = 0;
        g_status[0] = '\0';
        if (mods & 2) {                                  /* Ctrl: one more, or one less */
            if (is_marked(row) && nmarked() > 1) { g_mark[row] = 0; if (g_sel == row) { g_sel = -1; for (int i = 0; i < g_count; i++) if (g_mark[i]) { g_sel = i; break; } } }
            else { if (g_sel >= 0) g_mark[g_sel] = 1; g_mark[row] = 1; g_sel = row; }
            g_anchor = row;
        } else if (mods & 1) {                           /* Shift: from the anchor to here */
            int a = g_anchor >= 0 ? g_anchor : (g_sel >= 0 ? g_sel : row);
            memset(g_mark, 0, sizeof(g_mark));
            for (int i = a < row ? a : row; i <= (a < row ? row : a); i++) g_mark[i] = 1;
            g_sel = row;
        } else {
            /* a click on one of several selected: they stay (to be dragged)
             * unless the mouse comes up without moving */
            g_press_collapse = is_marked(row) && nmarked() > 1;
            if (!g_press_collapse) mark_only(row);
            g_press = row;
            g_press_x = mx;
            g_press_y = my;
        }
        if (dbl) { g_last_click_row = -1; g_press = -1; open_item(row); }
    }
}

/* the scroll bar's thumb (y in the window, height); 0 if all is shown */
static int thumb(int* y, int* h) {
    int lines = g_view_icons ? (g_count + per_row() - 1) / per_row() : g_count, track = BODY_Y + body_h() - list_top() - 8, m = max_scroll();
    if (!m || g_thispc) return 0;
    *h = track * content_rows() / lines;
    if (*h < 24) *h = 24;
    *y = list_top() + 4 + (track - *h) * g_scroll / m;
    return 1;
}

/* the item's rectangle on the screen; 0 if it is not shown */
static int item_rect(int i, int* x, int* y, int* w, int* h) {
    if (g_view_icons) {
        int pr = per_row(), r = i / pr - g_scroll, c = i % pr;
        if (r < 0 || r >= content_rows()) return 0;
        *x = g_x + content_x() + 6 + c * CELL_W + 2; *y = g_y + list_top() + r * CELL_H; *w = CELL_W - 4; *h = CELL_H - 4;
    } else {
        int r = i - g_scroll;
        if (r < 0 || r >= content_rows()) return 0;
        *x = g_x + content_x() + 2; *y = g_y + list_top() + r * ROW_H; *w = content_w() - SB_W - 4; *h = ROW_H;
    }
    return 1;
}

void explorer_mouse(int mx, int my, int left) {
    if (!g_open) return;
    if (g_sb_held) {
        int ty, th;
        if (!left || !thumb(&ty, &th)) { g_sb_held = 0; g_gen++; return; }
        int room = BODY_Y + body_h() - list_top() - 8 - th, was = g_scroll;
        if (room > 0) g_scroll = ((my - g_y - g_sb_held + 1 - list_top() - 4) * max_scroll() + room / 2) / room;
        clamp_scroll();
        if (g_scroll != was) g_gen++;
        return;
    }
    if (g_band) {
        if (!left) { g_band = 0; g_gen++; return; }
        g_band_x1 = mx; g_band_y1 = my;
        int x0 = g_band_x0 < mx ? g_band_x0 : mx, x1 = g_band_x0 < mx ? mx : g_band_x0;
        int y0 = g_band_y0 < my ? g_band_y0 : my, y1 = g_band_y0 < my ? my : g_band_y0;
        int first = -1;
        for (int i = 0; i < g_count; i++) {
            int x, y, w, h;
            if (!item_rect(i, &x, &y, &w, &h)) { continue; }
            /* (Details: the name's part of the row) */
            if (!g_view_icons) w = 200;
            int hit = x < x1 && x + w > x0 && y < y1 && y + h > y0;
            if (hit) { g_mark[i] = 1; if (first < 0) first = i; }
            else if (!(keyboard_mods() & 2)) g_mark[i] = 0;
        }
        g_sel = first;
        if (first >= 0) g_mark[first] = 1;
        g_gen++;
        return;
    }
    if (g_press >= 0) {
        if (!left) {                                    /* up without moving: only that one */
            if (g_press_collapse) mark_only(g_press);
            g_press = -1;
            g_gen++;
        } else if ((mx - g_press_x) * (mx - g_press_x) + (my - g_press_y) * (my - g_press_y) > 36) {
            /* it moved: a drag of what is selected (the desktop carries it:
             * deskctl drag, while the button is still down) */
            int n = marked_paths(g_dragged, 64);
            g_press = -1;
            g_ndragged = n;
            if (n) {
                const char* ptrs[64];
                char list[64];
                for (int i = 0; i < n; i++) ptrs[i] = g_dragged[i];
                if (fx_write_list(list, sizeof(list), "drag", ptrs, n) == 0) kport_cmd("deskctl drag %s", list);
                unlink(list);
            }
            g_gen++;
        }
        return;
    }
    int over = explorer_contains(mx, my);
    int h = over ? item_at(mx, my) : -2;
    int hn = over ? place_at(mx, my) : -1;
    int ht = over ? tool_at(mx, my) : -1;
    if (ht == T_ADDR && !g_addr_edit) for (int i = 0; i < g_ncrumb; i++) if (g_crumb[i].x0 >= 0 && mx - g_x >= g_crumb[i].x0 && mx - g_x < g_crumb[i].x1) ht = T_CRUMB + i;
    if (h < 0) h = -1;
    if (h != g_hover || hn != g_hover_nav || ht != g_hover_tool) {
        g_hover = h; g_hover_nav = hn; g_hover_tool = ht;
        g_gen++;
    }
}

/* ── drawing ──────────────────────────────────────────────────────── */

/* the picture at path, fitted into THUMB x THUMB on the details pane's colour */
static void make_thumb(const char* path) {
    drop_thumb();
    kstrlcpy(g_thumb_for, path, sizeof(g_thumb_for));
    int w = 0, h = 0;
    char err[64];
    unsigned int* img = __banana->image_load ? __banana->image_load(path, &w, &h, err, sizeof(err)) : NULL;
    if (!img || w <= 0 || h <= 0) { free(img); return; }
    g_thumb = (uint32_t*)kmalloc(THUMB * THUMB * 4);
    if (g_thumb) {
        int tw = THUMB, th = THUMB;                         /* (the aspect kept) */
        if (w >= h) th = h * THUMB / w; else tw = w * THUMB / h;
        if (tw < 1) tw = 1;
        if (th < 1) th = 1;
        int ox = (THUMB - tw) / 2, oy = (THUMB - th) / 2;
        uint32_t bg = C_DET;
        for (int i = 0; i < THUMB * THUMB; i++) g_thumb[i] = bg;
        for (int y = 0; y < th; y++)
            for (int x = 0; x < tw; x++)
                g_thumb[(oy + y) * THUMB + ox + x] = img[(int64_t)y * h / th * w + (int64_t)x * w / tw] & 0x00FFFFFFu;
    }
    free(img);
}

static void blit_thumb(int x, int y) {
    int stride, tw, th;
    uint32_t* dst = fb_target(&stride, &tw, &th);
    if (!dst || !g_thumb) return;
    for (int r = 0; r < THUMB; r++) {
        int yy = y + r;
        if (yy < 0 || yy >= th) continue;
        for (int c = 0; c < THUMB; c++) {
            int xx = x + c;
            if (xx >= 0 && xx < tw) dst[yy * stride + xx] = g_thumb[r * THUMB + c];
        }
    }
}

/* back, forward, up: a chevron, lit under the pointer */
static void nav_button(int t, int enabled, int dx, int dy) {
    int x, y, w, h;
    tool_rect(t, &x, &y, &w, &h);
    x += g_x; y += g_y;
    if (enabled && g_hover_tool == t) gfx_round_rect(x, y, w, h, 5, C_HOVER);
    gfx_chevron(x + w / 2, y + h / 2, dx, dy, 10, enabled ? C_TEXT : gfx_mix(C_NAVBAR, C_TEXT, 70));
}

/* a flat command-bar button: highlighted under the pointer */
static void cmd_button(int t, const char* label, int pressed) {
    int x, y, w, h;
    if (!tool_shown(t)) return;
    tool_rect(t, &x, &y, &w, &h);
    x += g_x; y += g_y;
    uint32_t bg = pressed ? C_SEL : g_hover_tool == t ? C_HOVER : C_CMD;
    if (bg != C_CMD) gfx_round_rect(x, y, w, h, 5, bg);
    gfx_draw_text(x + 10, y + 7, label, C_TEXT, bg);
    if (t == T_ORGANIZE) gfx_chevron(x + w - 13, y + h / 2, 0, 1, 6, C_DIM);      /* (a menu) */
}

static void draw_toolbars(void) {
    int x = g_x, y = g_y;
    gradient(x + 3, y + NAVBAR_Y, WIN_W - 6, NAVBAR_H, C_NAVBAR, C_NAVBAR2);
    nav_button(T_BACK, g_nback > 0, -1, 0);
    nav_button(T_FWD, g_nfwd > 0, 1, 0);
    nav_button(T_UP, strcmp(g_path, "/") != 0 || !g_thispc, 0, -1);

    /* the address bar: a folder icon, then the breadcrumb (or the path being typed) */
    int ax, ay, aw, ah;
    tool_rect(T_ADDR, &ax, &ay, &aw, &ah);
    ax += x; ay += y;
    frame(ax, ay, aw, ah, C_WHITE, g_addr_edit ? C_ACCENT : C_BOX_B);
    fileicon_draw(strcmp(g_path, "/") == 0 ? FI_COMPUTER : FI_FOLDER, ax + 4, ay + 3, 16);
    if (g_addr_edit) {
        int cols = (aw - 34) / 8;
        const char* s = g_addr;
        int n = (int)strlen(s);
        if (n > cols - 1) s += n - (cols - 1);            /* the end shows */
        gfx_draw_text(ax + 26, ay + 7, s, C_TEXT, C_WHITE);
        if ((timer_ms() / 500) % 2 == 0) gfx_fill_rect(ax + 26 + gfx_text_width(s), ay + 4, 1, 14, C_TEXT);
    } else {
        build_crumbs(ax + 26 - x, ax + aw - 8 - x);
        for (int i = 0; i < g_ncrumb; i++) {
            if (g_crumb[i].x0 < 0) continue;
            int cx0 = x + g_crumb[i].x0;
            uint32_t bg = g_hover_tool == T_CRUMB + i ? C_HOVER : C_WHITE;
            if (bg != C_WHITE) gfx_round_rect(cx0, ay + 2, g_crumb[i].x1 - g_crumb[i].x0, ah - 4, 4, bg);
            gfx_draw_text(cx0 + 4, ay + 7, g_crumb[i].label, i == g_ncrumb - 1 ? C_TEXT : C_DIM, bg);
            if (i < g_ncrumb - 1) {                       /* the little arrow between parts */
                gfx_chevron(x + g_crumb[i].x1 + 6, ay + ah / 2, 1, 0, 6, C_DIM);
            }
        }
    }

    /* the search box */
    int sx, sy, sw, sh;
    tool_rect(T_SEARCH, &sx, &sy, &sw, &sh);
    sx += x; sy += y;
    frame(sx, sy, sw, sh, C_WHITE, g_search_focus ? C_ACCENT : C_BOX_B);
    fileicon_draw(FI_SEARCH, sx + sw - 20, sy + 3, 16);
    int cols = (sw - 30) / 8;
    if (g_search[0] || g_search_focus) {
        draw_clip(sx + 6, sy + 7, g_search, cols, C_TEXT, C_WHITE);
        if (g_search_focus && (timer_ms() / 500) % 2 == 0) {
            int n = gfx_text_width(g_search);
            gfx_fill_rect(sx + 6 + (n > cols * 8 ? cols * 8 : n), sy + 4, 1, 14, C_TEXT);
        }
    } else {
        char ph[64];
        ksnprintf(ph, sizeof(ph), _("Search in %s"), g_thispc ? _("This PC") : !strcmp(g_path, TRASH_FILES) ? _("Recycle Bin") : base_name(g_path));
        draw_clip(sx + 6, sy + 7, ph, cols, TCL(0x8C99A8), C_WHITE);
    }

    /* the command bar */
    gradient(x + 3, y + CMD_Y, WIN_W - 6, CMD_H, C_CMD, C_CMD2);
    gfx_fill_rect(x + 3, y + CMD_Y + CMD_H - 1, WIN_W - 6, 1, C_LINE);
    cmd_button(T_ORGANIZE, _("Organize"), 0);
    cmd_button(T_NEWFOLDER, _("New folder"), 0);
    cmd_button(T_TERMINAL, _("Open in terminal"), 0);
    cmd_button(T_DETAILS, _("Details"), !g_view_icons);
    cmd_button(T_ICONS, _("Icons"), g_view_icons);
}

static void draw_nav_pane(void) {
    build_places();
    clamp_nav_scroll();
    int x = g_x + 3, y = g_y + BODY_Y, h = body_h();
    gfx_fill_rect(x, y, PANE_W - 3, h, C_PANE);
    gfx_fill_rect(x + PANE_W - 3, y, 1, h, C_LINE);
    int total = places_height();
    if (total > h) {                                  /* more than fits: a thin bar says where */
        int bh = h * h / total, by = (h - bh) * g_nav_scroll / (total - h);
        if (bh < 16) bh = 16;
        gfx_fill_rect(x + PANE_W - 7, y + by, 3, bh, TCL(0xB0B8C4));
    }
    for (int i = 0; i < NPLACES; i++) {
        int py = place_y(i);
        if (py < 0 || py + NAV_ROW > BODY_Y + h) continue;
        py += g_y;
        const place_t* p = &PLACES[i];
        int here = g_thispc ? p->icon == FI_COMPUTER : p->path && !p->head && strcmp(p->path, g_path) == 0;
        if (p->head && p->path && strcmp(p->path, g_path) == 0 && strcmp(g_path, "/") != 0) here = 1;
        uint32_t bg = C_PANE;
        int ix = p->head ? x + 6 : x + 22;
        if (here) { frame(x + 2, py, PANE_W - 8, NAV_ROW, C_SEL, C_SEL_B); bg = C_SEL; }
        else if (g_hover_nav == i) { frame(x + 2, py, PANE_W - 8, NAV_ROW, C_HOVER, C_HOVER_B); bg = C_HOVER; }
        fileicon_draw(p->icon, ix, py + 3, 16);
        draw_clip(ix + 22, py + 7, p->label, (PANE_W - (ix - x) - 30) / 8, p->head ? C_NAVTEXT : C_TEXT, bg);
    }
}

static void draw_rename_box(int x, int y, int w) {
    frame(x, y, w, 18, C_WHITE, C_ACCENT);
    int cols = (w - 8) / 8;
    const char* s = g_rename;
    int n = (int)strlen(s);
    if (n > cols - 1) s += n - (cols - 1);
    gfx_draw_text(x + 4, y + 5, s, C_TEXT, C_WHITE);
    gfx_fill_rect(x + 4 + gfx_text_width(s), y + 2, 1, 14, C_TEXT);
}

static void draw_details_view(void) {
    int x = g_x + content_x(), y = g_y + BODY_Y, w = content_w() - SB_W;
    int date_x, type_x, size_x;
    columns(&date_x, &type_x, &size_x);
    int name_end = date_x >= 0 ? date_x : type_x;
    /* headers */
    gfx_fill_rect(x, y, w, HDR_H, C_WHITE);
    gfx_fill_rect(x, y + HDR_H - 1, w, 1, TCL(0xE5E5E5));
    const char* hdr[4] = { _("Name"), _("Date modified"), _("Type"), _("Size") };
    int hx[4] = { 0, date_x, type_x, size_x };
    for (int c = 0; c < 4; c++) {
        if (hx[c] < 0) continue;
        gfx_draw_text(x + hx[c] + 8, y + 7, hdr[c], TCL(0x4C607A), C_WHITE);
        if (c) gfx_fill_rect(x + hx[c], y + 3, 1, HDR_H - 6, TCL(0xE5E5E5));
        if (g_sort == c) gfx_chevron(x + hx[c] + 18 + gfx_text_width(hdr[c]), y + 11, 0, g_sort_desc ? 1 : -1, 6, C_DIM);
    }
    int top = g_y + list_top();
    if (!g_count) {
        gfx_draw_text(x + 24, top + 10, g_search[0] ? _("No items match your search.") : _("This folder is empty."), C_DIM, C_WHITE);
        return;
    }
    for (int r = 0; r < content_rows() && g_scroll + r < g_count; r++) {
        int i = g_scroll + r;
        const item_t* it = &g_items[i];
        int ry = top + r * ROW_H;
        uint32_t bg = C_WHITE;
        if (is_marked(i) || i == g_drop_row) { frame(x + 2, ry, w - 4, ROW_H, C_SEL, C_SEL_B); bg = C_SEL; }
        else if (i == g_hover) { frame(x + 2, ry, w - 4, ROW_H, C_HOVER, C_HOVER_B); bg = C_HOVER; }
        fileicon_draw(icon_of(it), x + 6, ry + 2, 16);
        if (i == g_renaming) draw_rename_box(x + 26, ry + 1, name_end - 30);
        else draw_clip(x + 28, ry + 6, item_name(it), (name_end - 34) / 8, C_TEXT, bg);
        if (date_x >= 0) {
            char d[24];
            rtc_format(item_mtime(it), d, sizeof(d));
            gfx_draw_text(x + date_x + 8, ry + 6, d, TCL(0x6D6D6D), bg);
        }
        char t[64];
        type_of(it, t, sizeof(t));
        draw_clip(x + type_x + 8, ry + 6, t, (size_x - type_x - 12) / 8, TCL(0x6D6D6D), bg);
        if (!it->is_dir) {
            char s[24];
            human_size(item_size(it), s, sizeof(s));
            int sw = gfx_text_width(s);
            gfx_draw_text(x + w - 10 - sw, ry + 6, s, TCL(0x6D6D6D), bg);
        }
    }
}

static void draw_icons_view(void) {
    int x = g_x + content_x(), top = g_y + list_top(), pr = per_row();
    if (!g_count) {
        gfx_draw_text(x + 24, top + 10, g_search[0] ? _("No items match your search.") : _("This folder is empty."), C_DIM, C_WHITE);
        return;
    }
    for (int r = 0; r < content_rows(); r++) {
        for (int c = 0; c < pr; c++) {
            int i = (g_scroll + r) * pr + c;
            if (i >= g_count) return;
            const item_t* it = &g_items[i];
            int cx = x + 6 + c * CELL_W, cy = top + r * CELL_H;
            uint32_t bg = C_WHITE;
            if (is_marked(i) || i == g_drop_row) { frame(cx + 2, cy, CELL_W - 4, CELL_H - 4, C_SEL, C_SEL_B); bg = C_SEL; }
            else if (i == g_hover) { frame(cx + 2, cy, CELL_W - 4, CELL_H - 4, C_HOVER, C_HOVER_B); bg = C_HOVER; }
            fileicon_draw(icon_of(it), cx + (CELL_W - 48) / 2, cy + 6, 48);
            if (i == g_renaming) { draw_rename_box(cx + 2, cy + 58, CELL_W - 4); continue; }
            gfx_draw_label(cx + CELL_W / 2, cy + 58, CELL_W - 8, item_name(it), C_TEXT, bg);
        }
    }
}

static void draw_scrollbar(void) {
    int ty, th;
    if (!thumb(&ty, &th)) return;
    gfx_round_rect(g_x + content_x() + content_w() - 11, g_y + ty, 7, th, 3, gfx_mix(C_WHITE, C_TEXT, g_sb_held ? 130 : 80));
}

static void draw_details_pane(void) {
    int x = g_x + 3, y = g_y + WIN_H - DET_H - 3, w = WIN_W - 6;
    gradient(x, y, w, DET_H, C_DET, C_DET);
    gfx_fill_rect(x, y, w, 1, C_LINE);
    int ix = x + 12, iy = y + 5;
    int tx = ix + THUMB + 14;
    int cols = (w - (tx - x) - 12) / 8;
    char l1[112], l2[112], size[24], type[64];
    uint32_t bg = C_DET;
    if (g_thispc) {                                      /* This PC: how many drives */
        fileicon_draw(FI_COMPUTER, ix + 2, iy + 2, 48);
        char l[48];
        kstrlcpy(l, count(g_npc, "%d drive", "%d drives"), sizeof(l));
        gfx_draw_text(tx, y + 14, _("This PC"), C_TEXT, bg);
        gfx_draw_text(tx, y + 30, l, TCL(0x5E6F86), bg);
        return;
    }
    if (g_sel >= 0 && g_sel < g_count) {
        const item_t* it = &g_items[g_sel];
        type_of(it, type, sizeof(type));
        char path[FS_PATH_LEN];
        child_path(item_name(it), path, sizeof(path));
        if (!it->is_dir && is_image_file(it)) {
            if (strcmp(g_thumb_for, path)) make_thumb(path);
            if (g_thumb) blit_thumb(ix, iy);
            else fileicon_draw(FI_IMAGE, ix + 2, iy + 2, 48);
        } else {
            fileicon_draw(icon_of(it), ix + 2, iy + 2, 48);
        }
        kstrlcpy(l1, item_name(it), sizeof(l1));
        if (it->is_dir) {
            int n = fx_count(path);
            if (n < 0) n = 0;
            ksnprintf(l2, sizeof(l2), "%s    %s", type, ITEMS(n));
        } else {
            human_size(item_size(it), size, sizeof(size));
            ksnprintf(l2, sizeof(l2), "%s    %s", type, size);
        }
        char dm[24], dc[24];
        rtc_format(item_mtime(it), dm, sizeof(dm));
        rtc_format(item_ctime(it), dc, sizeof(dc));
        if (dm[0] && !g_status[0]) {
            char l3[112];
            if (dc[0]) ksnprintf(l3, sizeof(l3), _("Date modified: %s    Date created: %s"), dm, dc);
            else ksnprintf(l3, sizeof(l3), _("Date modified: %s"), dm);
            draw_clip(tx, y + 46, l3, cols, TCL(0x5E6F86), C_DET);
        }
    } else {
        fileicon_draw(strcmp(g_path, "/") == 0 ? FI_COMPUTER : FI_FOLDER_OPEN, ix + 2, iy + 2, 48);
        uint32_t bytes = 0;
        int nf = 0;
        for (int i = 0; i < g_count; i++) if (!g_items[i].is_dir) { nf++; bytes += item_size(&g_items[i]); }
        human_size(bytes, size, sizeof(size));
        if (g_search[0]) ksnprintf(l1, sizeof(l1), _("Found \"%s\": %s"), g_search, ITEMS(g_count));
        else kstrlcpy(l1, ITEMS(g_count), sizeof(l1));
        ksnprintf(l2, sizeof(l2), "%s    %s, %s", g_path, FILES(nf), size);
    }
    draw_clip(tx, y + 14, l1, cols, C_TEXT, bg);
    draw_clip(tx, y + 30, l2, cols, TCL(0x5E6F86), C_DET);
    if (g_status[0]) draw_clip(tx, y + 46, g_status, cols, g_status_warn ? C_WARN : C_TEXT, C_DET);
}

/* ── This PC: every mounted volume, as Windows shows its drives ─────────
 * The system disk ("/": the installed ext4 disk, or the live CD's RAM)
 * and each volume mounted under /mnt (USB sticks, SD cards, other disks
 * and partitions), each a tile with its icon, name, a bar of the space
 * used, and what is free of its size. A double click opens it. */
#define PC_MAX   (FS_MAX_MOUNTS + 1)
#define PC_TILE_W 264
#define PC_TILE_H 70
typedef struct {
    char       name[48];
    char       fs[16];
    char       path[FS_PATH_LEN];
    uint64_t   size, avail;
    fileicon_t icon;
} pcvol_t;
static pcvol_t g_pc[PC_MAX];
static int     g_pc_sel = -1, g_pc_last = -1;
static uint32_t g_pc_click_ms;

static void pc_scan(void) {
    int n = 0;
    vols_reload();                       /* (the system's first: the installed disk, or the live CD's memory) */
    for (int i = 0; i < g_nvols && n < PC_MAX; i++) {
        pcvol_t* v = &g_pc[n++];
        memset(v, 0, sizeof(*v));
        kstrlcpy(v->name, _(g_vols[i].label), sizeof(v->name));
        kstrlcpy(v->path, g_vols[i].point, sizeof(v->path));
        kstrlcpy(v->fs, g_vols[i].fs, sizeof(v->fs));
        v->size = (uint64_t)g_vols[i].total_kb << 10;
        v->avail = (uint64_t)g_vols[i].free_kb << 10;
        v->icon = g_vols[i].usb ? FI_USB : FI_DISK;
    }
    g_npc = n;
    if (g_pc_sel >= g_npc) g_pc_sel = -1;
}

static void bytes64(uint64_t b, char* out, int cap) {
    static const char* const U[] = { "B", "KB", "MB", "GB", "TB" };
    int u = 0;
    uint64_t whole = b, frac = 0;
    while (whole >= 1024 && u < 4) { frac = (whole % 1024) * 10 / 1024; whole /= 1024; u++; }
    if (u && whole < 100) ksnprintf(out, (size_t)cap, "%u.%u %s", (uint32_t)whole, (uint32_t)frac, _(U[u]));
    else ksnprintf(out, (size_t)cap, "%u %s", (uint32_t)whole, _(U[u]));
}

static void thispc_enter(void) {
    if (!g_thispc) {
        if (g_nback == HIST) { memmove(g_back[0], g_back[1], sizeof(g_back[0]) * (HIST - 1)); g_nback--; }
        kstrlcpy(g_back[g_nback++], g_path, FS_PATH_LEN);
        g_nfwd = 0;
    }
    kstrlcpy(g_path, "/", sizeof(g_path));
    g_thispc = 1;
    g_sel = g_hover = -1;
    g_pc_sel = -1;
    g_search[0] = 0;
    g_status[0] = 0;
    pc_scan();
    g_gen++;
}

/* tile i's rectangle (relative to the window) */
static void pc_tile(int i, int* tx, int* ty) {
    int per = (content_w() - 24) / (PC_TILE_W + 10);
    if (per < 1) per = 1;
    *tx = content_x() + 14 + (i % per) * (PC_TILE_W + 10);
    *ty = BODY_Y + 40 + (i / per) * (PC_TILE_H + 10);
}

static int pc_at(int mx, int my) {
    for (int i = 0; i < g_npc; i++) {
        int tx, ty;
        pc_tile(i, &tx, &ty);
        if (mx >= g_x + tx && mx < g_x + tx + PC_TILE_W && my >= g_y + ty && my < g_y + ty + PC_TILE_H) return i;
    }
    return -1;
}

static void draw_thispc(void) {
    pc_scan();
    int x = g_x + content_x(), y = g_y + BODY_Y, w = content_w(), h = body_h();
    gfx_fill_rect(x, y, w, h, C_WHITE);
    const char* head = _("Devices and drives");
    char cnt[16];
    ksnprintf(cnt, sizeof(cnt), "(%d)", g_npc);
    gfx_draw_text(x + 14, y + 14, head, C_TEXT, C_WHITE);
    gfx_draw_text(x + 20 + gfx_text_width(head), y + 14, cnt, C_DIM, C_WHITE);
    gfx_fill_rect(x + 28 + gfx_text_width(head) + gfx_text_width(cnt), y + 18, w - 60 - gfx_text_width(head) - gfx_text_width(cnt), 1, C_LINE);
    for (int i = 0; i < g_npc; i++) {
        int tx, ty;
        pc_tile(i, &tx, &ty);
        tx += g_x; ty += g_y;
        if (ty + PC_TILE_H > y + h) break;
        const pcvol_t* v = &g_pc[i];
        uint32_t bg = i == g_pc_sel ? C_SEL : C_WHITE;
        if (i == g_pc_sel) gfx_round_frame(tx, ty, PC_TILE_W, PC_TILE_H, 6, C_SEL, C_SEL_B);
        fileicon_draw(v->icon, tx + 8, ty + (PC_TILE_H - 48) / 2, 48);
        int ix = tx + 66, iw = PC_TILE_W - 66 - 12;
        /* the name, its filesystem small after it */
        int nw = gfx_text_width(v->name);
        gfx_draw_text_clip(ix, ty + 9, v->name, iw, C_TEXT, bg);
        if (v->fs[0] && nw + 12 + gfx_text_width(v->fs) <= iw) gfx_draw_text(ix + nw + 8, ty + 9, v->fs, C_DIM, bg);
        /* the space used: a rounded bar, red when nearly full */
        uint32_t pct = v->size ? (uint32_t)((v->size - v->avail) * 100u / v->size) : 0;
        gfx_round_rect(ix, ty + 28, iw, 12, 4, TCL(0xE3E6EA));
        int fw = (int)((uint64_t)iw * pct / 100u);
        if (fw > 0) gfx_round_rect(ix, ty + 28, fw < 8 ? 8 : fw, 12, 4, pct >= 90 ? 0x00D9443Au : C_ACCENT);
        char a[24], b[24], line[96];
        bytes64(v->avail, a, sizeof(a));
        bytes64(v->size, b, sizeof(b));
        if (v->size) ksnprintf(line, sizeof(line), _("%s free of %s"), a, b);
        else ksnprintf(line, sizeof(line), "%s", v->fs[0] ? v->fs : "");
        gfx_draw_text_clip(ix, ty + 48, line, iw, C_DIM, bg);
    }
}

/* a click on This PC: selects a drive; a double click opens it */
static void thispc_click(int mx, int my) {
    int i = pc_at(mx, my);
    uint32_t now = timer_ms();
    if (i >= 0 && i == g_pc_last && now - g_pc_click_ms < 500) {
        g_pc_last = -1;
        char p[FS_PATH_LEN];
        kstrlcpy(p, g_pc[i].path, sizeof(p));
        g_thispc = 0;
        go_to(p, 0);
        return;
    }
    g_pc_last = i;
    g_pc_click_ms = now;
    g_pc_sel = i;
    g_gen++;
}

/* the window's title: the folder shown */
void explorer_title(char* out, int cap) {
    ksnprintf(out, (size_t)cap, "%s", g_thispc ? _("This PC") : !strcmp(g_path, TRASH_FILES) ? _("Recycle Bin") : base_name(g_path));
}

void explorer_draw(const fb_info_t* fi) {
    (void)fi;
    if (!g_open) return;
    int x = g_x, y = g_y;
    gfx_fill_rect(0, 0, WIN_W, WIN_H, C_PANE);      /* (the frame and title bar: the desktop's, around the app's window) */
    draw_toolbars();
    draw_nav_pane();
    /* the content */
    gfx_fill_rect(x + content_x(), y + BODY_Y, content_w(), body_h(), C_WHITE);
    if (g_thispc) draw_thispc();
    else {
        if (g_view_icons) draw_icons_view();
        else draw_details_view();
        draw_scrollbar();
    }
    draw_details_pane();
    /* the selection box: a blue outline over a light blue tint */
    if (g_band) {
        int x0 = g_band_x0 < g_band_x1 ? g_band_x0 : g_band_x1, x1 = g_band_x0 < g_band_x1 ? g_band_x1 : g_band_x0;
        int y0 = g_band_y0 < g_band_y1 ? g_band_y0 : g_band_y1, y1 = g_band_y0 < g_band_y1 ? g_band_y1 : g_band_y0;
        int cx0 = g_x + content_x(), cy0 = g_y + BODY_Y, cx1 = cx0 + content_w() - SB_W, cy1 = g_y + BODY_Y + body_h();
        if (x0 < cx0) x0 = cx0;
        if (y0 < cy0) y0 = cy0;
        if (x1 > cx1) x1 = cx1;
        if (y1 > cy1) y1 = cy1;
        if (x1 > x0 && y1 > y0) {
            int stride, tw, th;
            uint32_t *t = fb_target(&stride, &tw, &th), tint = C_ACCENT;
            for (int yy = y0; t && yy < y1 && yy < th; yy++)
                for (int xx = x0; xx < x1 && xx < tw; xx++) {
                    uint32_t p = t[yy * stride + xx];
                    t[yy * stride + xx] = gfx_mix(p, tint, 50);
                }
            gfx_fill_rect(x0, y0, x1 - x0, 1, C_ACCENT); gfx_fill_rect(x0, y1 - 1, x1 - x0, 1, C_ACCENT);
            gfx_fill_rect(x0, y0, 1, y1 - y0, C_ACCENT); gfx_fill_rect(x1 - 1, y0, 1, y1 - y0, C_ACCENT);
        }
    }
}

/* ── dragging onto Files ──────────────────────────────────────────── */

/* where a drop at (mx, my) goes: a folder row (not one being dragged), a
 * place of the navigation pane, else the folder shown; "" if nowhere */
static void drop_target(int mx, int my, char* out, int cap, int* row, int* place) {
    *row = -1; *place = -1;
    out[0] = 0;
    if (!g_open || !explorer_contains(mx, my)) return;
    int pl = place_at(mx, my);
    if (pl >= 0) { *place = pl; kstrlcpy(out, PLACES[pl].path, (size_t)cap); return; }
    int r = item_at(mx, my);
    char rp[FS_PATH_LEN];
    int dragged = 0;
    if (r >= 0) {
        child_path(item_name(&g_items[r]), rp, sizeof(rp));
        for (int k = 0; k < g_ndragged; k++) if (!strcmp(g_dragged[k], rp)) dragged = 1;
    }
    if (r >= 0 && g_items[r].is_dir && !dragged) {
        *row = r;
        child_path(item_name(&g_items[r]), out, cap);
        return;
    }
    if (r != -2 || my - g_y >= BODY_Y) kstrlcpy(out, g_path, (size_t)cap);
}

void explorer_drag_over(int mx, int my) {
    char t[FS_PATH_LEN];
    int r, p;
    drop_target(mx, my, t, sizeof(t), &r, &p);
    if (r != g_drop_row || p != g_drop_place) { g_drop_row = r; g_drop_place = p; g_gen++; }
}

int explorer_drop(const char (*paths)[FS_PATH_LEN], int n, int mx, int my, int copy) {
    g_drop_row = g_drop_place = -1;
    g_gen++;
    char dst[FS_PATH_LEN];
    int r, p;
    drop_target(mx, my, dst, sizeof(dst), &r, &p);
    if (!dst[0]) return 0;
    int done = 0, trash = !strcmp(dst, TRASH_FILES);
    char err[64] = "", msg[240];
    for (int i = 0; i < n; i++) {
        if (trash) {
            if (trash_put(paths[i]) == 0) done++;
            else if (fx_perm_error() || fileops_failed_perm()) rt_add(RT_TRASH, paths[i], NULL, 0);
            continue;
        }
        if (fileops_transfer(paths[i], dst, copy, NULL, 0, err, sizeof(err)) == 0) done++;
        else if (fileops_failed_perm()) rt_paste_failed(paths[i], dst, copy, fileops_failed_stage(), 1);
    }
    g_ndragged = 0;
    scan();
    if (trash) ksnprintf(msg, sizeof(msg), _("Moved to the Recycle Bin: %s%s"), ITEMS(done), "");
    else if (done == n) ksnprintf(msg, sizeof(msg), copy ? _("Copied to \"%s\": %s") : _("Moved to \"%s\": %s"), fileops_base(dst), ITEMS(done));
    else ksnprintf(msg, sizeof(msg), copy ? _("%d of %d could not be copied: %s") : _("%d of %d could not be moved: %s"), n - done, n, _(err));
    set_status_c(msg, done < n);
    rt_ask(trash ? "delete files that belong to the system" : "put files in a folder that belongs to the system");
    return 1;
}

/* opens a path as a double click in Files would (the desktop's files,
 * `files --launch PATH`): 1 if that wants this window (a folder; a ZIP
 * file extracted into a new one), 0 if it was handed to another app */
int explorer_launch(const char* path) {
    if (fx_is_dir(path)) { explorer_open(path); return 1; }
    char dir[FS_PATH_LEN];
    fileops_parent(path, dir, sizeof(dir));
    kstrlcpy(g_path, dir, sizeof(g_path));
    g_search[0] = 0;
    scan();
    int went = g_went;
    g_open = 1;
    for (int i = 0; i < g_count; i++)
        if (!g_items[i].is_dir && !strcmp(item_name(&g_items[i]), fileops_base(path))) {
            g_sel = i;
            open_item(i);
            break;
        }
    return g_went != went || g_rt_asking;
}

/* the files changed (/proc/fsgen, the folder's date): read again, what
 * was selected kept */
void explorer_refresh(void) {
    if (!g_open) return;
    vols_reload();
    if (g_thispc) { g_gen++; return; }
    static char sel[FS_NAME_LEN], marked[64][FS_NAME_LEN];
    int nm = 0;
    sel[0] = 0;
    if (g_sel >= 0 && g_sel < g_count) kstrlcpy(sel, item_name(&g_items[g_sel]), sizeof(sel));
    for (int i = 0; i < g_count && nm < 64; i++) if (g_mark[i]) kstrlcpy(marked[nm++], item_name(&g_items[i]), FS_NAME_LEN);
    int ren = g_renaming;
    char renamed[FS_NAME_LEN] = "";
    if (ren >= 0 && ren < g_count) kstrlcpy(renamed, item_name(&g_items[ren]), sizeof(renamed));
    scan();
    g_sel = -1;
    g_renaming = -1;
    for (int i = 0; i < g_count; i++) {
        const char* n = item_name(&g_items[i]);
        if (sel[0] && !strcmp(n, sel)) g_sel = i;
        if (renamed[0] && !strcmp(n, renamed)) g_renaming = i;
        for (int k = 0; k < nm; k++) if (!strcmp(n, marked[k])) { g_mark[i] = 1; break; }
    }
    g_gen++;
}

const char* explorer_path(void) { return g_path; }

/* the window manager (gui/gui.c) moves, snaps and maximizes it through its geometry */
win_geom_t* explorer_geom(void) { return &g_win; }


/* the app's window is w x h: the explorer's frame just outside it */
void explorer_resize(int w, int h) {
    g_win.w = w + 6;
    g_win.h = h + NAVBAR_Y + 3;
    clamp_scroll();
    g_gen++;
}

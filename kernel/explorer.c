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
 */
#include "explorer.h"
#include "users.h"
#include "i18n.h"
#include "theme.h"
#include "keyboard.h"
#include "utf8.h"
#include "gfx.h"
#include "fs.h"
#include "kstring.h"
#include "kheap.h"
#include "timer.h"
#include "image.h"
#include "wallpaper.h"
#include "settings.h"
#include "winframe.h"
#include "gui.h"
#include "pkg.h"
#include "audio.h"
#include "ctxmenu.h"
#include "blockdev.h"
#include "volume.h"
#include "fileicons.h"
#include "fileops.h"
#include "elevate.h"
#include "keyboard.h"
#include "rtc.h"
#include "zip.h"
#include "shortcut.h"
#include "fsdisk.h"
#include "meminfo.h"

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
#define MAX_ITEMS 320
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
#define C_HOVER    TCL(0xEEF3F9)
#define C_HOVER_B  TCL(0xEEF3F9)
#define C_SEL      TCL(0xDDEAFB)
#define C_SEL_B    TCL(0xC2DAF7)
#define C_BOX_B    TCL(0xC9CED6)
#define C_WARN     TCL(0xB5452F)
#define C_DET      TCL(0xF6F7F9)

typedef struct {
    int is_dir;
    int idx;                            /* fs_get_dir / fs_get_file index */
} item_t;

static int      g_open;
static win_geom_t g_win = { .x = 24, .y = 24, .w = 760, .h = 500, .min_w = 560, .min_h = 330 };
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
static int      g_drop_row = -1, g_drop_place = -1;   /* where a drag would land (drawn) */
static int      g_confirm_delete;
static uint32_t g_last_click_ms;
static int      g_last_click_row = -1;
static char     g_status[112];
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
static int      g_thumb_for = -1;

static void select_name(const char* name);
static void extract_zip(const char* path, const char* name, int here);
static void ensure_visible(void);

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

/* text clipped to `max` characters, "..." when cut */
static void draw_clip(int x, int y, const char* s, int max, uint32_t fg, uint32_t bg) {
    char buf[96];
    if (max < 1) return;
    int n = (int)strlen(s);
    if (max > (int)sizeof(buf) - 1) max = (int)sizeof(buf) - 1;
    if (n <= max) { gfx_draw_text(x, y, s, fg, bg); return; }
    if (max <= 3) { memcpy(buf, s, (size_t)max); buf[max] = 0; gfx_draw_text(x, y, buf, fg, bg); return; }
    memcpy(buf, s, (size_t)(max - 3));
    memcpy(buf + max - 3, "...", 4);
    gfx_draw_text(x, y, buf, fg, bg);
}

static void human_size(uint32_t n, char* out, int cap) {
    if (n < 1024) ksnprintf(out, (size_t)cap, "%u bytes", n);
    else if (n < 1024 * 1024) ksnprintf(out, (size_t)cap, "%u KB", (n + 1023) / 1024);
    else ksnprintf(out, (size_t)cap, "%u.%u MB", n >> 20, ((n >> 10) & 1023) * 10 / 1024);
}

static const char* item_name(const item_t* it) {
    if (it->is_dir) { const fs_dir_t* d = fs_get_dir(it->idx); return d ? d->name : "?"; }
    fs_file_t* f = fs_file_info(it->idx);
    return (f && f->used) ? f->name : "?";
}

static uint32_t item_mtime(const item_t* it) {
    if (it->is_dir) { const fs_dir_t* d = fs_get_dir(it->idx); return d ? d->mtime : 0; }
    fs_file_t* f = fs_file_info(it->idx);
    return f ? f->mtime : 0;
}

static uint32_t item_ctime(const item_t* it) {
    if (it->is_dir) { const fs_dir_t* d = fs_get_dir(it->idx); return d ? d->ctime : 0; }
    fs_file_t* f = fs_file_info(it->idx);
    return f ? f->ctime : 0;
}

static uint32_t item_size(const item_t* it) {
    if (it->is_dir) return 0;
    fs_file_t* f = fs_file_info(it->idx);
    return f ? f->size : 0;
}

static void child_path(const char* name, char* out, int cap) {
    if (strcmp(g_path, "/") == 0) ksnprintf(out, (size_t)cap, "/%s", name);
    else ksnprintf(out, (size_t)cap, "%s/%s", g_path, name);
}

static const char* base_name(const char* path) {
    if (strcmp(path, "/") == 0) return "Local Disk (/)";
    const char* s = strrchr(path, '/');
    return s && s[1] ? s + 1 : path;
}

static void set_status_c(const char* s, int warn) {
    kstrlcpy(g_status, s, sizeof(g_status));
    g_status_warn = warn;
    g_gen++;
}
static void set_status(const char* s) { set_status_c(s, 0); }

static void drop_thumb(void) {
    kfree(g_thumb);
    g_thumb = NULL;
    g_thumb_for = -1;
}

static int has_ext(const char* name, const char* ext) {
    const char* dot = strrchr(name, '.');
    return dot && strcasecmp(dot, ext) == 0;
}

static int is_image_file(int fidx) {
    fs_file_t* f = fs_file_info(fidx);
    return f && f->used && wallpaper_is_image_name(f->name);
}

/* case-insensitive "contains" */
static int matches(const char* name, const char* q) {
    if (!q[0]) return 1;
    size_t n = strlen(q);
    for (const char* p = name; *p; p++) if (strncasecmp(p, q, n) == 0) return 1;
    return 0;
}

static void type_of(const item_t* it, char* buf, int cap) {
    if (it->is_dir) kstrlcpy(buf, "File folder", (size_t)cap);
    else fileicon_type_name(item_name(it), buf, cap);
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
    if (!c) c = strcasecmp(item_name(a), item_name(b));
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

static void scan(void) {
    /* (not on the GUI's 16 KiB task stack: from the heap, for the scan) */
    int* d = (int*)kmalloc(FS_LIST_MAX * sizeof(int));
    int* f = (int*)kmalloc(FS_LIST_MAX * sizeof(int));
    if (!d || !f) { kfree(d); kfree(f); g_count = 0; g_sel = g_hover = -1; clamp_scroll(); return; }
    int nd = fs_list_dirs(g_path, d, FS_LIST_MAX);
    if (nd < 0) {                       /* folder vanished: go home */
        kstrlcpy(g_path, HOME, sizeof(g_path));
        nd = fs_list_dirs(g_path, d, FS_LIST_MAX);
        if (nd < 0) { kstrlcpy(g_path, "/", sizeof(g_path)); nd = fs_list_dirs(g_path, d, FS_LIST_MAX); }
    }
    int nf = fs_list_files(g_path, f, FS_LIST_MAX);
    if (nd > FS_LIST_MAX) nd = FS_LIST_MAX;
    if (nf > FS_LIST_MAX) nf = FS_LIST_MAX;
    g_count = 0;
    /* names starting with a dot are hidden (settings, the Recycle Bin's
     * folder), like Windows' hidden files - unless Organize shows them */
    for (int i = 0; i < nd && g_count < MAX_ITEMS; i++) {
        item_t it = { 1, d[i] };
        if (item_name(&it)[0] == '.' && !g_show_hidden) continue;
        if (matches(item_name(&it), g_search)) g_items[g_count++] = it;
    }
    for (int i = 0; i < nf && g_count < MAX_ITEMS; i++) {
        item_t it = { 0, f[i] };
        if (item_name(&it)[0] == '.' && !g_show_hidden) continue;
        if (matches(item_name(&it), g_search)) g_items[g_count++] = it;
    }
    kfree(d);
    kfree(f);
    for (int i = 1; i < g_count; i++) {             /* insertion sort: a few hundred at most */
        item_t t = g_items[i];
        int j = i - 1;
        while (j >= 0 && before(&t, &g_items[j])) { g_items[j + 1] = g_items[j]; j--; }
        g_items[j + 1] = t;
    }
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
    if (fs_find_dir(p) < 0) fs_mkdir(p);
    go(p);
}

/* ── public API ───────────────────────────────────────────────────── */

static void explorer_open_inner(const char* path) {
    g_open = 1;
    g_win.dragging = g_win.resizing = 0;
    win_place_new(&g_win);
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
    g_win.dragging = g_win.resizing = 0;
    drop_thumb();
    g_gen++;
}

int explorer_is_open(void) { return g_open; }

int explorer_contains(int mx, int my) {
    return g_open && inside(mx, my, g_x, g_y, WIN_W, WIN_H);
}

uint32_t explorer_signature(void) {
    if (!g_open) return 0;
    /* files changed by a terminal meanwhile show up too */
    return g_gen * 2654435761u ^ fs_used_files() * 40503u ^ fs_used_dirs() * 977u ^
           fs_ram_used_bytes() ^ (uint32_t)(g_x << 16 | g_y) ^ (uint32_t)(g_win.w << 20 | g_win.h << 8) ^
           (uint32_t)(timer_ms() / 500) * (uint32_t)(g_search_focus || g_addr_edit || 0);   /* (the caret blinks) */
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
static char g_rt_msg[160];                 /* an install's own message (RT_INSTALL) */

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

static void rt_done(void* ctx, int allowed) {
    (void)ctx;
    int n = g_rt_n, done = 0;
    char msg[112], err[64];
    g_rt_asking = 0;
    if (!allowed) {
        g_rt_n = 0;
        set_status_c("Not allowed: an administrator's permission is needed", 1);
        return;
    }
    fileops_as_admin(1);
    const fs_cred_t* oc = fs_cred_swap(NULL);           /* (the system's rights, for these steps only) */
    for (int i = 0; i < n; i++) {
        rt_step_t* t = &g_rt[i];
        int ok = 0;
        switch (t->kind) {
        case RT_MKDIR:  ok = fs_find_dir(t->a) >= 0 || fs_mkdir(t->a) >= 0; break;
        case RT_MKFILE: ok = fs_find_file(t->a) >= 0 || fs_write_path(t->a, "", 0) >= 0; break;
        case RT_TRASH:  ok = trash_put(t->a) == 0; break;
        case RT_DELETE: ok = fileops_delete(t->a) == 0; break;
        case RT_DELSRC: ok = fs_find_dir(t->a) < 0 && fs_find_file(t->a) < 0 ? 1 : fileops_delete(t->a) == 0; break;
        case RT_RENAME: ok = fs_find_file(t->b) < 0 && fs_find_dir(t->b) < 0 && fs_move(t->a, t->b) >= 0; break;
        case RT_XFER:   ok = fileops_transfer(t->a, t->b, t->copy, NULL, 0, err, sizeof(err)) == 0; break;
        case RT_INSTALL: ok = pkg_install(t->a, g_rt_msg, sizeof(g_rt_msg)) == 0; break;
        }
        done += ok;
    }
    fs_cred_swap(oc);
    fileops_as_admin(0);
    g_rt_n = 0;
    drop_thumb();
    scan();
    if (n == 1 && g_rt[0].kind == RT_INSTALL) {           /* the package manager's own words */
        if (done) kstrlcpy(msg, g_rt_msg, sizeof(msg));
        else ksnprintf(msg, sizeof(msg), "Not installed: %s", g_rt_msg);
    } else if (done == n) ksnprintf(msg, sizeof(msg), "Done as administrator (%d item%s)", n, n == 1 ? "" : "s");
    else ksnprintf(msg, sizeof(msg), "%d of %d could not be done, even as administrator", n - done, n);
    set_status_c(msg, done < n);
}

/* after an action: ask for what was refused (1 if it asks) */
static int rt_ask(const char* what) {
    if (!g_rt_n || g_rt_asking) return 0;
    g_rt_asking = 1;
    set_status_c("Permission denied - asking an administrator...", 1);
    elevate_ask_async(session_uid(), "Files", what, rt_done, NULL);
    return 1;
}

static void new_folder(void) {
    char name[FS_NAME_LEN], path[FS_PATH_LEN];
    g_search[0] = 0;
    for (int n = 1; n < 100; n++) {
        if (n == 1) kstrlcpy(name, "New folder", sizeof(name));
        else ksnprintf(name, sizeof(name), "New folder (%d)", n);
        child_path(name, path, sizeof(path));
        if (fs_find_dir(path) >= 0 || fs_find_file(path) >= 0) continue;
        if (fs_mkdir(path) < 0) {
            if (fs_perm_error()) { rt_add(RT_MKDIR, path, NULL, 0); rt_ask("create a folder here"); return; }
            set_status_c("Could not create the folder", 1);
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
    char cwd[FS_PATH_LEN], msg[112];
    fs_cwd_path(cwd, sizeof(cwd));
    for (int i = 0; i < n; i++) {
        size_t pl = strlen(paths[i]);
        if (strncmp(cwd, paths[i], pl) == 0 && (cwd[pl] == '\0' || cwd[pl] == '/')) continue;   /* a terminal is in it */
        if (trash_put(paths[i]) == 0) done++;
        else if (fs_perm_error() || fileops_failed_perm()) rt_add(RT_TRASH, paths[i], NULL, 0);
    }
    drop_thumb();
    g_sel = -1;
    scan();
    if (done < n && rt_ask("delete files that belong to the system")) return;
    if (done == 1 && n == 1) ksnprintf(msg, sizeof(msg), "\"%s\" is in the Recycle Bin", fileops_base(paths[0]));
    else ksnprintf(msg, sizeof(msg), "%d item%s moved to the Recycle Bin%s", done, done == 1 ? "" : "s", done < n ? " (some could not be)" : "");
    set_status_c(msg, done < n);
}

static void delete_for_good(void) {
    if (nmarked() > 1) {
        static char paths[64][FS_PATH_LEN];
        int n = marked_paths(paths, 64);
        char msg[112];
        if (!g_confirm_delete) {
            g_confirm_delete = 1;
            ksnprintf(msg, sizeof(msg), "Delete these %d items for good? Press Delete again (Esc: no)", n);
            set_status_c(msg, 1);
            return;
        }
        g_confirm_delete = 0;
        for (int i = 0; i < n; i++)
            if (fileops_delete(paths[i]) != 0 && fs_perm_error()) rt_add(RT_DELETE, paths[i], NULL, 0);
        drop_thumb();
        g_sel = -1;
        scan();
        if (rt_ask("delete files that belong to the system")) return;
        ksnprintf(msg, sizeof(msg), "Deleted %d items", n);
        set_status(msg);
        return;
    }
    char name[FS_NAME_LEN], path[FS_PATH_LEN], cwd[FS_PATH_LEN], msg[112];
    kstrlcpy(name, item_name(&g_items[g_sel]), sizeof(name));
    child_path(name, path, sizeof(path));
    if (!g_confirm_delete) {
        g_confirm_delete = 1;
        ksnprintf(msg, sizeof(msg), "Delete \"%s\"%s for good? Press Delete again (Esc: no)", name,
                  g_items[g_sel].is_dir ? " and all it contains" : "");
        set_status_c(msg, 1);
        return;
    }
    g_confirm_delete = 0;
    if (g_items[g_sel].is_dir) {
        /* the shells' working directory (or a parent of it) stays */
        fs_cwd_path(cwd, sizeof(cwd));
        size_t pl = strlen(path);
        if (strncmp(cwd, path, pl) == 0 && (cwd[pl] == '\0' || cwd[pl] == '/')) {
            set_status_c("That folder is a terminal's current folder - cd elsewhere first", 1);
            return;
        }
    }
    if (fileops_delete(path) != 0 && fs_perm_error()) rt_add(RT_DELETE, path, NULL, 0);
    drop_thumb();
    g_sel = -1;
    scan();
    if (rt_ask("delete a file that belongs to the system")) return;
    ksnprintf(msg, sizeof(msg), "Deleted \"%s\"", name);
    set_status(msg);
}

static void install_package(const char* path) {
    char msg[160], m2[112];
    set_status(_("Installing..."));
    if (pkg_install(path, msg, sizeof(msg)) == 0) { kstrlcpy(m2, msg, sizeof(m2)); set_status(m2); return; }
    /* /apps and /usr are the system's: an administrator's yes, then the
     * install again with the system's rights - only for a package this
     * user can read (as the app API's pkg_install) */
    int perm = fs_perm_error() &&                      /* (before anything else resets it; a write refused, not a bad package) */
               (strstr(msg, "cannot create") || strstr(msg, "cannot write") || strstr(msg, "cannot unpack"));
    int fi = fs_find_file(path);
    if (perm && fi >= 0 && fs_access_entry(0, fi, 4)) {
        rt_add(RT_INSTALL, path, NULL, 0);
        if (rt_ask("install an app")) return;
    }
    ksnprintf(m2, sizeof(m2), "Not installed: %s", msg); set_status_c(m2, 1);
}

static void play_sound(const char* path) {
    char err[80], msg[112];
    if (audio_play_wav(path, err, sizeof(err)) == 0) { ksnprintf(msg, sizeof(msg), "Playing %s", strrchr(path, '/') + 1); set_status(msg); }
    else { ksnprintf(msg, sizeof(msg), "Cannot play it: %s", err); set_status_c(msg, 1); }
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
    pkg_info_t pi;
    if (is_audio(name) && pkg_get("music", &pi) == 0) return "music";
    if ((is_video(name) || is_audio(name)) && pkg_get("mediaplayer", &pi) == 0) return "mediaplayer";
    return NULL;
}

static int open_media(const char* path, const char* name) {
    const char* app = media_app(name);
    if (!app) return 0;
    char err[96], msg[112];
    char* argv[2] = { (char*)app, (char*)path };
    if (pkg_run(app, 2, argv, 1, err, sizeof(err)) < 0) { ksnprintf(msg, sizeof(msg), "Cannot play it: %s", err); set_status_c(msg, 1); }
    else { ksnprintf(msg, sizeof(msg), "Playing %s", name); set_status(msg); }
    return 1;
}

static void set_wallpaper(const char* path, const char* name) {
    char err[80], msg[112];
    set_status(_("Setting the wallpaper..."));
    if (wallpaper_set_file(path, IMAGE_FILL, err, sizeof(err)) == 0) { ksnprintf(msg, sizeof(msg), "Wallpaper: %s", name); set_status(msg); }
    else { ksnprintf(msg, sizeof(msg), "Not a usable picture: %s", err); set_status_c(msg, 1); }
}

/* pictures open in Photos (else the Browser shows them) */
static void open_picture(const char* path, const char* name) {
    pkg_info_t pi;
    if (pkg_get("photos", &pi) == 0) {
        char err[96], msg[112];
        char* argv[2] = { (char*)"photos", (char*)path };
        if (pkg_run("photos", 2, argv, 1, err, sizeof(err)) >= 0) { ksnprintf(msg, sizeof(msg), "Opened %s", name); set_status(msg); return; }
    }
    gui_open_browser(path);
}

/* Banana Code (the built-in editor app): a folder or a file */
static int has_code(void) { pkg_info_t pi; return pkg_get("code", &pi) == 0; }
static void open_in_code(const char* path) {
    char err[96], msg[112];
    char* argv[2] = { (char*)"code", (char*)path };
    if (pkg_run("code", 2, argv, 1, err, sizeof(err)) < 0) { ksnprintf(msg, sizeof(msg), "Banana Code: %s", err); set_status_c(msg, 1); }
}

static int is_font_name(const char* name) { return has_ext(name, ".ttf") || has_ext(name, ".TTF"); }

static void install_font(const char* path) {
    char msg[112];
    int rc = settings_install_font(path, msg, sizeof(msg));
    set_status_c(msg, rc != 0);
}

static void open_item(int i) {
    if (i < 0 || i >= g_count) return;
    const item_t* it = &g_items[i];
    char path[FS_PATH_LEN];
    child_path(item_name(it), path, sizeof(path));
    if (it->is_dir) { go(path); return; }
    if (shortcut_is(item_name(it))) {                /* a shortcut: what it points to */
        char target[FS_PATH_LEN];
        if (!shortcut_read(path, target, sizeof(target)) || !gui_open_target(target))
            set_status_c("This shortcut points to something that is not there any more", 1);
        return;
    }
    if (has_ext(item_name(it), ".bpk")) { install_package(path); return; }
    if (zip_is_zip_name(item_name(it))) { extract_zip(path, item_name(it), 0); return; }
    if (open_media(path, item_name(it))) return;
    if (has_ext(item_name(it), ".wav")) { play_sound(path); return; }
    if (is_video(item_name(it))) { set_status_c("Install the Media Player app to play videos", 1); return; }
    if (has_ext(item_name(it), ".html") || has_ext(item_name(it), ".htm") || has_ext(item_name(it), ".svg")) {
        gui_open_browser(path);
        return;
    }
    if (is_image_file(it->idx)) { open_picture(path, item_name(it)); return; }
    if (is_font_name(item_name(it))) { install_font(path); return; }
    gui_open_notepad(path);          /* text: the desktop's Notepad */
}

static void terminal_at(const char* path) {
    char cmd[FS_PATH_LEN + 16];
    ksnprintf(cmd, sizeof(cmd), "cd \"%s\"\n", path);
    gui_terminal_run(cmd);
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
    char msg[112];
    if (n == 1) ksnprintf(msg, sizeof(msg), "%s \"%s\" - paste it in another folder (Ctrl+V)", cut ? "Cut" : "Copied", fileops_base(paths[0]));
    else ksnprintf(msg, sizeof(msg), "%s %d items - paste them in another folder (Ctrl+V)", cut ? "Cut" : "Copied", n);
    set_status(msg);
}

static void paste_here(void) {
    if (fileops_clip_count()) {
        char msg[112];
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
    char dst[FS_PATH_LEN], msg[112];
    child_path(base, dst, sizeof(dst));
    for (int n = 2; (fs_find_file(dst) >= 0 || fs_find_dir(dst) >= 0) && n < 100; n++) {
        char nm[FS_NAME_LEN];
        ksnprintf(nm, sizeof(nm), "%s (%d)", base, n);
        child_path(nm, dst, sizeof(dst));
    }
    char err[64];
    set_status(g_clip_cut ? "Moving..." : "Copying...");
    int ok = fileops_transfer(g_clip, g_path, !g_clip_cut, dst, sizeof(dst), err, sizeof(err)) == 0;
    if (ok) ksnprintf(msg, sizeof(msg), "%s \"%s\"", g_clip_cut ? "Moved" : "Pasted", base);
    else {
        ksnprintf(msg, sizeof(msg), "Could not %s \"%s\": %s", g_clip_cut ? "move" : "copy", base, err);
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
        if (n == 1) kstrlcpy(name, "New Text Document.txt", sizeof(name));
        else ksnprintf(name, sizeof(name), "New Text Document (%d).txt", n);
        child_path(name, path, sizeof(path));
        if (fs_find_dir(path) >= 0 || fs_find_file(path) >= 0) continue;
        if (fs_write_path(path, "", 0) < 0) {
            if (fs_perm_error()) { rt_add(RT_MKFILE, path, NULL, 0); rt_ask("create a file here"); return; }
            set_status_c("Could not create the file", 1);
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
    char from[FS_PATH_LEN], to[FS_PATH_LEN], msg[112];
    child_path(item_name(&g_items[i]), from, sizeof(from));
    child_path(g_rename, to, sizeof(to));
    if (strcmp(from, to) == 0) { set_status(""); return; }
    if (fs_find_file(to) >= 0 || fs_find_dir(to) >= 0) { set_status_c("That name is taken", 1); return; }
    int bad = fs_move(from, to) < 0;
    if (bad && fs_perm_error()) { rt_add(RT_RENAME, from, to, 0); rt_ask("rename a file that belongs to the system"); return; }
    if (bad) ksnprintf(msg, sizeof(msg), "Could not rename it%s", fs_io_error() ? " (volume error)" : "");
    else ksnprintf(msg, sizeof(msg), "Renamed to \"%s\"", g_rename);
    scan();
    select_name(g_rename);
    set_status_c(msg, bad);
}

static void eject_here(void) {
    int mnt = fs_path_mount(g_path);
    if (!mnt) return;
    char point[FS_PATH_LEN], msg[112];
    kstrlcpy(point, fs_mount_point(mnt), sizeof(point));
    go(HOME);
    if (!blockdev_eject(mnt)) fs_unmount(mnt);
    ksnprintf(msg, sizeof(msg), "%s ejected - the drive can be removed", point);
    set_status(msg);
}

/* a drive's size: "62 MB", "1.5 GB", "931 GB" */
static void drive_size(uint64_t b, char* out, int cap) {
    static const char* const U[] = { "bytes", "KB", "MB", "GB", "TB" };
    int u = 0;
    uint64_t frac = 0;
    while (b >= 1024 && u < 4) { frac = (b % 1024) * 10 / 1024; b /= 1024; u++; }
    if (u && b < 10) ksnprintf(out, (size_t)cap, "%u.%u %s", (uint32_t)b, (uint32_t)frac, U[u]);
    else ksnprintf(out, (size_t)cap, "%u %s", (uint32_t)b, U[u]);
}

static void drive_label(int mnt, char* out, int cap, fileicon_t* icon);

static void properties(void) {
    char msg[112], size[24], type[40];
    if (g_sel < 0) {
        int nd = 0, nf = 0;
        uint32_t bytes = 0;
        for (int i = 0; i < g_count; i++) { if (g_items[i].is_dir) nd++; else { nf++; bytes += item_size(&g_items[i]); } }
        human_size(bytes, size, sizeof(size));
        int mnt = fs_path_mount(g_path);
        uint64_t total = 0, avail = 0;
        if (mnt && !strcmp(fs_mount_point(mnt), g_path) && volume_space(mnt, &total, &avail)) {
            /* a drive: what it holds, its filesystem, size and free space */
            char lab[48], tot[24], fr[24];
            fileicon_t ic;
            drive_label(mnt, lab, sizeof(lab), &ic);
            drive_size(total, tot, sizeof(tot));
            drive_size(avail, fr, sizeof(fr));
            ksnprintf(msg, sizeof(msg), "%s: %s, %s free of %s", lab, volume_fs_name(mnt), fr, tot);
        } else {
            ksnprintf(msg, sizeof(msg), "%s: %d folders, %d files, %s", g_path, nd, nf, size);
        }
    } else {
        const item_t* it = &g_items[g_sel];
        type_of(it, type, sizeof(type));
        if (it->is_dir) {
            char path[FS_PATH_LEN];
            int d[1], f[1];
            child_path(item_name(it), path, sizeof(path));
            int n = fs_list_dirs(path, d, 1) + fs_list_files(path, f, 1);
            ksnprintf(msg, sizeof(msg), "%s: %s, %d item%s", item_name(it), type, n, n == 1 ? "" : "s");
        } else {
            fs_file_t* f = fs_file_info(it->idx);
            human_size(f->size, size, sizeof(size));
            ksnprintf(msg, sizeof(msg), "%s: %s, %s (%u bytes)%s%s", f->name, type, size, f->size, f->mnt ? ", on " : "", f->mnt ? fs_mount_point(f->mnt) : "");
        }
    }
    set_status(msg);
}

/* ── ZIP archives (kernel/zip.c) ──────────────────────────────────── */

/* a name in this folder that is not taken: "name", "name (2)"... + ext */
static void free_name(const char* stem, const char* ext, char* path, int cap) {
    char nm[FS_NAME_LEN];
    for (int n = 1; n < 1000; n++) {
        if (n == 1) ksnprintf(nm, sizeof(nm), "%s%s", stem, ext);
        else ksnprintf(nm, sizeof(nm), "%s (%d)%s", stem, n, ext);
        child_path(nm, path, cap);
        if (fs_find_file(path) < 0 && fs_find_dir(path) < 0) return;
    }
}

/* "photos.zip" -> "photos", "notes.txt" -> "notes" (a folder keeps its whole name) */
static void stem_of(const char* name, int is_dir, char* out, int cap) {
    kstrlcpy(out, name, (size_t)cap);
    char* dot = is_dir ? NULL : strrchr(out, '.');
    if (dot && dot != out) *dot = 0;
}

/* here: into this folder; else into a new folder named after the archive, opened after */
static void extract_zip(const char* path, const char* name, int here) {
    char dest[FS_PATH_LEN], stem[FS_NAME_LEN], err[FS_PATH_LEN + 80], msg[160];
    zip_stats_t st;
    if (here) kstrlcpy(dest, g_path, sizeof(dest));
    else { stem_of(name, 0, stem, sizeof(stem)); free_name(stem, "", dest, sizeof(dest)); }
    set_status(_("Extracting..."));
    int rc = zip_extract(path, dest, 0, NULL, NULL, &st, err, sizeof(err));
    if (rc < 0) {
        if (!here && fs_find_dir(dest) >= 0 && !st.files && !st.dirs) fs_delete(dest, 1);
        scan();
        ksnprintf(msg, sizeof(msg), "Could not extract \"%s\": %s", name, err);
        set_status_c(msg, 1);
        return;
    }
    if (here) scan();
    else go(dest);
    int n = st.files;
    if (st.failed || st.skipped)
        ksnprintf(msg, sizeof(msg), "Extracted %d file%s - %d skipped, %d failed (%s)", n, n == 1 ? "" : "s", st.skipped, st.failed, err);
    else
        ksnprintf(msg, sizeof(msg), "Extracted %d file%s and %d folder%s from \"%s\"", n, n == 1 ? "" : "s", st.dirs, st.dirs == 1 ? "" : "s", name);
    set_status_c(msg, st.failed != 0);
}

/* the selected items into a new archive here, named after the one right-clicked */
static void compress_selected(void) {
    static char paths[64][FS_PATH_LEN];
    int n = marked_paths(paths, 64);
    if (!n || g_sel < 0) return;
    const char* ptrs[64];
    for (int i = 0; i < n; i++) ptrs[i] = paths[i];
    char stem[FS_NAME_LEN], zp[FS_PATH_LEN], err[FS_PATH_LEN + 80], msg[160];
    stem_of(item_name(&g_items[g_sel]), g_items[g_sel].is_dir, stem, sizeof(stem));
    free_name(stem, ".zip", zp, sizeof(zp));
    set_status(_("Compressing..."));
    zip_stats_t st;
    int rc = zip_create(zp, ptrs, n, 0, NULL, NULL, &st, err, sizeof(err));
    scan();
    if (rc < 0) { ksnprintf(msg, sizeof(msg), "Could not make the ZIP file: %s", err); set_status_c(msg, 1); return; }
    const char* zn = strrchr(zp, '/') + 1;
    select_name(zn);
    char a[24], b[24];
    human_size(st.bytes, a, sizeof(a));
    human_size(st.zbytes, b, sizeof(b));
    ksnprintf(msg, sizeof(msg), "Made \"%s\": %d file%s, %s -> %s", zn, st.files, st.files == 1 ? "" : "s", a, b);
    set_status(msg);
}

/* ── menus ────────────────────────────────────────────────────────── */

enum { M_OPEN = 1, M_EDIT, M_INSTALL, M_PLAY, M_WALLPAPER, M_COPY, M_CUT, M_PASTE, M_RENAME, M_DELETE,
       M_NEWFOLDER, M_NEWFILE, M_TERMINAL, M_REFRESH, M_USB, M_EJECT, M_PROPS, M_CLOSE, M_VIEW_DETAILS, M_VIEW_ICONS,
       M_SELECT_NONE, M_BROWSER, M_FONT, M_CODE, M_RESTORE, M_EMPTY_TRASH, M_DELETE_FOREVER, M_SELECT_ALL, M_HIDDEN,
       M_EXTRACT, M_EXTRACT_HERE, M_ZIP, M_SHORTCUT };

static void menu_cb_inner(int id, void* arg);
static void menu_cb(int id, void* arg) {
    const fs_cred_t* oc = fs_cred_swap((const fs_cred_t*)session_cred());
    menu_cb_inner(id, arg);
    fs_cred_swap(oc);
}
static void menu_cb_inner(int id, void* arg) {
    (void)arg;
    char path[FS_PATH_LEN];
    if (g_sel >= 0 && g_sel < g_count) child_path(item_name(&g_items[g_sel]), path, sizeof(path));
    else path[0] = 0;
    g_gen++;
    if (id != M_DELETE && id != M_EMPTY_TRASH && id != M_DELETE_FOREVER) g_confirm_delete = 0;
    switch (id) {
    case M_OPEN: if (g_sel >= 0) open_item(g_sel); break;
    case M_EDIT: if (path[0]) gui_open_notepad(path); break;
    case M_BROWSER: if (path[0]) gui_open_browser(path); break;
    case M_INSTALL: if (path[0]) install_package(path); break;
    case M_PLAY: if (path[0] && g_sel >= 0 && !open_media(path, item_name(&g_items[g_sel]))) play_sound(path); break;
    case M_WALLPAPER: if (path[0]) set_wallpaper(path, item_name(&g_items[g_sel])); break;
    case M_FONT: if (path[0]) install_font(path); break;
    case M_CODE: if (path[0]) open_in_code(path); break;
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
        if (g_sel >= 0 && g_sel < g_count && gui_desktop_shortcut(item_name(&g_items[g_sel]), path) == 0) set_status(_("A shortcut is on the desktop"));
        break;
    case M_CLOSE: explorer_close(); break;
    case M_VIEW_DETAILS: g_view_icons = 0; g_scroll = 0; break;
    case M_VIEW_ICONS: g_view_icons = 1; g_scroll = 0; break;
    case M_SELECT_NONE: g_sel = -1; memset(g_mark, 0, sizeof(g_mark)); break;
    case M_HIDDEN: g_show_hidden = !g_show_hidden; scan(); set_status(g_show_hidden ? "Hidden items are shown" : "Hidden items are hidden"); break;
    case M_SELECT_ALL: for (int i = 0; i < g_count; i++) g_mark[i] = 1; if (g_sel < 0 && g_count) g_sel = 0; break;
    case M_DELETE_FOREVER: g_confirm_delete = 1; delete_for_good(); break;
    case M_RESTORE: {
        static char paths[64][FS_PATH_LEN];
        int n = marked_paths(paths, 64), done = 0;
        for (int i = 0; i < n; i++) if (trash_restore(paths[i]) == 0) done++;
        g_sel = -1;
        scan();
        char msg[112];
        ksnprintf(msg, sizeof(msg), "Restored %d item%s to where %s came from", done, done == 1 ? "" : "s", done == 1 ? "it" : "they");
        set_status(msg);
        break;
    }
    case M_EMPTY_TRASH: {
        if (!g_confirm_delete) { g_confirm_delete = 2; set_status_c("Empty the Recycle Bin for good? Choose it again to confirm", 1); break; }
        g_confirm_delete = 0;
        int n = trash_empty();
        g_sel = -1;
        scan();
        char msg[112];
        ksnprintf(msg, sizeof(msg), "Emptied the Recycle Bin (%d item%s)", n, n == 1 ? "" : "s");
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
            items[n++] = (ctx_item_t){ "Restore", M_RESTORE, 0 };
            items[n++] = (ctx_item_t){ CTX_SEP, 0, 0 };
            items[n++] = (ctx_item_t){ "Delete for good", M_DELETE_FOREVER, 0 };
            items[n++] = (ctx_item_t){ "Properties", M_PROPS, 0 };
        } else {
            items[n++] = (ctx_item_t){ "Empty Recycle Bin", M_EMPTY_TRASH, g_count == 0 };
            items[n++] = (ctx_item_t){ "Select all", M_SELECT_ALL, g_count == 0 };
            items[n++] = (ctx_item_t){ "Refresh", M_REFRESH, 0 };
        }
        g_gen++;
        ctxmenu_open(mx, my, items, n, menu_cb, NULL);
        return;
    }
    if (row >= 0 && nmarked() > 1 && is_marked(row)) {     /* several: what applies to them all */
        g_sel = row;
        char t[40];
        ksnprintf(t, sizeof(t), "%d items selected", nmarked());
        items[n++] = (ctx_item_t){ t, 0, 1 };
        items[n++] = (ctx_item_t){ CTX_SEP, 0, 0 };
        items[n++] = (ctx_item_t){ "Cut", M_CUT, 0 };
        items[n++] = (ctx_item_t){ "Copy", M_COPY, 0 };
        items[n++] = (ctx_item_t){ "Compress to ZIP file", M_ZIP, 0 };
        items[n++] = (ctx_item_t){ CTX_SEP, 0, 0 };
        items[n++] = (ctx_item_t){ "Delete", M_DELETE, 0 };
        g_gen++;
        ctxmenu_open(mx, my, items, n, menu_cb, NULL);
        return;
    }
    if (row >= 0) {
        mark_only(row);
        g_confirm_delete = 0;
        const item_t* it = &g_items[row];
        const char* name = item_name(it);
        items[n++] = (ctx_item_t){ "Open", M_OPEN, 0 };
        if (!it->is_dir) {
            if (has_ext(name, ".bpk")) items[n++] = (ctx_item_t){ "Install app", M_INSTALL, 0 };
            if (zip_is_zip_name(name)) {
                items[n++] = (ctx_item_t){ "Extract to a folder", M_EXTRACT, 0 };
                items[n++] = (ctx_item_t){ "Extract here", M_EXTRACT_HERE, 0 };
            }
            if (has_ext(name, ".wav") || media_app(name)) items[n++] = (ctx_item_t){ "Play", M_PLAY, 0 };
            if (is_image_file(it->idx)) items[n++] = (ctx_item_t){ "Set as desktop background", M_WALLPAPER, 0 };
            if (is_font_name(name)) items[n++] = (ctx_item_t){ "Install font", M_FONT, 0 };
            if (has_ext(name, ".html") || has_ext(name, ".htm") || has_ext(name, ".svg") || is_image_file(it->idx))
                items[n++] = (ctx_item_t){ "Open in Browser", M_BROWSER, 0 };
            items[n++] = (ctx_item_t){ "Edit in Notepad", M_EDIT, 0 };
            if (has_code()) items[n++] = (ctx_item_t){ "Open in Banana Code", M_CODE, 0 };
        } else {
            items[n++] = (ctx_item_t){ "Open in a terminal", M_TERMINAL, 0 };
            if (has_code()) items[n++] = (ctx_item_t){ "Open in Banana Code", M_CODE, 0 };
        }
        items[n++] = (ctx_item_t){ CTX_SEP, 0, 0 };
        items[n++] = (ctx_item_t){ "Cut", M_CUT, 0 };
        items[n++] = (ctx_item_t){ "Copy", M_COPY, 0 };
        if (!(!it->is_dir && zip_is_zip_name(name))) items[n++] = (ctx_item_t){ "Compress to ZIP file", M_ZIP, 0 };
        items[n++] = (ctx_item_t){ CTX_SEP, 0, 0 };
        items[n++] = (ctx_item_t){ "Delete", M_DELETE, 0 };
        items[n++] = (ctx_item_t){ "Rename", M_RENAME, 0 };
        items[n++] = (ctx_item_t){ "Create shortcut on desktop", M_SHORTCUT, 0 };
        items[n++] = (ctx_item_t){ CTX_SEP, 0, 0 };
        items[n++] = (ctx_item_t){ "Properties", M_PROPS, 0 };
    } else {
        g_sel = -1;
        items[n++] = (ctx_item_t){ g_view_icons ? "View: Details" : "View: Large icons", g_view_icons ? M_VIEW_DETAILS : M_VIEW_ICONS, 0 };
        items[n++] = (ctx_item_t){ "Refresh", M_REFRESH, 0 };
        items[n++] = (ctx_item_t){ CTX_SEP, 0, 0 };
        items[n++] = (ctx_item_t){ "Paste", M_PASTE, g_clip[0] == 0 && fileops_clip_count() == 0 };
        items[n++] = (ctx_item_t){ "Select all", M_SELECT_ALL, g_count == 0 };
        items[n++] = (ctx_item_t){ CTX_SEP, 0, 0 };
        items[n++] = (ctx_item_t){ "New folder", M_NEWFOLDER, 0 };
        items[n++] = (ctx_item_t){ "New text document", M_NEWFILE, 0 };
        items[n++] = (ctx_item_t){ "Open a terminal here", M_TERMINAL, 0 };
        items[n++] = (ctx_item_t){ CTX_SEP, 0, 0 };
        if (fs_path_mount(g_path)) items[n++] = (ctx_item_t){ "Eject this drive", M_EJECT, 0 };
        items[n++] = (ctx_item_t){ "Properties", M_PROPS, 0 };
    }
    g_gen++;
    ctxmenu_open(mx, my, items, n, menu_cb, NULL);
}

static void organize_menu(int mx, int my) {
    ctx_item_t items[CTX_MAX_ITEMS];
    int n = 0, none = g_sel < 0;
    items[n++] = (ctx_item_t){ "Cut", M_CUT, none };
    items[n++] = (ctx_item_t){ "Copy", M_COPY, none };
    items[n++] = (ctx_item_t){ "Paste", M_PASTE, g_clip[0] == 0 };
    items[n++] = (ctx_item_t){ CTX_SEP, 0, 0 };
    items[n++] = (ctx_item_t){ "Select none", M_SELECT_NONE, none };
    items[n++] = (ctx_item_t){ CTX_SEP, 0, 0 };
    items[n++] = (ctx_item_t){ "Delete", M_DELETE, none };
    items[n++] = (ctx_item_t){ "Rename", M_RENAME, none };
    items[n++] = (ctx_item_t){ "New text document", M_NEWFILE, 0 };
    items[n++] = (ctx_item_t){ CTX_SEP, 0, 0 };
    items[n++] = (ctx_item_t){ "Properties", M_PROPS, 0 };
    items[n++] = (ctx_item_t){ "Refresh", M_REFRESH, 0 };
    items[n++] = (ctx_item_t){ CTX_SEP, 0, 0 };
    items[n++] = (ctx_item_t){ "Close", M_CLOSE, 0 };
    items[n++] = (ctx_item_t){ g_show_hidden ? "Hide hidden items" : "Show hidden items", M_HIDDEN, 0 };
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
    *size_x = w - 86;
    *type_x = *size_x - 150;
    if (*type_x < 160) *type_x = 160;
    *date_x = *type_x - 144;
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

/* "USB stick", "SATA disk"... for a drive without a volume label */
static const char* kind_name(const char* kind) {
    if (!strcmp(kind, "usb")) return "USB stick";
    if (!strcmp(kind, "sd")) return "SD card";
    if (!strcmp(kind, "mmc")) return "eMMC storage";
    if (!strcmp(kind, "scsi")) return "SCSI disk";
    if (!strcmp(kind, "nvme")) return "NVMe disk";
    if (!strcmp(kind, "virtio")) return "Virtual disk";
    if (!strcmp(kind, "sata")) return "SATA disk";
    if (!strcmp(kind, "ide")) return "IDE disk";
    return "Drive";
}

/* "DATA (sata2)": the volume's label (else what the drive is), then its folder */
static void drive_label(int mnt, char* out, int cap, fileicon_t* icon) {
    char line[160], label[40] = "";
    if (volume_describe(mnt, line, sizeof(line))) {
        const char* q = strchr(line, '"');
        const char* e = q ? strchr(q + 1, '"') : NULL;
        if (q && e && e > q + 1) {
            int n = (int)(e - q - 1);
            if (n >= (int)sizeof(label)) n = (int)sizeof(label) - 1;
            memcpy(label, q + 1, (size_t)n);
            label[n] = 0;
            while (n && label[n - 1] == ' ') label[--n] = 0;
        }
    }
    blockdev_t* bd = blockdev_of_mount(mnt, NULL);
    *icon = bd && (!strcmp(bd->kind, "usb") || !strcmp(bd->kind, "sd")) ? FI_USB : FI_DISK;
    const char* point = fs_mount_point(mnt);
    const char* base = strrchr(point, '/');
    base = base ? base + 1 : point;
    ksnprintf(out, (size_t)cap, "%s (%s)", label[0] ? label : kind_name(bd ? bd->kind : ""), base);
}

static char g_place_path[NBASE][FS_PATH_LEN];   /* (the home's places: the logged-in user's) */
static char g_home_label[40];

static void build_places(void) {
    int n = 0, nd = 0;
    for (int i = 0; i < NBASE; i++) {
        g_places[n++] = BASE_PLACES[i];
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
        for (int m = 1; m <= FS_MAX_MOUNTS && nd < FS_MAX_MOUNTS; m++) {
            const char* point = fs_mount_point(m);
            if (!point[0]) continue;
            fileicon_t icon;
            drive_label(m, g_drive_label[nd], sizeof(g_drive_label[nd]), &icon);
            kstrlcpy(g_drive_path[nd], point, sizeof(g_drive_path[nd]));
            g_places[n++] = (place_t){ g_drive_label[nd], icon, g_drive_path[nd], 0 };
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
    if (!strcmp(p->path, TRASH_FILES)) { fs_mkdir_p(TRASH_FILES); fs_mkdir_p(TRASH_INFO); go(TRASH_FILES); return; }
    if (strncmp(p->path, HOME, strlen(HOME)) == 0 && p->path[strlen(HOME)] == '/') go_library(p->path + strlen(HOME) + 1);
    else go(p->path);
}

/* the toolbar's controls (relative x, y, w, h) */
enum { T_BACK = 0, T_FWD, T_ADDR, T_SEARCH, T_ORGANIZE, T_NEWFOLDER, T_TERMINAL, T_UP, T_DETAILS, T_ICONS, T_COUNT };
static void tool_rect(int t, int* x, int* y, int* w, int* h) {
    int sw = WIN_W < 640 ? 150 : 190;
    switch (t) {
    case T_BACK:      *x = 8;  *y = NAVBAR_Y + 4; *w = 24; *h = 22; break;
    case T_FWD:       *x = 34; *y = NAVBAR_Y + 4; *w = 24; *h = 22; break;
    case T_ADDR:      *x = 64; *y = NAVBAR_Y + 4; *w = WIN_W - 64 - sw - 14; *h = 22; break;
    case T_SEARCH:    *x = WIN_W - sw - 8; *y = NAVBAR_Y + 4; *w = sw; *h = 22; break;
    case T_ORGANIZE:  *x = 8;   *y = CMD_Y + 2; *w = 84; *h = 22; break;
    case T_NEWFOLDER: *x = 96;  *y = CMD_Y + 2; *w = 88; *h = 22; break;
    case T_TERMINAL:  *x = 188; *y = CMD_Y + 2; *w = 136; *h = 22; break;
    case T_UP:        *x = 328; *y = CMD_Y + 2; *w = 32; *h = 22; break;
    case T_DETAILS:   *x = WIN_W - 132; *y = CMD_Y + 2; *w = 64; *h = 22; break;
    case T_ICONS:     *x = WIN_W - 66;  *y = CMD_Y + 2; *w = 58; *h = 22; break;
    }
}
static int tool_at(int mx, int my) {
    for (int t = 0; t < T_COUNT; t++) {
        int x, y, w, h;
        tool_rect(t, &x, &y, &w, &h);
        if (t == T_TERMINAL && WIN_W < 600) continue;
        if (inside(mx, my, g_x + x, g_y + y, w, h)) return t;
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
    kstrlcpy(g_crumb[0].label, "This PC", sizeof(g_crumb[0].label));
    g_ncrumb = 1;
    if (!strcmp(g_path, TRASH_FILES)) {
        kstrlcpy(g_crumb[1].path, TRASH_FILES, FS_PATH_LEN);
        kstrlcpy(g_crumb[1].label, "Recycle Bin", sizeof(g_crumb[0].label));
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

static void explorer_key_inner(char c) {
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
            if (fs_find_dir(p) >= 0 || strcmp(p, "/") == 0) go(p);
            else {
                char msg[112];
                ksnprintf(msg, sizeof(msg), "Cannot find \"%s\" - check the spelling", g_addr);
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

static void explorer_fkey_inner(int k) {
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

static void explorer_click_inner(int mx, int my) {
    if (!explorer_contains(mx, my)) return;
    int lx = mx - g_x, ly = my - g_y;
    g_gen++;

    if (ly < TITLE_H + 2) {
        int b = win_button_press(&g_win, 4, 12, mx, my);
        if (b == WIN_BTN_CLOSE) { explorer_close(); return; }
        if (b) return;
        win_title_press(&g_win, mx, my);
        return;
    }
    if (win_grip_press(&g_win, mx, my)) return;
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
        int keep = g_sel >= 0 ? g_items[g_sel].idx * 2 + g_items[g_sel].is_dir : -1;
        scan();
        for (int i = 0; i < g_count; i++) if (g_items[i].idx * 2 + g_items[i].is_dir == keep) g_sel = i;
        return;
    }

    /* scrollbar: arrows, then the track pages */
    int sbx = cx + content_w() - SB_W;
    int top = list_top(), bot = BODY_Y + body_h();
    if (lx >= sbx && lx < sbx + SB_W && ly >= top && ly < bot) {
        if (ly < top + SB_W) g_scroll--;
        else if (ly >= bot - SB_W) g_scroll++;
        else g_scroll += (ly < (top + bot) / 2) ? -(content_rows() - 1) : content_rows() - 1;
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

static void explorer_mouse_inner(int mx, int my, int left) {
    if (win_mouse(&g_win, mx, my, left)) { g_gen++; clamp_scroll(); return; }
    if (!g_open) return;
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
            /* it moved: a drag of what is selected (the desktop carries it) */
            static char paths[64][FS_PATH_LEN];
            int n = marked_paths(paths, 64);
            g_press = -1;
            if (n) gui_drag_begin(paths, n, GUI_DRAG_FILES);
            g_gen++;
        }
        return;
    }
    int over = explorer_contains(mx, my);
    int h = over ? item_at(mx, my) : -2;
    int hn = over ? place_at(mx, my) : -1;
    int ht = over ? tool_at(mx, my) : -1;
    if (h < 0) h = -1;
    if (h != g_hover || hn != g_hover_nav || ht != g_hover_tool) {
        g_hover = h; g_hover_nav = hn; g_hover_tool = ht;
        g_gen++;
    }
}

/* ── drawing ──────────────────────────────────────────────────────── */

static void make_thumb(int fidx) {
    drop_thumb();
    g_thumb_for = fidx;
    fs_file_t* f = fs_get_file(fidx);
    image_t img;
    char err[64];
    fs_pin(fidx);
    int bad = image_decode((const uint8_t*)f->content, f->size, &img, err, sizeof(err)) != 0;
    fs_unpin(fidx);
    if (bad) return;
    g_thumb = (uint32_t*)kmalloc(THUMB * THUMB * 4);
    if (g_thumb) image_render(&img, g_thumb, THUMB, THUMB, IMAGE_FIT, C_DET);
    image_free(&img);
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

/* a little round button with an arrow (back / forward) */
static void round_button(int x, int y, int w, int h, int enabled, int hover, int dir) {
    uint32_t fill = !enabled ? TCL(0xDCE5F1) : hover ? TCL(0xB9D9FB) : TCL(0xE9F1FB);
    uint32_t edge = enabled ? TCL(0x6E8DB5) : TCL(0xAFC1D7);
    gfx_fill_rect(x + 2, y, w - 4, h, edge);
    gfx_fill_rect(x, y + 2, w, h - 4, edge);
    gfx_fill_rect(x + 1, y + 1, w - 2, h - 2, edge);
    gfx_fill_rect(x + 2, y + 1, w - 4, h - 2, fill);
    gfx_fill_rect(x + 1, y + 2, w - 2, h - 4, fill);
    uint32_t a = enabled ? TCL(0x2A4E7E) : TCL(0x98AABF);
    int cx = x + w / 2, cy = y + h / 2;
    for (int i = 0; i < 5; i++) {                           /* an arrow head and shaft */
        int ax = dir < 0 ? cx - 4 + i : cx + 4 - i;
        gfx_fill_rect(ax, cy - i, 1, 2 * i + 1, a);
    }
    if (dir < 0) gfx_fill_rect(cx, cy - 1, 5, 3, a);
    else gfx_fill_rect(cx - 4, cy - 1, 5, 3, a);
}

/* a flat command-bar button: highlighted under the pointer */
static void cmd_button(int t, const char* label, int pressed) {
    int x, y, w, h;
    tool_rect(t, &x, &y, &w, &h);
    x += g_x; y += g_y;
    if (pressed) frame(x, y, w, h, TCL(0xC4DDF6), TCL(0x7DA2CE));
    else if (g_hover_tool == t) frame(x, y, w, h, TCL(0xE3EFFC), TCL(0xA9C6EA));
    /* a menu button: its label, then a small drop-down arrow */
    int arrow = t == T_ORGANIZE;
    int tw = gfx_text_width(label) + (arrow ? 10 : 0);
    int tx = x + (w - tw) / 2;
    gfx_draw_text(tx, y + 7, label, C_TEXT, pressed ? TCL(0xC4DDF6) : g_hover_tool == t ? TCL(0xE3EFFC) : C_CMD);
    if (arrow) {
        int ax = tx + gfx_text_width(label) + 4, ay = y + 10;
        for (int r = 0; r < 3; r++) gfx_fill_rect(ax + r, ay + r, 5 - 2 * r, 1, C_TEXT);
    }
}

static void draw_toolbars(void) {
    int x = g_x, y = g_y;
    gradient(x + 3, y + NAVBAR_Y, WIN_W - 6, NAVBAR_H, C_NAVBAR, C_NAVBAR2);
    round_button(x + 8, y + NAVBAR_Y + 4, 24, 22, g_nback > 0, g_hover_tool == T_BACK, -1);
    round_button(x + 34, y + NAVBAR_Y + 4, 24, 22, g_nfwd > 0, g_hover_tool == T_FWD, 1);

    /* the address bar: a folder icon, then the breadcrumb (or the path being typed) */
    int ax, ay, aw, ah;
    tool_rect(T_ADDR, &ax, &ay, &aw, &ah);
    ax += x; ay += y;
    frame(ax, ay, aw, ah, C_WHITE, g_addr_edit ? TCL(0x3C7FB1) : C_BOX_B);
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
            int hov = 0;
            uint32_t bg = C_WHITE;
            (void)hov;
            gfx_draw_text(cx0 + 4, ay + 7, g_crumb[i].label, C_TEXT, bg);
            if (i < g_ncrumb - 1) {                       /* the little arrow between parts */
                int sx = x + g_crumb[i].x1 + 3;
                for (int k = 0; k < 4; k++) gfx_fill_rect(sx + k, ay + 7 + k, 1, 8 - 2 * k, C_DIM);
            }
        }
    }

    /* the search box */
    int sx, sy, sw, sh;
    tool_rect(T_SEARCH, &sx, &sy, &sw, &sh);
    sx += x; sy += y;
    frame(sx, sy, sw, sh, C_WHITE, g_search_focus ? TCL(0x3C7FB1) : C_BOX_B);
    fileicon_draw(FI_SEARCH, sx + sw - 20, sy + 3, 16);
    int cols = (sw - 30) / 8;
    if (g_search[0] || g_search_focus) {
        draw_clip(sx + 6, sy + 7, g_search, cols, C_TEXT, C_WHITE);
        if (g_search_focus && (timer_ms() / 500) % 2 == 0) {
            int n = (int)strlen(g_search);
            if (n > cols) n = cols;
            gfx_fill_rect(sx + 6 + n * 8, sy + 4, 1, 14, C_TEXT);
        }
    } else {
        char ph[64];
        ksnprintf(ph, sizeof(ph), "Search %s", g_thispc ? "This PC" : strcmp(g_path, "/") == 0 ? "Local Disk" : !strcmp(g_path, TRASH_FILES) ? "Recycle Bin" : base_name(g_path));
        draw_clip(sx + 6, sy + 7, ph, cols, TCL(0x8C99A8), C_WHITE);
    }

    /* the command bar */
    gradient(x + 3, y + CMD_Y, WIN_W - 6, CMD_H, C_CMD, C_CMD2);
    gfx_fill_rect(x + 3, y + CMD_Y + CMD_H - 1, WIN_W - 6, 1, C_LINE);
    cmd_button(T_ORGANIZE, "Organize", 0);
    cmd_button(T_NEWFOLDER, "New folder", 0);
    if (WIN_W >= 600) cmd_button(T_TERMINAL, "Open in terminal", 0);
    cmd_button(T_UP, "Up", 0);
    cmd_button(T_DETAILS, "Details", !g_view_icons);
    cmd_button(T_ICONS, "Icons", g_view_icons);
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
    frame(x, y, w, 18, C_WHITE, TCL(0x3C7FB1));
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
    const char* hdr[4] = { "Name", "Date modified", "Type", "Size" };
    int hx[4] = { 0, date_x, type_x, size_x };
    for (int c = 0; c < 4; c++) {
        if (hx[c] < 0) continue;
        gfx_draw_text(x + hx[c] + 8, y + 7, hdr[c], TCL(0x4C607A), C_WHITE);
        if (c) gfx_fill_rect(x + hx[c], y + 3, 1, HDR_H - 6, TCL(0xE5E5E5));
        if (g_sort == c) {                                  /* the sort arrow */
            int ax = x + hx[c] + 8 + gfx_text_width(hdr[c]) + 8;
            for (int k = 0; k < 4; k++) {
                int yy = g_sort_desc ? y + 9 + k : y + 12 - k;
                gfx_fill_rect(ax + k, yy, 7 - 2 * k, 1, TCL(0x869BB4));
            }
        }
    }
    int top = g_y + list_top();
    if (!g_count) {
        gfx_draw_text(x + 24, top + 10, g_search[0] ? "No items match your search." : "This folder is empty.", C_DIM, C_WHITE);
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
        char t[40];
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
        gfx_draw_text(x + 24, top + 10, g_search[0] ? "No items match your search." : "This folder is empty.", C_DIM, C_WHITE);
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
            /* the name: up to two centred lines (gfx_draw_label wraps at
             * spaces; a long name without any is cut here) */
            const char* nm = item_name(it);
            int per = (CELL_W - 8) / 7, n = (int)strlen(nm);
            if (n <= per || strchr(nm, ' ')) { gfx_draw_label(cx + CELL_W / 2, cy + 58, CELL_W - 8, nm, C_TEXT, bg); continue; }
            char l1[24], l2[24];
            int cut = per;
            for (int k = per; k > per / 2; k--) if (nm[k] == '.' || nm[k] == '-' || nm[k] == '_') { cut = k; break; }
            memcpy(l1, nm, (size_t)cut); l1[cut] = 0;
            const char* rest = nm + cut;
            if ((int)strlen(rest) > per) { memcpy(l2, rest, (size_t)(per - 2)); memcpy(l2 + per - 2, "..", 3); }
            else kstrlcpy(l2, rest, sizeof(l2));
            gfx_draw_label(cx + CELL_W / 2, cy + 58, CELL_W - 8, l1, C_TEXT, bg);
            gfx_draw_label(cx + CELL_W / 2, cy + 72, CELL_W - 8, l2, C_TEXT, bg);
        }
    }
}

static void draw_scrollbar(void) {
    int x = g_x + content_x() + content_w() - SB_W, top = g_y + list_top(), h = body_h() - (list_top() - BODY_Y);
    gfx_fill_rect(x, top, SB_W, h, TCL(0xF0F0F0));
    int lines = g_view_icons ? (g_count + per_row() - 1) / per_row() : g_count;
    /* arrows */
    for (int k = 0; k < 4; k++) {
        gfx_fill_rect(x + 7 - k, top + 5 + k, 2 * k + 1, 1, TCL(0x606060));
        gfx_fill_rect(x + 7 - k, top + h - 6 - k, 2 * k + 1, 1, TCL(0x606060));
    }
    if (lines <= content_rows()) return;
    int track = h - 2 * SB_W;
    int th = track * content_rows() / lines;
    if (th < 16) th = 16;
    int ty = top + SB_W + (track - th) * g_scroll / (max_scroll() ? max_scroll() : 1);
    frame(x + 2, ty, SB_W - 4, th, TCL(0xCDCDCD), TCL(0xA6A6A6));
}

static void draw_details_pane(void) {
    int x = g_x + 3, y = g_y + WIN_H - DET_H - 3, w = WIN_W - 6;
    gradient(x, y, w, DET_H, C_DET, C_DET);
    gfx_fill_rect(x, y, w, 1, C_LINE);
    int ix = x + 12, iy = y + 5;
    int tx = ix + THUMB + 14;
    int cols = (w - (tx - x) - 12) / 8;
    char l1[112], l2[112], size[24], type[40];
    uint32_t bg = C_DET;
    if (g_thispc) {                                      /* This PC: how many drives */
        fileicon_draw(FI_COMPUTER, ix + 2, iy + 2, 48);
        char l[48];
        ksnprintf(l, sizeof(l), "%d drive%s", g_npc, g_npc == 1 ? "" : "s");
        gfx_draw_text(tx, y + 14, "This PC", C_TEXT, bg);
        gfx_draw_text(tx, y + 30, l, TCL(0x5E6F86), bg);
        return;
    }
    if (g_sel >= 0 && g_sel < g_count) {
        const item_t* it = &g_items[g_sel];
        type_of(it, type, sizeof(type));
        if (!it->is_dir && is_image_file(it->idx)) {
            if (g_thumb_for != it->idx) make_thumb(it->idx);
            if (g_thumb) blit_thumb(ix, iy);
            else fileicon_draw(FI_IMAGE, ix + 2, iy + 2, 48);
        } else {
            fileicon_draw(icon_of(it), ix + 2, iy + 2, 48);
        }
        kstrlcpy(l1, item_name(it), sizeof(l1));
        if (it->is_dir) {
            char path[FS_PATH_LEN];
            int d[1], f[1];
            child_path(item_name(it), path, sizeof(path));
            int n = fs_list_dirs(path, d, 1) + fs_list_files(path, f, 1);
            ksnprintf(l2, sizeof(l2), "%s    %d item%s", type, n, n == 1 ? "" : "s");
        } else {
            human_size(item_size(it), size, sizeof(size));
            ksnprintf(l2, sizeof(l2), "%s    Size: %s", type, size);
        }
        char dm[24], dc[24];
        rtc_format(item_mtime(it), dm, sizeof(dm));
        rtc_format(item_ctime(it), dc, sizeof(dc));
        if (dm[0] && !g_status[0]) {
            char l3[112];
            if (dc[0]) ksnprintf(l3, sizeof(l3), "Date modified: %s    Date created: %s", dm, dc);
            else ksnprintf(l3, sizeof(l3), "Date modified: %s", dm);
            draw_clip(tx, y + 46, l3, cols, TCL(0x5E6F86), C_DET);
        }
    } else {
        fileicon_draw(strcmp(g_path, "/") == 0 ? FI_COMPUTER : FI_FOLDER_OPEN, ix + 2, iy + 2, 48);
        uint32_t bytes = 0;
        int nf = 0;
        for (int i = 0; i < g_count; i++) if (!g_items[i].is_dir) { nf++; bytes += item_size(&g_items[i]); }
        human_size(bytes, size, sizeof(size));
        if (g_search[0]) ksnprintf(l1, sizeof(l1), "%d item%s match \"%s\"", g_count, g_count == 1 ? "" : "s", g_search);
        else ksnprintf(l1, sizeof(l1), "%d item%s", g_count, g_count == 1 ? "" : "s");
        ksnprintf(l2, sizeof(l2), "%s    %d file%s, %s", g_path, nf, nf == 1 ? "" : "s", size);
    }
    draw_clip(tx, y + 14, l1, cols, C_TEXT, bg);
    draw_clip(tx, y + 30, l2, cols, TCL(0x5E6F86), C_DET);
    if (g_status[0]) draw_clip(tx, y + 46, g_status, cols, g_status_warn ? C_WARN : TCL(0x2A6F2F), C_DET);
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
    meminfo_t m;
    meminfo_get(&m);
    pcvol_t* v = &g_pc[n++];
    memset(v, 0, sizeof(*v));
    if (fsdisk_is_installed()) {
        uint64_t used = 0;
        fsdisk_space(&used, &v->size);
        v->avail = v->size > used ? v->size - used : 0;
        kstrlcpy(v->fs, fsdisk_fs_type(), sizeof(v->fs));
        kstrlcpy(v->name, "Local Disk (/)", sizeof(v->name));
    } else {
        v->size = (uint64_t)m.total_kb << 10;           /* the live CD: the files live in RAM */
        v->avail = (uint64_t)m.free_kb << 10;
        kstrlcpy(v->fs, "ramfs", sizeof(v->fs));
        kstrlcpy(v->name, "System (/, in memory)", sizeof(v->name));
    }
    kstrlcpy(v->path, "/", sizeof(v->path));
    v->icon = FI_DISK;
    for (int mnt = 1; mnt <= FS_MAX_MOUNTS && n < PC_MAX; mnt++) {
        const char* point = fs_mount_point(mnt);
        if (!point[0]) continue;
        v = &g_pc[n++];
        memset(v, 0, sizeof(*v));
        drive_label(mnt, v->name, sizeof(v->name), &v->icon);
        kstrlcpy(v->path, point, sizeof(v->path));
        kstrlcpy(v->fs, volume_fs_name(mnt), sizeof(v->fs));
        if (!volume_space(mnt, &v->size, &v->avail)) v->size = v->avail = 0;
    }
    g_npc = n;
    if (g_pc_sel >= g_npc) g_pc_sel = -1;
}

static void bytes64(uint64_t b, char* out, int cap) {
    static const char* const U[] = { "B", "KB", "MB", "GB", "TB" };
    int u = 0;
    uint64_t whole = b, frac = 0;
    while (whole >= 1024 && u < 4) { frac = (whole % 1024) * 10 / 1024; whole /= 1024; u++; }
    if (u && whole < 100) ksnprintf(out, (size_t)cap, "%u.%u %s", (uint32_t)whole, (uint32_t)frac, U[u]);
    else ksnprintf(out, (size_t)cap, "%u %s", (uint32_t)whole, U[u]);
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
        if (fw > 0) gfx_round_rect(ix, ty + 28, fw < 8 ? 8 : fw, 12, 4, pct >= 90 ? 0x00D9443Au : TCL(0x2B7DE0));
        char a[24], b[24], line[96];
        bytes64(v->avail, a, sizeof(a));
        bytes64(v->size, b, sizeof(b));
        if (v->size) ksnprintf(line, sizeof(line), "%s free of %s", a, b);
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

void explorer_draw(const fb_info_t* fi) {
    (void)fi;
    if (!g_open) return;
    scan();
    int x = g_x, y = g_y;
    /* the frame and title bar, like the other windows */
    win_draw_frame_ex(x, y, WIN_W, WIN_H, TITLE_H - 1, 1, g_win.maxed, C_PANE, win_title_bg(1), TC(0x434D5E));
    fileicon_draw(FI_FOLDER, x + 9, y + 4, 16);
    char title[64];
    ksnprintf(title, sizeof(title), "%s", g_thispc ? "This PC" : strcmp(g_path, "/") == 0 ? "Local Disk (/)" : !strcmp(g_path, TRASH_FILES) ? "Recycle Bin" : base_name(g_path));
    win_draw_title(x + 31, y + 8, title, WIN_W - 130, 1, win_title_bg(1));
    win_draw_buttons(&g_win, 4, 12);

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
    gfx_draw_grip(x + WIN_W, y + WIN_H);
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
            uint32_t* t = fb_target(&stride, &tw, &th);
            for (int yy = y0; t && yy < y1 && yy < th; yy++)
                for (int xx = x0; xx < x1 && xx < tw; xx++) {
                    uint32_t p = t[yy * stride + xx];
                    t[yy * stride + xx] = ((p & 0x00FEFEFEu) >> 1) + ((0x00CFE3F8u & 0x00FEFEFEu) >> 1);   /* half and half */
                }
            gfx_fill_rect(x0, y0, x1 - x0, 1, TCL(0x3399FF)); gfx_fill_rect(x0, y1 - 1, x1 - x0, 1, TCL(0x3399FF));
            gfx_fill_rect(x0, y0, 1, y1 - y0, TCL(0x3399FF)); gfx_fill_rect(x1 - 1, y0, 1, y1 - y0, TCL(0x3399FF));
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
    if (r >= 0 && g_items[r].is_dir && !gui_drag_has(g_path, item_name(&g_items[r]))) {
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

static int explorer_drop_inner(const char (*paths)[FS_PATH_LEN], int n, int mx, int my, int copy) {
    g_drop_row = g_drop_place = -1;
    g_gen++;
    char dst[FS_PATH_LEN];
    int r, p;
    drop_target(mx, my, dst, sizeof(dst), &r, &p);
    if (!dst[0]) return 0;
    int done = 0, trash = !strcmp(dst, TRASH_FILES);
    char err[64] = "", msg[112];
    for (int i = 0; i < n; i++) {
        if (trash) {
            if (trash_put(paths[i]) == 0) done++;
            else if (fs_perm_error() || fileops_failed_perm()) rt_add(RT_TRASH, paths[i], NULL, 0);
            continue;
        }
        if (fileops_transfer(paths[i], dst, copy, NULL, 0, err, sizeof(err)) == 0) done++;
        else if (fileops_failed_perm()) rt_paste_failed(paths[i], dst, copy, fileops_failed_stage(), 1);
    }
    scan();
    if (trash) ksnprintf(msg, sizeof(msg), "%d item%s moved to the Recycle Bin", done, done == 1 ? "" : "s");
    else if (done == n) ksnprintf(msg, sizeof(msg), "%s %d item%s to %s", copy ? "Copied" : "Moved", done, done == 1 ? "" : "s", fileops_base(dst));
    else ksnprintf(msg, sizeof(msg), "%d of %d could not be %s: %s", n - done, n, copy ? "copied" : "moved", err);
    set_status_c(msg, done < n);
    rt_ask(trash ? "delete files that belong to the system" : "put files in a folder that belongs to the system");
    return 1;
}

/* opens a path as a double click in Files would (the desktop's files) */
static void explorer_launch_inner(const char* path) {
    if (fs_find_dir(path) >= 0) { explorer_open(path); gui_raise_files(); return; }
    char dir[FS_PATH_LEN];
    fileops_parent(path, dir, sizeof(dir));
    kstrlcpy(g_path, dir, sizeof(g_path));
    g_search[0] = 0;
    scan();
    int keep_open = g_open;
    for (int i = 0; i < g_count; i++)
        if (!g_items[i].is_dir && !strcmp(item_name(&g_items[i]), fileops_base(path))) {
            g_sel = i;
            open_item(i);
            break;
        }
    if (!keep_open) g_open = 0;
}

void explorer_refresh(void) { if (g_open) { scan(); g_gen++; } }

/* the window manager (kernel/gui.c) moves, snaps and maximizes it through its geometry */
win_geom_t* explorer_geom(void) { return &g_win; }

/* What a user does in this window has that user's rights (kernel/fs.c):
 * the logged-in one's - a system file is not theirs to change */
void explorer_open(const char* path) {
    const fs_cred_t* oc = fs_cred_swap((const fs_cred_t*)session_cred());
    explorer_open_inner(path);
    fs_cred_swap(oc);
}

void explorer_key(char c) {
    const fs_cred_t* oc = fs_cred_swap((const fs_cred_t*)session_cred());
    explorer_key_inner(c);
    fs_cred_swap(oc);
}

void explorer_fkey(int k) {
    const fs_cred_t* oc = fs_cred_swap((const fs_cred_t*)session_cred());
    explorer_fkey_inner(k);
    fs_cred_swap(oc);
}

void explorer_click(int mx, int my) {
    const fs_cred_t* oc = fs_cred_swap((const fs_cred_t*)session_cred());
    explorer_click_inner(mx, my);
    fs_cred_swap(oc);
}

void explorer_mouse(int mx, int my, int left) {
    const fs_cred_t* oc = fs_cred_swap((const fs_cred_t*)session_cred());
    explorer_mouse_inner(mx, my, left);
    fs_cred_swap(oc);
}

int explorer_drop(const char (*paths)[FS_PATH_LEN], int n, int mx, int my, int copy) {
    const fs_cred_t* oc = fs_cred_swap((const fs_cred_t*)session_cred());
    int r = explorer_drop_inner(paths, n, mx, my, copy);
    fs_cred_swap(oc);
    return r;
}

void explorer_launch(const char* path) {
    const fs_cred_t* oc = fs_cred_swap((const fs_cred_t*)session_cred());
    explorer_launch_inner(path);
    fs_cred_swap(oc);
}

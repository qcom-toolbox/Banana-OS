/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "notepad.h"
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
#include "textbuf.h"
#include "clipboard.h"
#include "winframe.h"
#include "gui.h"
#include "filechooser.h"
#include "kbnav.h"
#include "ctxmenu.h"
#include "rtc.h"
#include "../kport/toprinter.h"
#include <stdio.h>
#include <unistd.h>
#include "i18n.h"

/*
 * Notepad: a textbuf_t (gui/textbuf.c) in a window, laid out like
 * Windows' Notepad - a menu bar (File, Edit, View), the page edge to edge,
 * a status bar (Ln / Col, line endings, encoding). Click to place the
 * cursor, drag to select, double-click selects a word; Ctrl+A/C/X/V,
 * Ctrl+Z/Y (undo / redo), Ctrl+S/O/N, Ctrl+F (find), F3 / Ctrl+G (find
 * next), F5 (time and date); scrollbars. Its colours follow the theme.
 */

#define TITLE_H  20
#define MENU_Y   23                     /* the menu bar, under the title bar */
#define MENU_H   22
#define TEXT_Y   (MENU_Y + MENU_H + 1)
#define LINE_H   (gfx_cell_h() + 3)     /* the text size's cells (Settings > Fonts) */
#define CHAR_W   gfx_cell_w()
#define PAD_X    8                      /* the page's margins */
#define PAD_Y    5
#define SB       12
#define STATUS_H (g_statusbar ? 24 : 0)

#define C_PANEL  TC(0x1D232C)
#define C_TITLE  TC(0x384562)
#define C_TEXT   TC(0xE8EEF6)
#define C_DIM    TC(0x9AA6B6)
#define C_PAGE   TC(0x181C22)           /* (a light theme: white) */
#define C_INK    TC(0xE8EEF6)
#define C_SELBG  TC(0x2B5A9A)
#define C_BAR    TC(0x1F252E)           /* the status bar */
#define C_LINE   TC(0x2E3541)
#define C_ERR    TC(0xF08070)

static int g_statusbar = 1;             /* View > Status bar */

enum { P_NONE = 0, P_OPEN, P_SAVEAS, P_FIND, P_CLOSE };

static int        g_open;
/* the app's window (apps/notepad): its client area is the window below the
 * title bar the kernel's copy drew itself - the menu bar at its top */
static win_geom_t g_win = { .x = 0, .y = -MENU_Y, .w = 560, .h = 420 + MENU_Y, .min_w = 300, .min_h = 180, .maxed = 1 };
static textbuf_t  g_tb;
static int        g_tb_ready;
static char       g_path[FS_PATH_LEN];
static int        g_top, g_left;             /* first visible line / column */
static uint32_t   g_gen;
static int        g_selecting;               /* mouse drag selection */
static uint32_t   g_click_ms;
static int        g_click_x = -1, g_click_y = -1;
static int        g_sb_drag, g_sb_dy;
static int        g_esc;                     /* ESC sequence state */
static char       g_esc_digit;
static char       g_status[200];
static int        g_status_err;
static int        g_prompt;
static char       g_input[FS_PATH_LEN];
static char       g_find[64];
static int        g_after_save;              /* P_CLOSE: close once saved */
static int        g_confirm_new;             /* New pressed once with unsaved changes */
static int        chooser_on(void);

static void new_text(void);
static void status(const char* s, int err);

/* New: with unsaved changes, only the second press throws them away */
static void cmd_new(void) {
    if (g_tb.dirty && !g_confirm_new) {
        status(_("Unsaved changes: Save first, or New again to discard them"), 1);
        g_confirm_new = 1;
        return;
    }
    g_confirm_new = 0;
    new_text();
}

/* the menu bar's menus */
enum { M_FILE = 0, M_EDIT, M_VIEW, M_COUNT };
static const char* const MENUS[M_COUNT] = { N_("File"), N_("Edit"), N_("View") };
static int g_menu_open = -1;            /* the menu pulled down (-1 none) */

/* the menus' commands (ids above any key) */
enum { CMD_NEW = 256, CMD_OPEN, CMD_SAVE, CMD_SAVEAS, CMD_PRINT, CMD_EXIT,
       CMD_UNDO, CMD_REDO, CMD_CUT, CMD_COPY, CMD_PASTE, CMD_DELETE,
       CMD_FIND, CMD_FINDNEXT, CMD_SELALL, CMD_TIMEDATE, CMD_STATUSBAR };

/* ── geometry ─────────────────────────────────────────────────────── */

static int text_w(void) { return g_win.w - 2 - SB; }
static int text_h(void) { return g_win.h - TEXT_Y - STATUS_H - 1 - SB; }
static int vis_rows(void) { int r = (text_h() - PAD_Y) / LINE_H; return r < 1 ? 1 : r; }
static int vis_cols(void) { int c = (text_w() - 2 * PAD_X) / CHAR_W; return c < 1 ? 1 : c; }

/* a menu's place on the menu bar (from the window's left) */
static int menu_x(int m) {
    int x = 6;
    for (int i = 0; i < m; i++) x += gfx_text_width(_(MENUS[i])) + 20;
    return x;
}
static int menu_w(int m) { return gfx_text_width(_(MENUS[m])) + 20; }

/* ── undo / redo: snapshots of the text, one per burst of typing ───── */
#define UNDO_MAX   24
#define UNDO_LIMIT (1u << 20)           /* texts bigger than this: no undo (memory) */
typedef struct { char* s; uint32_t n; int cx, cy; } snap_t;
static snap_t   g_undo[UNDO_MAX], g_redo[UNDO_MAX];
static int      g_nundo, g_nredo;
static int      g_last_kind;            /* what the last edit was: 1 typing, 2 deleting, 3 other */
static uint32_t g_last_edit_ms;

static void snap_free(snap_t* s) { if (s->s) kfree(s->s); s->s = NULL; }
static void undo_clear(void) {
    for (int i = 0; i < g_nundo; i++) snap_free(&g_undo[i]);
    for (int i = 0; i < g_nredo; i++) snap_free(&g_redo[i]);
    g_nundo = g_nredo = 0;
    g_last_kind = 0;
}
static int snap_take(snap_t* s) {
    s->s = tb_text(&g_tb, &s->n);
    s->cx = g_tb.cx; s->cy = g_tb.cy;
    return s->s ? 0 : -1;
}
static void snap_push(snap_t* stack, int* n, snap_t* s) {
    if (*n == UNDO_MAX) {                       /* full: the oldest goes */
        snap_free(&stack[0]);
        memmove(stack, stack + 1, sizeof(snap_t) * (UNDO_MAX - 1));
        (*n)--;
    }
    stack[(*n)++] = *s;
}
/* before an edit: a new undo step, unless it goes on the same burst of typing */
static void undo_mark(int kind) {
    uint32_t now = timer_ms();
    int same = kind != 3 && kind == g_last_kind && now - g_last_edit_ms < 1500;
    g_last_kind = kind;
    g_last_edit_ms = now;
    if (same) return;
    uint32_t total = 0;
    for (int i = 0; i < g_tb.n; i++) total += g_tb.lines[i].len + 1;
    if (total > UNDO_LIMIT) return;
    snap_t s;
    if (snap_take(&s) != 0) return;
    snap_push(g_undo, &g_nundo, &s);
    for (int i = 0; i < g_nredo; i++) snap_free(&g_redo[i]);   /* a new edit: no redo */
    g_nredo = 0;
}
static void snap_restore(snap_t* s) {
    if (tb_load(&g_tb, s->s, s->n) == 0) {
        tb_goto(&g_tb, s->cx, s->cy < g_tb.n ? s->cy : g_tb.n - 1, 0);
        g_tb.dirty = 1;
    }
}
static void status(const char* s, int err);
static void follow_cursor(void);
static void undo_redo(int redo) {
    snap_t* from = redo ? g_redo : g_undo;
    int* nf = redo ? &g_nredo : &g_nundo;
    if (!*nf) { status(redo ? _("Nothing to redo") : _("Nothing to undo"), 0); return; }
    snap_t cur;
    if (snap_take(&cur) != 0) { status(_("Out of memory"), 1); return; }
    snap_t s = from[--*nf];
    snap_restore(&s);
    snap_free(&s);
    snap_push(redo ? g_undo : g_redo, redo ? &g_nundo : &g_nredo, &cur);
    g_last_kind = 0;
    follow_cursor();
}

static int inside(int mx, int my, int x, int y, int w, int h) {
    return mx >= x && mx < x + w && my >= y && my < y + h;
}

static void status(const char* s, int err) {
    kstrlcpy(g_status, s, sizeof(g_status));
    g_status_err = err;
    g_gen++;
}

static int longest_line(void) {
    int m = 0;
    for (int i = 0; i < g_tb.n; i++) if ((int)g_tb.lines[i].len > m) m = (int)g_tb.lines[i].len;
    return m;
}

/* scrolls so the cursor is visible */
static void follow_cursor(void) {
    int rows = vis_rows(), cols = vis_cols();
    if (g_tb.cy < g_top) g_top = g_tb.cy;
    if (g_tb.cy >= g_top + rows) g_top = g_tb.cy - rows + 1;
    int cc = tb_col(&g_tb, g_tb.cy, g_tb.cx);
    if (cc < g_left) g_left = cc;
    if (cc >= g_left + cols) g_left = cc - cols + 1;
    if (g_top < 0) g_top = 0;
    if (g_left < 0) g_left = 0;
}

static void clamp_scroll(void);

void notepad_wheel(int mx, int my, int dz) {
    (void)mx; (void)my;
    if (chooser_on()) { fc_wheel(dz); g_gen++; return; }   /* (the Open / Save As list) */
    g_top += dz * 3;
    clamp_scroll();
    g_gen++;
}

static void clamp_scroll(void) {
    int max_top = g_tb.n - vis_rows();
    if (g_top > max_top) g_top = max_top;
    if (g_top < 0) g_top = 0;
    int max_left = longest_line() - vis_cols() + 1;
    if (g_left > max_left) g_left = max_left;
    if (g_left < 0) g_left = 0;
}

/* ── files ────────────────────────────────────────────────────────── */

static void full_path(const char* in, char* out, int cap) {
    while (*in == ' ') in++;
    if (in[0] == '/') kstrlcpy(out, in, (size_t)cap);
    else if (in[0] == '~') ksnprintf(out, (size_t)cap, "%s%s", fs_home_path(), in + 1);
    else ksnprintf(out, (size_t)cap, "%s/%s", fs_home_path(), in);
}

static void new_text(void) {
    if (tb_load(&g_tb, "", 0) != 0) { status(_("Out of memory - text unchanged"), 1); return; }
    undo_clear();
    g_tb_ready = 1;
    g_path[0] = 0;
    g_top = g_left = 0;
    status(_("New text"), 0);
}

static int load(const char* path) {
    int idx = fs_find_file(path);
    char msg[200];
    if (idx < 0) {
        if (fs_find_dir(path) >= 0) { status(_("That is a folder"), 1); return -1; }
        /* a new file: it is created by the first save */
        if (tb_load(&g_tb, "", 0) != 0) { status(_("Out of memory - text unchanged"), 1); return -1; }
        g_tb_ready = 1;
        undo_clear();
        kstrlcpy(g_path, path, sizeof(g_path));
        g_top = g_left = 0;
        status(_("New file (saved on Ctrl+S)"), 0);
        return 0;
    }
    fs_pin(idx);
    fs_file_t* f = fs_get_file(idx);
    if (!f || !f->loaded || !f->content) {
        fs_unpin(idx);
        status(_("Could not read file - text unchanged"), 1);
        return -1;
    }
    if (fs_is_binary(idx)) { fs_unpin(idx); status(_("Not a text file (a picture or a download?)"), 1); return -1; }
    uint32_t size = f->size;
    int rc = tb_load(&g_tb, f->content, size);
    fs_unpin(idx);
    if (rc != 0) { status(_("Out of memory or too many lines - text unchanged"), 1); return -1; }
    undo_clear();
    g_tb_ready = 1;
    kstrlcpy(g_path, path, sizeof(g_path));
    g_top = g_left = 0;
    ksnprintf(msg, sizeof(msg), _("Opened %s (%u bytes)"), path, size);
    status(msg, 0);
    return 0;
}

static int save_to(const char* path) {
    uint32_t len;
    char* text = tb_text(&g_tb, &len);
    if (!text) { status(_("Out of memory - not saved"), 1); return -1; }
    int idx = fs_find_file(path);
    if (idx < 0) idx = fs_create(path);
    int rc = idx >= 0 ? fs_write(idx, text, len) : -1;
    kfree(text);
    if (rc != 0) { status(_("Could not save (bad name, missing folder, or out of space)"), 1); return -1; }
    kstrlcpy(g_path, path, sizeof(g_path));
    g_tb.dirty = 0;
    char msg[200];
    ksnprintf(msg, sizeof(msg), _("Saved %u bytes to %s"), len, path);
    status(msg, 0);
    return 0;
}

static void start_prompt(int kind, const char* initial) {
    g_prompt = kind;
    kstrlcpy(g_input, initial ? initial : "", sizeof(g_input));
    g_gen++;
}

/* ── Open / Save As: the file chooser (gui/filechooser.c) over the text,
 *    like Windows 7's dialogs ── */

static int g_fc;                             /* the chooser open is Notepad's */

static void np_open_done(const char* path) { g_fc = 0; load(path); g_gen++; }

static void np_save_done(const char* path) {
    g_fc = 0;
    if (save_to(path) == 0 && g_after_save) { g_after_save = 0; notepad_close(); }
    g_gen++;
}

/* where the dialogs start: the open file's folder, else Documents */
static void start_dir(char* out, int cap) {
    if (g_path[0]) {
        kstrlcpy(out, g_path, (size_t)cap);
        char* s = strrchr(out, '/');
        if (s && s != out) { *s = 0; return; }
    }
    kstrlcpy(out, fs_find_dir(fs_home_join("/Documents")) >= 0 ? fs_home_join("/Documents") : fs_home_path(), (size_t)cap);
}

static void open_dialog(void) {
    char dir[FS_PATH_LEN];
    start_dir(dir, sizeof(dir));
    g_after_save = 0;
    g_fc = 1;
    fc_open(_("Open"), dir, NULL, np_open_done);
    g_gen++;
}

static void save_dialog(void) {
    char dir[FS_PATH_LEN];
    start_dir(dir, sizeof(dir));
    const char* name = g_path[0] && strrchr(g_path, '/') ? strrchr(g_path, '/') + 1 : _("Untitled.txt");
    g_fc = 1;
    fc_save(_("Save As"), dir, name, np_save_done);
    g_gen++;
}

/* the chooser is open over the text (and is Notepad's) */
static int chooser_on(void) {
    if (g_fc && !fc_active()) g_fc = 0;          /* (closed: Cancel, Esc) */
    return g_fc;
}

static void save(void) {
    if (!g_path[0]) { save_dialog(); return; }
    save_to(g_path);
}

/* ── editing commands ─────────────────────────────────────────────── */

static void copy(void) {
    uint32_t n;
    char* s = tb_sel_text(&g_tb, &n);
    if (!s) {                                   /* nothing selected: the current line */
        tb_line_t* l = &g_tb.lines[g_tb.cy];
        clipboard_set(l->s, l->len);
        status(_("Copied the line"), 0);
        return;
    }
    clipboard_set(s, n);
    kfree(s);
    status(_("Copied"), 0);
}

static void cut(void) {
    undo_mark(3);
    uint32_t n;
    char* s = tb_sel_text(&g_tb, &n);
    if (s) {
        clipboard_set(s, n);
        kfree(s);
        tb_sel_delete(&g_tb);
    } else {
        s = tb_cut_line(&g_tb, &n);
        if (s) { clipboard_set(s, n); kfree(s); }
    }
    follow_cursor();
    g_gen++;
}

static void notepad_paste_inner(void) {
    if (!g_open) return;
    uint32_t n;
    const char* clip = clipboard_get(&n);
    if (g_prompt) {                                     /* into the prompt field */
        size_t l = strlen(g_input);
        for (uint32_t i = 0; i < n && l < sizeof(g_input) - 1; i++)
            if ((unsigned char)clip[i] >= 32) g_input[l++] = clip[i];
        g_input[l] = 0;
    } else {
        undo_mark(3);
        tb_insert(&g_tb, clip, n);
        follow_cursor();
    }
    g_gen++;
}

static void find_next(void) {
    if (!g_find[0]) { start_prompt(P_FIND, ""); return; }
    if (tb_find(&g_tb, g_find)) { follow_cursor(); status("", 0); }
    else {
        char msg[200];
        ksnprintf(msg, sizeof(msg), _("\"%s\" not found"), g_find);
        status(msg, 1);
    }
}

static void request_close(void) {
    if (g_tb.dirty) { start_prompt(P_CLOSE, ""); status("", 0); return; }   /* (the box asks: draw_close_box) */
    notepad_close();
}

/* "Do you want to save changes to ...?" - Save / Don't Save / Cancel, in
 * the middle of the window, as Windows 7's Notepad asks */
#define CB_W 380
#define CB_H 108
static void close_box(int* bx, int* by, int* bw) {
    *bw = g_win.w - 40 < CB_W ? g_win.w - 40 : CB_W;
    *bx = g_win.x + (g_win.w - *bw) / 2;
    *by = g_win.y + (g_win.h - CB_H) / 2;
}

/* its buttons, right to left: Cancel, Don't Save, Save (0, 1, 2), or -1 */
static int close_box_hit(int mx, int my) {
    int bx, by, bw;
    close_box(&bx, &by, &bw);
    if (my < by + CB_H - 32 || my >= by + CB_H - 10) return -1;
    for (int i = 0; i < 3; i++) {
        int x = bx + bw - 12 - (i + 1) * 100 + 8;
        if (mx >= x && mx < x + 92) return i;
    }
    return -1;
}

static void close_choose(int k) {
    g_prompt = P_NONE;
    if (k == 2) {                                          /* Save (and close once saved) */
        if (!g_path[0]) { save_dialog(); g_after_save = 1; }
        else if (save_to(g_path) == 0) notepad_close();
    } else if (k == 1) { g_tb.dirty = 0; notepad_close(); }   /* Don't Save */
    g_gen++;
}

static void draw_close_box(void) {
    int bx, by, bw;
    close_box(&bx, &by, &bw);
    gfx_soft_shadow(bx, by, bw, CB_H, 10, 16, 4, 130);
    gfx_round_frame(bx, by, bw, CB_H, 10, TC(0x262C36), TC(0x434D5E));
    gfx_draw_text(bx + 14, by + 10, _("Notepad"), TC(0x9AA6B6), TC(0x262C36));
    char line[96];
    const char* name = g_path[0] && strrchr(g_path, '/') ? strrchr(g_path, '/') + 1 : _("Untitled");
    ksnprintf(line, sizeof(line), _("Do you want to save changes to %s?"), name);
    gfx_draw_text_clip(bx + 14, by + 38, line, bw - 28, TC(0xE8EEF6), TC(0x262C36));
    static const char* const B[3] = { N_("Cancel"), N_("Don't Save"), N_("Save") };
    for (int i = 0; i < 3; i++) {
        int x = bx + bw - 12 - (i + 1) * 100 + 8, y = by + CB_H - 32;
        uint32_t base = i == 2 ? TC(0x3A7BD5) : TC(0x303740);
        gfx_round_rect(x, y, 92, 24, 6, base);
        gfx_draw_text(x + (92 - gfx_text_width(B[i])) / 2, y + 8, B[i], TC(0xFFFFFF), base);
    }
}

static void prompt_done(int ok) {
    int kind = g_prompt;
    g_prompt = P_NONE;
    g_gen++;
    if (!ok) { status("", 0); return; }
    char path[FS_PATH_LEN];
    switch (kind) {
    case P_OPEN:
        if (!g_input[0]) return;
        full_path(g_input, path, sizeof(path));
        load(path);
        break;
    case P_SAVEAS:
        if (!g_input[0]) return;
        full_path(g_input, path, sizeof(path));
        if (save_to(path) == 0 && g_after_save) { g_after_save = 0; notepad_close(); }
        break;
    case P_FIND:
        kstrlcpy(g_find, g_input, sizeof(g_find));
        find_next();
        break;
    }
}

/* ── window ───────────────────────────────────────────────────────── */

static void notepad_open_inner(const char* path) {
    if (!g_tb_ready) {
        if (tb_load(&g_tb, "", 0) != 0) { status(_("Out of memory - cannot open editor"), 1); return; }
        g_tb_ready = 1;
    }
    if (path && *path) {
        if (g_open && g_tb.dirty && strcmp(path, g_path) != 0) {
            /* keep the unsaved text: ask first */
            status(_("Save or close the current text first (Ctrl+S)"), 1);
        } else {
            char full[FS_PATH_LEN];
            full_path(path, full, sizeof(full));
            load(full);
        }
    } else if (!g_open && !g_path[0] && !g_tb.dirty) {
        status(_("Ctrl+O open, Ctrl+S save, Ctrl+F find, Ctrl+A/C/X/V, right-click pastes"), 0);
    }
    g_open = 1;
    g_gen++;
}

void notepad_close(void) {
    g_open = 0;
    g_prompt = P_NONE;
    g_selecting = 0;
    g_win.dragging = g_win.resizing = 0;
    if (g_tb_ready && !g_tb.dirty) {          /* nothing to lose: free the memory */
        tb_free(&g_tb);
        undo_clear();
        g_tb_ready = 0;
        g_path[0] = 0;
    }
    g_gen++;
}

int notepad_is_open(void) { return g_open; }

int notepad_contains(int mx, int my) {
    return g_open && inside(mx, my, g_win.x, g_win.y, g_win.w, g_win.h);
}

uint32_t notepad_signature(void) {
    if (!g_open) return 0;
    /* the caret blinks while Notepad has the keyboard */
    uint32_t blink = gui_notepad_focused() ? (timer_ms() / 500) & 1 : 0;
    return g_gen * 2654435761u ^ (uint32_t)((uint32_t)g_win.x << 16 | g_win.y) ^ (uint32_t)(g_win.w << 20 | g_win.h << 4) ^ blink ^
           (g_fc ? fc_generation() * 40503u : 0);       /* (the Open / Save As dialog) */
}

/* text position under the mouse */
static void pos_at(int mx, int my, int* x, int* y) {
    int top = g_win.y + TEXT_Y + PAD_Y;
    int row = (my - top) / LINE_H;
    int col = (mx - (g_win.x + 1 + PAD_X) + CHAR_W / 2) / CHAR_W;
    if (my < top) row = -1;
    *y = g_top + row;
    *x = g_left + (col < 0 ? 0 : col);
    if (*y < 0) { *y = 0; *x = 0; }
    if (*y >= g_tb.n) { *y = g_tb.n - 1; *x = 1 << 28; }
    else *x = tb_byte(&g_tb, *y, *x);         /* the column's character */
}

static int is_word(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || (unsigned char)c >= 128;
}

static void sb_geom(int* ty, int* th) {
    int track = text_h();
    int total = g_tb.n > vis_rows() ? g_tb.n : vis_rows();
    *th = track * vis_rows() / total;
    if (*th < 20) *th = 20;
    int range = g_tb.n - vis_rows();
    *ty = range > 0 ? (track - *th) * g_top / range : 0;
}

/* ── the menus' commands ──────────────────────────────────────────── */

static int has_selection(void) { int a, b, c, d; return tb_sel_bounds(&g_tb, &a, &b, &c, &d); }

static void insert_time_date(void) {
    rtc_datetime_t dt;
    if (rtc_read_datetime(&dt) != 0) { status(_("No clock"), 1); return; }
    char s[32];
    ksnprintf(s, sizeof(s), "%02u:%02u %02u/%02u/%04u", dt.hour, dt.minute, dt.day, dt.month, dt.year);
    undo_mark(3);
    tb_insert(&g_tb, s, (uint32_t)strlen(s));
    follow_cursor();
}

static void print_text(void) {
    uint32_t n = 0;
    char err[200] = "", msg[300];
    if (!print_there()) return;
    char* s = tb_text(&g_tb, &n);
    const char* p = s ? print_temp() : NULL;
    FILE* f = p ? fopen(p, "wb") : NULL;
    int bad = !f || (n && fwrite(s, 1, n, f) != n);
    if (f && fclose(f)) bad = 1;
    kfree(s);
    if (bad && p) unlink(p);
    if (!bad) bad = print_start(g_path[0] && strrchr(g_path, '/') ? strrchr(g_path, '/') + 1 : _("Untitled.txt"), p, 1, err, sizeof(err));
    if (bad) { ksnprintf(msg, sizeof(msg), "%s: %s", _("Could not print"), err[0] ? err : "/tmp"); status(msg, 1); }
}

static void command(int id) {
    g_gen++;
    g_status[0] = 0;
    switch (id) {
    case CMD_NEW:       cmd_new(); break;
    case CMD_OPEN:      open_dialog(); break;
    case CMD_SAVE:      save(); break;
    case CMD_SAVEAS:    save_dialog(); break;
    case CMD_PRINT:     print_text(); break;
    case CMD_EXIT:      request_close(); break;
    case CMD_UNDO:      undo_redo(0); break;
    case CMD_REDO:      undo_redo(1); break;
    case CMD_CUT:       cut(); break;
    case CMD_COPY:      copy(); break;
    case CMD_PASTE:     notepad_paste_inner(); break;
    case CMD_DELETE:
        if (has_selection()) { undo_mark(3); tb_sel_delete(&g_tb); }
        else { undo_mark(2); tb_delete(&g_tb); }
        follow_cursor();
        break;
    case CMD_FIND:      start_prompt(P_FIND, g_find); break;
    case CMD_FINDNEXT:  find_next(); break;
    case CMD_SELALL:    tb_select_all(&g_tb); break;
    case CMD_TIMEDATE:  insert_time_date(); break;
    case CMD_STATUSBAR: g_statusbar = !g_statusbar; clamp_scroll(); break;
    }
}

static void menu_cb(int id, void* arg) {
    (void)arg;
    g_menu_open = -1;
    const fs_cred_t* oc = fs_cred_swap((const fs_cred_t*)session_cred());
    command(id);
    fs_cred_swap(oc);
}

/* pulls menu m down from the menu bar */
static void open_menu(int m) {
    uint32_t clip_n = 0;
    clipboard_get(&clip_n);
    int has_sel = has_selection();
    ctx_item_t it[12];
    int n = 0;
#define ADD(l, i, d) it[n++] = (ctx_item_t){ (l), (i), (d) }
    if (m == M_FILE) {
        ADD("New\tCtrl+N", CMD_NEW, 0);
        ADD("Open...\tCtrl+O", CMD_OPEN, 0);
        ADD("Save\tCtrl+S", CMD_SAVE, 0);
        ADD("Save as...", CMD_SAVEAS, 0);
        if (print_there()) ADD("Print...\tCtrl+P", CMD_PRINT, 0);
        ADD(CTX_SEP, 0, 0);
        ADD("Exit", CMD_EXIT, 0);
    } else if (m == M_EDIT) {
        ADD("Undo\tCtrl+Z", CMD_UNDO, !g_nundo);
        ADD("Redo\tCtrl+Y", CMD_REDO, !g_nredo);
        ADD(CTX_SEP, 0, 0);
        ADD("Cut\tCtrl+X", CMD_CUT, !has_sel);
        ADD("Copy\tCtrl+C", CMD_COPY, !has_sel);
        ADD("Paste\tCtrl+V", CMD_PASTE, !clip_n);
        ADD("Delete\tDel", CMD_DELETE, 0);
        ADD(CTX_SEP, 0, 0);
        ADD("Find...\tCtrl+F", CMD_FIND, 0);
        ADD("Find next\tF3", CMD_FINDNEXT, 0);
        ADD("Select all\tCtrl+A", CMD_SELALL, 0);
        ADD("Time/Date\tF5", CMD_TIMEDATE, 0);
    } else ADD("Status bar", CMD_STATUSBAR, g_statusbar ? CTX_CHECK : 0);
#undef ADD
    g_menu_open = m;
    ctxmenu_open(g_win.x + menu_x(m), g_win.y + MENU_Y + MENU_H, it, n, menu_cb, NULL);
}

/* the right-click menu over the text (gui/gui.c asks for it) */
void notepad_context_menu(int mx, int my) {
    uint32_t clip_n = 0;
    clipboard_get(&clip_n);
    int has_sel = has_selection();
    ctx_item_t it[] = {
        { _("Undo"), CMD_UNDO, !g_nundo },
        { CTX_SEP, 0, 0 },
        { _("Cut"), CMD_CUT, !has_sel },
        { _("Copy"), CMD_COPY, !has_sel },
        { _("Paste"), CMD_PASTE, !clip_n },
        { _("Delete"), CMD_DELETE, 0 },
        { CTX_SEP, 0, 0 },
        { _("Select all"), CMD_SELALL, 0 },
    };
    ctxmenu_open(mx, my, it, (int)(sizeof(it) / sizeof(it[0])), menu_cb, NULL);
}

static void notepad_click_inner(int mx, int my) {
    if (!notepad_contains(mx, my)) return;
    int lx = mx - g_win.x, ly = my - g_win.y;
    g_gen++;
    if (chooser_on()) { fc_click(mx, my); return; }     /* Open / Save As */
    if (g_prompt == P_CLOSE) { int k = close_box_hit(mx, my); if (k == 0) { g_prompt = P_NONE; g_gen++; } else if (k > 0) close_choose(k); return; }
    if (ly >= MENU_Y && ly < MENU_Y + MENU_H) {         /* the menu bar */
        for (int m = 0; m < M_COUNT; m++)
            if (lx >= menu_x(m) && lx < menu_x(m) + menu_w(m)) { open_menu(m); return; }
        return;
    }
    /* vertical scrollbar */
    int sbx = 1 + text_w();
    if (inside(lx, ly, sbx, TEXT_Y, SB, text_h())) {
        int ty, th;
        sb_geom(&ty, &th);
        int rel = ly - TEXT_Y;
        if (rel >= ty && rel < ty + th) { g_sb_drag = 1; g_sb_dy = rel - ty; }
        else g_top += rel < ty ? -(vis_rows() - 1) : vis_rows() - 1;
        clamp_scroll();
        return;
    }
    /* horizontal scrollbar */
    if (inside(lx, ly, 1, TEXT_Y + text_h(), text_w(), SB)) {
        g_left += lx < 1 + text_w() / 2 ? -(vis_cols() / 2) : vis_cols() / 2;
        clamp_scroll();
        return;
    }
    /* text */
    if (inside(lx, ly, 1, TEXT_Y, text_w(), text_h())) {
        if (g_prompt && g_prompt != P_CLOSE) { g_prompt = P_NONE; }
        int x, y;
        pos_at(mx, my, &x, &y);
        uint32_t now = timer_ms();
        if (now - g_click_ms < 400 && y == g_click_y && (x == g_click_x || x == g_click_x + 1 || x == g_click_x - 1)) {
            /* double-click: the word */
            tb_line_t* l = &g_tb.lines[y];
            int a = x > (int)l->len ? (int)l->len : x, b = a;
            while (a > 0 && is_word(l->s[a - 1])) a--;
            while (b < (int)l->len && is_word(l->s[b])) b++;
            tb_goto(&g_tb, a, y, 0);
            tb_goto(&g_tb, b, y, 1);
            g_click_ms = 0;
            return;
        }
        g_click_ms = now;
        g_click_x = x;
        g_click_y = y;
        tb_goto(&g_tb, x, y, 0);
        g_tb.sel = 1;                          /* an anchor for dragging */
        g_tb.ax = g_tb.cx;
        g_tb.ay = g_tb.cy;
        g_selecting = 1;
    }
}

void notepad_mouse(int mx, int my, int left) {
    if (!g_open) return;
    if (chooser_on() && fc_mouse(mx, my, left)) g_gen++;
    if (!left) { g_selecting = 0; g_sb_drag = 0; return; }
    if (g_sb_drag) {
        int ty, th;
        sb_geom(&ty, &th);
        int track = text_h() - th, range = g_tb.n - vis_rows();
        if (track > 0 && range > 0) {
            int nt = (my - g_win.y - TEXT_Y - g_sb_dy) * range / track;
            if (nt != g_top) { g_top = nt; clamp_scroll(); g_gen++; }
        }
        return;
    }
    if (g_selecting) {
        int x, y;
        pos_at(mx, my, &x, &y);
        /* dragging past the edges scrolls */
        if (my < g_win.y + TEXT_Y && g_top > 0) g_top--;
        if (my > g_win.y + TEXT_Y + text_h() && g_top < g_tb.n - vis_rows()) g_top++;
        int ocx = g_tb.cx, ocy = g_tb.cy;
        tb_goto(&g_tb, x, y, 1);
        if (g_tb.cx != ocx || g_tb.cy != ocy) { follow_cursor(); g_gen++; }
    }
}

/* ── keyboard ─────────────────────────────────────────────────────── */

static void key_motion(char k) {
    int page = vis_rows() - 1;
    switch (k) {
    case 'A': tb_move(&g_tb, 0, -1, 0); break;
    case 'B': tb_move(&g_tb, 0, 1, 0); break;
    case 'C': tb_move(&g_tb, 1, 0, 0); break;
    case 'D': tb_move(&g_tb, -1, 0, 0); break;
    case 'H': tb_home(&g_tb, 0); break;
    case 'F': tb_end(&g_tb, 0); break;
    case 'I': tb_move(&g_tb, 0, -page, 0); g_top -= page; break;
    case 'G': tb_move(&g_tb, 0, page, 0); g_top += page; break;
    case 'P': undo_mark(2); tb_delete(&g_tb); break;
    }
    clamp_scroll();
    follow_cursor();
}

static void prompt_key(char c) {
    size_t n = strlen(g_input);
    if (g_prompt == P_CLOSE) {                     /* Enter / s / y: Save, n: Don't Save, Esc: Cancel */
        if (c == '\n' || c == 's' || c == 'S' || c == 'y' || c == 'Y') close_choose(2);
        else if (c == 'n' || c == 'N') close_choose(1);
        else if (c == 27) prompt_done(0);
        return;
    }
    if (c == '\n') prompt_done(1);
    else if (c == 27) prompt_done(0);
    else if (c == '\b') { if (n) u8_backspace(g_input, (int)n); }
    else if (c == 22) notepad_paste();
    else if ((unsigned char)c >= 32 && n < sizeof(g_input) - 1) { g_input[n] = c; g_input[n + 1] = 0; }
}

static void notepad_key_inner(char c) {
    if (!g_open) return;
    g_gen++;
    /* a dialog (Open / Save As, or "save the changes?") has the keys; an
     * arrow's ESC [ X comes in at once, so a lone Esc is known right away */
    if (chooser_on() || g_prompt == P_CLOSE) {
        g_esc = 0;
        if (c == 27) {
            char c2 = keyboard_try_getchar();
            if (c2 == '[') {
                char c3 = keyboard_try_getchar();
                if (c3 >= '0' && c3 <= '9') { keyboard_try_getchar(); c3 = c3 == '5' ? 'I' : c3 == '6' ? 'G' : 0; }
                int code = c3 == 'A' ? KB_UP : c3 == 'B' ? KB_DOWN : c3 == 'C' ? KB_RIGHT : c3 == 'D' ? KB_LEFT :
                           c3 == 'H' ? KB_HOME : c3 == 'F' ? KB_END : c3 == 'I' ? KB_PGUP : c3 == 'G' ? KB_PGDN : 0;
                if (g_fc && code) fc_nav(code);
                return;
            }
            if (g_fc) fc_key(27); else prompt_key(27);
            return;
        }
        if (g_fc) fc_key(c); else prompt_key(c);
        return;
    }
    /* ESC [ X (ours) or ESC [ n ~ (xterm, over SSH never reaches here but cheap) */
    if (g_esc == 1) {
        if (c == '[') { g_esc = 2; return; }
        g_esc = 0;
        if (g_prompt) prompt_key(27);
        else g_tb.sel = 0;
        /* fall through: c is an ordinary key */
    } else if (g_esc == 2) {
        if (c >= '0' && c <= '9') { g_esc_digit = c; g_esc = 3; return; }
        g_esc = 0;
        if (!g_prompt) key_motion(c);
        return;
    } else if (g_esc == 3) {
        g_esc = 0;
        static const char map[] = { 0, 'H', 0, 'P', 'F', 'I', 'G', 'H', 'F', 0 };
        if (!g_prompt && map[g_esc_digit - '0']) key_motion(map[g_esc_digit - '0']);
        return;
    }
    if (c == 27) { g_esc = 1; return; }
    if (g_prompt) { prompt_key(c); return; }
    if (c != 14) g_confirm_new = 0;
    g_status[0] = 0;                 /* the last message goes away with the next key */

    switch (c) {
    case 1:  tb_select_all(&g_tb); return;                         /* Ctrl+A */
    case 3:  copy(); return;                                       /* Ctrl+C */
    case 24: cut(); return;                                        /* Ctrl+X */
    case 22: notepad_paste(); return;                              /* Ctrl+V */
    case 19: save(); return;                                       /* Ctrl+S */
    case 15: open_dialog(); return;                                /* Ctrl+O */
    case 16: print_text(); return;                                 /* Ctrl+P */
    case 14: cmd_new(); return;                                    /* Ctrl+N */
    case 6:  start_prompt(P_FIND, g_find); return;                 /* Ctrl+F */
    case 7:  find_next(); return;                                  /* Ctrl+G */
    case 23: request_close(); return;                              /* Ctrl+W */
    case 26: undo_redo(0); return;                                 /* Ctrl+Z */
    case 25: undo_redo(1); return;                                 /* Ctrl+Y */
    case '\t': undo_mark(1); tb_insert(&g_tb, "    ", 4); break;
    case '\b': undo_mark(2); tb_backspace(&g_tb); break;
    case '\n': undo_mark(1); tb_insert(&g_tb, "\n", 1); break;
    default:
        if ((unsigned char)c < 32) return;
        undo_mark(1);
        tb_insert(&g_tb, &c, 1);
    }
    follow_cursor();
}

/* ── drawing ──────────────────────────────────────────────────────── */

/* the find (and file name) bar: a card at the top right of the page, like
 * Windows 11 Notepad's */
static void draw_find_bar(int px, int py, int pw) {
    const char* label = g_prompt == P_OPEN ? _("Open:") : g_prompt == P_SAVEAS ? _("Save as:") : _("Find:");
    int bw = pw - 24 < 340 ? pw - 24 : 340, bh = 40;
    int bx = px + pw - bw - 12, by = py + 8;
    gfx_soft_shadow(bx, by, bw, bh, 8, 10, 3, 100);
    gfx_round_frame(bx, by, bw, bh, 8, TC(0x232A35), TC(0x3E4757));
    int lw = gfx_text_width(label);
    gfx_draw_text(bx + 12, by + 16, label, C_DIM, TC(0x232A35));
    int fx = bx + 20 + lw, fw = bw - (fx - bx) - 12;
    gfx_round_frame(fx, by + 8, fw, 24, 5, TC(0x161A21), TC(0x3A78D8));
    int tw = gfx_text_width(g_input);
    const char* shown = g_input;
    while (*shown && tw > fw - 16) { shown++; tw = gfx_text_width(shown); }   /* (the end of a long one) */
    gfx_draw_text(fx + 8, by + 16, shown, C_INK, TC(0x161A21));
    if ((timer_ms() / 500) % 2 == 0) gfx_fill_rect(fx + 9 + tw, by + 12, 1, 16, C_INK);
}

void notepad_draw(const fb_info_t* fi) {
    (void)fi;
    if (!g_open) return;
    int x = g_win.x, y = g_win.y, w = g_win.w, h = g_win.h;
    int focused = gui_notepad_focused();
    uint32_t tbg = TC(0x1F252E);                  /* (the menu bar: the desktop draws the frame and title) */
    gfx_fill_rect(0, 0, w, h + y, C_PAGE);

    /* the menu bar: on the title bar's colour, the pulled-down menu lit */
    if (g_menu_open >= 0 && !ctxmenu_is_open()) g_menu_open = -1;
    gfx_fill_rect(x + 1, y + MENU_Y, w - 2, MENU_H, tbg);
    for (int m = 0; m < M_COUNT; m++) {
        int mx0 = x + menu_x(m), mw = menu_w(m);
        if (mx0 + mw > x + w - 6) break;
        uint32_t bg = tbg;
        if (m == g_menu_open) { bg = TC(0x343D4C); gfx_round_rect(mx0, y + MENU_Y + 2, mw, MENU_H - 4, 5, bg); }
        gfx_draw_text(mx0 + 10, y + MENU_Y + 7, _(MENUS[m]), C_TEXT, bg);
    }
    gfx_fill_rect(x + 1, y + TEXT_Y - 1, w - 2, 1, C_LINE);

    /* the page */
    int px = x + 1, py = y + TEXT_Y, pw = text_w(), ph = text_h();
    gfx_fill_rect(px, py, pw, ph, C_PAGE);
    int tx0 = px + PAD_X, ty0 = py + PAD_Y;
    int rows = vis_rows(), cols = vis_cols();
    int sx0, sy0, sx1, sy1;
    int has_sel = tb_sel_bounds(&g_tb, &sx0, &sy0, &sx1, &sy1);
    for (int r = 0; r < rows; r++) {
        int li = g_top + r;
        if (li >= g_tb.n) break;
        tb_line_t* l = &g_tb.lines[li];
        int ty = ty0 + r * LINE_H;
        int xi = u8_byte_at_col(l->s, (int)l->len, g_left);
        int cidx = u8_width(l->s, xi) - g_left;
        if (cidx < 0) { xi = u8_next(l->s, (int)l->len, xi); cidx = 1; }  /* (half a wide character scrolled off) */
        while (cidx < cols) {
            int in = has_sel && (li > sy0 || (li == sy0 && xi >= sx0)) && (li < sy1 || (li == sy1 && xi < sx1));
            /* the selection covers the line break too */
            if (xi >= (int)l->len) {
                if (in && xi == (int)l->len && li < sy1) gfx_fill_rect(tx0 + cidx * CHAR_W, ty - 1, CHAR_W / 2, LINE_H, C_SELBG);
                break;
            }
            uint32_t cp = u8_decode(l->s, (int)l->len, &xi);    /* (xi moves to the next one) */
            uint32_t ch = (cp == '\t' || cp < 32) ? ' ' : cp;
            int cw = gfx_char_cols(ch);                          /* (an emoji or CJK character: two cells) */
            if (!cw) continue;
            uint32_t bg = in ? C_SELBG : C_PAGE;
            if (in) gfx_fill_rect(tx0 + cidx * CHAR_W, ty - 1, CHAR_W * cw, LINE_H, bg);
            if (ch != ' ') gfx_draw_cell_cp(tx0 + cidx * CHAR_W, ty, ch, C_INK, bg);   /* (any character: gui/gfx.c) */
            cidx += cw;
        }
    }
    /* caret: a thin line */
    if (focused && !g_prompt && (timer_ms() / 500) % 2 == 0) {
        int cr = g_tb.cy - g_top, cc = tb_col(&g_tb, g_tb.cy, g_tb.cx) - g_left;
        if (cr >= 0 && cr < rows && cc >= 0 && cc <= cols)
            gfx_fill_rect(tx0 + cc * CHAR_W, ty0 - 1 + cr * LINE_H, 1, LINE_H, C_INK);
    }

    /* scrollbars: a quiet track, a rounded thumb */
    gfx_fill_rect(px + pw, py, SB, ph, C_PAGE);
    int ty, th;
    sb_geom(&ty, &th);
    if (g_tb.n > vis_rows()) gfx_round_rect(px + pw + 3, py + ty + 2, SB - 6, th - 4, 3, TC(0x4A5466));
    int last = !g_statusbar;                      /* the bottom row: its corners round with the window */
    int rr = g_win.maxed ? 0 : 7;
    if (last) gfx_round_rect_ex(px, py + ph, pw + SB, SB, rr, C_PAGE, 256, 4 | 8);
    else gfx_fill_rect(px, py + ph, pw + SB, SB, C_PAGE);
    int maxw = longest_line() + 1;
    if (maxw > cols) {
        int tw = pw * cols / maxw;
        if (tw < 20) tw = 20;
        int tx = (pw - tw) * g_left / (maxw - cols);
        gfx_round_rect(px + tx + 2, py + ph + 3, tw - 4, SB - 6, 3, TC(0x4A5466));
    }

    /* the status bar: a message on the left, where the cursor is on the right */
    if (g_statusbar) {
        int sy = y + h - 1 - STATUS_H;
        gfx_fill_rect(x + 1, sy, w - 2, 1, C_LINE);
        gfx_round_rect_ex(x + 1, sy + 1, w - 2, STATUS_H - 1, rr, C_BAR, 256, 4 | 8);
        char pos[48];
        ksnprintf(pos, sizeof(pos), _("Ln %d, Col %d"), g_tb.cy + 1, tb_col(&g_tb, g_tb.cy, g_tb.cx) + 1);
        const char* seg[3] = { pos, "Unix (LF)", "UTF-8" };
        int sx = x + w - 18;
        for (int i = 2; i >= 0; i--) {
            int sw = gfx_text_width(seg[i]);
            if (i == 0 && sw < 90) sw = 90;               /* (it does not jump as the numbers grow) */
            sx -= sw;
            gfx_draw_text(sx, sy + 8, seg[i], C_DIM, C_BAR);
            if (i) { sx -= 14; gfx_fill_rect(sx + 6, sy + 6, 1, STATUS_H - 12, C_LINE); }
        }
        if (g_status[0]) gfx_draw_text_clip(x + 12, sy + 8, g_status, sx - x - 24, g_status_err ? C_ERR : C_DIM, C_BAR);
    }
    /* the find bar, and the dialogs, over the text */
    if (g_prompt == P_OPEN || g_prompt == P_SAVEAS || g_prompt == P_FIND) draw_find_bar(px, py, pw);
    if (chooser_on()) fc_draw(x + 6, y + MENU_Y, w - 12, h - MENU_Y - STATUS_H - 10);
    if (g_prompt == P_CLOSE) draw_close_box();
}

static void notepad_fkey_inner(int k) {
    if (k == KEYF_F1 + 2) find_next();                    /* F3, like Ctrl+G */
    else if (k == KEYF_F1 + 4) { insert_time_date(); g_gen++; }   /* F5: the time and date */
}

/* the app's window: its client area w x h (apps/notepad/main.c) */
void notepad_resize(int w, int h) {
    g_win.w = w;
    g_win.h = h + MENU_Y;
    clamp_scroll();
    g_gen++;
}

/* its title, as the kernel's copy drew it: "*name - Notepad" */
void notepad_title(char* out, int cap) {
    const char* name = g_path[0] && strrchr(g_path, '/') ? strrchr(g_path, '/') + 1 : _("Untitled");
    ksnprintf(out, (size_t)cap, _("%s%s - Notepad"), g_tb.dirty ? "*" : "", name);
}

/* the close button: asks first when there are unsaved changes */
void notepad_request_close(void) { request_close(); }

/* What a user does in this window has that user's rights (fs/fs.c):
 * the logged-in one's - a system file is not theirs to change */
void notepad_open(const char* path) {
    const fs_cred_t* oc = fs_cred_swap((const fs_cred_t*)session_cred());
    notepad_open_inner(path);
    fs_cred_swap(oc);
}

void notepad_click(int mx, int my) {
    const fs_cred_t* oc = fs_cred_swap((const fs_cred_t*)session_cred());
    notepad_click_inner(mx, my);
    fs_cred_swap(oc);
}

void notepad_key(char c) {
    const fs_cred_t* oc = fs_cred_swap((const fs_cred_t*)session_cred());
    notepad_key_inner(c);
    fs_cred_swap(oc);
}

void notepad_fkey(int k) {
    const fs_cred_t* oc = fs_cred_swap((const fs_cred_t*)session_cred());
    notepad_fkey_inner(k);
    fs_cred_swap(oc);
}

void notepad_paste(void) {
    const fs_cred_t* oc = fs_cred_swap((const fs_cred_t*)session_cred());
    notepad_paste_inner();
    fs_cred_swap(oc);
}

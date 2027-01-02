/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "crash.h"
#include "terminal.h"
#include "utf8.h"
#include "types.h"
#include "fb.h"
#include "gfx.h"
#include "serial.h"
#include "tty.h"
#include "kstring.h"
#include "timer.h"
#include "task.h"
#include "kheap.h"
#include "splash.h"

#define VGA_WIDTH  80
#define VGA_HEIGHT 25
#define VGA_MEMORY ((uint16_t*)0xB8000)

/* Framebuffer console max grid (for 800x600 @ 8x8 => 100x75) */
#define FB_MAX_COLS 100
#define FB_MAX_ROWS 75

static size_t   term_row;
static size_t   term_col;
static uint8_t  term_color;
static uint16_t *term_buf;
static size_t   term_reserved_bottom = 0;
static terminal_mode_t term_mode = TERMINAL_MODE_VGA_TEXT;
static int term_fb_scale = 1; /* smaller font by default */
static size_t term_fb_cols = VGA_WIDTH;
static size_t term_fb_rows = VGA_HEIGHT;

/* framebuffer virtual terminals (count shared via terminal.h so other
 * modules can size their own per-window state to match) */
#define VT_MAX TERMINAL_VT_MAX
static uint32_t vt_chars[VT_MAX][FB_MAX_ROWS][FB_MAX_COLS];    /* Unicode characters (code points) */
/* a UTF-8 character still arriving, per vt */
static uint8_t  vt_u8_need[VT_MAX];
static uint32_t vt_u8_cp[VT_MAX];
static uint8_t vt_colors[VT_MAX][FB_MAX_ROWS][FB_MAX_COLS];
static size_t  vt_row[VT_MAX];
static size_t  vt_col[VT_MAX];
static uint8_t vt_color[VT_MAX];
static uint8_t vt_used[VT_MAX] = {1, 0, 0, 0}; /* vt0 reserved */
static int     vt_active = 0;
/* a GUI terminal window's own text grid (0 = the whole screen's grid) */
static size_t  vt_cols[VT_MAX];
static size_t  vt_rows[VT_MAX];

/* bumped on every change to any vt (text, colours, cursor): the GUI
 * compares it to decide whether terminal windows need repainting */
static volatile uint32_t g_term_gen = 1;

uint32_t terminal_generation(void) { return g_term_gen; }

static uint32_t vga_color_rgb(uint8_t c) {
    /* simple VGA palette */
    static const uint32_t pal[16] = {
        0x00000000u, 0x000000AAu, 0x0000AA00u, 0x0000AAAAu,
        0x00AA0000u, 0x00AA00AAu, 0x00AA5500u, 0x00AAAAAAu,
        0x00555555u, 0x005555FFu, 0x0055FF55u, 0x0055FFFFu,
        0x00FF5555u, 0x00FF55FFu, 0x00FFFF55u, 0x00FFFFFFu,
    };
    return pal[c & 0x0F];
}

static size_t terminal_fb_cols(void) {
    return term_fb_cols;
}

static size_t terminal_fb_rows(void) {
    return term_fb_rows;
}

static size_t terminal_width(void) {
    if (vt_active != 0 && vt_cols[vt_active] && term_mode != TERMINAL_MODE_VGA_TEXT) return vt_cols[vt_active];
    if (term_mode == TERMINAL_MODE_FRAMEBUFFER || term_mode == TERMINAL_MODE_SUSPENDED) return terminal_fb_cols();
    return VGA_WIDTH;
}

static size_t terminal_height(void) {
    if (vt_active != 0 && vt_rows[vt_active] && term_mode != TERMINAL_MODE_VGA_TEXT) return vt_rows[vt_active];
    if (term_mode == TERMINAL_MODE_FRAMEBUFFER || term_mode == TERMINAL_MODE_SUSPENDED) return terminal_fb_rows();
    return VGA_HEIGHT;
}

static void fb_recompute_grid(void) {
    if (!fb_available()) {
        term_fb_cols = VGA_WIDTH;
        term_fb_rows = VGA_HEIGHT;
        return;
    }

    const fb_info_t* fi = fb_info();
    if (!fi || fi->width == 0 || fi->height == 0) {
        term_fb_cols = VGA_WIDTH;
        term_fb_rows = VGA_HEIGHT;
        return;
    }

    int scale = term_fb_scale;
    if (scale < 1) scale = 1;

    uint32_t cols = fi->width  / (uint32_t)(8u * (uint32_t)scale);
    uint32_t rows = fi->height / (uint32_t)(8u * (uint32_t)scale);
    if (cols < 10) cols = 10;
    if (rows < 5)  rows = 5;
    if (cols > FB_MAX_COLS) cols = FB_MAX_COLS;
    if (rows > FB_MAX_ROWS) rows = FB_MAX_ROWS;

    term_fb_cols = (size_t)cols;
    term_fb_rows = (size_t)rows;

    if (term_col >= term_fb_cols) term_col = term_fb_cols - 1;
    if (term_row >= term_fb_rows) term_row = term_fb_rows - 1;
}

/* ── framebuffer console: deferred rendering ─────────────────────────
 * The framebuffer console (the shell before `startx`) always shows vt0.
 * Output only updates the text grid and marks rows dirty; the pixels are
 * brought up to date by terminal_flush(), which runs at most every ~25 ms
 * while output streams, whenever the system goes idle (gui_poll() and
 * the blocking waits call it), and immediately for interactive cursor
 * moves. Consecutive scrolls are coalesced into one block move of the
 * pixels. Painting every character (and moving the whole screen for
 * every line) as it was printed made long output crawl - `cat` of an
 * 8000-line file took ~28 s. */

#define CONSOLE_VT 0
#define FLUSH_INTERVAL_MS 25

static uint8_t  g_dirty[FB_MAX_ROWS];
static int      g_any_dirty = 1;
static uint32_t g_pending_scroll = 0;
static uint32_t g_last_flush_ms = 0;

/* where the underline cursor is currently painted */
static int    g_ov_valid = 0;
static size_t g_ov_row, g_ov_col;

static int fb_console_on(void) {
    return term_mode == TERMINAL_MODE_FRAMEBUFFER && gfx_available();
}

/* is the text being written right now what the console shows? */
static int fb_console_target(void) {
    return fb_console_on() && vt_active == CONSOLE_VT;
}

static void mark_dirty(size_t row) {
    if (row < FB_MAX_ROWS) {
        g_dirty[row] = 1;
        g_any_dirty = 1;
    }
}

static void mark_all_dirty(void) {
    for (size_t r = 0; r < FB_MAX_ROWS; r++) g_dirty[r] = 1;
    g_any_dirty = 1;
}

static void fb_draw_cell(size_t row, size_t col) {
    if (row >= terminal_fb_rows() || col >= terminal_fb_cols()) return;
    uint8_t color = vt_colors[CONSOLE_VT][row][col];
    if (vt_chars[CONSOLE_VT][row][col] == TERMINAL_WIDE_CONT) return;   /* (drawn with its first half) */
    int scale = term_fb_scale < 1 ? 1 : term_fb_scale;
    gfx_draw_char_scaled_cp((int)col * 8 * scale, (int)row * 8 * scale, scale, vt_chars[CONSOLE_VT][row][col],
                         vga_color_rgb(color & 0x0F), vga_color_rgb((color >> 4) & 0x0F));
}

static void fb_draw_cursor_overlay(size_t row, size_t col) {
    if (row >= terminal_fb_rows() || col >= terminal_fb_cols()) return;
    g_ov_valid = 1;
    g_ov_row = row;
    g_ov_col = col;

    uint8_t fg = vt_colors[CONSOLE_VT][row][col] & 0x0F;
    int scale = term_fb_scale < 1 ? 1 : term_fb_scale;
    int h = (scale > 1) ? 2 : 1;
    int cells = col + 1 < FB_MAX_COLS && vt_chars[CONSOLE_VT][row][col + 1] == TERMINAL_WIDE_CONT ? 2 : 1;
    gfx_fill_rect((int)col * 8 * scale, (int)row * 8 * scale + (8 * scale - h), 8 * scale * cells, h, vga_color_rgb(fg));
}

static void console_cursor(size_t* row, size_t* col) {
    /* the live copy is term_row/col while vt0 is the active vt */
    *row = (vt_active == CONSOLE_VT) ? term_row : vt_row[CONSOLE_VT];
    *col = (vt_active == CONSOLE_VT) ? term_col : vt_col[CONSOLE_VT];
}

/* ── a task's output for a program (kernel commands run as /bin programs:
 * kernel/kcmd.c) - written to its stdout instead of the screen, the colours
 * and cursor moves as ANSI escapes when that is a terminal ── */
#define REDIR_MAX 32
typedef struct {
    int    pid;                     /* the task (0: a free slot) */
    void (*put)(void* ctx, const char* s, uint32_t n);
    void*  ctx;
    int    ansi, cols, rows;
    int    fg, bg;                  /* the colour last sent (-1: none yet) */
    char   buf[512];
    uint32_t n;
} redir_t;
static redir_t g_redir[REDIR_MAX];
static int g_nredir;

/* the consoles' sink (kernel/vcons.c): while they run, what the kernel
 * prints for the screen goes to them as text with escapes instead */
static redir_t g_sink;
static int g_sink_on;

static redir_t* task_redir(void) {
    if (!g_nredir) return NULL;
    int me = task_current_pid() + 1;
    for (int i = 0; i < REDIR_MAX; i++) if (g_redir[i].pid == me) return &g_redir[i];
    return NULL;
}
static redir_t* redir_cur(void) {
    redir_t* r = task_redir();
    if (r) return r;
    return g_sink_on && vt_active == CONSOLE_VT ? &g_sink : NULL;
}
static void r_flush(redir_t* r) {
    if (r->n) { uint32_t n = r->n; r->n = 0; r->put(r->ctx, r->buf, n); }
}
static void r_out(redir_t* r, const char* s, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) {
        if (r->n == sizeof(r->buf)) r_flush(r);
        r->buf[r->n++] = s[i];
    }
    if (r == &g_sink) r_flush(r);           /* (its text right away: any task writes there) */
}
static void r_str(redir_t* r, const char* s) { r_out(r, s, (uint32_t)strlen(s)); }

/* the VGA colour as an ANSI one (light grey on black: the default) */
static void r_color(redir_t* r, int fg, int bg) {
    if (!r->ansi || (fg == r->fg && bg == r->bg)) return;
    static const uint8_t ansi[8] = { 0, 4, 2, 6, 1, 5, 3, 7 };
    char e[32];
    if (fg == VGA_COLOR_LIGHT_GREY && bg == VGA_COLOR_BLACK) ksnprintf(e, sizeof(e), "\x1b[0m");
    else if (bg == VGA_COLOR_BLACK) ksnprintf(e, sizeof(e), "\x1b[0;%um", (fg & 8 ? 90u : 30u) + ansi[fg & 7]);
    else ksnprintf(e, sizeof(e), "\x1b[0;%u;%um", (fg & 8 ? 90u : 30u) + ansi[fg & 7], (bg & 8 ? 100u : 40u) + ansi[bg & 7]);
    r_str(r, e);
    r->fg = fg;
    r->bg = bg;
}

int terminal_redirect_begin(void (*put)(void* ctx, const char* s, uint32_t n), void* ctx, int ansi, int cols, int rows) {
    for (int i = 0; i < REDIR_MAX; i++) {
        if (g_redir[i].pid) continue;
        redir_t* r = &g_redir[i];
        memset(r, 0, sizeof(*r));
        r->put = put; r->ctx = ctx; r->ansi = ansi;
        r->cols = cols > 0 ? cols : 80; r->rows = rows > 0 ? rows : 24;
        r->fg = VGA_COLOR_LIGHT_GREY; r->bg = VGA_COLOR_BLACK;
        r->pid = task_current_pid() + 1;
        g_nredir++;
        return 0;
    }
    return -1;
}

void terminal_redirect_end(void) {
    redir_t* r = redir_cur();
    if (!r) return;
    r_color(r, VGA_COLOR_LIGHT_GREY, VGA_COLOR_BLACK);
    r_flush(r);
    r->pid = 0;
    g_nredir--;
}

int terminal_redirected(void) { return task_redir() != NULL; }

static int capturing(void);
static int g_cap_held;              /* (the 32-bit shell's `> file` too) */
void* terminal_redirect_hold(void) {
    redir_t* r = task_redir();
    g_cap_held = capturing();
    if (r) r->pid = -r->pid;
    return r;
}

void terminal_redirect_unhold(void* h) {
    redir_t* r = (redir_t*)h;
    if (r) r->pid = -r->pid;
    g_cap_held = 0;
}

void terminal_console_sink(void (*put)(void* ctx, const char* s, uint32_t n), void* ctx, int cols, int rows) {
    if (!put) { g_sink_on = 0; return; }
    memset(&g_sink, 0, sizeof(g_sink));
    g_sink.put = put; g_sink.ctx = ctx; g_sink.ansi = 1;
    g_sink.cols = cols; g_sink.rows = rows;
    g_sink.fg = VGA_COLOR_LIGHT_GREY; g_sink.bg = VGA_COLOR_BLACK;
    g_sink_on = 1;
}

void terminal_console_sink_size(int cols, int rows) {
    g_sink.cols = cols;
    g_sink.rows = rows;
}

static void console_flush(void);

void terminal_flush(void) {
    { redir_t* r = redir_cur(); if (r) { r_flush(r); if (r != &g_sink) return; } }
    console_flush();
}

static int g_cursor_hidden;

static void console_flush(void) {
    if(crash_preview_active() || crash_in_progress())return;
    if (!fb_console_on()) return;
    if (splash_active()) return;            /* the boot screen is up: the text waits in the grid */
    size_t cr, cc;
    console_cursor(&cr, &cc);
    int cursor_moved = !g_ov_valid || g_ov_row != cr || g_ov_col != cc;
    if (!g_any_dirty && !g_pending_scroll && !cursor_moved) return;

    size_t rows = terminal_fb_rows();

    if (g_pending_scroll) {
        /* All the scrolls since the last flush: every row is painted again
         * from the text grid. (Moving the pixels up instead reads the whole
         * screen back from video memory - cheap in QEMU, but very slow on
         * real graphics cards and VirtualBox, and the more pixels the
         * slower: boot took ages at a resolution above 800x600.) */
        mark_all_dirty();
        g_pending_scroll = 0;
        g_ov_valid = 0;
    }
    if (g_ov_valid && (g_ov_row != cr || g_ov_col != cc)) mark_dirty(g_ov_row);   /* erase old underline */

    size_t cols = terminal_fb_cols();
    for (size_t r = 0; r < rows; r++) {
        if (!g_dirty[r]) continue;
        g_dirty[r] = 0;
        for (size_t c = 0; c < cols; c++) fb_draw_cell(r, c);
    }
    g_any_dirty = 0;
    if (!g_cursor_hidden) fb_draw_cursor_overlay(cr, cc);
    else g_ov_valid = 1, g_ov_row = cr, g_ov_col = cc;
    fb_present();
    g_last_flush_ms = timer_ms();
}

static void maybe_flush(void) {
    if ((uint32_t)(timer_ms() - g_last_flush_ms) >= FLUSH_INTERVAL_MS) terminal_flush();
}

static void fb_refresh_cursor(size_t old_row, size_t old_col) {
    /* interactive cursor movement: paint right away */
    (void)old_row; (void)old_col;
    if (fb_console_target()) terminal_flush();
}

static void fb_redraw_all(void) {
    if (!fb_console_on()) return;
    g_ov_valid = 0;
    g_pending_scroll = 0;
    mark_all_dirty();
    terminal_flush();
}

static inline void outb(uint16_t port, uint8_t val) {
    __asm__ volatile("outb %0,%1"::"a"(val),"Nd"(port));
}

static void terminal_update_cursor(void) {
    uint16_t pos = (uint16_t)(term_row * VGA_WIDTH + term_col);
    outb(0x3D4, 0x0F);
    outb(0x3D5, (uint8_t)(pos & 0xFF));
    outb(0x3D4, 0x0E);
    outb(0x3D5, (uint8_t)((pos >> 8) & 0xFF));
}

static void terminal_cursor_enable(void) {
    outb(0x3D4, 0x0A);
    outb(0x3D5, 0x0E); /* start scanline */
    outb(0x3D4, 0x0B);
    outb(0x3D5, 0x0F); /* end scanline */
}

static inline uint8_t vga_entry_color(uint8_t fg, uint8_t bg) {
    return fg | bg << 4;
}

/* VGA text mode draws code page 437: the Latin-1 characters it has */
static const unsigned char LATIN1_CP437[96] = {
    0xFF,0xAD,0x9B,0x9C,'?', 0x9D,'|', 0x15,'"', 'c', 0xA6,0xAE,0xAA,'-', 'r', '-',
    0xF8,0xF1,0xFD,'3', '\'','?', 0x14,0xFA,',', '1', 0xA7,0xAF,0xAC,0xAB,'?', 0xA8,
    'A', 'A', 'A', 'A', 0x8E,0x8F,0x92,0x80,'E', 0x90,'E', 'E', 'I', 'I', 'I', 'I',
    'D', 0xA5,'O', 'O', 'O', 'O', 0x99,'x', 'O', 'U', 'U', 'U', 0x9A,'Y', '?', 0xE1,
    0x85,0xA0,0x83,'a', 0x84,0x86,0x91,0x87,0x8A,0x82,0x88,0x89,0x8D,0xA1,0x8C,0x8B,
    '?', 0xA4,0x95,0xA2,0x93,'o', 0x94,0xF6,'o', 0x97,0xA3,0x96,0x81,'y', '?', 0x98,
};
/* ... and beyond Latin-1, what code page 437 has: box drawing, shades,
 * arrows, card suits, Greek and maths */
static const struct { uint16_t cp; uint8_t g; } UNI_CP437[] = {
    { 0x2500, 0xC4 }, { 0x2502, 0xB3 }, { 0x250C, 0xDA }, { 0x2510, 0xBF }, { 0x2514, 0xC0 }, { 0x2518, 0xD9 },
    { 0x251C, 0xC3 }, { 0x2524, 0xB4 }, { 0x252C, 0xC2 }, { 0x2534, 0xC1 }, { 0x253C, 0xC5 },
    { 0x2550, 0xCD }, { 0x2551, 0xBA }, { 0x2554, 0xC9 }, { 0x2557, 0xBB }, { 0x255A, 0xC8 }, { 0x255D, 0xBC },
    { 0x2560, 0xCC }, { 0x2563, 0xB9 }, { 0x2566, 0xCB }, { 0x2569, 0xCA }, { 0x256C, 0xCE },
    { 0x2580, 0xDF }, { 0x2584, 0xDC }, { 0x2588, 0xDB }, { 0x258C, 0xDD }, { 0x2590, 0xDE },
    { 0x2591, 0xB0 }, { 0x2592, 0xB1 }, { 0x2593, 0xB2 }, { 0x25A0, 0xFE },
    { 0x2190, 0x1B }, { 0x2191, 0x18 }, { 0x2192, 0x1A }, { 0x2193, 0x19 }, { 0x2194, 0x1D }, { 0x2195, 0x12 },
    { 0x25B2, 0x1E }, { 0x25BA, 0x10 }, { 0x25BC, 0x1F }, { 0x25C4, 0x11 }, { 0x25CB, 0x09 }, { 0x25D8, 0x08 },
    { 0x263A, 0x01 }, { 0x263B, 0x02 }, { 0x2665, 0x03 }, { 0x2666, 0x04 }, { 0x2663, 0x05 }, { 0x2660, 0x06 },
    { 0x2022, 0x07 }, { 0x266A, 0x0D }, { 0x266B, 0x0E }, { 0x263C, 0x0F }, { 0x2302, 0x7F },
    { 0x03B1, 0xE0 }, { 0x0393, 0xE2 }, { 0x03C0, 0xE3 }, { 0x03A3, 0xE4 }, { 0x03C3, 0xE5 }, { 0x03C4, 0xE7 },
    { 0x03A6, 0xE8 }, { 0x0398, 0xE9 }, { 0x03A9, 0xEA }, { 0x03B4, 0xEB }, { 0x221E, 0xEC }, { 0x03C6, 0xED },
    { 0x03B5, 0xEE }, { 0x2229, 0xEF }, { 0x2261, 0xF0 }, { 0x2265, 0xF2 }, { 0x2264, 0xF3 }, { 0x2248, 0xF7 },
    { 0x2219, 0xF9 }, { 0x221A, 0xFB }, { 0x207F, 0xFC }, { 0x20A7, 0x9E }, { 0x0192, 0x9F },
};

static char vga_glyph(uint32_t cp) {
    if (cp < 0x80) return (char)cp;
    if (cp >= 0xA0 && cp <= 0xFF) return (char)LATIN1_CP437[cp - 0xA0];
    for (unsigned i = 0; i < sizeof(UNI_CP437) / sizeof(UNI_CP437[0]); i++)
        if (UNI_CP437[i].cp == cp) return (char)UNI_CP437[i].g;
    return '?';
}

char terminal_cp437(uint32_t cp) { return vga_glyph(cp); }

static inline uint16_t vga_entry(char c, uint8_t color) {
    return (uint16_t)c | (uint16_t)color << 8;
}

static size_t terminal_usable_height(void) {
    size_t h = terminal_height();
    if (term_reserved_bottom >= h) return 0;
    return h - term_reserved_bottom;
}

void terminal_init(void) {
    term_row   = 0;
    term_col   = 0;
    term_color = vga_entry_color(VGA_COLOR_LIGHT_GREY, VGA_COLOR_BLACK);
    term_buf   = VGA_MEMORY;
    term_reserved_bottom = 0;
    terminal_cursor_enable();

    /* If framebuffer exists, default shell output to framebuffer (pre-startx). */
    if (fb_available()) {
        term_mode = TERMINAL_MODE_FRAMEBUFFER;
        term_fb_scale = 1; /* smaller font */
    }
    vt_active = 0;
    vt_row[0] = 0;
    vt_col[0] = 0;
    vt_color[0] = term_color;
    fb_recompute_grid();
    terminal_clear();
}

static void putentry_cp(uint32_t cp, uint8_t fg, uint8_t bg, size_t row, size_t col);


void terminal_clear(void) {
    if (capturing()) return;
    { redir_t* r = redir_cur(); if (r) { if (r->ansi) r_str(r, "\x1b[H\x1b[2J"); return; } }
    tty_clear_screen((int)vt_active);
    g_term_gen++;
    size_t h = terminal_usable_height();
    size_t w = terminal_width();

    if (term_mode == TERMINAL_MODE_SUSPENDED) {
        for (size_t y = 0; y < h; y++) {
            for (size_t x = 0; x < w; x++) {
                vt_chars[vt_active][y][x] = ' ';
                vt_colors[vt_active][y][x] = vt_color[vt_active];
            }
        }
        vt_row[vt_active] = 0;
        vt_col[vt_active] = 0;
        term_row = 0;
        term_col = 0;
        return;
    }

    if (term_mode == TERMINAL_MODE_FRAMEBUFFER && gfx_available()) {
        for (size_t y = 0; y < h; y++) {
            for (size_t x = 0; x < w; x++) {
                vt_chars[vt_active][y][x] = ' ';
                vt_colors[vt_active][y][x] = vt_color[vt_active];
            }
        }
        term_row = 0;
        term_col = 0;
        vt_row[vt_active] = 0;
        vt_col[vt_active] = 0;
        fb_redraw_all();
        return;
    }

    for (size_t y = 0; y < h; y++) {
        for (size_t x = 0; x < w; x++) {
            term_buf[y * VGA_WIDTH + x] = vga_entry(' ', term_color);
        }
    }
    term_row = 0;
    term_col = 0;
    terminal_update_cursor();
}

void terminal_setcolor(uint8_t fg, uint8_t bg) {
    { redir_t* r = redir_cur(); if (r) { r_color(r, fg, bg); return; } }
    term_color = vga_entry_color(fg, bg);
    vt_color[vt_active] = term_color;
}

static void terminal_scroll(void) {
    size_t h = terminal_usable_height();
    if (h == 0) return;
    size_t w = terminal_width();

    if ((term_mode == TERMINAL_MODE_FRAMEBUFFER && gfx_available()) || term_mode == TERMINAL_MODE_SUSPENDED) {
        memmove(&vt_chars[vt_active][0][0], &vt_chars[vt_active][1][0], (h - 1) * FB_MAX_COLS * sizeof(vt_chars[0][0][0]));
        memmove(&vt_colors[vt_active][0][0], &vt_colors[vt_active][1][0], (h - 1) * FB_MAX_COLS);
        for (size_t x = 0; x < w; x++) {
            vt_chars[vt_active][h - 1][x] = ' ';
            vt_colors[vt_active][h - 1][x] = vt_color[vt_active];
        }
        term_row = h - 1;
        term_col = 0;
        vt_row[vt_active] = term_row;
        vt_col[vt_active] = term_col;
        if (fb_console_target()) {
            /* dirty flags follow their text up; the pixels move at the
             * next flush, together with any further scrolls */
            memmove(g_dirty, g_dirty + 1, h - 1);
            g_dirty[h - 1] = 1;
            g_any_dirty = 1;
            g_pending_scroll++;
        }
        return;
    }

    for (size_t y = 1; y < h; y++)
        for (size_t x = 0; x < VGA_WIDTH; x++)
            term_buf[(y-1) * VGA_WIDTH + x] = term_buf[y * VGA_WIDTH + x];
    for (size_t x = 0; x < VGA_WIDTH; x++)
        term_buf[(h-1) * VGA_WIDTH + x] = vga_entry(' ', term_color);
    term_row = h - 1;
    term_col = 0;
}

static int g_serial_mirror = 1;

void terminal_serial_mirror(int on) {
    g_serial_mirror = on;
}

size_t terminal_get_width(void) {
    redir_t* r = redir_cur();
    return r ? (size_t)r->cols : terminal_width();
}

size_t terminal_get_height(void) {
    redir_t* r = redir_cur();
    return r ? (size_t)r->rows : terminal_usable_height();
}

/* Output capture for shell redirection (`cmd > file`): while a task
 * captures, what it prints goes into a buffer instead of the screen. */
static struct { int active, pid; char* buf; uint32_t len, cap; } g_cap;

int terminal_capture_start(void) {
    if (g_cap.active) return 0;
    g_cap.cap = 4096;
    g_cap.buf = (char*)kmalloc(g_cap.cap);
    if (!g_cap.buf) return 0;
    g_cap.len = 0;
    g_cap.pid = task_current_pid();
    g_cap.active = 1;
    return 1;
}

char* terminal_capture_stop(uint32_t* len) {
    char* b = g_cap.buf;
    *len = g_cap.len;
    g_cap.active = 0;
    g_cap.buf = NULL;
    return b;
}

static int capturing(void) {
    return g_cap.active && !g_cap_held && g_cap.pid == task_current_pid();
}

static void capture_putc(char c) {
    if (g_cap.len + 1 >= g_cap.cap) {
        if (g_cap.cap >= (32u << 20)) return;     /* the file size limit */
        char* nb = (char*)kmalloc(g_cap.cap * 2);
        if (!nb) return;
        memcpy(nb, g_cap.buf, g_cap.len);
        kfree(g_cap.buf);
        g_cap.buf = nb;
        g_cap.cap *= 2;
    }
    g_cap.buf[g_cap.len++] = c;
}

/* A wide character fills two cells (itself, then TERMINAL_WIDE_CONT):
 * writing over either half blanks the other one */
static void unwide(int v, size_t row, size_t col, size_t w) {
    uint32_t* line = vt_chars[v][row];
    if (line[col] == TERMINAL_WIDE_CONT) {
        if (col > 0) line[col - 1] = ' ';
    } else if (col + 1 < w && line[col + 1] == TERMINAL_WIDE_CONT) {
        line[col + 1] = ' ';
    }
}

/* a printable character (cw columns) into the active vt's grid at the
 * cursor, which moves past it. A wide one with only the last column left
 * goes to the next line, like xterm's. */
static void grid_put(uint32_t cp, int cw, size_t w, size_t h) {
    int v = (int)vt_active;
    if (w > FB_MAX_COLS) w = FB_MAX_COLS;
    if (term_row >= FB_MAX_ROWS || term_col >= w) return;
    if (cw == 2 && term_col + 1 >= w) {
        unwide(v, term_row, term_col, w);
        vt_chars[v][term_row][term_col] = ' ';
        vt_colors[v][term_row][term_col] = vt_color[v];
        if (fb_console_target()) mark_dirty(term_row);
        term_col = 0;
        if (++term_row == h) terminal_scroll();
    }
    size_t row = term_row, col = term_col;
    if (row >= FB_MAX_ROWS || col >= w || col + (size_t)cw > w) return;
    unwide(v, row, col, w);
    if (cw == 2) unwide(v, row, col + 1, w);
    vt_chars[v][row][col] = cp;
    vt_colors[v][row][col] = vt_color[v];
    if (cw == 2) {
        vt_chars[v][row][col + 1] = TERMINAL_WIDE_CONT;
        vt_colors[v][row][col + 1] = vt_color[v];
    }
    if (fb_console_target()) mark_dirty(row);
    term_col = col + (size_t)cw;
    if (term_col >= w) {
        term_col = 0;
        if (++term_row == h) terminal_scroll();
    }
}

/* backspace: one character left (both cells of a wide one), blanked */
static void grid_back(void) {
    int v = (int)vt_active;
    size_t col = term_col, row = term_row;
    if (col == 0 || col > FB_MAX_COLS || row >= FB_MAX_ROWS) return;
    col--;
    if (col > 0 && vt_chars[v][row][col] == TERMINAL_WIDE_CONT) col--;
    unwide(v, row, col, FB_MAX_COLS);
    vt_chars[v][row][col] = ' ';
    vt_colors[v][row][col] = vt_color[v];
    term_col = col;
    if (fb_console_target()) mark_dirty(term_row);
}

void terminal_putchar(char c) {
    if (capturing()) { capture_putc(c); return; }
    { redir_t* r = redir_cur(); if (r) { r_out(r, &c, 1); if (c == '\n' && !r->ansi) r_flush(r); return; } }
    g_term_gen++;
    /* the console shell (vt0) is mirrored to the serial port */
    if (vt_active == 0 && g_serial_mirror) serial_putc(c);
    /* ...and an SSH session's vt to its client */
    if (g_serial_mirror && vt_active != 0) tty_mirror((int)vt_active, c);

    /* text is UTF-8: é comes as two bytes, € as three, and each fills one
     * cell - an emoji or CJK character two (u8_wcwidth) */
    uint32_t cp = (unsigned char)c;
    {
        unsigned char b = (unsigned char)c;
        int v = (int)vt_active;
        if (b >= 0x80) {
            if ((b & 0xC0) == 0x80) {
                if (!vt_u8_need[v]) {
                    cp = 0xFFFD;
                } else {
                    vt_u8_cp[v] = vt_u8_cp[v] << 6 | (b & 0x3F);
                    if (--vt_u8_need[v]) return;
                    cp = vt_u8_cp[v];
                }
            } else {
                vt_u8_need[v] = (uint8_t)(b >= 0xF0 ? 3 : b >= 0xE0 ? 2 : b >= 0xC0 ? 1 : 0);
                vt_u8_cp[v] = b & (0x3Fu >> vt_u8_need[v]);
                if (vt_u8_need[v]) return;
                cp = 0xFFFD;
            }
        } else {
            vt_u8_need[v] = 0;
        }
    }

    int cw = 1;
    if (cp >= 0x300) {
        cw = u8_wcwidth(cp);
        if (!cw) return;                          /* a combining mark, a joiner: nothing to draw */
    }

    size_t h = terminal_usable_height();
    if (h == 0) return;
    size_t w = terminal_width();

    if (term_mode == TERMINAL_MODE_FRAMEBUFFER && gfx_available() && vt_active == CONSOLE_VT) {
        /* text grid only; the pixels follow in terminal_flush() */
        if (c == '\n') {
            term_col = 0;
            if (++term_row == h) terminal_scroll();
        } else if (c == '\r') {
            term_col = 0;
        } else if (c == '\b') {
            grid_back();
        } else {
            grid_put(cp, cw, w, h);
        }
        vt_row[CONSOLE_VT] = term_row;
        vt_col[CONSOLE_VT] = term_col;
        maybe_flush();
        return;
    }

    if (term_mode == TERMINAL_MODE_SUSPENDED || (term_mode == TERMINAL_MODE_FRAMEBUFFER && gfx_available())) {
        /* Keep backing store up to date so GUI can render terminal window
         * (also: a hidden window's shell writing while the console is up) */
        if (c == '\n') {
            term_col = 0;
            if (++term_row == h) terminal_scroll();
            vt_row[vt_active] = term_row;
            vt_col[vt_active] = term_col;
            return;
        }
        if (c == '\r') { term_col = 0; return; }
        if (c == '\b') {
            grid_back();
            vt_row[vt_active] = term_row;
            vt_col[vt_active] = term_col;
            return;
        }
        grid_put(cp, cw, w, h);
        vt_row[vt_active] = term_row;
        vt_col[vt_active] = term_col;
        return;
    }

    /* VGA text mode (no framebuffer) */
    if (c == '\n') {
        term_col = 0;
        if (++term_row == h)
            terminal_scroll();
        terminal_update_cursor();
        return;
    }
    if (c == '\r') {
        term_col = 0;
        terminal_update_cursor();
        return;
    }
    if (c == '\b') {
        if (term_col > 0) {
            term_col--;
            term_buf[term_row * VGA_WIDTH + term_col] = vga_entry(' ', term_color);
        }
        terminal_update_cursor();
        return;
    }

    for (int k = 0; k < cw; k++) {               /* (a wide character: its stand-in and a blank) */
        term_buf[term_row * VGA_WIDTH + term_col] = vga_entry(k ? ' ' : vga_glyph(cp), term_color);
        if (++term_col == w) {
            term_col = 0;
            if (++term_row == h)
                terminal_scroll();
        }
    }
    vt_row[vt_active] = term_row;
    vt_col[vt_active] = term_col;
    terminal_update_cursor();
}

void terminal_write(const char* str) {
    for (size_t i = 0; str[i]; i++)
        terminal_putchar(str[i]);
}

void terminal_writeln(const char* str) {
    terminal_write(str);
    terminal_putchar('\n');
}

void terminal_write_color(const char* str, uint8_t fg, uint8_t bg) {
    redir_t* r = redir_cur();
    if (r) {
        int ofg = r->fg, obg = r->bg;
        r_color(r, fg, bg);
        terminal_write(str);
        r_color(r, ofg, obg);
        return;
    }
    uint8_t saved = term_color, saved_vt = vt_color[vt_active];
    terminal_setcolor(fg, bg);
    terminal_write(str);
    term_color = saved;
    vt_color[vt_active] = saved_vt;     /* (terminal_clear paints with it) */
}

void terminal_cursor_left(void) {
    { redir_t* r = redir_cur(); if (r) { if (r->ansi) r_str(r, "\x1b[D"); return; } }
    g_term_gen++;
    if (term_col > 0) {
        size_t old_row = term_row, old_col = term_col;
        term_col--;
        if (term_col > 0 && term_mode != TERMINAL_MODE_VGA_TEXT && vt_chars[vt_active][term_row][term_col] == TERMINAL_WIDE_CONT)
            term_col--;                           /* (onto the wide character's first half) */
        if (term_mode != TERMINAL_MODE_FRAMEBUFFER) terminal_update_cursor();
        else fb_refresh_cursor(old_row, old_col);
    }
}

void terminal_cursor_right(void) {
    { redir_t* r = redir_cur(); if (r) { if (r->ansi) r_str(r, "\x1b[C"); return; } }
    g_term_gen++;
    size_t w = terminal_width();
    if (term_col + 1 < w) {
        size_t old_row = term_row, old_col = term_col;
        term_col++;
        if (term_col + 1 < w && term_mode != TERMINAL_MODE_VGA_TEXT && vt_chars[vt_active][term_row][term_col] == TERMINAL_WIDE_CONT)
            term_col++;                           /* (past a wide character) */
        if (term_mode != TERMINAL_MODE_FRAMEBUFFER) terminal_update_cursor();
        else fb_refresh_cursor(old_row, old_col);
    }
}

void terminal_set_cursor(size_t row, size_t col) {
    {
        redir_t* r = redir_cur();
        if (r) {
            if (r->ansi) { char e[24]; ksnprintf(e, sizeof(e), "\x1b[%u;%uH", (unsigned)row + 1, (unsigned)col + 1); r_str(r, e); }
            return;
        }
    }
    g_term_gen++;
    size_t h = terminal_usable_height();
    size_t w = terminal_width();
    size_t old_row = term_row, old_col = term_col;
    if (h == 0) { row = 0; col = 0; }
    else if (row >= h) row = h - 1;
    if (col >= w)  col = w - 1;
    term_row = row;
    term_col = col;
    if (term_mode != TERMINAL_MODE_FRAMEBUFFER) terminal_update_cursor();
    else fb_refresh_cursor(old_row, old_col);
}

void terminal_get_cursor(size_t* row, size_t* col) {
    if (row) *row = term_row;
    if (col) *col = term_col;
}

void terminal_set_reserved_bottom(size_t rows) {
    if (rows >= VGA_HEIGHT) rows = VGA_HEIGHT - 1;
    term_reserved_bottom = rows;
    size_t h = terminal_usable_height();
    if (h == 0) {
        term_row = 0;
        term_col = 0;
    } else {
        if (term_row >= h) term_row = h - 1;
        if (term_col >= VGA_WIDTH) term_col = VGA_WIDTH - 1;
    }
    if (term_mode != TERMINAL_MODE_FRAMEBUFFER) terminal_update_cursor();
}

void terminal_putentryat(char c, uint8_t fg, uint8_t bg, size_t row, size_t col) {
    putentry_cp((unsigned char)c, fg, bg, row, col);
}

static void putentry_cp(uint32_t cp, uint8_t fg, uint8_t bg, size_t row, size_t col) {
    {
        redir_t* r = redir_cur();
        if (r) {
            /* (a cell somewhere: the cursor kept where it was - top, the editor) */
            if (!r->ansi || cp == TERMINAL_WIDE_CONT) return;
            char e[40];
            int ofg = r->fg, obg = r->bg;
            ksnprintf(e, sizeof(e), "\x1b" "7\x1b[%u;%uH", (unsigned)row + 1, (unsigned)col + 1);
            r_str(r, e);
            r_color(r, fg, bg);
            char u[4];
            int n = cp < 0x80 ? (u[0] = (char)cp, 1) : cp < 0x800 ? (u[0] = (char)(0xC0 | cp >> 6), u[1] = (char)(0x80 | (cp & 63)), 2)
                  : cp < 0x10000 ? (u[0] = (char)(0xE0 | cp >> 12), u[1] = (char)(0x80 | ((cp >> 6) & 63)), u[2] = (char)(0x80 | (cp & 63)), 3)
                  : (u[0] = (char)(0xF0 | cp >> 18), u[1] = (char)(0x80 | ((cp >> 12) & 63)), u[2] = (char)(0x80 | ((cp >> 6) & 63)), u[3] = (char)(0x80 | (cp & 63)), 4);
            r_out(r, u, (uint32_t)n);
            r_color(r, ofg, obg);
            r_str(r, "\x1b" "8");
            return;
        }
    }
    g_term_gen++;
    if (row >= VGA_HEIGHT || col >= VGA_WIDTH) return;
    if (term_mode == TERMINAL_MODE_FRAMEBUFFER && gfx_available()) {
        uint8_t color = vga_entry_color(fg, bg);
        if (cp != TERMINAL_WIDE_CONT) unwide((int)vt_active, row, col, FB_MAX_COLS);
        else if (col + 1 < FB_MAX_COLS && vt_chars[vt_active][row][col + 1] == TERMINAL_WIDE_CONT) vt_chars[vt_active][row][col + 1] = ' ';
        vt_chars[vt_active][row][col] = cp;
        vt_colors[vt_active][row][col] = color;
        if (vt_active == CONSOLE_VT) { mark_dirty(row); terminal_flush(); }
        return;
    }

    uint8_t color = vga_entry_color(fg, bg);
    term_buf[row * VGA_WIDTH + col] = vga_entry(cp == TERMINAL_WIDE_CONT ? ' ' : vga_glyph(cp), color);
}

void terminal_write_at(const char* str, uint8_t fg, uint8_t bg, size_t row, size_t col) {
    if (!str) return;
    size_t x = col;
    int len = (int)strlen(str);
    for (int i = 0; i < len && x < VGA_WIDTH; ) {
        uint32_t cp = u8_decode(str, len, &i);                         /* (a UTF-8 character a cell, */
        int cw = u8_wcwidth(cp);                                       /*  a wide one two) */
        if (!cw) continue;
        if (cw == 2 && x + 1 >= VGA_WIDTH) break;
        putentry_cp(cp, fg, bg, row, x++);
        if (cw == 2) putentry_cp(TERMINAL_WIDE_CONT, fg, bg, row, x++);
    }
}

void terminal_screen_changed(void) {
    fb_recompute_grid();
    if (splash_active()) { splash_screen_changed(); return; }   /* (drawn again at the new size) */
    if (term_mode == TERMINAL_MODE_FRAMEBUFFER && gfx_available()) fb_redraw_all();
}

void terminal_set_mode(terminal_mode_t mode) {
    term_mode = mode;
    if (term_mode == TERMINAL_MODE_FRAMEBUFFER && gfx_available()) {
        fb_redraw_all();   /* back from the desktop: repaint everything */
    }
}

terminal_mode_t terminal_get_mode(void) {
    return term_mode;
}

void terminal_fb_set_scale(int scale) {
    if (scale < 1) scale = 1;
    if (scale > 4) scale = 4;
    term_fb_scale = scale;
    fb_recompute_grid();
    if (term_mode == TERMINAL_MODE_FRAMEBUFFER && gfx_available()) {
        fb_redraw_all();
    }
}

int terminal_fb_get_scale(void) {
    return term_fb_scale;
}

void terminal_fb_get_buffer(const uint32_t** chars, const uint8_t** colors, int* width, int* height, int* stride) {
    if (chars)  *chars = &vt_chars[vt_active][0][0];
    if (colors) *colors = (const uint8_t*)&vt_colors[vt_active][0][0];
    if (width)  *width = (int)terminal_width();
    if (height) *height = (int)terminal_height();
    if (stride) *stride = FB_MAX_COLS;
}

int terminal_vt_alloc(void) {
    g_term_gen++;
    for (int i = 1; i < VT_MAX; i++) {
        if (!vt_used[i]) {
            vt_used[i] = 1;
            vt_row[i] = 0;
            vt_col[i] = 0;
            vt_color[i] = vt_color[vt_active];
            for (size_t y = 0; y < FB_MAX_ROWS; y++) {
                for (size_t x = 0; x < FB_MAX_COLS; x++) {
                    vt_chars[i][y][x] = ' ';
                    vt_colors[i][y][x] = vt_color[i];
                }
            }
            return i;
        }
    }
    return -1;
}

void terminal_vt_free(int vt) {
    if (vt <= 0 || vt >= VT_MAX) return;
    vt_used[vt] = 0;
    if (vt_active == vt) terminal_vt_set_active(0);
}

void terminal_vt_set_active(int vt) {
    if (vt < 0 || vt >= VT_MAX) return;
    if (!vt_used[vt]) return;
    vt_active = vt;
    term_row = vt_row[vt_active];
    term_col = vt_col[vt_active];
    term_color = vt_color[vt_active];
}

int terminal_vt_get_active(void) {
    return vt_active;
}

void terminal_vt_get_buffer(int vt, const uint32_t** chars, const uint8_t** colors, int* width, int* height, int* stride) {
    if (vt < 0 || vt >= VT_MAX || !vt_used[vt]) {
        if (chars) *chars = NULL;
        if (colors) *colors = NULL;
        if (width) *width = 0;
        if (height) *height = 0;
        if (stride) *stride = 0;
        return;
    }
    if (chars)  *chars = &vt_chars[vt][0][0];
    if (colors) *colors = (const uint8_t*)&vt_colors[vt][0][0];
    if (width)  *width = (int)(vt_cols[vt] ? vt_cols[vt] : terminal_fb_cols());
    if (height) *height = (int)(vt_rows[vt] ? vt_rows[vt] : terminal_fb_rows());
    if (stride) *stride = FB_MAX_COLS;
}

void terminal_vt_get_cursor(int vt, size_t* row, size_t* col) {
    if (vt < 0 || vt >= VT_MAX || !vt_used[vt]) {
        if (row) *row = 0;
        if (col) *col = 0;
        return;
    }
    if (row) *row = vt_row[vt];
    if (col) *col = vt_col[vt];
}

int terminal_is_capturing(void) {
    return capturing();
}

void terminal_vt_set_size(int vt, int cols, int rows) {
    if (vt <= 0 || vt >= VT_MAX || !vt_used[vt]) return;
    if (cols < 10) cols = 10;
    if (rows < 3) rows = 3;
    if (cols > FB_MAX_COLS) cols = FB_MAX_COLS;
    if (rows > FB_MAX_ROWS) rows = FB_MAX_ROWS;
    size_t old_cols = vt_cols[vt] ? vt_cols[vt] : term_fb_cols;
    size_t old_rows = vt_rows[vt] ? vt_rows[vt] : term_fb_rows;
    if ((size_t)cols == old_cols && (size_t)rows == old_rows && vt_cols[vt]) return;
    /* the cursor's line stays visible: scroll the text up if the window got shorter */
    if (vt_row[vt] >= (size_t)rows) {
        size_t sh = vt_row[vt] - (size_t)rows + 1;
        memmove(&vt_chars[vt][0][0], &vt_chars[vt][sh][0], (FB_MAX_ROWS - sh) * FB_MAX_COLS * sizeof(vt_chars[0][0][0]));
        memmove(&vt_colors[vt][0][0], &vt_colors[vt][sh][0], (FB_MAX_ROWS - sh) * FB_MAX_COLS);
        for (size_t y = FB_MAX_ROWS - sh; y < FB_MAX_ROWS; y++)
            for (size_t x = 0; x < FB_MAX_COLS; x++) { vt_chars[vt][y][x] = ' '; vt_colors[vt][y][x] = vt_color[vt]; }
        vt_row[vt] -= sh;
    }
    /* cells that come into view are blank */
    for (size_t y = 0; y < FB_MAX_ROWS; y++)
        for (size_t x = 0; x < FB_MAX_COLS; x++)
            if ((y >= old_rows && y < (size_t)rows) || (x >= old_cols && x < (size_t)cols)) {
                vt_chars[vt][y][x] = ' ';
                vt_colors[vt][y][x] = vt_color[vt];
            }
    if (cols < FB_MAX_COLS)                       /* (no wide character cut in half at the edge) */
        for (size_t y = 0; y < (size_t)rows; y++)
            if (vt_chars[vt][y][cols] == TERMINAL_WIDE_CONT) { vt_chars[vt][y][cols] = ' '; vt_chars[vt][y][cols - 1] = ' '; }
    if (vt_col[vt] >= (size_t)cols) vt_col[vt] = (size_t)cols - 1;
    vt_cols[vt] = (size_t)cols;
    vt_rows[vt] = (size_t)rows;
    if (vt == vt_active) { term_row = vt_row[vt]; term_col = vt_col[vt]; }
    g_term_gen++;
}

/* ── the consoles (kernel/vcons.c) draw their screen straight into the
 * console's grid ── */
void terminal_console_size(int* cols, int* rows) {
    int fb = term_mode != TERMINAL_MODE_VGA_TEXT;
    *cols = (int)(fb ? terminal_fb_cols() : VGA_WIDTH);
    *rows = (int)(fb ? terminal_fb_rows() : VGA_HEIGHT);
}

void terminal_console_cell(int row, int col, uint32_t cp, uint8_t fg, uint8_t bg) {
    if (row < 0 || col < 0) return;
    uint8_t color = vga_entry_color(fg, bg);
    if (term_mode == TERMINAL_MODE_VGA_TEXT) {
        if (row >= VGA_HEIGHT || col >= VGA_WIDTH) return;
        VGA_MEMORY[row * VGA_WIDTH + col] = vga_entry(cp == TERMINAL_WIDE_CONT ? ' ' : vga_glyph(cp), color);
        return;
    }
    if (row >= FB_MAX_ROWS || col >= FB_MAX_COLS) return;
    if (vt_chars[CONSOLE_VT][row][col] == cp && vt_colors[CONSOLE_VT][row][col] == color) return;
    vt_chars[CONSOLE_VT][row][col] = cp;
    vt_colors[CONSOLE_VT][row][col] = color;
    if (fb_console_on()) mark_dirty((size_t)row);
    g_term_gen++;
}

void terminal_console_cursor(int row, int col, int visible) {
    if (row < 0) row = 0;
    if (col < 0) col = 0;
    vt_row[CONSOLE_VT] = (size_t)row;
    vt_col[CONSOLE_VT] = (size_t)col;
    if (vt_active == CONSOLE_VT) { term_row = (size_t)row; term_col = (size_t)col; }
    if (term_mode == TERMINAL_MODE_VGA_TEXT) {
        if (visible == g_cursor_hidden) {               /* (the hardware cursor on / off) */
            outb(0x3D4, 0x0A);
            outb(0x3D5, visible ? 0x0E : 0x20);
        }
        uint16_t pos = (uint16_t)(row * VGA_WIDTH + col);
        outb(0x3D4, 0x0F); outb(0x3D5, (uint8_t)(pos & 0xFF));
        outb(0x3D4, 0x0E); outb(0x3D5, (uint8_t)(pos >> 8));
    }
    g_cursor_hidden = !visible;
}

void terminal_console_flush(void) {
    console_flush();
}

void terminal_console_repaint(void) {
    if (term_mode == TERMINAL_MODE_FRAMEBUFFER) fb_redraw_all();
}

/* what the console shows at row, col (the consoles take it over: tty1 starts with it) */
void terminal_console_read(int row, int col, uint32_t* cp, uint8_t* fg, uint8_t* bg) {
    uint8_t color = 0x07;
    *cp = ' ';
    if (term_mode == TERMINAL_MODE_VGA_TEXT) {
        if (row < VGA_HEIGHT && col < VGA_WIDTH) {
            uint16_t e = VGA_MEMORY[row * VGA_WIDTH + col];
            *cp = (e & 0xFF) < 0x80 ? (e & 0xFF) : '?';
            color = (uint8_t)(e >> 8);
        }
    } else if (row < FB_MAX_ROWS && col < FB_MAX_COLS) {
        *cp = vt_chars[CONSOLE_VT][row][col];
        color = vt_colors[CONSOLE_VT][row][col];
    }
    *fg = color & 0x0F;
    *bg = (color >> 4) & 0x0F;
}

void terminal_console_get_cursor(int* row, int* col) {
    size_t r, c;
    console_cursor(&r, &c);
    *row = (int)r;
    *col = (int)c;
}

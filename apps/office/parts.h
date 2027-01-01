/* SPDX-License-Identifier: GPL-3.0-or-later */
/* What the windows of the office programs are made of: text, fields to type
 * in (draw.c), questions, menus, buttons, colours (parts.c). The program has the tables
 * and the few functions named here as its own */
#ifndef OFFICE_PARTS_H
#define OFFICE_PARTS_H
#include <banana.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "gfx.h"
#include "theme.h"
#include "i18n.h"
#include "ctxmenu.h"

/* ── the window ── */
extern int       W, H;                   /* its size */
extern uint32_t* PX;                     /* its pixels */
extern uint32_t  g_gen;                  /* goes up: draw again */
extern int       g_mx, g_my;             /* the mouse */

#define MENU_H  24
#define TOOL_H  34
#define SB      12                       /* a scroll bar */
#define C_BAR   TC(0x1F252E)
#define C_PAGE  TC(0x181C22)
#define C_INK   TC(0xE8EEF6)
#define C_DIM   TC(0x9AA6B6)
#define C_LINE  TC(0x2E3541)
#define C_FIELD TC(0x262C36)
#define C_EDGE  TC(0x434D5E)
#define C_SEL   TC(0x3A7BD5)
#define C_ERR   TC(0xF08070)
#define N(m) ((int)(sizeof(m) / sizeof((m)[0])))

static inline int least(int a, int b) { return a < b ? a : b; }
static inline int most(int a, int b) { return a > b ? a : b; }
static inline int in(int x, int y, int x0, int y0, int w, int h) { return x >= x0 && y >= y0 && x < x0 + w && y < y0 + h; }

/* ── text ── */
int  text_w(const char* s, int bold, int px);
int  text_n(const char* s, int n, int font, int px);                   /* of n bytes, in one of font.h's */
int  text_h(int px);                     /* a line's height */
int  text_up(int px);                    /* ... its letters' above their foot */
/* drawn from x with its top at y, inside x0..x1, y0..y1 */
void text_at(int x, int y, int x0, int y0, int x1, int y1, const char* s, int bold, int italic, int px, uint32_t color);
/* n bytes in one of font.h's, their foot at `base` */
void text_foot(int x, int base, int x0, int y0, int x1, int y1, const char* s, int n, int font, int italic, int px, uint32_t color);
void box(int x0, int y0, int x1, int y1, uint32_t c);                  /* filled, kept inside the window */
void shade(int x0, int y0, int x1, int y1, uint32_t c, int alpha);
void ln(int x0, int y0, int x1, int y1, uint32_t c);
void letter(int x, int y, const char* s, int bold, int italic, int px, uint32_t c);                                           /* in the middle of 16 x 16 */

/* ── what it says at the bottom, until the next key ── */
extern char g_say[240];
extern int  g_say_bad;
void say(const char* s, int bad);

/* ── a line of text to type in ── */
typedef struct { char t[400]; int cur, all; } field_t;                 /* all: the next letter replaces it */
void field_set(field_t* f, const char* s);
void field_key(field_t* f, int k);
void field_draw(const field_t* f, int x, int y, int w, int h, int on);

/* the box Ctrl+F opens */
extern field_t g_find;
extern int     g_finding;
void find_box(int right, int y, int on); /* drawn; its right end, its top */
int  find_hit(int x, int y);             /* 0 not in it, 1 its text, 2 Next, 3 closed */

/* ── what is over the window ── */
enum { P_NONE, P_ASK, P_COLOR, P_PAPER, P_KEYS, P_OWN };
extern int g_pop;
typedef void (*answer_t)(int button);    /* 0: the first ...; the last one is Cancel */
void ask(answer_t done, const char* b0, const char* b1, const char* b2, const char* fmt, const char* what);
void ask_draw(void);
void ask_key(int code, int k);           /* kbnav.h's */
void ask_click(int x, int y);
void colors_open(int pop);               /* P_COLOR: letters', P_PAPER: what is behind them */
void colors_draw(void);
#define COLOR_NONE 0xFFFFFFFFu
int  colors_click(int x, int y, uint32_t* c);                          /* 1: one was chosen (COLOR_NONE: none of them) */
void keys_draw(const char* const (*keys)[2], int n);

/* ── commands ── (those every program has; its own from CMD_OWN on) */
enum {
    CMD_NONE, CMD_NEW, CMD_OPEN, CMD_SAVE, CMD_SAVE_AS, CMD_CLOSE, CMD_UNDO, CMD_REDO, CMD_CUT, CMD_COPY, CMD_PASTE, CMD_CLEAR, CMD_ALL, CMD_FIND, CMD_FIND_NEXT,
    CMD_BOLD, CMD_ITALIC, CMD_UNDERLINE, CMD_STRIKE, CMD_LEFT, CMD_CENTER, CMD_RIGHT, CMD_COLOR, CMD_BIGGER, CMD_SMALLER, CMD_PLAIN, CMD_ABOUT_KEYS, CMD_PDF, CMD_PRINT, CMD_OWN = 100,
};
typedef struct { int cmd; const char* name; const char* key; } item_t;
typedef struct { const char* name; const int* m; int n; } menu_t;
/* the program's */
extern const item_t ITEMS[];
extern const int    NITEMS;
extern const menu_t MENUS[];
extern const int    NMENUS;
extern const int    TOOLS[];             /* 0: a line between */
extern const int    NTOOLS;
void do_it(int cmd);
int  off(int cmd);                       /* nothing it could do now */
int  on(int cmd);                        /* what it does is so already */
int  menu_ready(void);                   /* a menu is about to open: 0 it cannot */
int  icon_own(int cmd, int x, int y, uint32_t c);                      /* 16 x 16: 0 it has none (parts.c draws those every program has) */
uint32_t ink_now(void);                  /* the letters' colour, for its button */
int  tool_text(int cmd, char* t, size_t cap);                          /* a button with a text and a list: its width; 0 an icon's */

/* ── menus, buttons ── */
extern int g_menu;                       /* the one open, -1 another list */
const item_t* item(int cmd);
void open_at(int x, int y, const int* cmds, int n);
void do_command(int id, void* arg);
void menus_draw(void);
int  menu_at(int x, int y);
void menu_open(int i);
int  tool_at(int x, int y);
int  tool_x(int cmd);                    /* where its button is */
void tools_draw(void);
const char* tool_says(void);             /* what the button under the mouse does; NULL none */
const char* lost_text(const char* lost); /* "charts, links": each in the person's language */
int  kb(int k, int mods);                /* kbnav.h's name of a key */

/* ── files' names ── */
const char* base(const char* p);
int  ends(const char* p, const char* e);
const char* folder(const char* path);    /* of the file, or Documents */

/* ── the file ── */
typedef struct {
    const char* unnamed;                 /* "Workbook" */
    const char* type;                    /* ".xlsx": the kind that keeps all */
    const char* const* types;            /* all it can open; NULL after the last */
    const char *open, *only, *without;   /* the open window's title; "%s keeps only ..."; "Saving removes ...: %s" */
    int  (*dirty)(void);
    void (*fresh)(void);                 /* a new one is in the window */
    void (*load)(const char* path);      /* this one is; or it says why not */
    int  (*save)(const char* path, char* err, size_t cap);           /* 0: saved, and no longer dirty */
    int  (*pdf)(const char* path, char* err, size_t cap);            /* as it is on paper: 0, or why not (in English) */
    int  (*more)(void);                  /* there is more in it than a text file keeps */
    const char* (*lost)(void);           /* what its file has that is not kept: "charts, links" */
} files_t;
extern const files_t FILES;              /* the program's */
extern char g_path[1024];                /* the file, "" none yet */
extern int  g_quit;
void file_taken(const char* path);       /* what is in the window is this one's now */
int  file_ours(const char* name);
int  file_do(int cmd);                   /* New, Open, Save, Save As, Export as PDF, Print, Close: 1 */
void file_open(const char* path);        /* dropped on the window: first, is the one in it saved? */
void file_first(const char* arg);        /* the command line's */
void file_title(int win, const char* program);

/* ── what is over the window ── (menus, questions, the files, colours: they have the keys and the mouse first) */
void over_draw(const char* const (*keys)[2], int nkeys);
int  over_any(void);
int  over_key(int k, int mods);          /* 1: it was for them */
int  over_click(int x, int y);           /* (not colours: colors_click) */
int  over_moved(int x, int y);           /* g_mx, g_my; 1: draw again */
void over_close(void);                   /* the window's X */
uint32_t over_sig(void);                 /* changes: draw again */
/* the modifiers a key was typed with. A control character is Ctrl and its
 * letter, also where nobody held Ctrl (guikeys, a remote screen) */
static inline int mods_of(int k) {
    int m = __banana->key_mods();
    return k > 0 && k < 32 && k != '\b' && k != '\t' && k != '\n' && k != '\r' && k != 27 ? m | BANANA_MOD_CTRL : m;
}

#endif

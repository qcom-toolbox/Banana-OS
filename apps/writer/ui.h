/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Writer's window: main.c (commands, menus, keys), page.c (the pages on the
 * screen, pictures, scrolling). The document: doc.h, its lines: layout.h */
#ifndef WRITER_UI_H
#define WRITER_UI_H
#include "../office/parts.h"
#include "layout.h"

#define STATUS_H 26
#define TOP      (MENU_H + TOOL_H)
#define VIEW_R   (W - SB)
#define VIEW_B   (H - STATUS_H)

extern doc_t* D;
extern view_t L;
extern pos_t  g_at, g_from;              /* the cursor; the other end of what is chosen */
extern int    g_end;                     /* it is at a line's end rather than at the next one's start */
extern int    g_zoom;                    /* percent */
int chosen(pos_t* a, pos_t* b);          /* 0: nothing, and both are the cursor */
int picture(void);                       /* what is chosen is one picture: its number */

enum {
    CMD_PASTE_TEXT = CMD_OWN, CMD_REPLACE, CMD_MARK, CMD_MONO, CMD_SUPER, CMD_SUB, CMD_JUSTIFY, CMD_BULLETS, CMD_NUMBERS, CMD_LISTS, CMD_IN, CMD_OUT, CMD_STYLES, CMD_SIZES, CMD_LINES,
    CMD_TABLE, CMD_PICTURE, CMD_LINK, CMD_UNLINK, CMD_OPEN_LINK, CMD_DATE, CMD_PAGE_BREAK, CMD_LINE_BREAK, CMD_NO_BREAK,
    CMD_ROW_ABOVE, CMD_ROW_BELOW, CMD_COL_LEFT, CMD_COL_RIGHT, CMD_DEL_ROW, CMD_DEL_COL, CMD_DEL_TABLE, CMD_TABLE_LINES,
    CMD_PIC_SMALLER, CMD_PIC_BIGGER, CMD_PIC_WIDE, CMD_PIC_OWN,
    CMD_A4, CMD_LETTER, CMD_UPRIGHT, CMD_ACROSS, CMD_NARROW, CMD_USUAL, CMD_WIDE,
    CMD_ZOOM_IN, CMD_ZOOM_OUT, CMD_ZOOM_100, CMD_ZOOM_WIDE, CMD_COUNT,
    CMD_STYLE = 200, CMD_SIZE = 300, CMD_LINE = 400, CMD_LIST = 500,
};
enum { P_TABLE = P_OWN, P_LINK };

/* ── page.c ── */
void page_take(void);                    /* another document is in the window */
void page_draw(void);
void page_show(void);                    /* the cursor is in view */
void page_scroll(int dx, int dy);        /* pixels */
int  page_hit(int x, int y, pos_t* at, int* end);                      /* the place nearest to there; 0: not on the pages */
int  page_spot(int* x, int* y, int* h);  /* where the cursor is on the screen; 1 in view */
void page_zoom(int percent);             /* 0: as wide as the window */
int  page_down(int x, int y);            /* the left button: a scroll bar, a picture's corner: 1 */
void page_drag(int x, int y);
void page_up(void);
int  page_busy(void);
int  page_room(void);                    /* the column's width, 1/96 inch */
int  picture_at(int x, int y, pos_t* at);                              /* one is there: its place */
/* picture.c: a picture's file as w x h pixels (free() them); NULL it cannot be read */
uint32_t* picture_read(const uint8_t* d, size_t n, int w, int h);
#endif

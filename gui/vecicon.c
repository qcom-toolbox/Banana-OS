/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * The pictures of the desktop's icons (vecicon.h): each a text with a few
 * shapes on a grid of 64 x 64, drawn smooth at the size asked for. A shape is
 * a letter and its numbers, then one colour or two (from its top to its
 * bottom):
 *   R x y w h r    a rectangle, its corners rounded by r
 *   E x y rx ry    an ellipse around (x, y)
 *   O x y rx ry w  its outline, w thick
 *   L x0 y0 x1 y1 w  a line with round ends, w thick
 *   P x y x y ...  a polygon
 *   X x y rx ry    an elliptic hole in all that is there
 *   @n             what follows is n percent opaque
 * Whole numbers only: the 32-bit kernel draws them too.
 */
#include "vecicon.h"
#include "gfx.h"
#include "kheap.h"
#include "kstring.h"

/* ── the drawings ───────────────────────────────────────────────── */

#define FOLDER "R 4 10 27 14 4 #D1932A R 4 15 56 38 4 #D1932A R 4 22 56 32 4 #FFDB7C #F2B840 "
#define PAGE   "P 12 3 40 3 54 17 54 61 12 61 #93A1B2 P 14 5 39 5 39 18 52 18 52 59 14 59 #FFFFFF #EEF2F7 P 40 6 51 17 40 17 #C6D1DE "
#define BAND   "R 5 8 54 48 9 "

static const char* const DRAWING[VI_COUNT] = {
    [VI_FOLDER]      = FOLDER,
    [VI_FOLDER_OPEN] = "R 4 9 27 14 4 #D1932A R 4 14 52 40 4 #D1932A R 11 18 42 26 2 #FFFFFF #E8EDF3 P 13 28 63 28 55 55 4 55 #FFDB7C #F2B840",
    [VI_FILE]        = PAGE,
    [VI_TEXT]        = PAGE "R 20 24 26 4 1 #A7B4C3 R 20 32 26 4 1 #A7B4C3 R 20 40 26 4 1 #A7B4C3 R 20 48 16 4 1 #A7B4C3",
    [VI_IMAGE]       = PAGE "R 18 24 30 28 2 #5FADF0 #B4DCF9 E 40 32 4 4 #FFE483 P 18 50 27 37 34 45 39 40 48 50 #3E9E55 R 18 48 30 4 2 #3E9E55",
    [VI_AUDIO]       = PAGE "E 24 49 5 4 #E8742C E 40 46 5 4 #E8742C L 27 48 27 29 4 #E8742C L 43 45 43 26 4 #E8742C P 25 28 45 23 45 31 25 36 #E8742C",
    [VI_VIDEO]       = PAGE "R 17 26 32 26 4 #7A5CC8 #553C9E P 28 31 41 39 28 47 #FFFFFF",
    [VI_PDF]         = PAGE "R 6 28 42 21 4 #EC5146 #C9302A L 13 33 13 44 3 #FFFFFF L 13 33 17 33 3 #FFFFFF L 18 34 18 37 3 #FFFFFF L 17 38 13 38 3 #FFFFFF "
                       "L 25 33 25 44 3 #FFFFFF L 25 33 28 34 3 #FFFFFF L 30 36 30 41 3 #FFFFFF L 28 43 25 44 3 #FFFFFF L 37 33 37 44 3 #FFFFFF L 37 33 42 33 3 #FFFFFF L 37 38 41 38 3 #FFFFFF",
    [VI_CODE]        = PAGE "L 26 28 18 37 4 #2F7FD6 L 18 37 26 46 4 #2F7FD6 L 40 28 48 37 4 #2F7FD6 L 48 37 40 46 4 #2F7FD6 L 36 26 30 48 3 #93A1B2",
    [VI_SHEET]       = PAGE "R 18 24 30 28 2 #31B96E #1F9455 R 18 32 30 2 0 #FFFFFF R 18 41 30 2 0 #FFFFFF R 27 24 2 28 0 #FFFFFF",
    [VI_LETTER]      = PAGE "R 18 24 30 28 2 #468FEA #2A6ACB R 22 30 22 3 1 #FFFFFF R 22 37 22 3 1 #FFFFFF R 22 44 13 3 1 #FFFFFF",
    [VI_WEB]         = PAGE "E 33 39 13 13 #57B0F8 #1C66D2 @75 O 33 39 6 12 2 #FFFFFF R 21 38 24 2 0 #FFFFFF",
    [VI_ARCHIVE]     = PAGE "R 24 5 4 4 0 #A07F45 R 28 9 4 4 0 #A07F45 R 24 13 4 4 0 #A07F45 R 28 17 4 4 0 #A07F45 R 24 21 4 4 0 #A07F45 R 28 25 4 4 0 #A07F45 "
                       "R 21 30 14 19 4 #B79150 #8B6A35 R 26 37 4 7 2 #FFF7E4",
    [VI_PACKAGE]     = "P 32 4 60 17 32 30 4 17 #FFE392 P 4 17 32 30 32 61 4 47 #F6C749 #DFA631 P 60 17 60 47 32 61 32 30 #D99C2C #BC7F1D "
                       "@70 P 16 11 21 9 49 22 49 33 44 35 44 24 #FFF6D6",
    [VI_PROGRAM]     = "R 3 7 58 50 7 #3579D0 #265CA6 R 6 19 52 35 4 #F8FAFD #E6ECF3 E 12 13 3 3 #FF6F62 E 21 13 3 3 #FFCB4D E 30 13 3 3 #55CF70 "
                       "L 15 28 23 35 4 #3A4656 L 23 35 15 42 4 #3A4656 R 28 41 17 4 2 #3A4656",
    [VI_COMPUTER]    = "P 27 44 37 44 41 56 23 56 #66758A R 17 54 30 6 2 #8796A9 R 3 6 58 41 5 #445063 #2D3746 R 7 10 50 32 2 #79C2FA #2B78D8 @25 P 7 10 40 10 18 42 7 42 #FFFFFF",
    [VI_DISK]        = "R 3 16 58 33 7 #D3DBE5 #98A5B5 R 3 34 58 15 7 #B4BFCC #8795A7 R 3 34 58 5 0 #B4BFCC R 10 23 34 4 2 #8492A4 E 52 42 3 3 #3FD670",
    [VI_USB]         = "R 22 3 20 18 3 #DCE3EB #A9B5C3 R 27 8 3 6 0 #4A5666 R 34 8 3 6 0 #4A5666 R 16 18 32 43 7 #5B9EEC #2A64B6 R 27 50 10 3 1 #BFE0FF",
    [VI_HOME]        = "R 45 9 8 16 1 #B04A35 P 32 14 53 34 53 60 11 60 11 34 #FBE6BE #EBC88C P 32 3 63 33 58 39 32 15 6 39 1 33 #E4614A #C5442F "
                       "R 26 40 12 20 2 #94602F R 16 41 7 8 1 #6DB6EE R 42 41 7 8 1 #6DB6EE",
    [VI_DOCUMENTS]   = FOLDER "R 20 27 25 22 2 #FFFFFF R 24 32 17 3 1 #9DABBC R 24 38 17 3 1 #9DABBC R 24 44 10 3 1 #9DABBC",
    [VI_PICTURES]    = FOLDER "R 17 27 31 22 2 #FFFFFF R 19 29 27 18 1 #5FADF0 #B4DCF9 E 40 34 3 3 #FFE483 P 19 47 27 37 33 43 38 39 46 47 #3E9E55",
    [VI_MUSIC]       = FOLDER "E 26 46 5 4 #2F6FC9 E 41 43 5 4 #2F6FC9 L 29 45 29 30 4 #2F6FC9 L 44 42 44 27 4 #2F6FC9 P 27 29 46 25 46 32 27 36 #2F6FC9",
    [VI_VIDEOS]      = FOLDER "R 17 27 31 22 4 #7A5CC8 #553C9E P 28 31 40 38 28 45 #FFFFFF",
    [VI_DOWNLOADS]   = FOLDER "R 28 26 8 13 1 #2FA356 P 20 37 44 37 32 50 #2FA356",
    [VI_FAVORITES]   = "P 32 4 41 23 61 26 46 40 50 60 32 50 14 60 18 40 3 26 23 23 #FFD95C #F0A91E",
    [VI_LIBRARY]     = "R 4 8 13 48 2 #5B9EEC #2F6CBF R 18 4 13 52 2 #EA6254 #BC3A30 R 32 12 12 44 2 #5CC27C #35914F P 46 14 56 11 63 54 53 57 #F7C34C #D6942A "
                       "@60 R 4 16 13 4 0 #FFFFFF R 18 13 13 4 0 #FFFFFF R 32 20 12 4 0 #FFFFFF @100 R 2 56 60 4 1 #7C5A36",
    [VI_SEARCH]      = "@30 E 26 26 18 18 #9CD0FF @100 O 26 26 18 18 6 #7C8CA1 L 41 41 56 56 9 #7C8CA1",
    [VI_TRASH]       = "R 24 4 16 9 4 #8796A9 X 32 10 5 3 R 8 10 48 8 3 #9DABBC #7C8CA1 P 12 19 52 19 48 61 16 61 #CBD5E0 #98A5B5 L 23 27 25 53 3 #7C8CA1 L 32 27 32 53 3 #7C8CA1 L 41 27 39 53 3 #7C8CA1",
    [VI_TRASH_FULL]  = "P 15 14 20 2 33 1 37 14 #FFFFFF #DCE3EB P 32 14 38 3 50 6 50 14 #E6ECF3 #C6D1DE L 24 5 27 9 2 #A7B4C3 L 42 7 45 10 2 #A7B4C3 "
                       "R 8 12 48 7 3 #9DABBC #7C8CA1 P 12 20 52 20 48 61 16 61 #CBD5E0 #98A5B5 L 23 28 25 53 3 #7C8CA1 L 32 28 32 53 3 #7C8CA1 L 41 28 39 53 3 #7C8CA1",

    /* the programs: a tile, and what it is for on it */
    [VI_TERMINAL]    = BAND "#54647C R 7 10 50 44 7 #2A3546 #151C27 L 16 24 25 32 5 #FFD34E L 25 32 16 40 5 #FFD34E R 30 38 18 5 2 #E8EEF6",
    [VI_FILES]       = "R 4 7 27 14 4 #D1932A R 4 12 56 42 4 #D1932A R 10 16 44 24 3 #FFFFFF #DCE6F1 R 15 20 26 3 1 #A7B4C3 R 4 27 56 30 4 #FFDB7C #F2B840 R 22 40 20 5 2 #CB9029",
    [VI_NOTEPAD]     = "R 10 3 42 58 6 #FFFFFF #E6ECF3 R 10 3 42 14 6 #5B9EEC #3B7BD0 R 10 11 42 6 0 #3B7BD0 R 17 25 27 4 1 #A7B4C3 R 17 34 27 4 1 #A7B4C3 R 17 43 15 4 1 #A7B4C3 "
                       "L 38 54 56 31 9 #F7B93E P 31 62 33 51 41 57 #3A4656",
    [VI_BROWSER]     = "E 32 32 29 29 #62BBFF #1A5DCB @70 O 32 32 13 28 3 #FFFFFF R 4 31 56 3 0 #FFFFFF R 8 18 48 3 0 #FFFFFF R 8 43 48 3 0 #FFFFFF",
    [VI_APPS]        = "R 5 5 25 25 7 #66B3FA #2F78DC R 34 5 25 25 7 #6AD68C #36A25B R 5 34 25 25 7 #FFDB6B #EFAD2C R 34 34 25 25 7 #FF9272 #DE5B39",
    [VI_TASKMGR]     = BAND "#54647C R 7 10 50 44 7 #2A3546 #151C27 L 12 34 20 34 4 #5FE08C L 20 34 26 20 4 #5FE08C L 26 20 35 45 4 #5FE08C L 35 45 41 30 4 #5FE08C L 41 30 52 30 4 #5FE08C",
    [VI_DEVMGR]      = "P 23 40 33 40 36 50 20 50 #66758A R 14 49 28 5 2 #8796A9 R 3 7 50 36 5 #D3DBE5 #A5B1C0 R 7 11 42 27 2 #6DB9F8 #2B72D0 "
                       "R 31 37 30 3 1 #C9A13B R 31 45 30 3 1 #C9A13B R 31 53 30 3 1 #C9A13B R 34 32 24 28 4 #37445A #1D2633 R 41 40 10 12 2 #5FE08C",
    [VI_DISKMGR]     = "R 3 9 54 34 7 #D3DBE5 #98A5B5 R 10 16 25 7 3 #3B7BD0 R 38 16 12 7 3 #F0B030 R 10 29 20 4 2 #8492A4 E 45 45 17 17 #FFFFFF E 45 45 14 14 #5B9EEC #2F6CBF P 45 45 45 30 60 30 60 45 #F0B030 O 45 45 16 16 3 #FFFFFF",
    [VI_SETTINGS]    = "L 32 7 32 57 13 #8B9AAE L 7 32 57 32 13 #8B9AAE L 14 14 50 50 13 #8B9AAE L 50 14 14 50 13 #8B9AAE E 32 32 22 22 #C3CEDB #8B9AAE E 32 32 13 13 #66758A X 32 32 9 9",
    [VI_INSTALL]     = "R 3 38 58 22 7 #D3DBE5 #98A5B5 E 51 49 3 3 #3FD670 R 11 47 24 4 2 #8492A4 R 26 3 12 20 2 #4FCB73 P 13 20 51 20 32 41 #4FCB73 #2FA356",
    [VI_MUSICPLAYER] = BAND "#F0648F #B03A8C E 25 43 7 6 #FFFFFF E 43 39 7 6 #FFFFFF L 29 42 29 21 5 #FFFFFF L 47 38 47 17 5 #FFFFFF P 27 20 49 14 49 23 27 29 #FFFFFF",
    [VI_AMETHYST]    = BAND "#8C6CF0 #5530B8 P 32 13 46 25 32 51 18 25 #EDE6FF P 32 13 46 25 32 25 #D3C4FF P 18 25 32 25 32 51 #C6B3FF P 32 25 46 25 32 51 #A98CF5",
    [VI_MEDIAPLAYER] = BAND "#FF9A56 #DE5A30 P 24 19 48 32 24 45 #FFFFFF",
    [VI_PHOTOS]      = BAND "#FFFFFF #E6ECF3 R 9 12 46 40 5 #5FADF0 #C3E4FB E 44 22 5 5 #FFE066 P 9 48 23 28 34 42 42 33 55 48 #3E9E55 #2C7E42 R 9 46 46 6 5 #2C7E42",
    [VI_CODEEDITOR]  = BAND "#3A8DEB #1F57B5 L 24 21 14 32 5 #FFFFFF L 14 32 24 43 5 #FFFFFF L 40 21 50 32 5 #FFFFFF L 50 32 40 43 5 #FFFFFF L 35 18 29 46 4 #FFD34E",
    [VI_LINK]        = "@35 E 32 33 30 30 #000000 @100 E 32 32 28 28 #FFFFFF L 21 43 41 23 8 #2F78DC L 27 21 43 21 8 #2F78DC L 43 21 43 37 8 #2F78DC",

    /* the Device Manager's */
    [VI_DV_DISPLAY]    = "R 2 12 6 46 2 #8796A9 R 6 16 56 34 4 #45B066 #2C7A43 R 14 50 34 7 1 #D9B23C E 42 33 13 13 #22303F E 42 33 10 10 #A9B6C6 #7C8CA1 E 42 33 4 4 #22303F R 13 23 12 20 2 #22303F",
    [VI_DV_CDROM]      = "E 32 32 29 29 #EEF2F7 #AEBBCB @80 P 32 32 8 14 22 3 #FFFFFF P 32 32 56 50 42 61 #7FBDF5 P 32 32 60 26 61 38 #C9A6F0 @100 E 32 32 12 12 #8FA0B4 X 32 32 6 6",
    [VI_DV_KEYBOARD]   = "R 2 14 60 37 6 #F2F5F9 #AEBBCB R 8 20 6 5 1 #54647C R 17 20 6 5 1 #54647C R 26 20 6 5 1 #54647C R 35 20 6 5 1 #54647C R 44 20 12 5 1 #54647C "
                         "R 8 29 12 5 1 #54647C R 23 29 6 5 1 #54647C R 32 29 6 5 1 #54647C R 41 29 6 5 1 #54647C R 50 29 6 5 1 #54647C R 17 39 30 6 1 #54647C",
    [VI_DV_MOUSE]      = "R 15 3 34 58 16 #8796A9 R 18 6 28 52 13 #FFFFFF #C6D1DE R 31 6 3 22 0 #8796A9 R 18 27 28 3 0 #8796A9 R 28 12 9 12 4 #3B7BD0",
    [VI_DV_NETWORK]    = "L 32 20 32 46 5 #7C8CA1 L 12 33 52 33 5 #7C8CA1 L 12 33 12 46 5 #7C8CA1 L 52 33 52 46 5 #7C8CA1 R 21 3 22 19 4 #66B3FA #2F78DC "
                         "R 2 43 19 18 4 #6AD68C #36A25B R 43 43 19 18 4 #6AD68C #36A25B R 23 43 18 18 4 #6AD68C #36A25B",
    [VI_DV_PROCESSOR]  = "L 18 4 18 60 4 #C9A13B L 32 4 32 60 4 #C9A13B L 46 4 46 60 4 #C9A13B L 4 18 60 18 4 #C9A13B L 4 32 60 32 4 #C9A13B L 4 46 60 46 4 #C9A13B "
                         "R 10 10 44 44 5 #5A6B84 #2A3546 R 20 20 24 24 3 #C6D1DE #8796A9",
    [VI_DV_SOUND]      = "O 30 32 27 26 6 #3B7BD0 O 30 32 15 14 6 #3B7BD0 X 0 32 40 99 P 4 23 17 23 35 7 35 57 17 41 4 41 #7C8CA1 #3A4656",
    [VI_DV_USB]        = "L 32 14 32 52 5 #3B7BD0 P 32 2 41 16 23 16 #3B7BD0 E 32 55 7 7 #3B7BD0 L 32 46 15 35 5 #3B7BD0 L 15 35 15 27 5 #3B7BD0 E 15 24 6 6 #3B7BD0 "
                         "L 32 39 49 29 5 #3B7BD0 L 49 29 49 22 5 #3B7BD0 R 43 11 12 12 1 #3B7BD0",
    [VI_DV_CONTROLLER] = "R 3 9 58 42 5 #45B066 #2C7A43 R 11 51 42 7 1 #D9B23C R 11 17 24 22 3 #22303F R 15 21 16 14 2 #66758A R 42 17 12 8 1 #DCE3EB R 42 30 12 8 1 #DCE3EB",
    [VI_DV_PORTS]      = "P 2 15 62 15 55 49 9 49 #DCE3EB #8796A9 P 8 20 56 20 51 44 13 44 #4A8FE0 #2A5A9E E 17 27 3 3 #FFFFFF E 27 27 3 3 #FFFFFF E 37 27 3 3 #FFFFFF E 47 27 3 3 #FFFFFF "
                         "E 22 37 3 3 #FFFFFF E 32 37 3 3 #FFFFFF E 42 37 3 3 #FFFFFF",
    [VI_DV_INPUT]      = "E 15 40 13 17 #66758A #37445A E 49 40 13 17 #66758A #37445A R 10 14 44 33 13 #7C8CA1 #43516A L 15 30 27 30 5 #FFFFFF L 21 24 21 36 5 #FFFFFF E 40 35 4 4 #FFD34E E 47 26 4 4 #FF8A7E",
    [VI_DV_SYSTEM]     = "R 3 3 58 58 6 #45B066 #2C7A43 R 10 10 26 26 3 #22303F R 15 15 16 16 2 #C6D1DE #8796A9 R 42 10 5 28 1 #DCE3EB R 51 10 5 28 1 #DCE3EB R 10 43 36 5 1 #D9B23C R 10 52 36 5 1 #D9B23C",
    [VI_DV_OTHER]      = "R 3 3 58 58 11 #9DABBC #7C8CA1 R 6 6 52 52 8 #FFFFFF #E0E6EE L 22 24 25 17 7 #3B7BD0 L 25 17 38 16 7 #3B7BD0 L 38 16 41 25 7 #3B7BD0 L 41 25 32 33 7 #3B7BD0 L 32 33 32 38 7 #3B7BD0 E 32 50 5 5 #3B7BD0",
    [VI_WARNING]       = "P 32 2 63 59 1 59 #B87D00 P 32 11 56 55 8 55 #FFE07A #FFC933 L 32 26 32 39 7 #4A3200 E 32 49 4 4 #4A3200",
};

/* ── drawing them ───────────────────────────────────────────────── */

#define SUB   4                                    /* samples along a pixel's side */
#define UNIT  256                                  /* of the grid's units, in the numbers below */

typedef struct { int32_t r, g, b, a; } px_t;       /* colour times opacity (0..255 * 256), opacity (0..65536) */
typedef struct { char op; int n; int v[24]; uint32_t c0, c1; int alpha; } shape_t;

static int hex(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'A' && c <= 'F' ? c - 'A' + 10 : 0; }

/* the next shape of a drawing: where the one after it begins, NULL: none */
static const char* next_shape(const char* s, shape_t* o) {
    o->n = 0; o->c0 = o->c1 = 0; o->op = 0;
    int colours = 0;
    while (*s) {
        if (*s == ' ') { s++; continue; }
        if (*s == '#') {
            uint32_t c = 0;
            for (s++; hex(*s) || *s == '0'; s++) c = c << 4 | (uint32_t)hex(*s);
            if (!colours++) o->c0 = c;
            o->c1 = c;
        } else if (*s >= '0' && *s <= '9') {
            int v = 0;
            for (; *s >= '0' && *s <= '9'; s++) v = v * 10 + *s - '0';
            if (o->n < 24) o->v[o->n++] = v * UNIT;
        } else if (o->op) return s;
        else if (*s == '@') {
            o->alpha = 0;
            for (s++; *s >= '0' && *s <= '9'; s++) o->alpha = o->alpha * 10 + *s - '0';
        } else o->op = *s++;
    }
    return o->op ? s : NULL;
}

static int in_ellipse(int dx, int dy, int rx, int ry) {
    if (rx <= 0 || ry <= 0) return 0;
    int64_t a = (int64_t)dx * ry, b = (int64_t)dy * rx, c = (int64_t)rx * ry;
    return a * a + b * b <= c * c;
}

static int inside(const shape_t* s, int x, int y) {
    const int* v = s->v;
    switch (s->op) {
    case 'R': {
        int dx = x - v[0], dy = y - v[1], r = v[4];
        if (dx < 0 || dy < 0 || dx >= v[2] || dy >= v[3]) return 0;
        if (dx > v[2] / 2) dx = v[2] - dx;
        if (dy > v[3] / 2) dy = v[3] - dy;
        return dx >= r || dy >= r || in_ellipse(r - dx, r - dy, r, r);
    }
    case 'E': case 'X': return in_ellipse(x - v[0], y - v[1], v[2], v[3]);
    case 'O': return in_ellipse(x - v[0], y - v[1], v[2] + v[4] / 2, v[3] + v[4] / 2) && !in_ellipse(x - v[0], y - v[1], v[2] - v[4] / 2, v[3] - v[4] / 2);
    case 'L': {
        int64_t lx = v[2] - v[0], ly = v[3] - v[1], px = x - v[0], py = y - v[1], r = v[4] / 2;
        int64_t len = lx * lx + ly * ly, t = px * lx + py * ly;
        if (t <= 0 || !len) return px * px + py * py <= r * r;
        if (t >= len) { px = x - v[2]; py = y - v[3]; return px * px + py * py <= r * r; }
        int64_t cross = px * ly - py * lx;             /* (at most 2^31: its square fits) */
        if (cross < 0) cross = -cross;
        return cross <= 0x7FFFFFFF && cross * cross <= r * r * len;
    }
    case 'P': {
        int in = 0, n = s->n / 2;
        for (int i = 0, j = n - 1; i < n; j = i++) {
            int xi = v[i * 2], yi = v[i * 2 + 1], xj = v[j * 2], yj = v[j * 2 + 1];
            if ((yi > y) == (yj > y)) continue;
            int64_t a = (int64_t)(x - xi) * (yj - yi), b = (int64_t)(xj - xi) * (y - yi);
            if (yj > yi ? a < b : a > b) in = !in;
        }
        return in;
    }
    }
    return 0;
}

/* what the shape can reach: x0 y0 x1 y1 */
static void reach(const shape_t* s, int* b) {
    const int* v = s->v;
    if (s->op == 'P') {
        b[0] = b[1] = 1 << 30; b[2] = b[3] = -(1 << 30);
        for (int i = 0; i + 1 < s->n; i += 2) {
            if (v[i] < b[0]) b[0] = v[i];
            if (v[i] > b[2]) b[2] = v[i];
            if (v[i + 1] < b[1]) b[1] = v[i + 1];
            if (v[i + 1] > b[3]) b[3] = v[i + 1];
        }
    } else if (s->op == 'L') {
        int r = v[4] / 2;
        b[0] = (v[0] < v[2] ? v[0] : v[2]) - r; b[2] = (v[0] < v[2] ? v[2] : v[0]) + r;
        b[1] = (v[1] < v[3] ? v[1] : v[3]) - r; b[3] = (v[1] < v[3] ? v[3] : v[1]) + r;
    } else if (s->op == 'R') { b[0] = v[0]; b[1] = v[1]; b[2] = v[0] + v[2]; b[3] = v[1] + v[3]; }
    else { int w = s->op == 'O' ? v[4] / 2 : 0; b[0] = v[0] - v[2] - w; b[1] = v[1] - v[3] - w; b[2] = v[0] + v[2] + w; b[3] = v[1] + v[3] + w; }
}

void vecicon_render(const char* d, int size, uint32_t* out) {
    px_t* p = (px_t*)kzalloc(sizeof(px_t) * (size_t)size * (size_t)size);
    shape_t s;
    memset(out, 0, sizeof(uint32_t) * (size_t)size * (size_t)size);
    if (!p) return;
    s.alpha = 100;
    while (d && (d = next_shape(d, &s)) != NULL) {
        int b[4];
        reach(&s, b);
        int x0 = b[0] * size / (64 * UNIT), x1 = b[2] * size / (64 * UNIT) + 1, y0 = b[1] * size / (64 * UNIT), y1 = b[3] * size / (64 * UNIT) + 1;
        if (x0 < 0) x0 = 0;
        if (y0 < 0) y0 = 0;
        if (x1 > size) x1 = size;
        if (y1 > size) y1 = size;
        int tall = b[3] > b[1] ? b[3] - b[1] : 1;
        for (int y = y0; y < y1; y++) {
            int at = ((y * 2 + 1) * 64 * UNIT / (size * 2) - b[1]);      /* how far down the shape: its colour */
            at = at < 0 ? 0 : at > tall ? 256 : at * 256 / tall;
            uint32_t c = s.c0 == s.c1 ? s.c0 : gfx_mix(s.c0, s.c1, at);
            for (int x = x0; x < x1; x++) {
                int hit = 0;
                for (int i = 0; i < SUB * SUB; i++)
                    hit += inside(&s, (x * SUB * 2 + i % SUB * 2 + 1) * (64 * UNIT) / (size * SUB * 2), (y * SUB * 2 + i / SUB * 2 + 1) * (64 * UNIT) / (size * SUB * 2));
                if (!hit) continue;
                int a = hit * 256 / (SUB * SUB) * s.alpha / 100;       /* 0..256 */
                px_t* q = &p[y * size + x];
                int keep = 256 - a;
                q->r = q->r * keep / 256; q->g = q->g * keep / 256; q->b = q->b * keep / 256; q->a = q->a * keep / 256;
                if (s.op == 'X') continue;
                q->r += (int)(c >> 16 & 255) * a; q->g += (int)(c >> 8 & 255) * a; q->b += (int)(c & 255) * a; q->a += a * 256;
            }
        }
    }
    for (int i = 0; i < size * size; i++) {
        px_t* q = &p[i];
        int a = q->a / 256;
        if (a <= 0) continue;
        uint32_t r = (uint32_t)(q->r / a), g = (uint32_t)(q->g / a), bl = (uint32_t)(q->b / a);
        if (r > 255) r = 255;
        if (g > 255) g = 255;
        if (bl > 255) bl = 255;
        out[i] = (uint32_t)(a > 255 ? 255 : a) << 24 | r << 16 | g << 8 | bl;
    }
    kfree(p);
}

const char* vecicon_drawing(vecicon_t k) { return (unsigned)k < VI_COUNT && DRAWING[k] ? DRAWING[k] : DRAWING[VI_FILE]; }

/* a picture with its opacity in the top byte, on what is drawn */
void vecicon_blit(const uint32_t* px, int size, int x, int y) {
    for (int yy = 0; yy < size; yy++)
        for (int xx = 0; xx < size; ) {
            uint32_t c = px[yy * size + xx], a = c >> 24;
            int run = 1;
            while (a == 255 && xx + run < size && px[yy * size + xx + run] == c) run++;    /* (runs of one colour: one rectangle) */
            if (a == 255) gfx_fill_rect(x + xx, y + yy, run, 1, c & 0xFFFFFFu);
            else if (a) gfx_blend_px(x + xx, y + yy, c & 0xFFFFFFu, (int)(a + (a >> 7)));
            xx += run;
        }
}

/* each drawing is made once at each size asked for */
#define SIZES 6
static struct { int size; uint32_t* px[VI_COUNT]; } g_made[SIZES];

void vecicon_draw(vecicon_t k, int x, int y, int size) {
    if ((unsigned)k >= VI_COUNT || size < 8 || size > 128) return;
    int i = 0;
    while (i < SIZES && g_made[i].size && g_made[i].size != size) i++;
    if (i == SIZES) {                                                    /* (never: the desktop has four) */
        i = 0;
        for (int j = 0; j < VI_COUNT; j++) { kfree(g_made[0].px[j]); g_made[0].px[j] = NULL; }
    }
    g_made[i].size = size;
    uint32_t** px = &g_made[i].px[k];
    if (!*px) {
        uint32_t* made = (uint32_t*)kmalloc(sizeof(uint32_t) * (size_t)size * (size_t)size);
        if (!made) return;
        vecicon_render(vecicon_drawing(k), size, made);
        *px = made;
    }
    vecicon_blit(*px, size, x, y);
}

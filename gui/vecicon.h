/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef VECICON_H
#define VECICON_H

#include "types.h"

/*
 * The desktop's pictures, smooth at any size (vecicon.c): kinds of files and
 * places (fileicons.h draws them), and the system's programs (progicons.h).
 */
typedef enum {
    /* as fileicon_t (fileicons.h), in the same order */
    VI_FOLDER = 0, VI_FOLDER_OPEN,
    VI_FILE, VI_TEXT, VI_IMAGE, VI_AUDIO, VI_VIDEO, VI_PACKAGE, VI_ARCHIVE, VI_PROGRAM, VI_WEB, VI_PDF, VI_CODE, VI_SHEET, VI_LETTER,
    VI_COMPUTER, VI_DISK, VI_USB, VI_HOME, VI_DOCUMENTS, VI_PICTURES, VI_MUSIC, VI_VIDEOS, VI_DOWNLOADS,
    VI_FAVORITES, VI_LIBRARY, VI_SEARCH, VI_TRASH, VI_TRASH_FULL,
    /* the programs */
    VI_TERMINAL, VI_FILES, VI_NOTEPAD, VI_BROWSER, VI_APPS, VI_TASKMGR, VI_DEVMGR, VI_DISKMGR, VI_SETTINGS, VI_INSTALL,
    VI_MUSICPLAYER, VI_AMETHYST, VI_MEDIAPLAYER, VI_PHOTOS, VI_CODEEDITOR,
    VI_LINK,                                    /* the arrow on a shortcut */
    /* devices, and the mark on one without a driver */
    VI_DV_DISPLAY, VI_DV_CDROM, VI_DV_KEYBOARD, VI_DV_MOUSE, VI_DV_NETWORK, VI_DV_PROCESSOR, VI_DV_SOUND, VI_DV_USB, VI_DV_CONTROLLER,
    VI_DV_PORTS, VI_DV_INPUT, VI_DV_SYSTEM, VI_DV_OTHER, VI_WARNING,
    VI_COUNT
} vecicon_t;

/* draws it, size x size pixels (8 to 128), its top-left at (x, y) */
void vecicon_draw(vecicon_t kind, int x, int y, int size);

/* what it is made of, for who wants the pixels: 0xAARRGGBB, size * size of them */
const char* vecicon_drawing(vecicon_t kind);
void vecicon_render(const char* drawing, int size, uint32_t* out);
/* such pixels, on what is drawn */
void vecicon_blit(const uint32_t* px, int size, int x, int y);

#endif

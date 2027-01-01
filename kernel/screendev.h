/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef SCREENDEV_H
#define SCREENDEV_H

#include "winsrv.h"
#include "../gui/gui.h"
#include "../gui/notification.h"
#include "pkg.h"

/*
 * /dev/screen: the desktop is a program (apps/desktop, 64-bit), and this is
 * how it sees the screen, the mouse and the keyboard, and the apps' windows
 * (kernel/winsrv.h). Only that program may open it, as the user who is
 * logged in, one at a time (kernel/desktop.c starts it).
 *
 * It draws into a picture it shares with the system (SD_MAP) and says when
 * it is finished (SD_SHOW): only then does it reach the screen. The mouse
 * pointer is the system's: it follows the hand whatever the program does,
 * and so is the administrator's question (gui/eprompt.c) - drawn over the
 * picture, its keys and clicks never seen by the program.
 *
 * Each request is an ioctl: a structure read and written in place. 0, or a
 * negative errno.
 */
#define SD_REQ(n, type) (0x53000000ul | (unsigned long)(n) << 16 | sizeof(type))
#define SD_IS(req)      (((req) >> 24) == 0x53)
#define SD_SIZE(req)    ((req) & 0xFFFFu)

/* ── what is new ── waits (at most wait_ms) until something is */
#define SD_KEYS  64
#define SD_FKEYS 8
typedef struct {
    uint32_t wait_ms;
    /* how things are now. A number that changed: look at what it stands for */
    int32_t  w, h;               /* the screen */
    uint32_t screen;             /* the shared picture is another one: SD_MAP again */
    uint32_t repaint;            /* draw everything again */
    int32_t  away;               /* the lock screen has the screen, the mouse and the keyboard */
    int32_t  x, y, buttons;      /* the mouse; buttons: 1 left, 2 right, 4 middle */
    int32_t  mods;               /* keyboard_mods() */
    uint32_t press_ms;           /* the last key press */
    int32_t  captured;           /* the window that has the mouse, -1 */
    int32_t  capture_pending;
    uint32_t serial;             /* the last window opened (SDW_LOOKED: up to there) */
    uint32_t change[APPWIN_MAX], gen[APPWIN_MAX];      /* winsrv_change(), winsrv_gen() */
    uint32_t wallpaper, theme, lang, font, clips;
    int32_t  volume;
    uint32_t toast;              /* the notification shown, 0: none */
    uint32_t browser_seq;
    int32_t  messages;           /* waiting (SD_MESSAGE) */
    int32_t  osk;                /* the on-screen keyboard: 1 shown, + 2 its button belongs on the taskbar */
    /* what happened since the last look */
    int32_t  dz;                 /* wheel notches, + = down */
    int32_t  nkeys, nfkeys;
    uint8_t  key[SD_KEYS];       /* characters typed (an arrow: ESC [ X) */
    uint8_t  key_mods[SD_KEYS];  /* ... each with the modifiers held then */
    int32_t  fkey[SD_FKEYS];     /* KEYF_* */
} sd_look_t;
#define SD_LOOK SD_REQ(1, sd_look_t)

/* ── the picture ── (the program draws only while it does not wait here) */
typedef struct { uint64_t px; int32_t w, h; uint32_t screen; int32_t pad; } sd_map_t;   /* w pixels a row; munmap the one before */
#define SD_MAP SD_REQ(2, sd_map_t)
typedef struct { uint32_t screen; int32_t whole, x, y, w, h; } sd_show_t;     /* whole: what differs from the last one */
#define SD_SHOW SD_REQ(3, sd_show_t)
typedef struct { int32_t shape; } sd_pointer_t;                               /* CUR_*, -1: none */
#define SD_POINTER SD_REQ(4, sd_pointer_t)
/* the wallpaper, w x h */
typedef struct { uint64_t px; int32_t w, h, stride, pad; } sd_wallpaper_t;
#define SD_WALLPAPER SD_REQ(5, sd_wallpaper_t)

/* ── the apps' windows ── */
typedef struct { int32_t id; winsrv_info_t i; } sd_info_t;
#define SD_INFO SD_REQ(10, sd_info_t)
/* window serial's picture, at most w x h of it, into the shared one at x, y;
 * clear: BANANA_CLEAR pixels left out */
typedef struct { int32_t id; uint32_t serial; int32_t x, y, w, h, clear; } sd_blit_t;
#define SD_BLIT SD_REQ(11, sd_blit_t)
typedef struct { int32_t id; uint32_t serial; banana_event_t ev; } sd_push_t;
#define SD_PUSH SD_REQ(12, sd_push_t)
enum { SDW_LOOKED, SDW_RESIZE, SDW_STOP, SDW_FOCUS, SDW_RELEASE, SDW_MEDIA, SDW_KILL };
typedef struct { int32_t op, id; uint32_t serial; int32_t a, b, rc; } sd_win_t;
#define SD_WIN SD_REQ(13, sd_win_t)
typedef struct { int32_t id; uint32_t serial; int32_t x, y, n, rc; uint64_t paths; } sd_drop_t;   /* n of FS_PATH_LEN bytes */
#define SD_DROP SD_REQ(14, sd_drop_t)

/* ── what the system is asked for ── */
/* an order in words, and what it answers:
 *   lock | switch | restart | shutdown | sleep | quit | console N (and quit) | layout |
 *   log TEXT | browser URL | sysconf PAGE\001STATUS\001APP (- : none) */
typedef struct { char text[8448]; char answer[128]; } sd_order_t;      /* (an address for the browser: up to 8 KB) */
#define SD_ORDER SD_REQ(20, sd_order_t)
typedef struct { int32_t set, rc; char key[32]; char value[4096]; } sd_setting_t;          /* taskbar_* */
#define SD_SETTING SD_REQ(21, sd_setting_t)
typedef struct {
    int32_t  installer, live, sleep, people, password, consoles;
    uint32_t uid;
    char     user[32], home[64], terminal[64];
} sd_facts_t;
#define SD_FACTS SD_REQ(22, sd_facts_t)
enum { SDC_COUNT, SDC_PEEK, SDC_USE, SDC_DELETE, SDC_PIN, SDC_CLEAR };       /* the clipboard's history */
typedef struct { int32_t op, i, on, rc; uint32_t len; int32_t pinned; char text[512]; } sd_clip_t;
#define SD_CLIP SD_REQ(23, sd_clip_t)
enum { SDT_GET, SDT_DISMISS, SDT_ACTION };                                 /* the notification shown */
enum { SDT_COUNT = SDT_ACTION + 1, SDT_PEEK, SDT_CLEAR, SDT_POST };        /* ... and those before */
typedef struct { int32_t op, i, rc; uint32_t remaining_ms; notify_item_t item; } sd_note_t;
#define SD_NOTE SD_REQ(24, sd_note_t)
typedef struct { char name[32]; int32_t rc, pad; pkg_info_t info; } sd_pkg_t;
#define SD_PKG SD_REQ(25, sd_pkg_t)
typedef struct { uint64_t out; int32_t max, n; } sd_pkgs_t;                   /* pkg_info_t each */
#define SD_PKGS SD_REQ(26, sd_pkgs_t)

/* ── what it tells the system ── */
#define SD_WINDOWS_MAX 64
typedef struct { int32_t n, pad; gui_win_info_t w[SD_WINDOWS_MAX]; int32_t owner[SD_WINDOWS_MAX]; } sd_windows_t;
#define SD_WINDOWS SD_REQ(30, sd_windows_t)    /* the taskbar's windows (gui_windows, /proc/sysload) */
typedef struct { char text[8192]; } sd_menu_t;
#define SD_MENU SD_REQ(31, sd_menu_t)          /* gui_menu_info()'s answer */

/* ── what the system asks of it ── words with \001 between them: the name of
 * a gui.h function without gui_, its arguments. wants: an SD_ANSWER is
 * waited for */
typedef struct { uint64_t buf; uint32_t cap, len, id; int32_t wants; } sd_message_t;    /* len 0: none */
#define SD_MESSAGE SD_REQ(40, sd_message_t)
typedef struct { uint32_t id; int32_t rc; } sd_answer_t;
#define SD_ANSWER SD_REQ(41, sd_answer_t)

/* ── the system's side (kernel/screendev.c) ── */
#ifndef BANANA_USER_WORKER
int  screendev_open(void);                     /* 0, -16 (one has it) */
void screendev_close(void);
/* a request but SD_LOOK (arg: checked, SD_SIZE bytes) */
long screendev_request(unsigned long req, void* arg);
int  screendev_look(sd_look_t* l);             /* 1: something is new; fills l either way */
/* kernel/app.c's: is it the calling program's memory; the shared picture in it */
int  app_user_ok(const void* p, uint64_t n);

/* for kernel/desktop.c */
void screendev_repaint(void);
void screendev_new_screen(void);               /* another size, or somebody else's picture was up */
void screendev_away(int on);                   /* (waits for a frame being shown) */
int  screendev_is_away(void);
void screendev_cursor_tick(void);              /* the timer interrupt: the pointer follows the mouse between two frames */
void screendev_text_changed(void);
void screendev_drop(void);                     /* the desktop is off: its picture is let go */
int  screendev_opened(void);                   /* the program has it */
/* a message for the program; wait: its answer (-1: none came) */
int  screendev_tell(int wait, int n, const char* const* words);
int  screendev_windows(gui_win_info_t* out, int max);
int  screendev_window_owner(int handle);
int  screendev_menu(char* out, int cap);
#endif

#endif

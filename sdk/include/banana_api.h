/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef BANANA_API_H
#define BANANA_API_H

/*
 * The Banana OS application interface (ABI), version 22.
 *
 * An app is a position-independent ELF executable (built by the SDK for
 * i686 and x86_64, both packed in one .bpk). Banana OS loads it, applies
 * its relocations and calls its entry point with a pointer to the table
 * below - every service the system offers an app goes through it. The
 * SDK's crt0 keeps that pointer; its libc (printf, fopen, malloc, ...)
 * and banana.h are thin wrappers over these calls.
 *
 * This header is shared by the kernel and the SDK, so it only uses the
 * compiler's built-in types. New calls are only ever added at the end;
 * `size` tells an app how much of the table the running system has.
 */

#define BANANA_API_MAGIC   0x414E4142u     /* "BANA" */
#define BANANA_API_VERSION 39u

/* open() flags */
#define BANANA_O_READ    0x01
#define BANANA_O_WRITE   0x02
#define BANANA_O_CREATE  0x04
#define BANANA_O_TRUNC   0x08
#define BANANA_O_APPEND  0x10
#define BANANA_O_NOCTTY  0x20          /* (version 27) a terminal opened is not made the controlling one */

/* seek() whence */
#define BANANA_SEEK_SET 0
#define BANANA_SEEK_CUR 1
#define BANANA_SEEK_END 2

/* a package (repo_list) */
#define BANANA_PKG_INSTALLED  1    /* installed (installed: its version) */
#define BANANA_PKG_UPGRADABLE 2    /* a newer version is in a repository */
#define BANANA_PKG_AVAILABLE  4    /* in a repository (version: the newest) */
#define BANANA_PKG_AUTO       8    /* installed only because another one needs it */
typedef struct {
    char         name[25];
    char         title[48];
    char         version[24];      /* the repository's */
    char         installed[24];    /* "" if not installed */
    char         type[8];          /* console, gui, driver */
    char         category[24];
    char         description[160];
    char         author[48];
    char         depends[128];
    unsigned int size;             /* download size */
    int          flags;            /* BANANA_PKG_* */
} banana_pkg_t;

/* a package repository (repo_sources, version 15) */
typedef struct {
    char url[200];
    int  has_key;                  /* its package list must be signed with its key */
    int  trusted;                  /* taken without a signature */
} banana_repo_source_t;

/* a game controller (version 12): the Xbox layout whatever the device */
#define BANANA_PAD_A      0x0001u
#define BANANA_PAD_B      0x0002u
#define BANANA_PAD_X      0x0004u
#define BANANA_PAD_Y      0x0008u
#define BANANA_PAD_LB     0x0010u
#define BANANA_PAD_RB     0x0020u
#define BANANA_PAD_BACK   0x0040u
#define BANANA_PAD_START  0x0080u
#define BANANA_PAD_LS     0x0100u    /* the sticks pressed in */
#define BANANA_PAD_RS     0x0200u
#define BANANA_PAD_UP     0x0400u    /* the d-pad */
#define BANANA_PAD_DOWN   0x0800u
#define BANANA_PAD_LEFT   0x1000u
#define BANANA_PAD_RIGHT  0x2000u
#define BANANA_PAD_GUIDE  0x4000u    /* the Xbox / PS / Home button */
#define BANANA_PAD_LT     0x8000u    /* the triggers pressed past half */
#define BANANA_PAD_RT     0x10000u

typedef struct {
    int          connected;
    char         name[40];
    int          lx, ly, rx, ry;     /* sticks: -32767..32767, + = right / down */
    int          lt, rt;             /* triggers: 0..32767 */
    unsigned int buttons;            /* BANANA_PAD_* */
} banana_gamepad_t;

/* window events */
#define BANANA_EV_NONE        0
#define BANANA_EV_KEY         1    /* key: ASCII, or one of BANANA_KEY_* */
#define BANANA_EV_MOUSE_DOWN  2    /* x,y client coordinates; button 1 left / 2 right / 3 middle */
#define BANANA_EV_MOUSE_UP    3
#define BANANA_EV_MOUSE_MOVE  4    /* buttons: bit 0 left, 1 right, 2 middle (capture) */
#define BANANA_EV_CLOSE       5    /* the close button: clean up and exit */
#define BANANA_EV_FOCUS       6    /* x = 1 gained / 0 lost */
#define BANANA_EV_RESIZE      7    /* (resizable windows) x, y = the new size: fetch
                                      win_pixels() again and redraw */
#define BANANA_EV_WHEEL       8    /* (after win_wheel) y = notches, + = toward the user */
#define BANANA_EV_DROP        9    /* (version 13) files dropped on the window: x, y where,
                                      key = how many - win_dropped() gives their paths */
#define BANANA_EV_MOUSE_REL   10   /* v20: captured motion, x/y = dx/dy, right/down positive */
#define BANANA_EV_CAPTURE     11   /* v20: x = 1 captured / 0 released; buttons = held mask */
#define BANANA_EV_SHOW        12   /* (win_popup) the desktop shows it: x, y = the screen's size */
#define BANANA_EV_HIDE        13   /* (win_popup) the desktop hid it (a click elsewhere, the Start button) */
#define BANANA_EV_SCANCODE    14   /* (after win_raw_keys) key = the key's set-1 scancode
                                      (0x00-0x7F), | 0x100 if it came after 0xE0;
                                      x = 1 pressed / 0 released */
/* (win_popup) a pixel the desktop does not draw: what is under it shows */
#define BANANA_CLEAR          0xFF000000u

/* key_mods() */
#define BANANA_MOD_SHIFT 1
#define BANANA_MOD_CTRL  2
#define BANANA_MOD_ALT   4

#define BANANA_KEY_UP     0x101
#define BANANA_KEY_DOWN   0x102
#define BANANA_KEY_LEFT   0x103
#define BANANA_KEY_RIGHT  0x104
#define BANANA_KEY_HOME   0x105
#define BANANA_KEY_END    0x106
#define BANANA_KEY_PGUP   0x107
#define BANANA_KEY_PGDN   0x108
#define BANANA_KEY_DELETE 0x109
#define BANANA_KEY_F1     0x111    /* F1..F12: BANANA_KEY_F1 + 0 .. 11 */
#define BANANA_KEY_F12    0x11C
#define BANANA_KEY_PLAY   0x120    /* the media keys (laptops: Fn + F-key) */
#define BANANA_KEY_STOP   0x121
#define BANANA_KEY_NEXT   0x122
#define BANANA_KEY_PREV   0x123
#define BANANA_KEY_SHIFT  0x130    /* key_down() only: either Shift, Ctrl, Alt */
#define BANANA_KEY_CTRL   0x131
#define BANANA_KEY_ALT    0x132

/* web_poll() flags */
#define BANANA_WEB_DIRTY    1    /* a new picture: web_draw() it */
#define BANANA_WEB_LOADING  2    /* a page is loading */
#define BANANA_WEB_TITLE    4    /* the title or the address changed: web_info() */
#define BANANA_WEB_MESSAGE  8    /* the page called banana.postMessage(): web_message() */

/* web_ctl() (version 38): a browser's tab - the system browser's engine
 * with its downloads, alerts, uploads, new tabs, selection and game keys
 * (apps/browser). BANANA_WEBCTL_OPEN (view -1, in: int w, h) opens one: a
 * view id the other web_* calls take too (web_load, web_draw, web_event:
 * a click or a typed key, web_scroll, web_go, web_info, web_poll,
 * web_resize, web_close). It reads and writes files as the app's user. */
#define BANANA_WEBCTL_OPEN       1   /* view -1, in int[2] w, h: the view id, -1 */
#define BANANA_WEBCTL_STATE      2   /* out banana_webstate_t */
#define BANANA_WEBCTL_SHOW       3   /* in "1" / "0": laid out and drawn (the tab shown) or not */
#define BANANA_WEBCTL_ALERT      4   /* out: the page's alert() text, taken: its length, -1 none */
#define BANANA_WEBCTL_NEWTAB     5   /* out: an address the page opened in a new tab, taken: length, -1 */
#define BANANA_WEBCTL_PICK       6   /* in: the file chosen for the page's <input type=file> ("": none) */
#define BANANA_WEBCTL_SELECT     7   /* in int[5] on, x0, y0, x1, y1: the text selected (page coordinates: y + scroll) */
#define BANANA_WEBCTL_COPY       8   /* out: the selected text: its length, -1 none */
#define BANANA_WEBCTL_LINK       9   /* in int[2] x, y: out the link's address there: length, -1 none */
#define BANANA_WEBCTL_KEY       10   /* in banana_webkey_t: a key down / up for the page (games) */
#define BANANA_WEBCTL_PASTE     11   /* in: text typed into the page's focused field */
#define BANANA_WEBCTL_DOWNLOAD  12   /* in: an address saved to ~/Downloads (http(s): a DLREQ for the window) */
#define BANANA_WEBCTL_DLREQ     13   /* out "name\turl": a download for the window to run (http_save), taken: length, -1 */
#define BANANA_WEBCTL_STATUS    14   /* in "0text" / "1text" (an error): the tab's status line */
#define BANANA_WEBCTL_SCROLLTO  15   /* in int: the page's y at the top */
#define BANANA_WEBCTL_APPNAV    16   /* out: an about:downloads address the window makes the page of, taken: length, -1 */
#define BANANA_WEBCTL_HTML      17   /* in "address\nHTML": that page shown in the tab at that address (about:downloads) */

typedef struct {
    int  loading, status_err;
    int  scroll, page_h;            /* the page's y at the top, its height */
    int  can_back, can_fwd;
    int  alert, pick, newtab;       /* the page asks: BANANA_WEBCTL_ALERT / PICK / NEWTAB */
    int  sel_on;
    int  live;                      /* scripts and no text field focused: keys as BANANA_WEBCTL_KEY */
    int  field;                     /* a text field is focused */
    int  dlreq;                     /* a download for the window: BANANA_WEBCTL_DLREQ */
    int  appnav;                    /* an about:downloads address for the window: BANANA_WEBCTL_APPNAV */
    unsigned int gen;               /* changes with the rest */
    char status[160];
} banana_webstate_t;

typedef struct {
    int  down, keycode, mods;       /* keycode: the DOM's (65 'A', 37 ArrowLeft...); mods: 1 Shift, 2 Ctrl, 4 Alt */
    char key[16], code[24];         /* KeyboardEvent.key and .code */
} banana_webkey_t;


/* the system fonts (font_draw / font_width / font_metrics) */
#define BANANA_FONT_SANS       0    /* DejaVu Sans */
#define BANANA_FONT_SANS_BOLD  1
#define BANANA_FONT_MONO       2    /* DejaVu Sans Mono */
#define BANANA_FONT_MONO_BOLD  3

/* draw_text(): a background of BANANA_TRANSPARENT leaves the pixels alone */
#define BANANA_TRANSPARENT 0xFF000000u

typedef struct {
    int type;
    int x, y;
    int button;      /* MOUSE_DOWN / MOUSE_UP: 1 = left, 2 = right */
    int buttons;     /* MOUSE_MOVE: buttons held */
    int key;         /* KEY */
} banana_event_t;

typedef struct {
    unsigned int size;        /* bytes (files) */
    int          is_dir;
} banana_stat_t;

/* fs_ustat (version 28): mode as Linux's st_mode (S_IFREG, S_IFDIR,
 * S_IFLNK | permissions) */
typedef struct {
    unsigned int       mode, uid, gid, nlink;
    unsigned long long size, ino, dev;
    long long          atime, mtime, ctime;
} banana_ustat_t;

/* fs_statfs: the file system a path is on, as df shows it - blocks of
 * bsize bytes; type as Linux's statfs f_type (ramfs, ext4, vfat, exfat,
 * proc...) */
typedef struct {
    unsigned long long bsize, blocks, bfree, bavail, files, ffree;
    unsigned int       type, namelen;
} banana_statfs_t;

typedef struct {
    char         name[64];
    unsigned int size;
    int          is_dir;
} banana_dirent_t;

/* proc_list (version 30): a process as ps shows it */
typedef struct {
    int  pid, ppid, pgid, sid;
    int  tty;                    /* its terminal: /dev/pts/N (N), BANANA_TTY_CONSOLE | minor a console, -2 the kernel's, -1 none */
    int  tpgid;                  /* that terminal's foreground group */
    char state;                  /* R running, S in a system call, T stopped, Z a zombie */
    char __pad[3];
    unsigned int threads;
    unsigned long long mem;      /* bytes of memory it holds */
    unsigned long long start_ms; /* when it started (milliseconds since boot) */
    unsigned long long sigpending;
    unsigned long long cpu_ms;   /* processor time used */
    unsigned long long uip;      /* where in its program it last ran (an offset) */
    unsigned int cpu_pct;        /* its share of a processor now */
    char sched;                  /* the scheduler's view: R running, r ready, S sleeping, A on another core */
    char __pad2[3];
    char name[32];
    char wchan[32];              /* the system call it is in */
    char cmdline[160];           /* its arguments */
} banana_procinfo_t;

typedef struct {
    int year, month, day;     /* 2026, 1..12, 1..31 */
    int hour, minute, second;
    int weekday;              /* 0 = Sunday */
} banana_time_t;

/* http_fetch(): any request, any answer (API version 10) */
typedef struct {
    const char*   method;        /* "GET", "POST", ... (NULL: GET) */
    const char*   url;           /* http:// or https:// */
    const char*   headers;       /* extra header lines, each "Name: value\r\n" (NULL: none) */
    const char*   body;          /* NULL: none */
    unsigned long body_len;
    const char*   content_type;  /* of the body (NULL: application/json) */
    int           timeout_ms;    /* per wait for the server (0: 20 s) */
} banana_http_req_t;

typedef struct {
    int           status;        /* 200, 401, ... */
    char*         data;          /* the body, NUL-terminated (free() it) */
    unsigned long len;
    char          content_type[96];
    char          err[128];      /* why it failed (-1) */
} banana_http_resp_t;

/* http_save(): a request whose answer's body goes to a file descriptor as
 * it comes (version 38) - the browser's downloads, curl, wget. The caller
 * sets the "in" fields first (zero: the defaults); the "out" ones fill as it
 * goes - the caller's other threads may read them, and set cancel. */
#define BANANA_XFER_ANY      1   /* the body whatever the status (else a 2xx's only) */
#define BANANA_XFER_NOFOLLOW 2   /* redirects not followed (location says where) */
#define BANANA_XFER_TEXT     4   /* stops at a NUL byte (binary to a terminal): code 23, err "binary" */
#define BANANA_XFER_INCLUDE  8   /* the answer's status line and headers go to fd first (curl -i / -I) */
typedef struct {
    /* in */
    volatile int cancel;                  /* set: it stops at the next piece (code 42) */
    int          flags;                   /* BANANA_XFER_* */
    int          family;                  /* 0: IPv4, then IPv6 if on; 4 or 6: only that */
    int          ciphers;                 /* TLS 1.3: 0 all, 1 AES-128-GCM only, 2 ChaCha20 only */
    int          trace_fd;                /* curl -v: "* " notes, "> " the request, "< " the answers' headers (0: none) */
    int          max_redirects;           /* 0: 10 */
    const char*  user_agent;              /* NULL: the browser's */
    /* out */
    int          status;                  /* the HTTP status (after redirects) */
    int          code;                    /* 0, or curl's exit code for what failed: 6 resolve, 7 connect,
                                           * 23 write, 28 timeout, 35 TLS, 42 cancelled, 56 receive */
    volatile unsigned long long got;      /* body bytes written */
    volatile unsigned long long total;    /* the body's length (0: not known) */
    volatile unsigned int rate;           /* bytes a second, lately */
    unsigned int __pad;
    char         reason[64];              /* "OK", "Not Found"... */
    char         content_type[96];
    char         location[512];           /* a redirect not followed: where it points */
    char         err[160];                /* why it failed (-1) */
} banana_http_prog_t;

/* a camera picture (version 34: camera) */
typedef struct {
    int          width, height;
    int          format;               /* BANANA_CAM_XRGB or BANANA_CAM_JPEG */
    unsigned int seq;                  /* its number: 1, 2, ... */
    unsigned int bytes;                /* what is in the buffer (OPEN: what a picture can need) */
} banana_camframe_t;

typedef struct banana_api {
    unsigned int magic;       /* BANANA_API_MAGIC */
    unsigned int version;     /* BANANA_API_VERSION */
    unsigned int size;        /* sizeof(banana_api_t) on the running system */
    const char*  arch;        /* "i686" or "x86_64" */
    const char*  os_version;  /* "0.6" */

    /* ── process ─────────────────────────────────────────── */
    void  (*exit)(int code);                            /* never returns */

    /* ── console (the terminal the app was started from) ─── */
    /* fd 1 / 2: the terminal; fd >= 3: an open file */
    long  (*write)(int fd, const void* buf, unsigned long len);
    int   (*getchar)(void);         /* waits for a key; -1 if the app has no terminal */
    int   (*trygetchar)(void);      /* a key, or 0 */
    int   (*readline)(char* buf, int max);   /* a line with echo + backspace, no '\n'; its length */
    void  (*set_color)(int fg, int bg);      /* VGA colors 0..15 */
    void  (*clear_screen)(void);
    void  (*term_size)(int* cols, int* rows);
    void  (*set_cursor)(int row, int col);

    /* ── memory (everything is freed when the app exits) ─── */
    void* (*malloc)(unsigned long size);
    void  (*free)(void* p);
    void* (*realloc)(void* p, unsigned long size);

    /* ── files: paths like the shell's (/home/banana, ~, relative) ── */
    int   (*open)(const char* path, int flags);         /* fd >= 3, or -1 */
    long  (*read)(int fd, void* buf, unsigned long len);
    long  (*seek)(int fd, long off, int whence);         /* new position */
    int   (*close)(int fd);
    int   (*remove)(const char* path);                  /* file or empty folder */
    int   (*mkdir)(const char* path);
    int   (*rename)(const char* from, const char* to);
    int   (*stat)(const char* path, banana_stat_t* st);  /* 0, or -1 if missing */
    int   (*readdir)(const char* path, int index, banana_dirent_t* ent);   /* 0, or -1 past the end */
    int   (*getcwd)(char* buf, int size);
    int   (*chdir)(const char* path);

    /* ── time ─────────────────────────────────────────────── */
    unsigned int (*ticks_ms)(void);                     /* since boot */
    void  (*sleep_ms)(unsigned int ms);
    void  (*yield)(void);
    void  (*localtime)(banana_time_t* t);
    unsigned int (*random)(void);                       /* from the kernel's CSPRNG */

    /* ── windows (on the desktop: `startx`) ───────────────── */
    int   (*win_open)(const char* title, int w, int h); /* window id, or -1 (no desktop / too many) */
    unsigned int* (*win_pixels)(int win);               /* w*h pixels 0x00RRGGBB, row by row */
    void  (*win_update)(int win);                       /* show what was drawn */
    int   (*win_event)(int win, banana_event_t* ev);    /* 1 if *ev got an event, 0 if none */
    void  (*win_close)(int win);
    void  (*win_set_title)(int win, const char* title);
    void  (*win_size)(int win, int* w, int* h);
    /* text with the system's 8x8 font into any pixel buffer */
    void  (*draw_text)(unsigned int* px, int stride, int w, int h, int x, int y,
                       const char* s, unsigned int fg, unsigned int bg);
    const unsigned char* font8x8;                       /* 128 glyphs of 8 rows, bit 0 = leftmost */

    /* ── network ──────────────────────────────────────────── */
    /* GET http:// or https://: *data (free() it) and *len; 0, or -1 with
     * err (if given) set; ctype gets the Content-Type if given */
    int   (*http_get)(const char* url, char** data, unsigned long* len,
                      char* ctype, int ccap, char* err, int ecap);

    /* ── sound ────────────────────────────────────────────── */
    /* queues PCM (8/16-bit, 1/2 channels, any rate - it is resampled);
     * waits while the queue is full; -1 without a sound card */
    int   (*audio_play)(const void* pcm, unsigned long bytes, int rate, int channels, int bits);
    void  (*audio_beep)(int hz, int ms);                /* PC speaker (or the card) */
    int   (*audio_busy)(void);                          /* 1 while queued sound plays */

    /* ── clipboard ────────────────────────────────────────── */
    void  (*clipboard_set)(const char* text, unsigned long len);
    const char* (*clipboard_get)(unsigned long* len);

    /* ── more console ─────────────────────────────────────── */
    int   (*interrupted)(void);     /* 1 once Ctrl+C was pressed in the app's terminal */

    /* ── version 2 ────────────────────────────────────────── */
    /* lets the user resize and maximize the window (not smaller than
     * min_w x min_h); the app gets BANANA_EV_RESIZE and must take the
     * new buffer from win_pixels() - the old one is gone after that event */
    void  (*win_set_resizable)(int win, int min_w, int min_h);

    /* ── version 3: threads ───────────────────────────────── */
    /* fn(arg) runs in a new thread (its own 1 MiB stack) alongside the
     * others; the timer shares the CPUs between them. Returns the thread
     * id (> 0), or -1. All of an app's threads end when it exits. */
    int   (*thread_create)(int (*fn)(void* arg), void* arg);
    int   (*thread_join)(int id);       /* waits for it to end: what fn returned */
    int   (*thread_id)(void);           /* 0 in the main thread */
    void  (*thread_exit)(int ret);      /* ends the calling thread (the main one: the app) */
    int   (*cpu_count)(void);           /* processor cores Banana OS uses */

    /* ── version 4: waiting between threads ───────────────── */
    /* sleeps while *addr == expected (until wake() or timeout_ms; -1:
     * no timeout): 0 when the value changed / it was woken, 1 on timeout */
    int   (*wait)(volatile int* addr, int expected, int timeout_ms);
    /* wakes up to count threads waiting on addr (0: all); how many */
    int   (*wake)(volatile int* addr, int count);

    /* ── version 5: web views (the system browser's engine) ── */
    /* A web view loads and runs a page (HTML, CSS, JavaScript) in the
     * background and keeps a w x h picture of it; the app shows it with
     * web_draw() wherever it likes in its window and passes it the mouse
     * and keys. Pages talk to the app with banana.postMessage(text) and
     * get the app's web_post() as a "message" event (event.data). */
    int   (*web_open)(int w, int h);                    /* view id, or -1 */
    void  (*web_close)(int view);
    int   (*web_load)(int view, const char* url);       /* http(s)://, file://, a path, about:; 0 or -1 */
    int   (*web_load_html)(int view, const char* html, const char* base_url);
    void  (*web_resize)(int view, int w, int h);
    int   (*web_poll)(int view);                        /* BANANA_WEB_* since the last poll */
    /* copies the picture to (x, y) of a buf_w x buf_h buffer (clipped) */
    void  (*web_draw)(int view, unsigned int* px, int stride, int x, int y, int buf_w, int buf_h);
    /* a window event in view coordinates: clicks, keys (typing, arrows/PgUp/PgDn scroll) */
    void  (*web_event)(int view, const banana_event_t* ev);
    void  (*web_scroll)(int view, int dy);
    void  (*web_go)(int view, int delta);               /* -1 back, 1 forward, 0 reload */
    int   (*web_info)(int view, char* title, int tcap, char* url, int ucap);   /* 1 while loading */
    /* runs JavaScript in the page, waits; the value as text (objects as JSON); 0 or -1 */
    int   (*web_eval)(int view, const char* js, char* out, int cap);
    int   (*web_message)(int view, char* out, int cap); /* next banana.postMessage() text: its length, -1 none */
    int   (*web_post)(int view, const char* msg);       /* a "message" event in the page */

    /* ── version 6: fonts (TrueType, anti-aliased, UTF-8) ─── */
    /* text in one of the BANANA_FONT_* faces, size pixels high (per em),
     * into any w x h pixel buffer; (x, y) is the top-left of the line.
     * Returns the x just after the text. */
    int   (*font_draw)(unsigned int* px, int stride, int w, int h, int x, int y,
                       int font, int size, const char* text, unsigned int color);
    int   (*font_width)(int font, int size, const char* text);     /* pixels */
    /* ascent above the baseline, descent below it, and the line height */
    void  (*font_metrics)(int font, int size, int* ascent, int* descent, int* line_h);

    /* ── version 7: the sound queue, for players ──────────── */
    unsigned int (*audio_queued_ms)(void);    /* queued sound not played yet */
    void  (*audio_stop)(void);                /* drops what is queued (pause, seek) */
    int   (*audio_volume)(int percent);       /* sets it (0..100; -1: only reads it); the volume */
    /* this window gets the media keys (BANANA_KEY_PLAY...) even when
     * another one has the focus - for music players */
    void  (*win_media_keys)(int win);

    /* ── version 8: any HTTP request (POST forms, JSON APIs) ── */
    /* method "GET" / "POST" / ...; body (NULL: none) with its Content-Type
     * (NULL: application/x-www-form-urlencoded); the answer like http_get */
    int   (*http_request)(const char* method, const char* url, const char* body, unsigned long body_len,
                          const char* content_type, char** data, unsigned long* len,
                          char* ctype, int ccap, char* err, int ecap);

    /* ── version 9: pictures ──────────────────────────────── */
    /* decodes a picture file (PNG, JPEG, BMP, GIF): *w x *h pixels
     * 0x00RRGGBB, row by row (free() them); NULL with err set */
    unsigned int* (*image_load)(const char* path, int* w, int* h, char* err, int ecap);
    /* makes it the desktop's wallpaper - mode 0 fill, 1 fit, 2 stretch,
     * 3 center - and adds it to Settings' pictures; 0, or -1 with err */
    int   (*set_wallpaper)(const char* path, int mode, char* err, int ecap);

    /* ── version 10: for tools (Banana Code) ──────────────── */
    /* a request with any method and headers; the answer whatever its
     * status (resp->data even for 4xx / 5xx): 0, or -1 if the server could
     * not be reached (resp->err) */
    int   (*http_fetch)(const banana_http_req_t* req, banana_http_resp_t* resp);
    int   (*key_mods)(void);           /* BANANA_MOD_* held now */
    /* the mouse wheel comes as BANANA_EV_WHEEL instead of Up / Down keys */
    void  (*win_wheel)(int win);
    /* installs a .bpk (like `pkg install`): 0, or -1 - msg says what happened */
    int   (*pkg_install)(const char* path, char* msg, int mcap);
    /* starts an installed app (a console app in a terminal window of its own) */
    int   (*app_run)(const char* name, int argc, char** argv, char* err, int ecap);

    /* ── version 11: the package manager (apt, the App Store) ── */
    /* fetches the repositories' package lists: how many packages, or -1 (msg) */
    int   (*repo_update)(char* msg, int mcap);
    /* every package: the repositories' (newest for this computer) and the
     * installed ones; how many there are (fills out up to max) */
    int   (*repo_list)(banana_pkg_t* out, int max);
    /* installs a package and what it depends on, or upgrades it: 0 / -1 (msg) */
    int   (*repo_install)(const char* name, char* msg, int mcap);
    int   (*repo_remove)(const char* name, char* msg, int mcap);
    /* what an update / install is doing: percent, or -1 when nothing runs */
    int   (*repo_status)(char* msg, int mcap);
    /* a picture file for the package (downloaded once): 0 with its path, -1 */
    int   (*repo_icon)(const char* name, char* path, int pcap);
    /* upgrades every package that has a newer version: how many, or -1 */
    int   (*repo_upgrade)(char* msg, int mcap);

    /* ── version 12: game controllers ──────────────────────── */
    /* controller `index` (0-3, in the order they were plugged in): 1 and
     * its state now, or 0 if there is none */
    int   (*gamepad)(int index, banana_gamepad_t* out);

    /* ── version 13: drag and drop ─────────────────────────── */
    /* after BANANA_EV_DROP: path `index` (0..key-1) of the last drop on
     * the window; 0, or -1 if there is no such path */
    int   (*win_dropped)(int win, int index, char* path, int cap);

    /* ── version 14: keys held down, several at once (games) ── */
    /* 1 while `key` is held and this app has the keyboard, 0 otherwise:
     * a character by its place on a US keyboard ('w' is the key above
     * 's' on AZERTY too) - letters, digits, ' ', '\n', '\t', '\b', 27 for
     * Esc - or BANANA_KEY_UP..DELETE, BANANA_KEY_F1..F12,
     * BANANA_KEY_SHIFT / CTRL / ALT. Ask for every key a frame needs. */
    int   (*key_down)(int key);

    /* ── version 15: the repositories (apt sources, the App Store's servers) ── */
    /* the sources: how many (fills out up to max) */
    int   (*repo_sources)(banana_repo_source_t* out, int max);
    /* adds one: url https://, http:// or file://; key_hex its Ed25519
     * key (64 hex digits) or NULL / "" with trusted = 1 to take it
     * unsigned. 0, or -1 (msg). Then repo_update() fetches its list. */
    int   (*repo_add_source)(const char* url, const char* key_hex, int trusted, char* msg, int mcap);
    /* removes the one with this URL: 0, or -1 (msg) */
    int   (*repo_remove_source)(const char* url, char* msg, int mcap);

    /* ── version 16: mapped memory (mmap, <sys/mman.h>) ────────── */
    /* 64-bit: len bytes of addresses of the app's own (rounded up to 4 KiB
     * pages) that get memory - zeroed - when first touched, so a big range
     * can be reserved and used little by little. prot: BANANA_PROT_*;
     * flags BANANA_MAP_FIXED: at addr exactly, replacing what was mapped
     * there (otherwise addr is a hint). The address, or NULL. 32-bit:
     * zeroed memory right away, prot not enforced. */
    void* (*vm_map)(void* addr, unsigned long len, int prot, int flags);
    int   (*vm_unmap)(void* addr, unsigned long len);           /* 0, or -1 */
    /* touching a page against its protection is a bad access: 0, or -1
     * if some of the range is not mapped */
    int   (*vm_protect)(void* addr, unsigned long len, int prot);

    /* ── version 17: threads for <pthread.h> ───────────────────── */
    /* like thread_create, on the stack [stack, stack + size) - the app's
     * memory (mapped, with its own guard pages), kept by it - or, with
     * stack NULL, on size bytes of new stack (0: 1 MiB). Id, or -1 */
    int   (*thread_start)(int (*fn)(void* arg), void* arg, void* stack, unsigned long size);
    /* nobody will thread_join it: it is forgotten as soon as it ends; 0, -1 */
    int   (*thread_detach)(int id);
    /* the calling thread's thread pointer - FS on x86_64, what __thread
     * variables are found from; -1 on the 32-bit system (no TLS there) */
    int   (*tls_set)(void* tp);
    /* the memory there is for apps and what is free now, in bytes */
    void  (*mem_info)(unsigned long long* total, unsigned long long* avail);
    /* this app's process id (getpid): no two apps since boot share one */
    int   (*app_id)(void);

    /* ── version 18: BSD sockets (<sys/socket.h>), TCP and UDP over IPv4 ── */
    /* Linux's constants and struct sockaddr_in; a socket is a file
     * descriptor (read, write, close work on it); errors are negative
     * errno numbers. Waiting calls let the app be stopped meanwhile. */
    int   (*sock_open)(int family, int type, int proto);      /* fd */
    int   (*sock_bind)(int fd, const void* sa, int len);
    int   (*sock_listen)(int fd, int backlog);
    int   (*sock_accept)(int fd, void* sa, int* len);          /* a new fd */
    int   (*sock_connect)(int fd, const void* sa, int len);
    /* sa NULL: to the connected peer; bytes sent */
    long  (*sock_send)(int fd, const void* buf, unsigned long len, int flags, const void* sa, int salen);
    /* bytes received (0: the peer closed); the sender in sa if given */
    long  (*sock_recv)(int fd, void* buf, unsigned long len, int flags, void* sa, int* salen);
    int   (*sock_shutdown)(int fd, int how);
    /* get (set 0) or set (1) an option: val holds *len bytes */
    int   (*sock_opt)(int fd, int set, int level, int name, void* val, int* len);
    int   (*sock_name)(int fd, int peer, void* sa, int* len);  /* getsockname / getpeername */
    /* op 1: non-blocking (arg 1 on, 0 off); 2: non-blocking?; 3: bytes to read */
    int   (*sock_ctl)(int fd, int op, int arg);
    /* struct pollfd { int fd; short events, revents; } fds[n]: how many are
     * ready (sockets, files, the terminal), 0 after timeout_ms (-1: none) */
    int   (*poll)(void* fds, int n, int timeout_ms);
    /* a host name's IPv4 address (DNS; dotted ones and localhost too) into
     * ip[4], network order: 0, or -1 */
    int   (*resolve)(const char* name, unsigned char* ip);

    /* ── version 19: signals (<signal.h>) ──────────────────────────── */
    /* Linux's numbers. The SDK gives the system one entry point, entry(sig,
     * info, uc), run on the thread's stack (or its sigaltstack) with a
     * banana_siginfo_t and a banana_ucontext_t: the registers it was
     * stopped with, which the handler may change - returning resumes from
     * them (sigreturn). 64-bit: a CPU fault in app code (bad access,
     * division by zero, invalid instruction...) becomes SIGSEGV / SIGFPE /
     * SIGILL / SIGBUS / SIGTRAP for a handler; other signals come when the
     * thread next leaves a system call or is interrupted. 32-bit: only
     * raise() reaches a handler (the SDK calls it itself). */
    int   (*sig_entry)(void (*entry)(int sig, void* info, void* uc));
    /* what sig does: BANANA_SIG_DEFAULT / IGNORE / CATCH; how: 1 on the
     * alternate stack (SA_ONSTACK). A system with poll_word: and 4, with 2 a
     * read, a wait for a child... its handler cut short is made again
     * (SA_RESTART), without 2 it is EINTR. Without 4 a pipe's or a socket's
     * is made again, the rest is EINTR */
    int   (*sig_action)(int sig, int disposition, int how);
    /* the calling thread's blocked signals (bit sig - 1): how 0 block, 1
     * unblock, 2 set; old gets the previous mask (either may be NULL) */
    int   (*sig_mask)(int how, const unsigned long long* set, unsigned long long* old);
    /* sends sig to one of the app's threads (thread id, as thread_id()), or
     * to the app (-1: whichever thread does not block it): 0, -1 */
    int   (*sig_send)(int thread, int sig);
    /* the calling thread's alternate signal stack: ss {sp, flags, size},
     * old the previous one (either may be NULL); 0, -1 */
    int   (*sig_altstack)(const void* ss, void* old);
    /* the signals pending for the calling thread (or the app), bit sig - 1 */
    unsigned long long (*sig_pending)(void);
    /* v20: only a foreground window may capture. Escape and focus loss,
     * minimize, desktop switch, close or app exit release it. 0 / -1. */
    int   (*win_capture_mouse)(int win,int capture);
    int   (*win_mouse_captured)(int win); /* 1 active, 0 released, -1 invalid */
    /* v21: the time in UTC, seconds since 1970 (0: no clock); and how far
     * the local time is from it - seconds east of UTC - at the instant utc
     * (0: now), with the summer time of the zone set in Settings */
    unsigned int (*time_utc)(void);
    int   (*utc_offset)(unsigned int utc);
    /* v22: optional GPU contexts and owned resources (banana_gpu.h). */
    int (*gpu_call)(unsigned op, const void* request, unsigned request_size, void* data, unsigned size);
    /* v23: the desktop's language - "en", "fr", "de" (Settings > Language) - into out: 0, or -1 */
    int (*language)(char* out, int cap);
    /* v24: an Intel GPU's 3D (gen 5 - 7.5, for Mesa's crocus): one of Linux's
     * DRM / i915 requests - req its ioctl number, arg its structure - what
     * the SDK's ioctl() on a /dev/dri/card0 it opened sends. 0, or -errno */
    int (*drm_ioctl)(unsigned long req, void* arg);

    /* ── version 25: Unix file descriptors ─────────────────────────
     * Descriptors point at open file descriptions, shared by dup (and
     * fork): the position, the status flags. 0, 1 and 2 start as the
     * terminal; any of them may be closed or replaced. Errors: -errno. */
    /* a pipe: fds[0] reads what fds[1] writes; flags Linux's O_NONBLOCK /
     * O_CLOEXEC */
    int (*fd_pipe)(int* fds, int flags);
    /* a connected pair of AF_UNIX stream sockets, flags as fd_pipe */
    int (*fd_socketpair)(int* fds, int flags);
    /* another descriptor for fd's description: exactly to (BANANA_DUP_TO:
     * what was there closes first) or the lowest free one >= to; with
     * BANANA_DUP_CLOEXEC close-on-exec. The new number. */
    int (*fd_dup)(int fd, int to, int flags);
    /* Linux's F_GETFD / F_SETFD (FD_CLOEXEC) and F_GETFL / F_SETFL (O_ACCMODE,
     * O_APPEND, O_NONBLOCK: Linux's values) */
    int (*fd_fcntl)(int fd, int cmd, long arg);
    /* what fd is: out a banana_fdinfo_t */
    int (*fd_info)(int fd, void* out);

    /* ── version 26: Unix processes ──────────────────────────────────
     * A process's pid is getpid()'s. 64-bit only (the 32-bit system: -ENOSYS).
     * fork: a copy of the calling process (its memory copy-on-write, the same
     * descriptors), 0 in the child, the child's pid in the parent.
     * exec: the program at path replaces the calling one (argv, envp: NULL-
     * ended; a #! script runs its interpreter) - it returns only if it
     * cannot (-errno). The new program finds envp after argv's NULL.
     * wait: Linux's wait4 - pid (-1 any child, 0 its group, < -1 the group
     * -pid), status (or NULL), options (WNOHANG 1; WNOWAIT 0x01000000: the
     * child stays to be waited for again), rusage (or NULL: zeroed);
     * the pid of a child that ended, 0 (WNOHANG: none yet), -errno.
     * ids: process pid's (0: the caller) pid, ppid, pgid, sid into out[4].
     * setpgid, setsid, kill: as POSIX's; errors -errno. */
    int (*proc_fork)(void);
    int (*proc_exec)(const char* path, char* const* argv, char* const* envp);
    int (*proc_wait)(int pid, int* status, int options, void* rusage);
    int (*proc_ids)(int pid, int* out);
    int (*proc_setpgid)(int pid, int pgid);
    int (*proc_setsid)(void);
    int (*proc_kill)(int pid, int sig);

    /* ── version 27: terminals ───────────────────────────────────────
     * open() knows /dev: null, zero, full, random, urandom, tty, console,
     * ptmx (a new pseudo-terminal's master), pts/N (its slave), stdin,
     * stdout, stderr, fd/N. A session leader opening a terminal without
     * BANANA_O_NOCTTY makes it its controlling terminal. ioctl on a
     * terminal: Linux's request numbers (TCGETS / TCSETS* with the SDK's
     * struct termios, TIOCGWINSZ, TIOCSWINSZ, TIOCSCTTY, TIOCNOTTY,
     * TIOCGPGRP, TIOCSPGRP, TIOCGSID, TIOCGPTN, TIOCSPTLCK, FIONREAD,
     * TIOCOUTQ, TCFLSH, TCSBRK, TCXONC): 0 or -errno (-ENOTTY: not one).
     * Job control: SIGSTOP / SIGTSTP / SIGTTIN / SIGTTOU stop a process,
     * SIGCONT continues it; proc_wait's WUNTRACED 2, WCONTINUED 8. */
    int (*tty_ioctl)(int fd, unsigned long req, void* arg);

    /* ── version 28: Unix files ───────────────────────────────────────
     * What the files' own records say: the mode (type and permissions),
     * owner, times, symbolic links. Errors are -errno. fs_ustat: follow 0
     * is lstat (the link itself); fs_fdstat: an open file's (-EBADF for a
     * descriptor that is not a file); fs_utime: its last change, seconds
     * since 1970 (-1: now); fs_unlink: dir 1 removes an empty folder
     * (rmdir), 0 anything else (unlink: -EISDIR for a folder); fs_fdattr:
     * what 1 chmod(a), 2 chown(a, b; -1 keeps one), 3 the time (a). */
    int (*fs_ustat)(const char* path, int follow, banana_ustat_t* st);
    int (*fs_fdstat)(int fd, banana_ustat_t* st);
    int (*fs_chmod)(const char* path, unsigned int mode);
    int (*fs_chown)(const char* path, int uid, int gid);
    int (*fs_symlink)(const char* target, const char* linkpath);
    int (*fs_readlink)(const char* path, char* buf, int cap);      /* its length */
    int (*fs_utime)(const char* path, int follow, long long mtime);
    int (*fs_unlink)(const char* path, int dir);
    int (*fs_fdattr)(int fd, int what, long long a, long long b);
    /* open() of a folder (read only) gives a descriptor of type
     * BANANA_FD_DIR; fs_fdpath: its absolute path (a file's too) - its length */
    int (*fs_fdpath)(int fd, char* buf, int cap);

    /* ── version 29: hard links, both times ───────────────────────────
     * fs_link: newpath another name of the file oldpath names (a link
     * there is not followed; -EPERM for a folder or on FAT / exFAT,
     * -EXDEV across volumes, -EEXIST); fs_utimes: the last access's and
     * last change's times, seconds since 1970, -1 now, -2 as it is.
     * fs_fdattr also takes what 4: the two times (a, b - the same way);
     * and (build 247) what 5: the file cut to - or grown to - a bytes
     * (ftruncate; -EINVAL from older kernels). */
    int (*fs_link)(const char* oldpath, const char* newpath);
    int (*fs_utimes)(const char* path, int follow, long long atime, long long mtime);

    /* ── version 30: a timer ──────────────────────────────────────────
     * proc_alarm: signal sig to the process value_us microseconds from now
     * (0: none; -1: only old is filled in), then every interval_us (0: once) - alarm(), setitimer(),
     * timer_create(); old (optional): what was left and its interval */
    int (*proc_alarm)(int sig, long long value_us, long long interval_us, long long* old);
    /* proc_list: the processes (as many as fit in max): how many */
    int (*proc_list)(banana_procinfo_t* out, int max);
    /* sig_suspend: the calling thread's mask becomes *mask and it waits
     * until a signal it does not block comes (at once: none can slip in
     * between); -EINTR - the signal's handler runs as it returns */
    int (*sig_suspend)(const unsigned long long* mask);
    /* kcmd: one of the system's own commands (startx, install, pkg...: what
     * the old built-in shell had) run with this program's stdin and stdout
     * - 0, 127 if there is no such command (apps/kcmd: their /bin links) */
    int (*kcmd)(const char* line);
    /* poll_mask: poll with the calling thread's mask *mask while it waits
     * (set at once: pselect, ppoll); the caller sets its mask back after */
    int (*poll_mask)(void* fds, int n, int timeout_ms, const unsigned long long* mask);
    /* version 31: completed file/directory synchronization. 0 or -errno;
     * live RAM root succeeds without disk I/O; installed root flushes;
     * other mounts: ENOSYS; backup freeze: EBUSY. */
    int (*fd_sync)(int fd);
    /* version 32: bounded browser-worker IPC. Only a kernel-created,
     * restricted worker may use its own channel; no caller-supplied IDs. */
    int (*web_ipc)(int op, const void* in, unsigned int len, void* out, unsigned int cap);
    /* version 33: the time since boot in nanoseconds (the shared hardware
     * counter ticks_ms is made from: HPET or ACPI PM timer) into *out; 0.
     * The SDK's clock_gettime and gettimeofday use it: before, they had
     * whole milliseconds only */
    int (*uptime_ns)(unsigned long long* out);
    /* version 34: the microphone and the camera (BANANA_HAS(api, mic)).
     * mic: BANANA_MIC_OPEN starts recording for this app: 48000 (the rate:
     * always 48 kHz), -19 (ENODEV) without a microphone, -5 if it does not
     * start. BANANA_MIC_READ / BANANA_MIC_READ_MONO: what was recorded since
     * the open or the last read - 16-bit samples, 2 channels / both mixed
     * into 1 - into buf (len bytes): how many frames, 0 if nothing came
     * yet (it never waits); about 1.3 s are kept for a reader that falls
     * behind. BANANA_MIC_LEVEL: the loudest sample of the last ~100 ms
     * (0..32767). BANANA_MIC_NAME: its name into buf. BANANA_MIC_CLOSE (or
     * the app's end) stops it. Webcams' and headsets' microphones (USB) are
     * the one used while they are plugged in. */
    int (*mic)(int op, void* buf, unsigned int len);
    /* camera: BANANA_CAM_OPEN starts a USB webcam (UVC) - info: its size,
     * and in info->bytes the buffer a picture needs; 0, or -19 (ENODEV),
     * -5. BANANA_CAM_FRAME: the newest picture not taken yet, into buf
     * (len bytes): 1 (info: BANANA_CAM_XRGB - width x height 0x00RRGGBB
     * pixels - or BANANA_CAM_JPEG, a JPEG file of info->bytes to decode),
     * 0 if none came since the last one, -22 if buf is too small, -5.
     * BANANA_CAM_NAME: its name into buf. BANANA_CAM_CLOSE (or the app's
     * end) stops it. */
    int (*camera)(int op, void* buf, unsigned int len, banana_camframe_t* info);
    /* version 35: users (BANANA_HAS(api, auth)).
     * proc_cred: the calling process's ids, Unix's way. BANANA_CRED_GET:
     * ids[0..5] = real, effective, saved user id, real, effective, saved
     * group id (bytes >= 24). BANANA_CRED_GROUPS: its supplementary groups
     * into ids, how many. BANANA_CRED_SETRESUID / _SETRESGID: ids[0..2]
     * (-1: kept) - root any, others only to ids they have; _SETUID /
     * _SETGID: ids[0] (root: all three); _SETGROUPS: root only; _NEWGRP:
     * all three group ids become ids[0], one the user is in (an older
     * system: -EINVAL). 0, or -1 (EPERM). */
    int (*proc_cred)(int op, unsigned int* ids, unsigned long bytes);
    /* auth: acting as another user. BANANA_AUTH_DOAS_CHECK (user: the
     * target, NULL root; cmd: what will run): 0 permitted now without a
     * password, 1 permitted once the caller's password is given, -1 not
     * permitted (/etc/doas.conf), -2 no such user. BANANA_AUTH_DOAS: the
     * same check, secret the caller's password (NULL when none is needed):
     * 0 and the process is that user now (all its ids and groups), -13 a
     * wrong password, -1 not permitted. BANANA_AUTH_SU: becomes user (NULL
     * root) with that user's password (none needed for root): 0, -13, -1
     * (locked - root has no password: doas). BANANA_AUTH_FORGET: no more
     * remembered password here (doas -L). BANANA_AUTH_CHECK: 1 if secret is
     * the password of user (NULL: the caller's; another's: root only), 0.
     * BANANA_AUTH_PASSWD: user's (NULL: the caller's) password becomes
     * secret (NULL or "": none) - cmd the current one (the caller's own,
     * when it has one); another's: root. 0, -13, -1. BANANA_AUTH_KCMD: cmd
     * is a system command line (kcmd): 1 if it changes the system and the
     * caller must be made root first (doas), 0 if it may run as it is.
     * BANANA_AUTH_MODERN: the SDK's start-up says the program knows about
     * users (built for version 35 or later): its paths are left as they are.
     * A program that never says so is an older one - run by another user
     * than banana, its paths in /home/banana are that user's home instead
     * (Settings > Users: on by default, off, or not for some apps). */
    int (*auth)(int op, const char* user, const char* secret, const char* cmd);
    /* version 36: the cores thread id may run on (sched_setaffinity): id -1
     * the calling thread, 0 the main one, else thread_create's; set 1 sets
     * *mask (bit c: core c - 0 to cpu_count() - 1), 0 reads it. 0, -3 no
     * such thread, -22 no core of those there are (BANANA_HAS(api,
     * sched_affinity)) */
    int (*sched_affinity)(int id, int set, unsigned long long* mask);
    /* version 37: a Driver Kit driver's host (apps/drvhost, banana_drvhost.h):
     * only the process the 64-bit kernel started for a driver module may
     * call it - -1 for any other */
    long (*drv_call)(int op, long a, long b, long c, long d, long e);
    /* version 38: a browser's tab (BANANA_WEBCTL_*, above): view's (-1:
     * none), op's in (len bytes) and out (cap bytes); what the op says, -1 */
    int (*web_ctl)(int view, int op, const void* in, unsigned int len, void* out, unsigned int cap);
    /* version 38: req (method, url, headers, body, timeout_ms) with its
     * answer's body written to fd as it comes (a file, a pipe, the
     * terminal), prog (may be NULL: the defaults, a 2xx's body) its options
     * and how far it is; cookie_view: a browser tab of the app's whose
     * BANANA_WEBCTL_DLREQ gave this url - its cookies are sent (they stay in
     * the kernel), -1 none. 0: the whole answer came (and what was wanted of
     * it written); -1: prog->code, prog->err */
    int (*http_save)(const banana_http_req_t* req, int fd, banana_http_prog_t* prog, int cookie_view);
    /* win_popup: the desktop's Start menu - a window with no frame, hidden
     * until the desktop shows it above the taskbar (BANANA_EV_SHOW) and hands
     * it the pointer and the keys; hidden again by the desktop
     * (BANANA_EV_HIDE) or by win_popup_done. Only for the system's startmenu,
     * run as the desktop's user; one at a time. Its id (win_pixels,
     * win_update, win_event, win_close as any window), or -1. */
    int  (*win_popup)(int w, int h);
    void (*win_popup_done)(int win);
    /* on: while this window has the focus, every key comes as
     * BANANA_EV_SCANCODE (presses and releases, the modifiers too) and none
     * as BANANA_EV_KEY, and the desktop's own keys (Alt+Tab, Ctrl+T...)
     * go to it as well - for remote desktop and emulators. 0, -1 */
    int  (*win_raw_keys)(int win, int on);
    /* the screen as the desktop shows it, for a remote desktop server (root
     * only, 64-bit): screen_size writes its width and height; screen_read
     * copies the w x h pixels at x, y (0x00RRGGBB, rows stride bytes apart)
     * into dst. 0, or -1 (not root, out of the screen, no screen) */
    int  (*screen_size)(int* w, int* h);
    int  (*screen_read)(int x, int y, int w, int h, void* dst, int stride);
    /* input as if it came from this machine's own devices (root only):
     * BANANA_INJECT_KEY a = a set-1 scancode (| 0x100: an 0xE0 one), b = 1
     * pressed / 0 released; _MOUSE a, b = the pointer's place in pixels, c =
     * the buttons held (bit 0 left, 1 right, 2 middle); _WHEEL a = steps (+
     * down). 0, or -1 */
    int  (*input_inject)(int kind, int a, int b, int c);
    /* the file system path is on (64-bit): its size, what is used and
     * free, its files (statfs, statvfs, df). 0, -2 (no such path), -5 */
    int  (*fs_statfs)(const char* path, banana_statfs_t* out);
    /* the machine's name, kept in /etc/hostname (root only, 64-bit):
     * 0, -1 (not root), -22 (1-63 letters, digits, hyphens), -5 (not saved) */
    int  (*sethostname)(const char* name);
    /* the kernel's log (64-bit): its last len bytes (at most 64 KiB) into
     * buf; the bytes written (klogctl, dmesg) */
    int  (*klog_read)(char* buf, int len);
    /* a process's nice value, -20 .. 19 (64-bit): set 0 answers it, set 1
     * changes it to nice - lower than it was only for root, another user's
     * process neither; *out: the value after. pid 0: the caller. 0, or -3
     * (no such process), -1 (EPERM), -13 (EACCES: lower needs root) */
    int  (*proc_nice)(int pid, int set, int nice, int* out);
    /* version 39 (64-bit): descriptors along a socket pair (sendmsg /
     * recvmsg's SCM_RIGHTS). fd_sendfds sends len bytes (at least 1) with
     * nfds (at most BANANA_FDS_MAX) of the app's descriptors - the
     * receiver gets them with the first byte: bytes sent, or -errno.
     * fd_recvfds reads as recv does, and the descriptors that come with
     * its first byte are the app's: *nfds says how many fds[] has room
     * for, and then how many came (| BANANA_FDS_TRUNC: more came than
     * there was room for - closed). flags: MSG_DONTWAIT, MSG_NOSIGNAL,
     * MSG_CMSG_CLOEXEC. -88 (ENOTSOCK): fd is no socket pair */
    long (*fd_sendfds)(int fd, const void* buf, unsigned long len, const int* fds, int nfds, int flags);
    long (*fd_recvfds)(int fd, void* buf, unsigned long len, int* fds, int* nfds, int flags);
    /* a memory file (memfd_create, 64-bit): read, written, ftruncate'd
     * (fs_fdattr 5), stat'ed as a file; flags: BANANA_MFD_CLOEXEC. Its
     * descriptor, or -errno */
    int  (*memfd_create)(const char* name, unsigned int flags);
    /* mmap MAP_SHARED of a memory file: len bytes from off (a page
     * multiple, inside it) - the same pages as every other process mapping
     * it; munmap (vm_unmap) lets go. The address, or -errno (-19 ENODEV:
     * fd is not a memory file) */
    long (*vm_map_fd)(void* addr, unsigned long len, int prot, int flags, int fd, unsigned long long off);
    /* poll, over (0) too once *word is not val: looked at after the
     * descriptors, and wake(word) ends the wait - for a library that has
     * descriptors of its own beside the system's (mlibc's epoll, eventfd) */
    int  (*poll_word)(void* fds, int n, int timeout_ms, volatile int* word, int val);

    /* message queues, semaphores and memory by name or by key (mq_open; msgget,
     * semget, shmget), signals that carry a number (sigqueue, sigtimedwait) and
     * timers (timer_create): what op is and what io has for it, BANANA_IPC_*
     * below. 0 or more, or -errno */
    long (*ipc)(int op, void* io);

    /* give up this process's rights but these, for good: what the
     * BANANA_KEEP_* bits say, and the paths of `rules` - len bytes of texts,
     * each ended by a NUL: 'r' (may be read), 'x' (read, and run) or 'w' (read
     * and written, and things made and removed in it), then an absolute path,
     * with all that is in it. Its children are born with the same. It may be
     * called again, to give up more: nothing comes back. 0, or -errno
     * (docs/SECURITY.md; C: confine() in <confine.h>) */
    int  (*confine)(unsigned int keep, const char* rules, unsigned long len);
} banana_api_t;

/* confine()'s */
#define BANANA_KEEP_NET       0x001u   /* the network */
#define BANANA_KEEP_UDP       0x002u   /* ... only to send and receive datagrams, and to look names up */
#define BANANA_KEEP_EXEC      0x004u   /* to start the programs its 'x' paths name */
#define BANANA_KEEP_JIT       0x008u   /* to run code it makes, or loads (dlopen); with _EXEC too */
#define BANANA_KEEP_WINDOW    0x010u   /* windows, and what is typed and clicked in them */
#define BANANA_KEEP_CLIPBOARD 0x020u
#define BANANA_KEEP_AUDIO     0x040u   /* to be heard */
#define BANANA_KEEP_MIC       0x080u
#define BANANA_KEEP_CAMERA    0x100u
#define BANANA_KEEP_GPU       0x200u
#define BANANA_KEEP_IPC       0x400u   /* memory, semaphores, queues and sockets that others find by their name */

#define BANANA_FDS_MAX    32
#define BANANA_FDS_TRUNC  0x40000000
#define BANANA_MFD_CLOEXEC 1

#define BANANA_INJECT_KEY   1
#define BANANA_INJECT_MOUSE 2
#define BANANA_INJECT_WHEEL 3

/* ipc()'s: a[] in and out (ns: nanoseconds), p and n a buffer. Numbers are Linux's */
typedef struct { long long a[8]; void* p; unsigned long n; } banana_ipc_t;
#define BANANA_IPC_NONE       0        /* 1: the system has these */
/* POSIX message queues: p the name, a: flags, mode, how many, how long -> a descriptor */
#define BANANA_IPC_MQ_OPEN    1
#define BANANA_IPC_MQ_UNLINK  2        /* p: the name */
#define BANANA_IPC_MQ_SEND    3        /* a: descriptor, priority, until (UTC ns; -1: no end; -2: not a time) */
#define BANANA_IPC_MQ_RECV    4        /* ... -> bytes; a[1] the priority */
#define BANANA_IPC_MQ_ATTR    5        /* a: descriptor, set?, flags -> a[2] flags, how many, how long, there now */
#define BANANA_IPC_MQ_NOTIFY  6        /* a: descriptor, how (0 no more, 1 signal, 2 nothing, 3 thread), signal, value -> a number */
#define BANANA_IPC_MQ_NOTED   7        /* a: descriptor, that number: waits - 1 a message came, 0 no more */
/* System V: kind 0 messages, 1 semaphores, 2 memory */
#define BANANA_IPC_SV_GET    10        /* a: kind, key, size, flags -> id */
#define BANANA_IPC_SV_RM     11        /* a: kind, id */
#define BANANA_IPC_SV_STAT   12        /* a: kind, id; p: 16 long long (kernel/ipc.h) */
#define BANANA_IPC_SV_SET    13        /* a: kind, id, uid, gid, mode, a queue's most bytes */
#define BANANA_IPC_MSGSND    14        /* a: id, type, flags; p, n: the text */
#define BANANA_IPC_MSGRCV    15        /* ... -> bytes; a[1] its type */
#define BANANA_IPC_SEMOP     16        /* a: id, ns at most (-1: no end); p: n struct sembuf */
#define BANANA_IPC_SEMCTL    17        /* a: id, which, command, value; p: all the values */
#define BANANA_IPC_SHMAT     18        /* a: id, where (0: anywhere), flags -> the address */
#define BANANA_IPC_SHMDT     19        /* a: the address */
/* signals */
#define BANANA_IPC_SIGSEND   20        /* a: process, signal, value, si_code, thread (-1: any) */
#define BANANA_IPC_SIGWAIT   21        /* a: the set, ns at most (-1: no end); p: a banana_siginfo_t, or NULL -> the signal */
/* timers: clock 0 the time of day, 1 since the start, 2 the processors' for this process */
#define BANANA_IPC_TIMER_NEW  22       /* a: clock, how (1 signal, 2 nothing, 3 thread), signal, value, thread -> id */
#define BANANA_IPC_TIMER_SET  23       /* a: id, absolute?, ns, every ns -> a[2], a[3] as they were */
#define BANANA_IPC_TIMER_GET  24       /* a: id -> a[2], a[3] */
#define BANANA_IPC_TIMER_OVER 25       /* a: id -> how often it was up unheard */
#define BANANA_IPC_TIMER_DEL  26
#define BANANA_IPC_TIMER_WAIT 27       /* a: id: waits until it is up -> how often it was */
#define BANANA_IPC_CPUTIME    28       /* -> a: processor time in us: this process's, its children's (waited for), this thread's */

#define BANANA_SIG_DEFAULT 0
#define BANANA_SIG_IGNORE  1
#define BANANA_SIG_CATCH   2

/* what a signal handler gets (the SDK's siginfo_t and ucontext_t are these) */
typedef struct {
    int   si_signo, si_errno, si_code, __pad0;
    void* si_addr;                     /* the address a bad access touched */
    int   si_pid, si_uid;
    long  si_value;
    long  __pad1[11];
} banana_siginfo_t;

typedef struct { void* ss_sp; int ss_flags; unsigned long ss_size; } banana_stack_t;

/* the x87 / SSE registers as FXSAVE stores them (Linux's struct _libc_fpstate) */
struct _libc_fpxreg { unsigned short significand[4], exponent, __glibc_reserved1[3]; };
struct _libc_xmmreg { unsigned int element[4]; };
struct _libc_fpstate {
    unsigned short cwd, swd, ftw, fop;
    unsigned long long rip, rdp;
    unsigned int mxcsr, mxcr_mask;
    struct _libc_fpxreg _st[8];
    struct _libc_xmmreg _xmm[16];
    unsigned int __glibc_reserved1[24];
};

/* the registers, Linux's order for x86_64 (REG_R8 = 0 ... REG_RIP = 16) */
typedef struct {
    long long gregs[23];
    struct _libc_fpstate* fpregs;      /* -> fpregs_mem (FXSAVE format) */
    unsigned long long __reserved[8];
} banana_mcontext_t;

typedef struct banana_ucontext {
    unsigned long           uc_flags;
    struct banana_ucontext* uc_link;
    banana_stack_t          uc_stack;
    banana_mcontext_t       uc_mcontext;
    unsigned long long      uc_sigmask[16];    /* (the first word: signals 1-64) */
    unsigned char           fpregs_mem[512] __attribute__((aligned(16)));
} banana_ucontext_t;

/* proc_cred / auth (version 35) */
#define BANANA_CRED_GET        0
#define BANANA_CRED_GROUPS     1
#define BANANA_CRED_SETRESUID  2
#define BANANA_CRED_SETRESGID  3
#define BANANA_CRED_SETGROUPS  4
#define BANANA_CRED_SETUID     5
#define BANANA_CRED_SETGID     6
#define BANANA_CRED_NEWGRP     9          /* (7: the umask, 8: a resource limit - the C library's) */
#define BANANA_AUTH_DOAS_CHECK 0
#define BANANA_AUTH_DOAS       1
#define BANANA_AUTH_SU         2
#define BANANA_AUTH_FORGET     3
#define BANANA_AUTH_CHECK      4
#define BANANA_AUTH_PASSWD     5
#define BANANA_AUTH_KCMD       6
#define BANANA_AUTH_MODERN     7      /* (crt0) built for users: no /home/banana redirect */

/* mic / camera (version 34) */
#define BANANA_MIC_OPEN      0
#define BANANA_MIC_READ      1
#define BANANA_MIC_CLOSE     2
#define BANANA_MIC_NAME      3
#define BANANA_MIC_READ_MONO 4
#define BANANA_MIC_LEVEL     5
#define BANANA_CAM_OPEN      0
#define BANANA_CAM_FRAME     1
#define BANANA_CAM_CLOSE     2
#define BANANA_CAM_NAME      3
#define BANANA_CAM_XRGB      1
#define BANANA_CAM_JPEG      2

/* 1 if the running system's table has the call `field` (newer than the app?) */
#define BANANA_HAS(api, field) \
    ((api)->size >= (unsigned long)((const char*)&(api)->field - (const char*)(api)) + sizeof(void*))

/* 64-bit: vm_map hands out addresses from here on (kernel/uvm.h's
 * UVM_BASE); the memory the kernel allocates for an app (malloc, http_get's
 * data...) is below it - the SDK's heap tells the two apart so */
#define BANANA_VM_BASE 0x0000640000000000ull

/* vm_map / vm_protect (the same values as kernel/uvm.h) */
#define BANANA_PROT_NONE  0
#define BANANA_PROT_READ  1
#define BANANA_PROT_WRITE 2
#define BANANA_PROT_EXEC  4
#define BANANA_MAP_FIXED  1

/* fd_dup flags; fd_info's answer */
#define BANANA_DUP_TO      1
#define BANANA_DUP_CLOEXEC 2
#define BANANA_FD_FILE 1                /* type: kernel/kfile.h's KF_* */
#define BANANA_FD_SOCK 2
#define BANANA_FD_PIPE 3                /* a pipe's end, or a socket pair's (is_sock) */
#define BANANA_FD_TERM 4
#define BANANA_FD_PTM  5                /* a pseudo-terminal's master: size its number (pts/N) */
#define BANANA_FD_PTS  6                /* ... its slave */
/* a pty that is one of the consoles (fd_info's size, procinfo's tty):
 * this | 1..6 /dev/tty1..6, | 64 /dev/ttyS0 (Linux's minors) - else the N of /dev/pts/N */
#define BANANA_TTY_CONSOLE 0x10000
#define BANANA_FD_DEV  7                /* /dev/null, zero, full, random: size which (1-4) */
#define BANANA_FD_DIR  8                /* a folder (version 28) */
typedef struct {
    int type, flags;                    /* flags: as F_GETFL */
    int is_sock, cloexec;
    unsigned long long size;            /* a file's */
    unsigned long long id;              /* the description (same id: the same one) */
} banana_fdinfo_t;

/* the app's entry point (the SDK's crt0 provides it) */
typedef int (*banana_entry_t)(const banana_api_t* api, int argc, char** argv);

#endif

/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef GUI_H
#define GUI_H

#include "fs.h"

#include "types.h"

void gui_init(void);
void gui_poll(void);
/* the timer interrupt: moves the mouse pointer while no task draws the desktop */
void gui_cursor_tick(void);

void gui_set_enabled(int enabled);
int  gui_is_enabled(void);
void gui_request_redraw(void);            /* the desktop drawn again soon (any task) */

/* returns 1 if key was consumed by GUI */
int gui_handle_key(char c);

/* pass 'A' (up) or 'B' (down) for ESC [ sequences */
int gui_handle_arrow(char esc_code);

/* Which vt currently owns keyboard focus: the frontmost open GUI terminal
 * window's vt, or 0 for the plain console shell when the GUI is off (or
 * on, but no window is open/focused yet - nothing reads keys then).
 * Each per-window shell task must check this before consuming a
 * keystroke, so typing only ever reaches the window you're looking at. */
int gui_focused_vt(void);

/* Closes the GUI terminal window that owns `vt` (same as clicking its 'x'
 * button). Used by the shell's "exit" builtin. Returns 1 if a window was
 * closed. */
int gui_close_terminal_by_vt(int vt);

/* opens the Files window at `path` (NULL: home); 0 if the desktop is not running */
int gui_open_files(const char* path);
/* ... with the item `select` of it selected */
int gui_open_files_at(const char* dir, const char* select);
/* a file opened as a double click in Files would (its app, Notepad...; a folder: Files there) */
int gui_launch_file(const char* path);
/* a terminal window running `cmd` */
void gui_terminal_run(const char* cmd);
/* opens the Browser window (url NULL: its current page); 0 if the desktop is not running */
int gui_open_browser(const char* url);
/* the same, the classic Banana Browser (the kernel's engine) even where Ladybird runs */
int gui_open_browser_classic(const char* url);
/* opens a shortcut's target (gui/shortcut.h): app:NAME, a web address, a folder, a file; 0 if it cannot */
int gui_open_target(const char* target);
/* puts a shortcut to target on the desktop (name.link in ~/Desktop); 0 = ok */
int gui_desktop_shortcut(const char* name, const char* target);
/* opens Notepad (path NULL: what it has open, or a new text); 0 if the desktop is not running */
int gui_open_notepad(const char* path);
/* 1 while Notepad is the front window (it gets the keyboard) */
/* 1 while an installed app's window is in front (it gets the keyboard) */
int gui_appwin_focused(void);

/* opens Apps / the Task Manager; 0 if the desktop is not running */
int gui_open_apps(void);
int gui_open_taskmgr(const char* what);   /* apps/taskmgr; what: "cpu", "cores", "gpu" or NULL */
int gui_open_devmgr(void);
int gui_open_diskmgr(void);
int gui_open_settings_page(int page);   /* SETTINGS_PAGE_* */
int gui_open_settings(void);   /* the Settings window (0 without the desktop) */
void gui_new_version(int build);                /* a notification that opens Settings > System update */
int gui_open_settings_app(const char* name);   /* Settings > Apps (name selected, or NULL) */
int  gui_open_installer(void);       /* the live CD's installer window; 0 if not here */
/* what the Start menu (apps/startmenu) asks for, through deskctl: done by
 * the desktop's loop. An action: shutdown, restart, lock, switch, quit,
 * sleep, install, or app:NAME (Terminal, Files, ... or an installed app).
 * 0, or -1 (no such thing) */
int  gui_desktop_action(const char* what);
int  gui_show_path(const char* path);          /* a folder in Files; a file: selected in its folder */
int  gui_pin_target(const char* target, int on);   /* app:NAME on / off the taskbar */
int  gui_menu_info(char* out, int cap);        /* installer, sleep, users, pinned lines */
/* a desktop popup's app running as the desktop's user (gui/appwin.h's kind) */
void gui_popup_ensure(int kind, const char* pkg, uint32_t* started, int* warned);
void gui_text_changed(void);
/* drag and drop: Files (and the desktop) hand the desktop what is dragged;
 * it follows the mouse and lands where the button comes up */
#define GUI_DRAG_FILES   1
#define GUI_DRAG_DESKTOP 2
void gui_drag_begin(const char (*paths)[FS_PATH_LEN], int n, int source);
int  gui_drag_has(const char* dir, const char* name);   /* dir/name is being dragged */
/* the taskbar: 0 icons and titles, 1 icons only, 2 titles only */
void gui_set_taskbar_style(int style);
int  gui_taskbar_style(void);
/* the virtual desktops' buttons on the taskbar: shown (1, the default) or not */
void gui_set_taskbar_desks(int on);
int  gui_taskbar_desks(void);         /* the text size / interface font (Settings > Fonts) */
void gui_screen_changed(void);       /* a new resolution (gpu/display.c) */

/* the open windows (taskbar order), for the Task Manager */
typedef struct {
    int  handle;
    char title[48];
    int  minimized;
    int  focused;
} gui_win_info_t;
int  gui_windows(gui_win_info_t* out, int max);
void gui_window_close(int handle);
void gui_window_activate(int handle);   /* restore + bring to front */
int  gui_window_owner(int handle);      /* an app's window: its app id; the desktop's own: -1 */

#endif


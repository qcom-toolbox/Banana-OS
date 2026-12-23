# The window system

On the 64-bit system the desktop is a program, `apps/desktop`, in ring 3,
as the user who is logged in. The 32-bit kernel has no programs of that
kind and keeps the desktop inside; the sources are the same (`gui/`), compiled
for one or the other (`BANANA_DESKTOP` where they differ).

## Who does what

**The kernel** keeps what every program depends on, and what no program of a
user's may decide:

- the apps' windows (`kernel/winsrv.c`): whose each one is, the picture its
  app draws into and the one shown, its size, its title, the events its app
  has not read. The apps' calls (`win_*`) go there, on whatever processor
  core the app runs, without waiting for the desktop;
- the screen: the frame is compared and copied by the kernel
  (`fb_present_damage()`), with the display drivers under it;
- the mouse pointer (`gui/cursor.c`): the timer interrupt moves it, so it
  follows the hand even while the desktop is busy;
- the keyboard and mouse drivers, the raw keys and the mouse a game asked for;
- the login screen, the lock screen (`gui/login.c`) and the administrator's
  question (`gui/eprompt.c`), drawn over the desktop's picture: their keys
  and clicks never reach the desktop's program;
- the notifications and the clipboard's history: texts and lists, posted by
  any program.

**The desktop's program** has the rest: where a window is, what is above
it, its frame, which window gets a key or a click, the taskbar, the icons, the
menus, the shortcuts, dragging files.

## `/dev/screen`

One device, opened by one program at a time: the one in `/apps/desktop`, run
by the user who is logged in. Each request is an `ioctl` with a structure
(`kernel/screendev.h`):

| Request | |
| --- | --- |
| `SD_LOOK` | waits for something new, at most so long: the mouse, the keys typed, a number for each window that changes with it, the size of the screen... |
| `SD_MAP` | the picture, shared memory the program draws into |
| `SD_SHOW` | the picture is finished: to the screen, whole or a part of it |
| `SD_BLIT` | a window's picture into the shared one, copied by the kernel: the program never has the apps' memory |
| `SD_INFO`, `SD_PUSH`, `SD_WIN`, `SD_DROP` | a window's size and title; an event for its app; resize, focus, stop; files let go over it |
| `SD_ORDER` | lock, switch user, shut down... in words |
| `SD_FACTS`, `SD_SETTING`, `SD_CLIP`, `SD_NOTE`, `SD_PKG`... | what it shows and has no other way to know |
| `SD_WINDOWS`, `SD_MENU` | what the system is told: the taskbar's windows (`/proc/sysload`), what the Start menu may offer |
| `SD_MESSAGE`, `SD_ANSWER` | what the system asks of it: open this folder, run this in a terminal (`deskctl`, a program's `open_url`...) |

The apps' API did not change, nor did the apps.

## When it ends

The windows and their pictures are the kernel's: the program is started
again (`kernel/desktop.c`) and finds every window; no app ends with it. The
windows come back where a new one is put, not where they were. If it ends
three times in ten seconds the text console is shown, with a line that says
so; `startx` tries again.

## The sources

| | |
| --- | --- |
| `kernel/desktop.c` | starts and watches the program; `gui.h`'s functions as messages to it |
| `kernel/screendev.c` | `/dev/screen` |
| `kernel/winsrv.c` | the windows |
| `apps/desktop/main.c` | the program's loop, the messages |
| `apps/desktop/shim.c` | what `gui/` called in the kernel, asked through `/dev/screen` |
| `gui/gui.c`, `gui/appwin.c`... | the desktop itself, both systems' |

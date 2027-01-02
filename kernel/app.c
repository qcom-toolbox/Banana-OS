/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "screendev.h"
#include "app.h"
#include "drvhost.h"
static long a_drv_call(int op, long a, long b, long c, long d, long e);
#include "web_worker.h"
#include "i18n.h"
#include "gpu_virgl.h"
#include "gpu_i915.h"
#include "winsrv.h"
#include "audio.h"
#include "audioin.h"
#include "users.h"
#include "../shell/netcmds.h"
#include "passwd.h"
#include "elevate.h"
#include "../usb/uvc.h"
#include "fs.h"
#include "fsdisk.h"
#include "blockdev.h"
#include "disk.h"
#include "kheap.h"
#include "kstring.h"
#include "task.h"
#include "timer.h"
#include "terminal.h"
#include "keyboard.h"
#include "fb.h"
#include "usb.h"
#include "gui.h"
#include "rtc.h"
#include "tz.h"
#include "random.h"
#include "sysinfo.h"
#include "clipboard.h"
#include "serial.h"
#include "font8x8.h"
#include "paging.h"
#include "../net/http.h"
#include "../sdk/include/banana_api.h"
#include "procfs.h"
#include "smp.h"
#include "spinlock.h"
#include "zswap.h"
#include "upage.h"
#include "webview.h"
#include "browser.h"
#include "font.h"
#include "pkg.h"
#include "repo.h"
#include "wallpaper.h"
#include "image.h"
#include "gamepad.h"
#include "umem.h"
#include "uspace.h"
#include "spec.h"
#include "idt.h"
#include "uvm.h"
#include "fpu.h"

#ifdef __x86_64__
/* the SDK's heap tells kernel memory from mapped memory by this address */
_Static_assert(BANANA_VM_BASE == UVM_BASE, "BANANA_VM_BASE (banana_api.h) must be kernel/uvm.h's UVM_BASE");
#endif
#include "meminfo.h"
#include "hostname.h"
#include "volume.h"
#include "hmem.h"
#include "upage.h"
#include "usock.h"
#include "../shell/shell.h"
#include "../usb/adbdev.h"
#include "../net/dhcpdev.h"
#include "repodev.h"
#include "fetchdev.h"
#include "webdev.h"
#include "kfile.h"
#include "ipc.h"
#include "sigq.h"
#include "ubuf.h"
#include "uaccess.h"
#include "filelock.h"
#include "kshm.h"
#include "fshare.h"
#include "kunix.h"
#include "confined.h"
#include "pty.h"
#include "vcons.h"
#include "random.h"
#include "../net/net.h"

/* file descriptors: 0..255 - files, sockets, pipes, the terminal (the SDK's
 * own - eventfd, epoll - come after them, from 256: sdk/lib/ufd.c).
 * Java keeps every jar of its class path open: Minecraft ran out at 64 */
#define APP_FDS     256
#define APP_STACK   (1u << 20)        /* 1 MiB */
#define APP_GUARD   (16u << 10)       /* unmapped pages under it (64-bit): an overflow faults */
/* 64-bit: a program may ask for a bigger main stack, as on Linux with
 * ld -z stack-size=N (its PT_GNU_STACK size), up to this. Only the pages it
 * touches take memory. (Ladybird LibJS compiles a function only with 1 MiB
 * of stack to spare, as an 8 MiB Linux stack allows.) */
#define APP_STACK_MAX (64u << 20)
#define STACK_CANARY 0xB4A4A5C0u      /* at the bottom of the stack: checked on every system call */
#define APP_KEYQ    32
/* the most a program's segments may span: 64-bit, Ladybird's renderer
 * (ladybird-render) is 123 MB */
#if defined(__x86_64__)
#define APP_MAX_IMAGE (256u << 20)
#else
#define APP_MAX_IMAGE (64u << 20)
#endif
#define APP_THREADS 64                /* extra threads per app (api->thread_create): a thread per core on big machines */
/* 64-bit: the kernel stack of each app thread - its system calls run there
 * (the app's own stack is in ring 3's reach), with a guard page under it */
#define APP_KSTACK  (128u << 10)

/* ── per-app state ─────────────────────────────────────────────────── */

/* a thread's signals: blocked and pending ones (bit sig - 1), its sigaltstack */
typedef struct {
    uint64_t  blocked, pending;
    uintptr_t alt_sp;
    uint64_t  alt_size;
    int       alt_flags;
} sigstate_t;

/* a thread an app started: a task of its own running app code on its own stack */
typedef struct {
    int       used;
    int       pid;             /* its task, -1 once it ended */
    int     (*fn)(void*);
    void*     arg;
    uint8_t*  stack;           /* stack_size bytes (the app's memory), APP_GUARD under them */
    size_t    stack_size;
    int       own_stack;       /* the app gave it (thread_start): not freed here */
    int       detached;        /* its record goes as soon as it ends (no thread_join) */
    uint8_t*  kstack;          /* 64-bit: its system calls' stack (kstack_new) */
    uintptr_t saved_sp;        /* app_enter(): where app_leave() returns to */
    int       running;         /* in app code (between app_enter() and its return) */
    volatile int done;
    int       joiner;          /* 1 + the task asleep in thread_join until it is done, or 0 */
    int       ret;
    sigstate_t sig;            /* its mask, signals sent to it, its alternate stack */
} athread_t;

/* doas by a rule for one command (kernel/elevate.h) */
typedef struct { uint32_t uid; char by[USER_NAME_MAX]; elevate_only_t only; } doas_once_t;

typedef struct {
    int       used;
    int       id;              /* slot index: the window owner id */
    int       pid;             /* the task it runs in */
    int       own_task;        /* started with app_spawn() */
    char      name[32];
    uspace_t* us;              /* 64-bit: its page tables (kernel/uspace.c) */
    umem_t*   mem;             /* everything it has: code, stacks, malloc() (kernel/umem.c) */
    uintptr_t base;            /* where the ELF was loaded (crash reports: app+offset) */
    banana_entry_t entry;
    uint8_t*  guard;           /* APP_GUARD bytes, page-aligned */
    uint8_t*  stack;           /* stack_bytes above the guard */
    uint32_t  stack_bytes;     /* APP_STACK, or what its ELF asked for (64-bit) */
    int       guarded;
    uint8_t*  kstack;          /* 64-bit: the main thread's system calls' stack */
    banana_api_t* uapi;        /* 64-bit: the call table in its memory (system call stubs) */
    uintptr_t ret_stub;        /* ... and where its entry (or a thread) returns to */
    char*     clip;            /* clipboard_get()'s copy, in its memory */
    /* its file descriptors: open file descriptions (kernel/kfile.c),
     * shared with the other descriptors dup made for them */
    kfile_t*  fdt[APP_FDS];
    int        locks;            /* it took a fcntl() lock: closing a file drops its own on it (kernel/filelock.h) */
    spinlock_t fd_lock;          /* fdt's entries changing (a call on another core takes a reference under it) */
    uint8_t   cloexec[APP_FDS];
    uintptr_t saved_sp;        /* the kernel stack app_enter() left: exit() returns there */
    int       exit_code;
    uint64_t  cpu_base_us;     /* processor time its task had before it (app_exec: the shell's task) */
    uint64_t  cpu_done_us;     /* ... of its threads that ended; all it had, once it ended (cpu_end) */
    uint64_t  cpu_kids_us;     /* ... of its children that ended and were waited for, with theirs */
    int       cpu_end;
    int       vt;              /* the terminal it was started from */
    int       has_term;
    int       keyq[APP_KEYQ];
    int       kq_head, kq_tail;
    int       esc;             /* ESC [ parsing in getchar() */
    int       handles_int;     /* called interrupted(): Ctrl+C no longer stops it */
    int       interrupted;
    int       daemon;          /* a service (svc.c) or its child: no window, no terminal */
    uint32_t  last_breath;
    int       kill_req;        /* Task Manager: End task */
    int       running;         /* between app_enter() and its return */
    char      crash_msg[192];  /* why it crashed (app_fault), printed by run() */
    char      crash_place[150];     /* where in its memory that was, for the log */
    int       argc;
    char**    argv;
    uintptr_t code_lo, code_hi; /* where its code is: the timer may switch away from there */
    athread_t threads[APP_THREADS];
    int       exit_req;        /* a thread called exit() / crashed: every thread stops */
    int       exit_req_code;
    int       seq;             /* its process id (getpid): counts the apps started since boot */
    /* signals (version 19): what each does, where handlers start, the main
     * thread's mask and alternate stack, signals sent to the app itself */
    sigstate_t msig;
    uint8_t   sig_disp[65];    /* BANANA_SIG_* */
    uint64_t  sig_onstack;     /* bit sig - 1: on the alternate stack */
    uint64_t  sig_told, sig_again;   /* ... the C library said how a call it cuts short goes on; it is made again (SA_RESTART) */
    uint8_t   chld_how;        /* SIGCHLD's: 8 not when a child stops or goes on, 16 a child that ends is not kept */
    uint64_t  sig_pending;     /* sent to the app: the first thread not blocking one takes it */
    uintptr_t sig_entry;       /* the SDK's entry(sig, info, uc) */
    uintptr_t sigret_stub;     /* ... returns there: sigreturn */
    /* Unix processes (version 26): its pid is seq; its parent's (0: started by
     * the system, nobody waits for it), its process group and session. Ended
     * while its parent lives: a zombie - nothing left but its status, until
     * the parent waits for it. */
    int       ppid, pgid, sid;
    int       zombie;
    int       wstatus;         /* as waitpid gives it */
    int       term_sig;        /* the signal that ended it (0: exit) */
    int       waiting;         /* in waitpid: the terminal's keys are not for it */
    doas_once_t* once;         /* doas, a rule for one command: who that becomes once it starts, or NULL */
    void*     fork_frame;      /* a fork's child: the registers it goes on with (sysframe_t) */
    uintptr_t fork_fs;         /* ... and its thread pointer */
    int       exec_next;       /* execve: the new program is ready - run() starts it */
    char      exe[128];        /* the program's file (prof: its symbols) */
    uspace_t* old_us;          /* ... the old one's space and memory, freed then */
    umem_t*   old_mem;
    /* terminals and job control (version 27): its controlling terminal (a
     * pty; NULL: none - or the console it was started on), stopped by
     * SIGSTOP / SIGTSTP / SIGTTIN / SIGTTOU (that signal; 0: running), what
     * its parent's waitpid has yet to hear (WUNTRACED, WCONTINUED) */
    struct pty* ctty;
    int       stopped;
    int       stop_reported;
    int       cont_report;
    /* its timer (version 30: alarm, setitimer, timer_create): signal alarm_sig
     * at timer_ms() alarm_at (0: none), then every alarm_every ms */
    uint32_t  alarm_at, alarm_every;
    int       alarm_sig;
    /* for ps (version 30: proc_list): its command line, when it started */
    char      cmdline[160];
    uintptr_t args_at, env_at;   /* its arguments and environment in its memory, as it got them (/proc/PID/cmdline, environ) */
    uint32_t  args_len, env_len;
    uint32_t  start_ms;
    int       web_restricted;
    int       own_code;                /* its code is a copy of its own, not shared (load_elf_at) */
    int       textrel;                 /* its dynamic linker writes in its code (load_elf_image, elf_protect) */
    int       drv_mod1;        /* a Driver Kit module's host (drivers/drvhost.c): its module + 1 */
    uint32_t  web_deadline, web_cpu_start, web_cpu_limit;
    uint32_t  web_stop_reason, web_stop_cpu;
    uint32_t  web_window, web_window_cpu;
    /* the microphone and the camera (version 34): open for it, its place */
    int       mic_on, cam_on;
    int       cam_w, cam_h;
    uint64_t  mic_cursor;
    /* who it is (version 35): its file rights - the effective user, group
     * and groups (fs/fs.c checks them) - and the real and saved ids */
    fs_cred_t cred;
    uint32_t  ruid, suid, rgid, sgid;
    uint32_t  umask;           /* what its C library leaves out of a new file's permissions; the programs it starts get it too */
    uint64_t  lim[LIM_N][2];   /* its resource limits (setrlimit: now, at most), if lim_set; the programs it starts get them too */
    int       lim_set;         /* (0: the system's - lim_default) */
    uint32_t  cpu_told;        /* (RLIMIT_CPU: the second SIGXCPU was last sent at) */
    int       modern;          /* its start-up said it knows about users (else: /home/banana redirected) */
    int       abi;             /* its ELF note's ABI (docs/ABI.md): 1 calls by number, gets no table; 2 also starts as System V */
    uintptr_t at_phdr;         /* (ABI 2: its program headers where loaded, for the auxiliary vector) */
    uintptr_t interp_entry;    /* (PT_INTERP: where its dynamic linker starts; 0: none) */
    uintptr_t interp_base;     /* (its dynamic linker's load bias: AT_BASE) */
    uint32_t  at_phnum;
    uint32_t  cam_seq;
} app_proc_t;
static void creds_tell(const app_proc_t* p);

/* a resource limit of p as it is now (LIM_NONE: none) - docs/ABI.md */
static uint64_t lim_default(int res, int most) {
    switch (res) {
    case LIM_STACK: return most ? LIM_NONE : APP_STACK;     /* (the main thread's, of the next program) */
    case LIM_CORE: return most ? LIM_NONE : 0;              /* (none is ever written) */
    case LIM_NPROC: return APP_MAX;
    case LIM_NOFILE: return APP_FDS;
    case LIM_NICE: case LIM_RTPRIO: return 0;
    }
    return LIM_NONE;
}
static uint64_t lim_of(const app_proc_t* p, int res) { return p->lim_set ? p->lim[res][0] : lim_default(res, 0); }

/* pending signals change on several cores at once (a stop seen by the
 * child's, the parent taking its own): no update lost */
#ifdef __x86_64__
#define SIG_OR(x, v)  __atomic_or_fetch(&(x), (v), __ATOMIC_SEQ_CST)
#define SIG_AND(x, v) __atomic_and_fetch(&(x), (v), __ATOMIC_SEQ_CST)
#else
#define SIG_OR(x, v)  ((x) |= (v))
#define SIG_AND(x, v) ((x) &= (v))
#endif

static app_proc_t g_procs[APP_MAX];
/* the system call each task is in (its slot + 1; 0: none) - ps's WCHAN */
#ifdef __x86_64__
static uint16_t g_insys[TASK_MAX];
static uintptr_t g_lastip[TASK_MAX];      /* where in user code it last was (ps -o uip) */
#endif

/* argv as one line (ps shows it) */
static void cmdline_set(app_proc_t* p, int argc, char** argv) {
    size_t n = 0;
    for (int i = 0; i < argc && argv && argv[i] && n + 2 < sizeof(p->cmdline); i++) {
        if (i) p->cmdline[n++] = ' ';
        for (const char* c = argv[i]; *c && n + 1 < sizeof(p->cmdline); c++) p->cmdline[n++] = *c;
    }
    p->cmdline[n] = 0;
    p->start_ms = timer_ms();
}
/* the environment a program the system starts gets (execve passes its own):
 * the first three are the logged-in user's (env_for_session) */
static char g_env_home[80] = "HOME=/home/banana", g_env_user[48] = "USER=banana", g_env_logname[48] = "LOGNAME=banana";
static const char* g_default_env[] = {
    g_env_home, g_env_user, g_env_logname, "PATH=/usr/local/bin:/bin:/usr/bin:/apps", "CONFIG_SITE=/apps/libc-dev/config.site",
#ifdef __x86_64__
    "LANG=C.UTF-8", "SHELL=/bin/bash", "TMPDIR=/tmp", "TERM=banana", NULL,     /* (GNU bash: ports/bash) */
#else
    "LANG=C.UTF-8", "SHELL=/bin/sh", "TMPDIR=/tmp", "TERM=banana", NULL,
#endif
};
static int g_seq = 100;                 /* the last pid given (an app slot's seq) */
#ifdef __x86_64__
static void* g_sysframe[TASK_MAX];      /* the registers each task's system call came in with (fork) */
#endif
#ifdef __x86_64__
static uint8_t* stack_map(app_proc_t* p, size_t size, size_t guard);
static void stack_unmap(app_proc_t* p, uint8_t* stack, size_t size, size_t guard);
#endif
/* (terminals and job control: further down) */
struct kfile;
static long pts_read(app_proc_t* p, kfile_t* f, void* buf, unsigned long len);
static long pts_write(app_proc_t* p, kfile_t* f, const void* buf, unsigned long len);
static long ptm_read(app_proc_t* p, kfile_t* f, void* buf, unsigned long len);
static long ptm_write(app_proc_t* p, kfile_t* f, const void* buf, unsigned long len);
static long dev_read(kfile_t* f, void* buf, unsigned long len);
static long dev_write(kfile_t* f, unsigned long len);
static int  dev_open(app_proc_t* p, const char* path, int flags);
#ifdef __x86_64__
static void proc_stop(app_proc_t* p, int sig);
static void stop_wait(app_proc_t* p);
#endif
static void ctty_set(app_proc_t* p, struct pty* t);
static int  pgrp_signal(int pgrp, int sig);
static banana_api_t g_api;
static sigstate_t* sig_state(app_proc_t* p);     /* (the calling thread's signals) */


/* which app - and which of its threads - each task runs (by pid): every
 * system call asks (cur), on any core, so it is a lookup, not a search */
static int16_t g_pid_app[TASK_MAX];     /* app id + 1; 0: none */
static int8_t  g_pid_thr[TASK_MAX];     /* thread index + 1; 0: the app's main thread */

static void pid_set(int pid, int app, int thr) {
    if (pid < 0 || pid >= TASK_MAX) return;
    g_pid_thr[pid] = (int8_t)(thr + 1);
    g_pid_app[pid] = (int16_t)(app + 1);
}

static void pid_clear(int pid, int app) {
    if (pid < 0 || pid >= TASK_MAX || g_pid_app[pid] != app + 1) return;
    g_pid_app[pid] = 0;
    g_pid_thr[pid] = 0;
}

static volatile uint8_t g_claim[APP_MAX];     /* (prepare, below) */
static int claim_slot(void);

static app_proc_t* cur(void) {
    int pid = task_current_pid();
    if (pid < 0 || pid >= TASK_MAX || !g_pid_app[pid]) return NULL;
    app_proc_t* p = &g_procs[g_pid_app[pid] - 1];
    return p->used ? p : NULL;
}

/* the calling thread of app p, NULL for its main thread */
static athread_t* cur_thread(app_proc_t* p) {
    int pid = task_current_pid();
    if (!p || pid < 0 || pid >= TASK_MAX || !g_pid_thr[pid] || g_pid_app[pid] != p->id + 1) return NULL;
    athread_t* t = &p->threads[g_pid_thr[pid] - 1];
    return t->used && t->pid == pid ? t : NULL;
}

/* ends the calling app right away (exit(), Ctrl+C, closed twice) */
int  app_enter(int (*fn)(void*), void* arg, void* stack_top, uintptr_t* saved_sp);
void app_leave(uintptr_t saved_sp, int code) __attribute__((noreturn));
static void held_drop(void);           /* (the descriptions the calling task holds: kfile references) */

static void __attribute__((noreturn)) leave(app_proc_t* p, int code) {
    athread_t* t = cur_thread(p);
    if (t) {
        /* exit(), Ctrl+C, End task or a crash in a thread: the whole app
         * ends - its main thread and the other threads notice exit_req */
        if (!p->exit_req) { p->exit_req = 1; p->exit_req_code = code; }
        t->running = 0;
        held_drop(); app_leave(t->saved_sp, code);
    }
    p->exit_code = code;
    p->running = 0;
    held_drop(); app_leave(p->saved_sp, code);
}

/* a thread's return value (thread_join), or the end of the whole app */
static void __attribute__((noreturn)) leave_thread(app_proc_t* p, athread_t* t, int ret) {
    (void)p;
    t->running = 0;
    held_drop(); app_leave(t->saved_sp, ret);
}

static void key_push(app_proc_t* p, int c) {
    int next = (p->kq_head + 1) % APP_KEYQ;
    if (next == p->kq_tail) return;
    p->keyq[p->kq_head] = c;
    p->kq_head = next;
}

static int key_pop(app_proc_t* p) {
    if (p->kq_head == p->kq_tail) return 0;
    int c = p->keyq[p->kq_tail];
    p->kq_tail = (p->kq_tail + 1) % APP_KEYQ;
    return c;
}

static int focused(app_proc_t* p) {
    return p->has_term && gui_focused_vt() == p->vt;
}

/* Called from the API calls an app makes: lets the rest of the system
 * run now and then (tasks are cooperative), paints the terminal, and
 * notices Ctrl+C and windows closed for good. */
static void breathe(app_proc_t* p, int force) {
    if (!p) return;
    uint32_t now = timer_ms();
    if (p->exit_req) leave(p, p->exit_req_code);
    /* the 32-bit kernel has no guard pages: a smashed canary stops the app */
#ifndef __x86_64__
    if (!cur_thread(p) && *(volatile uint32_t*)p->stack != STACK_CANARY) {
        ksnprintf(p->crash_msg, sizeof(p->crash_msg), "%s: stack overflow - it used more than %u KiB of stack "
                  "(big local arrays? malloc them)", p->name, APP_STACK >> 10);
        p->term_sig = 11;
        *(volatile uint32_t*)p->stack = STACK_CANARY;
        leave(p, 139);
    }
#endif
    if (!force && now - p->last_breath < 20) return;
    p->last_breath = now;
    if (appwin_kill_requested(p->id) || p->kill_req) { p->term_sig = 9; leave(p, 137); }
    if (focused(p) && !p->waiting) {                /* (a shell waiting for its child: the keys are the child's) */
        char c = keyboard_try_getchar();
        if (c == 3) {
            p->interrupted = 1;
#ifdef __x86_64__
            /* a SIGINT handler (or SIG_IGN) takes Ctrl+C instead */
            if (p->sig_disp[2] == BANANA_SIG_CATCH) SIG_OR(p->sig_pending, 1ull << 1);
            else if (p->sig_disp[2] == BANANA_SIG_IGNORE) {}
            else
#endif
            if (!p->handles_int) { terminal_writeln("^C"); p->term_sig = 2; leave(p, 130); }
        } else if (c) {
            key_push(p, (unsigned char)c);
        }
    }
    /* (a service has nothing on the screen: it only lets the others in) */
    if (p->daemon) task_yield();
    else gui_poll();                    /* paints, and yields to the other tasks */
    terminal_vt_set_active(p->vt);
}

void app_breathe(void) { breathe(cur(), 0); }
int app_cur_terminal(void) { app_proc_t* p = cur(); return p && (p->has_term || p->ctty); }

/* the calling task is a service's (gui_poll: nothing to do for it) */
int app_cur_daemon(void) { app_proc_t* p = cur(); return p && p->daemon; }
int app_cur_exe(char* out, int cap) {
    app_proc_t* p = cur();
    kstrlcpy(out, p ? p->exe : "", (size_t)cap);
    return p != NULL;
}

/* ── memory ────────────────────────────────────────────────────────── */

static void* a_malloc(unsigned long size) {
    app_proc_t* p = cur();
    if (!p || size > (256ul << 20)) return NULL;
    return umem_alloc(p->mem, size);
}

static void a_free(void* ptr) {
    app_proc_t* p = cur();
    if (p && ptr) umem_free(p->mem, ptr);
}

static void* a_realloc(void* ptr, unsigned long size) {
    app_proc_t* p = cur();
    if (!p || size > (256ul << 20)) return NULL;
    return umem_realloc(p->mem, ptr, size);
}

/* memory of app `owner` (its window pictures: kernel/winsrv.c) */
void* app_mem_alloc(int owner, size_t size) {
    if (owner < 0 || owner >= APP_MAX || !g_procs[owner].used || g_procs[owner].zombie) return NULL;
    return umem_alloc(g_procs[owner].mem, size);
}

void app_mem_free(int owner, void* ptr) {
    if (owner < 0 || owner >= APP_MAX || !g_procs[owner].used || g_procs[owner].zombie) return;
    umem_free(g_procs[owner].mem, ptr);
}

/* 1 if [ptr, ptr + n) is p's: its blocks, or what it mapped (kernel/uvm.h) */
static int own(app_proc_t* p, const void* ptr, size_t n) {
    return umem_owns(p->mem, ptr, n) || uvm_owns(p->us, ptr, n);
}

static int own_str(app_proc_t* p, const char* s) {
    uintptr_t w = user_open();
    int ok = umem_owns_str(p->mem, s) || uvm_owns_str(p->us, s);
    user_close(w);
    return ok;
}

/* ── mmap (version 16) ─────────────────────────────────────────────────
 * 64-bit: reserved addresses, pages on first touch, protection (uvm.h).
 * 32-bit: no region of its own - zeroed app memory, protection ignored. */

#ifdef __x86_64__
static int in_uvm(uint64_t v) { return v >= UVM_BASE && v - UVM_BASE < UVM_SIZE; }
#endif
static void* a_vm_map(void* addr, unsigned long len, int prot, int flags) {
    app_proc_t* p = cur();
    if (!p || !len) return NULL;
#ifdef __x86_64__
    /* (over a file or shared memory mapped there: that mapping ends) */
    int shm = flags & UVM_FIXED ? kshm_unmap(p->us, (uintptr_t)addr, len) : 0;
    if (shm > 0 && cpu_id() == 0) fshare_idle();
    if (shm < 0) return NULL;
    return (void*)uvm_map(p->us, p->mem, (uintptr_t)addr, len, prot, flags);
#else
    (void)prot;
    if ((flags & UVM_FIXED) && addr) {                  /* only over memory it has: cleared */
        if (!umem_owns(p->mem, addr, len)) return NULL;
        memset(addr, 0, len);
        return addr;
    }
    if (len > (256ul << 20)) return NULL;
    void* m = umem_alloc_pages(p->mem, (len + 4095) & ~4095ul, 0);
    if (m) memset(m, 0, (len + 4095) & ~4095ul);
    return m;
#endif
}

static int a_vm_unmap(void* addr, unsigned long len) {
    app_proc_t* p = cur();
    if (!p || !addr) return -1;
#ifdef __x86_64__
    int shm = kshm_unmap(p->us, (uintptr_t)addr, len);     /* (memory files' pages: theirs, let go) */
    if (shm < 0) return -1;
    int r = uvm_unmap(p->us, p->mem, (uintptr_t)addr, len);
    if (shm && cpu_id() == 0) fshare_idle();               /* (a file's: here, syscall_here sends it home) */
    return shm ? 0 : r;
#else
    if (!umem_owns(p->mem, addr, len)) return -1;
    size_t whole = umem_pages_size(p->mem, addr);
    if (whole && len >= whole) umem_free_pages(p->mem, addr, 0);   /* a whole mapping goes */
    else memset(addr, 0, len);                          /* (part of one: it stays, cleared) */
    return 0;
#endif
}

static int a_vm_protect(void* addr, unsigned long len, int prot) {
    app_proc_t* p = cur();
    if (!p || !addr) return -1;
#ifdef __x86_64__
    /* its ordinary memory (the system's malloc) is always readable and
     * writable; with no-execute it runs only once made so (PROT_EXEC: a JIT) */
    if (umem_owns(p->mem, addr, len ? len : 1))
        return uspace_exec(p->us, (uintptr_t)addr, len ? len : 1, (prot & UVM_EXEC) != 0) == 0 ? 0 : -1;
    int shm = kshm_protect(p->us, (uintptr_t)addr, len, prot);
    if (shm) return shm > 0 ? 0 : shm;
    return uvm_protect(p->us, (uintptr_t)addr, len, prot);
#else
    (void)prot;
    return umem_owns(p->mem, addr, len) ? 0 : -1;
#endif
}

/* kernel/idt.c, every page fault (any core, either mode): a page of the
 * running app's mmap region touched for the first time gets its memory */
int app_vm_fault(uintptr_t addr, uint32_t err, int from_user, int ints_on) {
    app_proc_t* p = cur();
    if (!p || !p->us) return 0;
#ifdef __x86_64__
    {   /* the kernel's tables loaded (not the app's): a page put in its tables
         * would not help - the access would fault again, forever */
        uintptr_t cr3;
        __asm__ volatile("mov %%cr3, %0" : "=r"(cr3));
        if ((cr3 & ~(uintptr_t)0xFFF & 0x000FFFFFFFFFF000ull) != uspace_cr3(p->us)) return 0;
    }
#endif
    /* (it gives up - out of memory - only once 400 rounds in a row freed nothing) */
    for (int idle = 0; idle < 400; ) {
        uint32_t idx = 0;
        int r = uvm_fault(p->us, p->mem, addr, err | (from_user || ints_on ? 0 : UVM_NOWAIT), &idx);
        if(r==4 && p->web_restricted){
            if(cpu_id()!=0){
                if(!from_user)return 0;
                task_ap_go_home();
            }
            p->term_sig=9;__asm__ volatile("sti");leave(p,137);
        }
        if (r != 2 && r != 3) return r == 1;
#ifdef __x86_64__
        /* the page is in the swap area on the disk (kernel/zswap.c): read in -
         * where the fault may wait (app code, or the kernel with interrupts
         * on), on the boot core, which drives the disks */
        if (!from_user && !ints_on) return 0;
        if (cpu_id() != 0) {
            if (!from_user) return 0;
            task_ap_go_home();
        }
        __asm__ volatile("sti");
        /* 2: the page is on the disk; 3: no memory for it - some is made (compressed,
         * written out) or, if none can be yet, a moment waited */
        int rc = r == 2 ? zswap_disk_in(idx) : (int)zswap_reclaim();
        if (r == 2 && rc == -2) rc = (int)zswap_reclaim() ? 0 : -2;   /* (no memory to read it into) */
        idle = (r == 2 ? rc == 0 : rc > 0) ? 0 : idle + 1;
        __asm__ volatile("cli");
        if (r == 2 && rc == -1) { klog("vm fault: disk read of %u failed\n", idx); return 0; }
#else
        (void)from_user; (void)ints_on;
        return 0;
#endif
    }
#ifdef __x86_64__
    {
        zswap_stats_t z;
        zswap_stats(&z);
        klog("app: out of memory - no page for %p (heap %u KiB free, high %llu KiB free, pool %llu/%llu KiB, "
             "%u compressed in %llu KiB, %u on the disk in %llu KiB, %u entries)\n", (void*)addr,
             (uint32_t)((kheap_total_bytes() - kheap_used_bytes()) >> 10),
             (unsigned long long)((hmem_total_bytes() - hmem_used_bytes()) >> 10),
             (unsigned long long)(upage_used_bytes() >> 10), (unsigned long long)(upage_held_bytes() >> 10),
             (uint32_t)z.pages, (unsigned long long)(z.bytes >> 10), z.disk_pages,
             (unsigned long long)(z.disk_used >> 10), z.entries);
    }
#endif
    return 0;
}

#ifdef __x86_64__
/* The program's pages at [a, a + n) can be written to: 1, each brought in if
 * it was not there - from the disk too, which waits. back: on the way back
 * to its code (on another core it goes to the boot core to wait); else in a
 * system call: one made on another core, with interrupts off, cannot wait. */
static int user_pages(app_proc_t* p, uintptr_t a, uint64_t n, int back) {
    uintptr_t fl;
    __asm__ volatile("pushf; pop %0" : "=r"(fl));
    int ints = (fl & 0x200) != 0, ok = 1;
    if (!back && (!ints || cpu_id() != 0)) return uvm_user_writable(p->us, p->mem, a, n);
    for (uint64_t pg = a & ~4095ull; ok && pg < (uint64_t)a + n; pg += 4096) {
        if (uvm_user_writable(p->us, p->mem, (uintptr_t)pg, 1)) continue;
        ok = in_uvm(pg) && app_vm_fault((uintptr_t)pg, 2, back, ints);
        if (ints) __asm__ volatile("sti" ::: "memory");
    }
    return ok;
}
static int user_writable(app_proc_t* p, uintptr_t a, uint64_t n) { return n && user_pages(p, a, n, 0); }

/* n bytes put in the program's memory on the way back to its code: 1, or 0
 * (not its own, or not to be written) */
static int user_put(app_proc_t* p, uintptr_t to, const void* from, uint32_t n) {
    if (!in_uvm(to)) {                                     /* (its older heap: always there) */
        if (!uvm_user_writable(p->us, p->mem, to, n)) return 0;
        user_copy((void*)to, from, n);
        return 1;
    }
    for (int i = 0; i < 1000; i++) {
        if (uvm_copy_out_now(p->us, to, from, n) == 0) return 1;
        if (!user_pages(p, to, n, 1)) return 0;
        if (i < 8) continue;
        if (cpu_id() != 0) task_ap_go_home();              /* (who has the page may wait for this core) */
        uintptr_t fl;                                      /* (another thread forks: its pages are shared meanwhile) */
        __asm__ volatile("pushf; pop %0; sti" : "=r"(fl) :: "memory");
        task_sleep_ms(1);
        if (!(fl & 0x200)) __asm__ volatile("cli" ::: "memory");
    }
    return 0;
}
/* ... and from it: n bytes a program has at `from`, 0 if it has none there */
static int user_get(app_proc_t* p, void* to, uintptr_t from, uint32_t n) {
    if (!in_uvm(from)) { user_copy(to, (const void*)from, n); return 1; }
    for (int i = 0; i < 1000; i++) {
        if (uvm_copy_in_now(p->us, from, to, n, 0) == 0) return 1;
        for (uint64_t pg = from & ~4095ull; pg < (uint64_t)from + n; pg += 4096) {
            if (uvm_copy_in_now(p->us, (uintptr_t)pg, NULL, 1, 0) == 0) continue;
            int ok = in_uvm(pg) && app_vm_fault((uintptr_t)pg, 0, 1, 1);
            __asm__ volatile("sti" ::: "memory");
            if (!ok) return 0;
        }
        if (i >= 8) task_sleep_ms(1);                      /* (taken again each time: others need memory too) */
    }
    return 0;
}
#endif

#ifdef __x86_64__
/* ── the pointers of a call ────────────────────────────────────────────
 * A system call does not work in the program's memory: what its arguments
 * point at is copied into the kernel's before the call (call_in, by the
 * letters of g_spec), the call gets the copy, and what it changed there is
 * put back after it (call_out). So nothing another thread of the program
 * writes meanwhile can change what was checked, a page that is gone is an
 * error (EFAULT) instead of a fault in the middle of something, and with
 * SMAP (kernel/uaccess.h) the call has no way to the program's memory at
 * all. A pointer the letters do not know of - in a structure, or of a size
 * only the call knows - is copied by the call itself: call_copy, call_str.
 *
 * Not copied: what may be big (read, write, send, recv, a picture to draw
 * in). Those calls copy it themselves, a piece at a time or straight to
 * where it goes, with the window open for the copy only (user_copy). And
 * the few of g_open have it open from their beginning to their end. */
#define CALL_MEM  9216                  /* its copies, on the kernel stack (a path's buffer fits, twice); the rest: the heap */
#define CALL_PTRS 24
typedef struct {
    int n;
    uint32_t used;
    struct { uintptr_t va; uint8_t* k; uint32_t len; uint8_t back, heap; } c[CALL_PTRS];
    uint8_t mem[CALL_MEM] __attribute__((aligned(16)));
} callmem_t;
static callmem_t* g_callmem[TASK_MAX];

static callmem_t* callmem(void) {
    int pid = task_current_pid();
    return pid >= 0 && pid < TASK_MAX ? g_callmem[pid] : NULL;
}
/* the call is over, or its thread is (leave): its copies go */
static void callmem_drop(void) {
    callmem_t* cm = callmem();
    if (!cm) return;
    g_callmem[task_current_pid()] = NULL;
    for (int i = 0; i < cm->n; i++) if (cm->c[i].heap) kfree(cm->c[i].k);
}
/* block k of the heap's: freed with the call. 0: no place in its list (freed now) */
static int callmem_keep(callmem_t* cm, void* k) {
    if (cm->n == CALL_PTRS) { kfree(k); return 0; }
    cm->c[cm->n].va = 0; cm->c[cm->n].k = (uint8_t*)k; cm->c[cm->n].len = 0;
    cm->c[cm->n].back = 0; cm->c[cm->n++].heap = 1;
    return 1;
}

/* a copy of the n bytes at ptr for the rest of the call - back: put back
 * after it where it changed; NULL: not the program's memory (or no memory
 * for it) */
static void* copy_for_call(const void* ptr, size_t n, int back) {
    app_proc_t* p = cur();
    callmem_t* cm = callmem();
    if (!p || !cm || !ptr || !n || n > (64u << 20) || cm->n == CALL_PTRS) return NULL;
    /* (back: twice - as the call gets it, and as it was) */
    uint32_t one = ((uint32_t)n + 15u) & ~15u, both = back ? 2 * one : one;
    int heap = both > CALL_MEM - cm->used;
    uint8_t* k = heap ? (uint8_t*)kmalloc(both) : cm->mem + cm->used;
    if (!k) return NULL;
    /* (there now, by its own tables: its own - else whose it is is looked up) */
    if ((!in_uvm((uintptr_t)ptr) || uvm_copy_in_now(p->us, (uintptr_t)ptr, k, (uint32_t)n, 0) != 0) &&
        (!own(p, ptr, n) || !user_get(p, k, (uintptr_t)ptr, (uint32_t)n))) { if (heap) kfree(k); return NULL; }
    if (back) copy_few(k + one, k, n);
    if (!heap) cm->used += both;
    cm->c[cm->n].va = (uintptr_t)ptr; cm->c[cm->n].k = k; cm->c[cm->n].len = (uint32_t)n;
    cm->c[cm->n].back = (uint8_t)back; cm->c[cm->n++].heap = (uint8_t)heap;
    return k;
}
static void* call_copy(const void* ptr, size_t n) { return copy_for_call(ptr, n, 1); }

/* the length of the text at s, n if it does not end in there */
static uint32_t text_len(const char* s, uint32_t n) {
    uint32_t i = 0;
    while (i < n && s[i]) i++;
    return i;
}

/* ... of the string at s (not put back) */
static char* call_str(const char* s) {
    app_proc_t* p = cur();
    callmem_t* cm = callmem();
    if (!p || !cm || !s || cm->n == CALL_PTRS) return NULL;
    char* d = (char*)cm->mem + cm->used, *heap = NULL;
    uint32_t cap = CALL_MEM - cm->used, got = 0, step = 128;      /* (most are short) */
    for (;;) {
        while (got < cap) {                             /* (up to the end of a page: the next may not be there) */
            uintptr_t at = (uintptr_t)s + got;
            uint32_t n = 4096u - (uint32_t)(at & 4095u);
            if (n > cap - got) n = cap - got;
            if (n > step) n = step;
            step = 4096;
            if ((!in_uvm(at) || uvm_copy_in_now(p->us, at, d + got, n, 0) != 0) &&
                (!own(p, (const void*)at, n) || !user_get(p, d + got, at, n))) { kfree(heap); return NULL; }
            uint32_t len = text_len(d + got, n);
            got += len;
            if (len == n) continue;
            cm->c[cm->n].va = 0; cm->c[cm->n].k = (uint8_t*)d; cm->c[cm->n].len = got + 1;
            cm->c[cm->n].back = 0; cm->c[cm->n++].heap = heap != NULL;
            if (!heap) cm->used += (got + 16u) & ~15u;
            return d;
        }
        cap = cap < 4096u ? 8192u : cap * 2;
        char* nb = cap > (64u << 20) ? NULL : (char*)kmalloc(cap);
        if (!nb) { kfree(heap); return NULL; }
        memcpy(nb, d, got);
        kfree(heap);
        d = heap = nb;
    }
}

/* 1 if what the copy k was made of may be written: for a call that must
 * know before it does anything (call_out says so after it) */
static int call_writable(const void* k) {
    app_proc_t* p = cur();
    const callmem_t* cm = callmem();
    for (int i = 0; p && cm && i < cm->n; i++)
        if (cm->c[i].k == (const uint8_t*)k) return cm->c[i].back && user_writable(p, cm->c[i].va, cm->c[i].len);
    return 0;
}

/* what the call changed in its copies, put in the program's memory; 0: it
 * has none there any more, or may not write it */
static int call_out(app_proc_t* p, callmem_t* cm) {
    int ok = 1;
    for (int i = 0; i < cm->n; i++) {
        if (!cm->c[i].back) continue;
        const uint8_t* k = cm->c[i].k, *was = k + ((cm->c[i].len + 15u) & ~15u);
        uint32_t len = cm->c[i].len;
        for (uint32_t at = 0; at < len; ) {
            if (!((at | (uintptr_t)k) & 7) && len - at >= 8 && *(const uint64_t*)(k + at) == *(const uint64_t*)(was + at)) { at += 8; continue; }
            if (k[at] == was[at]) { at++; continue; }
            uint32_t end = at + 1;                      /* (one piece, up to 16 bytes that are as they were) */
            for (uint32_t j = end; j < len && j < end + 16; j++) if (k[j] != was[j]) end = j + 1;
            ok &= user_put(p, cm->c[i].va + at, k + at, end - at);
            at = end;
        }
    }
    return ok;
}
#else
#define call_copy(ptr, n) ((void*)(ptr))
#define copy_for_call(ptr, n, back) ((void*)(ptr))
#define call_str(s) ((char*)(s))
#endif

/* 1 if [ptr, ptr + n) is the calling app's memory, or a copy of it its call
 * was given (64-bit: what a system call may touch on its behalf; the 32-bit
 * kernel does not check) */
static int uok(const void* ptr, size_t n) {
#ifdef __x86_64__
    app_proc_t* p = cur();
    const callmem_t* cm = callmem();
    for (int i = 0; cm && i < cm->n; i++)
        if ((const uint8_t*)ptr >= cm->c[i].k && (const uint8_t*)ptr < cm->c[i].k + cm->c[i].len)
            return n <= cm->c[i].len - (size_t)((const uint8_t*)ptr - cm->c[i].k);
    return p && own(p, ptr, n);
#else
    (void)ptr; (void)n;
    return 1;
#endif
}

/* n bytes put at `to`, an address a program gave: 1, 0 if that is not its
 * memory (or not to be written) */
static int give(void* to, const void* k, size_t n) {
#ifdef __x86_64__
    app_proc_t* p = cur();
    return p && own(p, to, n) && user_put(p, (uintptr_t)to, k, (uint32_t)n);
#else
    memcpy(to, k, n);
    return 1;
#endif
}

/* ── console ───────────────────────────────────────────────────────── */

static long fd_write(app_proc_t* p, int fd, const void* buf, unsigned long len);
static void proc_signal(app_proc_t* t, int sig);
static int  proc_send(app_proc_t* t, int thread, const sigq_info_t* i);
static app_proc_t* proc_by_pid(int pid);
#define SIG_QUIET(sig) ((sig) == 17 || (sig) == 18 || (sig) == 23 || (sig) == 28)     /* CHLD CONT URG WINCH: nothing, by default */

/* writing to the terminal (a KF_CONS descriptor) */
static long cons_write(app_proc_t* p, const void* buf, unsigned long len) {
    const char* s = (const char*)buf;
    char chunk[257];
    unsigned long i = 0;
    while (i < len) {
        int n = 0;
        uintptr_t w = user_open();
        while (i < len && n < 256) {
            char c = s[i++];
            if (c) chunk[n++] = c;
        }
        user_close(w);
        chunk[n] = 0;
        terminal_write(chunk);
    }
    breathe(p, 0);
    return (long)len;
}

static long a_write(int fd, const void* buf, unsigned long len) {
    app_proc_t* p = cur();
    if (!p) return -1;
    return fd_write(p, fd, buf, len);
}

/* the next key for the app (ESC sequences become BANANA_KEY_*), 0 if none */
static int next_key(app_proc_t* p) {
    for (;;) {
        if (focused(p)) {                       /* F-keys and media keys: events of their own */
            int f = KEYF_CODE(keyboard_take_fkey());
            if (f >= KEYF_F1 && f < KEYF_F1 + 12) return BANANA_KEY_F1 + (f - KEYF_F1);
            if (f == KEYF_PLAY) return BANANA_KEY_PLAY;
            if (f == KEYF_STOP) return BANANA_KEY_STOP;
            if (f == KEYF_NEXT) return BANANA_KEY_NEXT;
            if (f == KEYF_PREV) return BANANA_KEY_PREV;
        }
        int c = key_pop(p);
        if (!c && focused(p)) c = (unsigned char)keyboard_try_getchar();
        if (!c) return 0;
        if (c == 3) {
            p->interrupted = 1;
            if (!p->handles_int) { terminal_writeln("^C"); leave(p, 130); }
            return 3;
        }
        if (p->esc == 0 && c == 27) {
            /* an arrow key sends ESC [ X right away; a lone ESC is ESC */
            uint32_t t0 = timer_ms();
            int c2 = 0;
            while (!c2 && timer_ms() - t0 < 30) { c2 = key_pop(p); if (!c2) c2 = (unsigned char)keyboard_try_getchar(); }
            if (c2 != '[') { if (c2) key_push(p, c2); return 27; }
            int c3 = 0;
            t0 = timer_ms();
            while (!c3 && timer_ms() - t0 < 30) { c3 = key_pop(p); if (!c3) c3 = (unsigned char)keyboard_try_getchar(); }
            switch (c3) {
            case 'A': return BANANA_KEY_UP;
            case 'B': return BANANA_KEY_DOWN;
            case 'C': return BANANA_KEY_RIGHT;
            case 'D': return BANANA_KEY_LEFT;
            case 'H': return BANANA_KEY_HOME;
            case 'F': return BANANA_KEY_END;
            case 'P': return BANANA_KEY_DELETE;
            case 'I': return BANANA_KEY_PGUP;
            case 'G': return BANANA_KEY_PGDN;
            case '5': keyboard_try_getchar(); return BANANA_KEY_PGUP;
            case '6': keyboard_try_getchar(); return BANANA_KEY_PGDN;
            case '3': keyboard_try_getchar(); return BANANA_KEY_DELETE;
            default: continue;
            }
        }
        return c;
    }
}

static int a_getchar(void) {
    app_proc_t* p = cur();
    if (!p || !p->has_term) return -1;
    for (;;) {
        int c = next_key(p);
        if (c) return c;
        breathe(p, 1);
        if (appwin_kill_requested(p->id)) leave(p, 137);
        task_sleep_ms(10);
        terminal_vt_set_active(p->vt);
    }
}

static int a_trygetchar(void) {
    app_proc_t* p = cur();
    if (!p || !p->has_term) return 0;
    breathe(p, 0);
    return next_key(p);
}

static int a_readline(char* buf, int max) {
    app_proc_t* p = cur();
    if (!p || max <= 0) return -1;
    int n = 0;
    buf[0] = 0;
    for (;;) {
        int c = a_getchar();
        if (c < 0) return -1;
        if (c == '\n' || c == '\r') { terminal_putchar('\n'); break; }
        if (c == '\b' || c == 127) {
            if (n > 0) { n--; terminal_cursor_left(); terminal_putchar(' '); terminal_cursor_left(); }
            continue;
        }
        if (c < 32 || c > 126) continue;
        if (n < max - 1) { buf[n++] = (char)c; terminal_putchar((char)c); }
    }
    buf[n] = 0;
    return n;
}

static void a_set_color(int fg, int bg) { terminal_setcolor((uint8_t)(fg & 15), (uint8_t)(bg & 15)); }
static void a_clear(void) { terminal_clear(); }
static void a_term_size(int* c, int* r) {
    if (c) *c = (int)terminal_get_width();
    if (r) *r = (int)terminal_get_height();
}
static void a_set_cursor(int r, int c) {
    if (r < 0) r = 0;
    if (c < 0) c = 0;
    terminal_set_cursor((size_t)r, (size_t)c);
}

static int a_interrupted(void) {
    app_proc_t* p = cur();
    if (!p) return 0;
    p->handles_int = 1;
    breathe(p, 0);
    int r = p->interrupted;
    p->interrupted = 0;
    return r;
}

/* ── files ─────────────────────────────────────────────────────────── */

/* the description behind descriptor fd, with a reference the caller lets
 * go (kfile_put), NULL if none (a file deleted meanwhile: none). The
 * reference is taken under fd_lock: a close by another thread on another
 * core (pipe_here, call_here) frees the description as soon as the table
 * lets go of it - one read from the table without the lock and then
 * referenced was a description already freed, its memory someone else's
 * (issue 54: poll() spun for ever, interrupts off, on a "pipe lock" that
 * was a freed pipe's bytes). */
static kfile_t* fd_ref(app_proc_t* p, int fd) {
    if (!p || fd < 0 || fd >= APP_FDS) return NULL;
    fd = (int)spec_index((uint32_t)fd, APP_FDS);
    uintptr_t fl = spin_lock_irq(&p->fd_lock);
    kfile_t* f = kfile_ref(p->fdt[fd]);
    spin_unlock_irq(&p->fd_lock, fl);
    if (f && f->type == KF_FILE) {
        fs_file_t* ff = fs_file_info(f->fidx);
        if (!ff || !ff->used) { kfile_put(f); return NULL; }
    }
    return f;
}

/* its type (KF_*), -1 if none: under fd_lock, nothing kept */
static int fd_type(app_proc_t* p, int fd) {
    if (!p || fd < 0 || fd >= APP_FDS) return -1;
    fd = (int)spec_index((uint32_t)fd, APP_FDS);
    uintptr_t fl = spin_lock_irq(&p->fd_lock);
    int t = p->fdt[fd] ? (int)p->fdt[fd]->type : -1;
    spin_unlock_irq(&p->fd_lock, fl);
    return t;
}


/* A system call working on a descriptor holds a reference to its
 * description while it runs (HOLD), so a close / dup2 by another thread
 * meanwhile cannot free it under it. If the call never returns - the app
 * stopped, or crashed in it - held_drop lets go of what it held. */
#define HELD_MAX 4
static kfile_t* g_held[TASK_MAX][HELD_MAX];
static uint8_t  g_nheld[TASK_MAX];

/* f, a reference the caller has: let go by held_drop from here on */
static kfile_t* held(kfile_t* f) {
    int pid = task_current_pid();
    if (f && pid >= 0 && pid < TASK_MAX && g_nheld[pid] < HELD_MAX) g_held[pid][g_nheld[pid]++] = f;
    return f;
}
static kfile_t* hold(int fd) { return held(fd_ref(cur(), fd)); }

static void unhold(kfile_t** pf) {
    kfile_t* f = *pf;
    if (!f) return;
    int pid = task_current_pid();
    if (pid >= 0 && pid < TASK_MAX)
        for (int i = g_nheld[pid] - 1; i >= 0; i--)
            if (g_held[pid][i] == f) {
                g_held[pid][i] = g_held[pid][--g_nheld[pid]];
                break;
            }
    kfile_put(f);
}

static void held_drop(void) {
#ifdef __x86_64__
    callmem_drop();
    ipc_wait_over(task_current_pid());
#endif
    int pid = task_current_pid();
    if (pid < 0 || pid >= TASK_MAX) return;
    while (g_nheld[pid]) kfile_put(g_held[pid][--g_nheld[pid]]);
}

#define HOLD(var, fd) __attribute__((cleanup(unhold))) kfile_t* var = hold(fd)
/* f (a reference the caller gives) at the lowest free descriptor >= min:
 * its number, or -24 (EMFILE: f let go) */
static int fd_install(app_proc_t* p, kfile_t* f, int min, int cloexec) {
    int most = p->lim_set && p->lim[LIM_NOFILE][0] < APP_FDS ? (int)p->lim[LIM_NOFILE][0] : APP_FDS;
    uintptr_t fl = spin_lock_irq(&p->fd_lock);
    for (int i = min < 0 ? 0 : min; i < most; i++) {
        if (p->fdt[i]) continue;
        p->fdt[i] = f;
        p->cloexec[i] = (uint8_t)(cloexec != 0);
        spin_unlock_irq(&p->fd_lock, fl);
        return i;
    }
    spin_unlock_irq(&p->fd_lock, fl);
    kfile_put(f);
    return -24;
}

/* descriptor fd goes (its description when it was the last one): 0, -9 */
/* the file a lock is on: fs/fs.c's index, a folder's, a memory file; -2: a
 * thing nobody locks here (a pipe, a terminal, /proc) */
static int64_t lock_file(const kfile_t* f) {
    if (f->type == KF_FILE) return f->fidx;
    if (f->type == KF_DIR) {
        int d = f->path ? fs_find_dir(f->path) : -1;
        return d < 0 ? -2 : ((int64_t)1 << 40) | d;
    }
#ifdef __x86_64__
    if (f->type == KF_SHM) return ((int64_t)1 << 62) | ((int64_t)(uintptr_t)f->shm & (((int64_t)1 << 62) - 1));
#endif
    return -2;
}

/* one of p's descriptors for f is no more: p's fcntl() locks on the file go
 * with any of them, as POSIX has it */
static void fd_let_go(app_proc_t* p, kfile_t* f) {
#ifdef __x86_64__
    if (f && f->type == KF_MQ) kmq_closed(f->mq, p->seq);
#endif
    if (f && p->locks && (f->type == KF_FILE || f->type == KF_SHM)) flk_drop((void*)(uintptr_t)p->seq, lock_file(f));
    kfile_put(f);
}

static int fd_close(app_proc_t* p, int fd) {
    if (!p || fd < 0 || fd >= APP_FDS || !p->fdt[fd]) return -9;
    uintptr_t fl = spin_lock_irq(&p->fd_lock);
    kfile_t* f = p->fdt[fd];
    p->fdt[fd] = NULL;
    p->cloexec[fd] = 0;
    spin_unlock_irq(&p->fd_lock, fl);
    fd_let_go(p, f);
    return 0;
}

/* a new app's 0, 1 and 2: the terminal it runs on */
static int fd_std(app_proc_t* p) {
    kfile_t* c = kfile_new(KF_CONS, KF_READ | KF_WRITE);
    if (!c) return -1;
    p->fdt[0] = c;
    p->fdt[1] = kfile_ref(c);
    p->fdt[2] = kfile_ref(c);
    return 0;
}

/* a program's path. One that runs from the system's image (its app is a link
 * to /system: the live system, and until it was copied an installed one) is
 * where the app is, /apps/NAME, as everywhere else */
static void exe_path(int fi, char* out, int cap) {
    char p[FS_PATH_LEN];
    fs_file_path(fi, p, sizeof(p));
    kstrlcpy(out, !strncmp(p, "/system" PKG_DIR "/", 7 + sizeof(PKG_DIR)) ? p + 7 : p, (size_t)cap);
}

/* what a GPU worker may read: mlibc's and Mesa's libraries and the GPU's device - the
 * file's own path (as the filesystem has it: no "..", no link), read-only */
static int gpu_path_ok(const char* path, int flags) {
    if (flags & (BANANA_O_WRITE | BANANA_O_CREATE | BANANA_O_TRUNC | BANANA_O_APPEND)) return 0;
    if (!strncmp(path, "/dev/dri/", 9) && !strstr(path, "..")) return 1;
    int f = fs_find_file(path);
    if (f < 0) return 0;
    char real[FS_PATH_LEN];
    fs_file_path(f, real, sizeof(real));
    static const char* const dirs[] = { "/lib/", "/usr/lib/", "/apps/mlibc/", "/apps/mesa/", "/usr/java/lib/", "/usr/share/drirc.d/",
                                        "/system/apps/mlibc/", "/system/apps/mesa/", "/system/unpack/java/lib/" };
    for (unsigned i = 0; i < sizeof(dirs) / sizeof(dirs[0]); i++)
        if (!strncmp(real, dirs[i], strlen(dirs[i]))) return 1;
    return 0;
}

/* why nothing is at path: -ENOTDIR when a part before its end is a file,
 * -ELOOP when its links go round in circles, else what the caller says */
/* why it was not allowed: EACCES, or EROFS (a folder of the image) */
static int perm_errno(void) { int e = fs_perm_errno(); return e ? e : -13; }
static int not_there(const char* path, int other) { int e = fs_through_file(path); return e ? e : other; }

/* a process's short name (/proc/PID/comm): its argv[0]'s, without the dash
 * a login shell's begins with */
static void name_of(char* name, size_t cap, const char* arg0) {
    const char* base = strrchr(arg0, '/');
    base = base ? base + 1 : arg0;
    kstrlcpy(name, base[0] == '-' && base[1] ? base + 1 : base, cap);
}

static app_proc_t* proc_by_pid(int pid);

/* ── a confined program (kernel/confined.h) ── */

int app_keeps(uint32_t what) {
    const app_proc_t* p = cur();
    return !p || !p->cred.only || (p->cred.only->keep & what) != 0;
}

/* may p know of t, signal it? A confined one: only who is confined with it (its
 * children, who gave up more) */
static int confine_sees(const app_proc_t* p, const app_proc_t* t) {
    if (!p || !p->cred.only || t == p) return 1;
    for (const confine_t* c = t->cred.only; c; c = c->up) if (c == p->cred.only) return 1;
    return 0;
}

/* the same of a path in /dev (as the program says it), and in /proc (clean:
 * procfs_path); want as confine_path's */
static int confine_dev(const app_proc_t* p, const char* path, uint32_t want) {
    return !p || !p->cred.only || (!strstr(path, "..") && confine_path(p->cred.only, path, want));
}
static int confine_proc(const app_proc_t* p, const char* pp, uint32_t want) {
    if (!p || !p->cred.only || confine_path(p->cred.only, pp, want)) return 1;
    if ((want & 2u) || pp[5] != '/') return 0;
    int pid = 0;
    const char* c = pp + 6;
    for (; *c >= '0' && *c <= '9' && pid < 100000000; c++) pid = pid * 10 + (*c - '0');
    if (c == pp + 6 || (*c && *c != '/')) return 0;
    const app_proc_t* t = proc_by_pid(pid);
    return t && confine_sees(p, t);
}
static uint32_t want_of(int flags) {
    return (flags & (BANANA_O_WRITE | BANANA_O_TRUNC | BANANA_O_APPEND | BANANA_O_CREATE) ? 2u : 0u) | (!flags || (flags & BANANA_O_READ) ? 4u : 0u);
}

/* a number for an open description that has no file: the same each time it
 * is asked for, and not its address */
static uint32_t kf_ino(const void* p) {
    static uint32_t key;
    if (!key) key = random_u32() | 1u;
    return (uint32_t)((uintptr_t)p >> 3) * key;
}
uint32_t app_file_number(const void* kfile) { return kf_ino(kfile); }

/* what a descriptor is, as Linux's /proc/PID/fd says it */
static void fd_text(kfile_t* f, char* out, int cap) {
    static const char* const dev[] = { "?", "null", "zero", "full", "random" };
    out[0] = 0;
    switch (f->type) {
    case KF_FILE: fs_file_path(f->fidx, out, cap); break;
    case KF_DIR: case KF_MEM: if (f->path) kstrlcpy(out, f->path, (size_t)cap); break;
    case KF_SOCK: ksnprintf(out, (size_t)cap, "socket:[%u]", kf_ino(f->sock)); break;
#ifdef KF_UNIX
    case KF_UNIX: ksnprintf(out, (size_t)cap, "socket:[%u]", kf_ino(f)); break;
#endif
    case KF_PIPE:
        if (f->is_sock) ksnprintf(out, (size_t)cap, "socket:[%u]", kf_ino(f));
        else if (kfifo_file(f) >= 0) fs_file_path(kfifo_file(f), out, cap);
        else ksnprintf(out, (size_t)cap, "pipe:[%u]", kf_ino(f->in ? f->in : f->out));     /* (both ends say the same) */
        break;
    case KF_CONS: kstrlcpy(out, "/dev/console", (size_t)cap); break;
    case KF_PTM: kstrlcpy(out, "/dev/ptmx", (size_t)cap); break;
    case KF_PTS: {                                      /* (a console by its own name, as `tty` says) */
        int m = vcons_minor(f->pty);
        if (m == 64) kstrlcpy(out, "/dev/ttyS0", (size_t)cap);
        else ksnprintf(out, (size_t)cap, m ? "/dev/tty%d" : "/dev/pts/%d", m ? m : pty_index(f->pty));
        break;
    }
    case KF_DEV: ksnprintf(out, (size_t)cap, "/dev/%s", f->dev >= 1 && f->dev <= 4 ? dev[f->dev] : dev[0]); break;
    case KF_SHM: kstrlcpy(out, "/memfd:", (size_t)cap); break;
    }
    if (!out[0]) kstrlcpy(out, "anon_inode:[device]", (size_t)cap);
}

/* may the asker look into p (its descriptors, its environment)? */
static int may_look(const app_proc_t* p) {
    const app_proc_t* me = cur();
    return !me || me == p || !(me->web_restricted || (me->cred.uid && (me->cred.uid != p->cred.uid || me->cred.uid != p->ruid)));
}

/* /proc/PID/cmdline and environ: the strings it was started with, each ended
 * by a NUL, as they are in its memory now (setproctitle writes there). A
 * block for kfree, or NULL: *len -13 not the asker's to see, 0 none */
char* app_proc_strings(int pid, int env, int* len) {
    app_proc_t* p = proc_by_pid(pid);
    *len = 0;
    if (!p) return NULL;
    if (env && !may_look(p)) { *len = -13; return NULL; }
#ifdef __x86_64__
    uint32_t n = env ? p->env_len : p->args_len;
    if (p->zombie || !p->us || !n) return NULL;
    if (n > 4u << 20) n = 4u << 20;
    char* b = (char*)kmalloc(n);
    if (b && uvm_peek(p->us, env ? p->env_at : p->args_at, b, n) == 0) { *len = (int)n; return b; }
    kfree(b);                                           /* (it unmapped them, or they are compressed) */
#endif
    return NULL;
}

int app_fd_next(int pid, int fd, char* out, int cap) {
    app_proc_t* p = proc_by_pid(pid);
    if (!p || p->zombie || fd < 0) return -1;
    if (!may_look(p)) return -13;
    for (; fd < APP_FDS; fd++) {
        kfile_t* f = fd_ref(p, fd);
        if (!f) continue;
        if (out) fd_text(f, out, cap);
        kfile_put(f);
        return fd;
    }
    return -1;
}

int app_proc_cwd(int pid, char* out, int cap) {
    app_proc_t* p = proc_by_pid(pid);
    if (!p || p->zombie) return -1;
    if (!may_look(p)) return -13;
    fs_dir_path(task_cwd_of(p->pid), out, cap);
    return out[0] ? 0 : -1;
}

/* /proc/PID/maps: the ranges of its memory region. The program's file is
 * named at those its code is in, the stack at the one its arguments are in */
char* app_proc_maps(int pid, int* len) {
    app_proc_t* p = proc_by_pid(pid);
    *len = 0;
    if (!p) return NULL;
    if (!may_look(p)) { *len = -13; return NULL; }
#ifdef __x86_64__
    enum { AT_ONCE = 64, LINE = 240 };
    uvm_range_t* r = (uvm_range_t*)kmalloc(AT_ONCE * sizeof(*r));
    char* b = NULL;
    uint32_t n = 0, cap = 0;
    for (int i = 0, k; r && !p->zombie && p->us && (k = uvm_ranges(p->us, i, r, AT_ONCE)) > 0; i += k) {
        if (cap - n < (uint32_t)(k * LINE)) {
            char* more = (char*)krealloc(b, cap = n + (uint32_t)(k * LINE) + 4096);
            if (!more) { kfree(b); b = NULL; break; }
            b = more;
        }
        for (int j = 0; j < k; j++) {
            const char* name = r[j].start < p->code_hi && r[j].end > p->code_lo ? p->exe
                             : p->args_at >= r[j].start && p->args_at < r[j].end ? "[stack]" : "";
            n += (uint32_t)ksnprintf(b + n, LINE, "%llx-%llx %c%c%cp 00000000 00:00 0%s%s\n", (unsigned long long)r[j].start, (unsigned long long)r[j].end,
                                     r[j].prot & UVM_READ ? 'r' : '-', r[j].prot & UVM_WRITE ? 'w' : '-', r[j].prot & UVM_EXEC ? 'x' : '-',
                                     name[0] ? "                          " : "", name);
        }
    }
    kfree(r);
    if (b) *len = (int)n;
    return b ? b : (char*)kzalloc(1);
#else
    return (char*)kzalloc(1);
#endif
}

/* the descriptors, the memory or the environment of a process that is not the asker's */
static int proc_hidden(const char* pp) {
    int pid = procfs_fd(pp, NULL);
    if (!pid) pid = procfs_environ(pp);
    if (!pid) pid = procfs_maps(pp);
    return pid && app_fd_next(pid, 0, NULL, 0) == -13;
}

static int a_open(const char* path, int flags);
static int file_open(app_proc_t* p, int idx, int flags, int made);
/* open() of a /proc path (absolute, clean): -errno */
static int proc_open(app_proc_t* p, const char* pp, int flags, int depth) {
    if (proc_hidden(pp) || !confine_proc(p, pp, want_of(flags) ? want_of(flags) : 4)) return -13;
    int k = procfs_kind(pp);
    if (k == 3) {                                       /* self, exe: what it points to */
        char t[FS_PATH_LEN], full[FS_PATH_LEN];
        int fd, own = procfs_fd(pp, &fd) == p->seq;
        if (own && fd_type(p, fd) != KF_FILE && fd_type(p, fd) != KF_DIR) {     /* (a pipe has no other name) */
            ksnprintf(full, sizeof(full), "/dev/fd/%d", fd);
            return dev_open(p, full, flags);
        }
        if (own && fd_type(p, fd) == KF_FILE) {          /* (deleted: it has no name to open it by) */
            HOLD(h, fd);
            if (h && h->type == KF_FILE && fs_file_info(h->fidx)->gone) return file_open(p, h->fidx, flags, 0);
        }
        if (depth > 2 || procfs_link(pp, t, sizeof(t)) < 0) return -2;
        if (t[0] != '/') { ksnprintf(full, sizeof(full), "/proc/%s", t); return proc_open(p, full, flags, depth + 1); }
        return a_open(t, flags);
    }
    if (!k) return (flags & BANANA_O_CREATE) ? -13 : -2;
    int wr = (flags & (BANANA_O_WRITE | BANANA_O_TRUNC | BANANA_O_APPEND)) != 0;
    if (wr && (k != 1 || procfs_writable(pp) < (p->cred.uid ? 2 : 1))) return -13;   /* (read-only, but for root's orders) */
    if (k == 2) {
        kfile_t* d = kfile_new(KF_DIR, KF_READ);
        char* ap = (char*)kmalloc(FS_PATH_LEN);
        if (!d || !ap) { kfree(ap); kfile_put(d); return -12; }
        kstrlcpy(ap, pp, FS_PATH_LEN);
        d->path = ap;
        int fd = fd_install(p, d, 0, 0);
        return fd < 0 ? -24 : fd;
    }
    uint32_t len = 0;
    char* text = procfs_read(pp, &len);
    if (!text) return -2;
    kfile_t* f = kfile_new(KF_MEM, !wr ? KF_READ : KF_WRITE | (flags & KF_READ));
    if (!f) { kfree(text); return -12; }
    f->mem = text;
    f->path = (char*)kmalloc(FS_PATH_LEN);             /* (where orders go; /proc/PID/fd) */
    if (!f->path) { kfile_put(f); return -12; }
    kstrlcpy(f->path, pp, FS_PATH_LEN);
    f->mem_len = len;
    f->pos = 0;
    int fd = fd_install(p, f, 0, 0);
    return fd < 0 ? -24 : fd;
}

#define L_O_EXCL 0x80                     /* (Linux O_EXCL, with BANANA_O_CREATE) */
static int fifo_open(app_proc_t* p, int idx, int flags);
static int a_open(const char* path, int flags) {
    app_proc_t* p = cur();
    if (!p || !path || !*path) return -1;
    if (p->web_restricted && (p->web_restricted != 2 || !gpu_path_ok(path, flags))) return -13;
    if (!strncmp(path, "/dev/", 5)) return confine_dev(p, path, want_of(flags) ? want_of(flags) : 4) ? dev_open(p, path, flags) : -13;   /* (-errno) */
    /* (asked here too: two programs making one lock file at the same moment) */
    if ((flags & BANANA_O_CREATE) && (flags & L_O_EXCL) && fs_name_used(path)) return -17;
    {   /* /proc: made now (kernel/procfs.c) */
        char pp[FS_PATH_LEN];
        if (procfs_path(path, pp, sizeof(pp))) return proc_open(p, pp, flags, 0);
    }
    if ((flags & BANANA_O_CREATE) && path[strlen(path) - 1] == '/') return -21;     /* ("x/" is no file's name) */
    int didx = fs_find_dir(path);
    if (didx >= 0) {
        /* a folder: a descriptor that knows where it is (read: EISDIR) */
        if (flags & (BANANA_O_WRITE | BANANA_O_TRUNC | BANANA_O_APPEND)) return -21;
        if (!fs_access_entry(1, didx, 1)) return -13;
        kfile_t* d = kfile_new(KF_DIR, KF_READ);
        char* ap = (char*)kmalloc(FS_PATH_LEN);
        if (!d || !ap) { kfree(ap); kfile_put(d); return -12; }
        fs_dir_path(didx, ap, FS_PATH_LEN);
        if (!ap[0]) kstrlcpy(ap, "/", FS_PATH_LEN);
        d->path = ap;
        int fd = fd_install(p, d, 0, 0);
        return fd < 0 ? -24 : fd;
    }
    int idx = fs_find_file(path), made = idx < 0;
    if (made) {
        if (!(flags & BANANA_O_CREATE)) return not_there(path, -1);
        int there;
        idx = fs_create_new(path, &there);
        if (idx < 0) return fs_perm_error() ? perm_errno() : not_there(path, -1);
        /* (another program made it while the disk was waited for: not this one's) */
        if (there && (flags & L_O_EXCL)) return -17;
        made = !there;
    }
    return file_open(p, idx, flags, made);
}

/* a descriptor for file idx (made: by this open, so it may write it whatever
 * the mode says), or -errno */
static int file_open(app_proc_t* p, int idx, int flags, int made) {
    int empty = !made && (flags & BANANA_O_TRUNC) && (flags & BANANA_O_WRITE);
    if (!made) {
        uint32_t want = ((flags & BANANA_O_WRITE) || (flags & (BANANA_O_TRUNC | BANANA_O_APPEND)) ? 2u : 0u) |
                        (!flags || (flags & BANANA_O_READ) ? 4u : 0u);
        uint32_t kind = fs_file_mode(idx) & FS_S_IFMT;
        /* only its name (fstat: chmod and cp ask so): neither read nor written,
         * a pipe is not opened - nobody waits, nobody has a reader */
        int name = (flags & KF_O_PATH) && (kind == FS_S_IFSOCK || kind == FS_S_IFIFO);
        if (!fs_access_entry(0, idx, name ? 0 : want)) return perm_errno();   /* EACCES, EROFS */
        if (name) { flags = KF_O_PATH; empty = 0; }
        else if (kind == FS_S_IFSOCK) return -6;                     /* ENXIO: a socket is connected to */
        else if (kind == FS_S_IFIFO) return fifo_open(p, idx, flags);
    }
    kfile_t* f = kfile_new(KF_FILE, (flags ? flags : BANANA_O_READ) & (KF_READ | KF_WRITE | KF_APPEND));
    if (!f) return -1;
    f->fidx = idx;
    fs_opened(idx);                    /* (its entry stays from here on, whoever deletes it: emptying it waits for the disk) */
    if (empty && fs_write(idx, "", 0) != 0) {
        int rc = fs_perm_error() ? perm_errno() : -1;
        kfile_put(f);
        return rc;
    }
    f->pos = (flags & BANANA_O_APPEND) ? fs_file_info(idx)->size : 0;
    int fd = fd_install(p, f, 0, 0);
    return fd < 0 ? -1 : fd;
}

/* the terminal: a line, with its newline */
static long cons_read(app_proc_t* p, void* buf, unsigned long len) {
    if (!p || !len) return 0;
    char* b = (char*)buf;
    char line[1024];                                    /* (the kernel's: the keys may take their time) */
    int n = a_readline(line, (int)(len > 1024 ? 1024 : len));
    if (n < 0) return 0;
    user_copy(b, line, (size_t)n + 1);
    if ((unsigned long)n < len) user_copy(b + n++, "\n", 1);
    return n;
}

/* a pipe, waiting as a blocking descriptor does: a read until there is
 * something (or the end), a write until all of it went in */
static int  sig_waiting(app_proc_t* p);
static void unix_sleep(app_proc_t* p, uint32_t gen);

/* an AF_UNIX socket of messages (SOCK_DGRAM, SOCK_SEQPACKET: kernel/kunix.c):
 * one is sent, or taken, whole - waiting for it unless the socket or the
 * flags (MSG_DONTWAIT) say not to */
static int is_msgs(const kfile_t* h) {
#ifdef __x86_64__
    return h && h->type == KF_UNIX && kunix_type(h) != KUNIX_STREAM;
#else
    (void)h;
    return 0;
#endif
}
/* An AF_UNIX socket's call that waits, since `since`: 1 when it may no longer
 * (SO_RCVTIMEO, SO_SNDTIMEO), else 0 after a nap: until something changed,
 * as unix_sleep, or its time is up */
static uint32_t sock_left(const kfile_t* h, int wr, uint32_t since) {
    uint32_t t = h->tmo[wr], past = timer_ms() - since;
    return !t ? ~0u : past < t ? t - past : 0;
}
static int sock_nap(app_proc_t* p, uint32_t gen, const kfile_t* h, int wr, uint32_t since) {
    uint32_t left = sock_left(h, wr, since);
    if (!left) return 1;
    if (left < (p->daemon ? 500u : 20u)) { kpipe_sleep(gen, left); breathe(p, 1); }
    else unix_sleep(p, gen);
    return 0;
}
static long msgs_send(app_proc_t* p, kfile_t* h, const void* buf, unsigned long len, kfile_t** files, int nf,
                      int flags, const void* sa, int salen) {
#ifdef __x86_64__
    uint32_t since = timer_ms();
    for (;;) {
        uint32_t gen = kpipe_generation();
        long r = kunix_send(h, buf, len, files, nf, sa, salen);
        if (r == -32 && kunix_type(h) == KUNIX_SEQ && !(flags & 0x4000)) SIG_OR(p->sig_pending, 1ull << 12);   /* MSG_NOSIGNAL */
        if (r != -11 || (flags & 0x40) || (h->flags & KF_NONBLOCK)) return r;
        if (p->exit_req || p->kill_req || sig_waiting(p)) return -4;
        if (sock_nap(p, gen, h, 1, since)) return r;
    }
#else
    (void)p; (void)h; (void)buf; (void)len; (void)files; (void)nf; (void)flags; (void)sa; (void)salen; (void)sock_nap;
    return -88;
#endif
}
static long msgs_recv(app_proc_t* p, kfile_t* h, void* buf, unsigned long len, int flags, kfile_t** files, int room,
                      int* nf, int* lost, void* sa, int* salen) {
#ifdef __x86_64__
    uint32_t since = timer_ms();
    for (;;) {
        uint32_t gen = kpipe_generation();
        long r = kunix_recv(h, buf, len, flags, files, room, nf, lost, sa, salen, NULL);
        if (r != -11 || (flags & 0x40) || (h->flags & KF_NONBLOCK)) return r;
        if (p->exit_req || p->kill_req || sig_waiting(p)) return -4;
        if (sock_nap(p, gen, h, 0, since)) return r;
    }
#else
    (void)p; (void)h; (void)buf; (void)len; (void)flags; (void)files; (void)room; (void)nf; (void)lost; (void)sa; (void)salen;
    return -88;
#endif
}

/* (inside the kernel only) a read or a write of a pipe or a pair of sockets a
 * signal cut short: its handler runs now, then the call is made again - or it
 * is EINTR, when the C library said so (sig_check). A program from before it
 * could say never sees it: a handler ran only once the bytes were there */
#define CUT_READ (-512)

static long pipe_io(app_proc_t* p, kfile_t* f, void* buf, unsigned long len, int wr) {
    unsigned long done = 0;
    uint32_t since = timer_ms();
    for (;;) {
        long r = wr ? kpipe_write(f, (const uint8_t*)buf + done, len - done) : kpipe_read(f, buf, len);
        uint32_t left = r == -11 ? sock_left(f, wr, since) : 0;
        if (r == -11 && left && !(f->flags & KF_NONBLOCK)) {
            if (sig_waiting(p)) return done ? (long)done : CUT_READ;
            uint32_t nap = p->daemon ? 500 : 20;
            kpipe_wait(f, wr ? KF_POLLOUT : KF_POLLIN, left < nap ? left : nap);
            breathe(p, 0);
            continue;
        }
        if (r == -32) {                                  /* no reader: SIGPIPE (it ends the app by default) */
#ifdef __x86_64__
            SIG_OR(p->sig_pending, 1ull << 12);
#endif
            return done ? (long)done : -32;
        }
        if (r < 0) return done ? (long)done : r;
        if (!wr) return r;
        done += (unsigned long)r;
        if (done >= len) return (long)done;
    }
}

/* the next *n bytes (at most) of a /proc text: where they start, its place
 * moved past them - atomically, as reads of one description may be on two
 * cores at once (kernel and rw_here) */
static uint32_t mem_claim(kfile_t* f, uint32_t* n) {
    for (;;) {
        uint32_t at = f->pos;
        uint32_t left = at < f->mem_len ? f->mem_len - at : 0;
        uint32_t k = *n > left ? left : *n;
        if (__sync_bool_compare_and_swap(&f->pos, at, at + k)) { *n = k; return at; }
    }
}

#ifdef __x86_64__
static int sig_waiting(app_proc_t* p);
/* a phone's adb or fastboot interface (/dev/usb/androidN): what one transfer
 * brought, or all of a write */
static long phone_io(app_proc_t* p, kfile_t* f, void* buf, uint32_t len, int wr) {
    uint32_t done = 0;
    if (!len) return 0;
    for (;;) {
        int h = adbdev_of(f->dev);
        if (h < 0) return done ? (long)done : -19;       /* ENODEV: unplugged */
        if (wr) {
            uint32_t c = len - done > 65536 ? 65536 : len - done;
            if (adbdev_write(h, (const uint8_t*)buf + done, c) < 0) return adbdev_of(f->dev) < 0 ? -19 : -5;
            if ((done += c) == len) return (long)done;
        } else {
            int r = adbdev_read(h, buf, len, f->flags & KF_NONBLOCK ? 0 : 20);
            if (r > 0) return r;
            if (r < 0) return adbdev_of(f->dev) < 0 ? -19 : -5;
            if (f->flags & KF_NONBLOCK) return -11;
        }
        if (sig_waiting(p)) return done ? (long)done : -4;
        breathe(p, 0);
    }
}

/* /dev/repo: a call for the repositories' program; its answer, a write */
static long repo_io(app_proc_t* p, kfile_t* f, void* buf, uint32_t len, int wr) {
    char b[700];
    if (wr) {
        if (len > REPO_MOST) return -22;
        char* k = (char*)kmalloc(len + 1);
        if (!k) return -12;
        user_copy(k, buf, len);
        k[len] = 0;
        int rc = repodev_write(k, len);
        kfree(k);
        return rc ? rc : (long)len;
    }
    for (;;) {
        int n = repodev_read(b, sizeof(b));
        if (n > 0) {
            if ((uint32_t)n > len) n = (int)len;
            user_copy(buf, b, (size_t)n);
            return n;
        }
        if (f->flags & KF_NONBLOCK) return -11;
        if (sig_waiting(p)) return -4;
        breathe(p, 0);
        task_sleep_ms(10);
    }
}

/* /dev/fetch: a client that needs a process; /dev/fetch/N: its frames (net/fetchdev.h) */
static long fetch_io(app_proc_t* p, kfile_t* f, void* buf, uint32_t len, int wr) {
    for (;;) {
        uint32_t gen = kpipe_generation();
        long r = wr ? fetchdev_write(f->dev, buf, len) : fetchdev_read(f->dev, buf, len);
        if (r != -11) { breathe(p, 0); return r; }
        if (f->flags & KF_NONBLOCK) return r;
        if (sig_waiting(p)) return -4;
        kpipe_sleep(gen, 100);
        breathe(p, 0);
    }
}

/* /dev/webhost: a user who needs a process; /dev/webhost/UID: its requests, and their answers (kernel/webdev.h) */
static long web_io(app_proc_t* p, kfile_t* f, void* buf, uint32_t len, int wr) {
    if (wr) return webdev_write(f->dev, buf, len);
    for (;;) {
        uint32_t gen = kpipe_generation();
        long r = webdev_read(f->dev, buf, len);
        if (r != -11) { breathe(p, 0); return r; }
        if (f->flags & KF_NONBLOCK) return r;
        if (sig_waiting(p)) return -4;
        if (f->dev) webdev_wait(f->dev, 100);
        else kpipe_sleep(gen, 100);
        breathe(p, 0);
    }
}

/* /dev/dhcp: what the network wants, once a change; an order a write */
static long dhcp_io(app_proc_t* p, kfile_t* f, void* buf, uint32_t len, int wr) {
    char b[512];
    if (wr) {
        if (!len || len >= sizeof(b)) return -22;
        user_copy(b, buf, len);
        b[len] = 0;
        int rc = dhcpdev_write(b);
        return rc ? rc : (long)len;
    }
    for (;;) {
        int n = dhcpdev_read(b, sizeof(b));
        if (n > 0) {
            if ((uint32_t)n > len) n = (int)len;
            user_copy(buf, b, (size_t)n);
            return n;
        }
        if (f->flags & KF_NONBLOCK) return -11;
        if (sig_waiting(p)) return -4;
        breathe(p, 0);
    }
}
#endif

/* A file's place belongs to all who have the descriptor - `make -j4 > log`:
 * make, its compilers - and reading or writing there waits for the disk: one
 * at a time, or two write to the same place. */
static void pos_take(kfile_t* f) {
    while (f->pos_task) task_sleep_ms(1);
    f->pos_task = task_current_pid() + 1;
}
static void pos_give(kfile_t** f) { (*f)->pos_task = 0; }
#define AT_ITS_PLACE(f) __attribute__((cleanup(pos_give), unused)) kfile_t* placed = (pos_take(f), f)

/* A program's memory may have to be brought back first, which waits - and the
 * file system holds the file meanwhile, or what it copies from is moved by
 * who writes to it. So it goes through memory of the kernel's, this much at
 * a time (kernel/ubuf.h). */
#define FILE_STEP (256u << 10)

/* the part asked for only: a big file on the disk is not read whole */
#ifdef __x86_64__
/* 1: buf is the program's (the kernel reads and writes files for it too) */
static int prog_buf(app_proc_t* p, const void* buf, unsigned long n) {
    return ubuf_is(buf) || (p && umem_owns(p->mem, buf, n));
}
#endif

static long file_read(app_proc_t* p, kfile_t* f, uint8_t* buf, uint32_t len) {
    AT_ITS_PLACE(f);
#ifdef __x86_64__
    if (prog_buf(p, buf, len)) {
        fs_file_t* ff = fs_file_info(f->fidx);
        if (!ff || !ff->used) return -1;
        uint32_t left = f->pos < ff->size ? ff->size - f->pos : 0;
        if (len > left) len = left;
        if (!len) return fs_read(f->fidx, f->pos, buf, 0) < 0 ? -1 : 0;
        uint32_t step = len < FILE_STEP ? len : FILE_STEP;
        uint8_t* k = ubuf_alloc(&step, 512);
        if (!k) return -12;
        uint32_t got = 0;
        long rc = 0;
        while (got < len && !rc) {
            uint32_t n = len - got < step ? len - got : step;
            int r = fs_read(f->fidx, f->pos, k, n);
            if (r <= 0) { rc = r < 0 ? -1 : 0; break; }
            if (!user_put(p, (uintptr_t)buf + got, k, (uint32_t)r)) { rc = -14; break; }
            f->pos += (uint32_t)r;
            got += (uint32_t)r;
            if ((uint32_t)r < n) break;
        }
        kfree(k);
        return got ? (long)got : rc;
    }
#endif
    (void)p;
    int n = fs_read(f->fidx, f->pos, buf, len);
    if (n < 0) return -1;
    f->pos += (uint32_t)n;
    return n;
}

/* n bytes of the kernel's, at the file's place or its end: 0 or -1 */
static int file_put(kfile_t* f, const void* data, uint32_t n) {
    if (f->flags & KF_APPEND) return fs_append_opened(f->fidx, data, n, &f->pos) ? -1 : 0;
    if (fs_write_opened(f->fidx, f->pos, data, n) != 0) return -1;
    f->pos += n;
    return 0;
}

static long file_write(app_proc_t* p, kfile_t* f, const uint8_t* buf, unsigned long len) {
    AT_ITS_PLACE(f);
    fs_file_t* ff = fs_file_info(f->fidx);             /* (its data is not read in for a write) */
    if (!ff || !ff->used) return -1;
    if (f->flags & KF_APPEND) f->pos = ff->size;
    if (len > 0xFFFFFFFFul - f->pos) return -27;       /* EFBIG */
    uint64_t most = lim_of(p, LIM_FSIZE);
    if (len && most != LIM_NONE && f->pos + (uint64_t)len > most) {     /* (up to the limit; then SIGXFSZ) */
        if (f->pos >= most) { proc_signal(p, 25); return -27; }
        len = (unsigned long)(most - f->pos);
    }
#ifdef __x86_64__
    if (len && prog_buf(p, buf, len)) {
        uint32_t step = len < FILE_STEP ? (uint32_t)len : FILE_STEP, done = 0;
        uint8_t* k = ubuf_alloc(&step, 512);
        if (!k) return -12;
        long rc = 0;
        while (done < len && !rc) {
            uint32_t n = len - done < step ? (uint32_t)(len - done) : step;
            if (!user_get(p, k, (uintptr_t)buf + done, n)) rc = -14;
            else if (file_put(f, k, n) != 0) rc = -1;
            else done += n;
        }
        kfree(k);
        return done ? (long)done : rc;
    }
#endif
    return file_put(f, buf, (uint32_t)len) ? -1 : (long)len;
}

static long a_read(int fd, void* buf, unsigned long len) {
    app_proc_t* p = cur();
    HOLD(f, fd);
    if (!f) return -9;
    if (!(f->flags & KF_READ)) return -9;
    uint32_t n32 = len > 0x7FFFFFFFul ? 0x7FFFFFFFu : (uint32_t)len;
    switch (f->type) {
    case KF_CONS: return cons_read(p, buf, len);
    case KF_SOCK: return usock_recv(f->sock, buf, n32, 0, NULL, NULL);
    case KF_PIPE: return pipe_io(p, f, buf, n32, 0);
    case KF_UNIX: return is_msgs(f) ? msgs_recv(p, f, buf, n32, 0, NULL, 0, NULL, NULL, NULL, NULL) : -107;     /* ENOTCONN */
    case KF_PTS:  return pts_read(p, f, buf, n32);
    case KF_PTM:  return ptm_read(p, f, buf, n32);
    case KF_DEV:  return dev_read(f, buf, n32);
#ifdef __x86_64__
    case KF_PHONE: return phone_io(p, f, buf, n32, 0);
    case KF_DHCP: return dhcp_io(p, f, buf, n32, 0);
    case KF_REPO: return repo_io(p, f, buf, n32, 0);
    case KF_FETCH: return fetch_io(p, f, buf, n32, 0);
    case KF_WEB: return web_io(p, f, buf, n32, 0);
#endif
    case KF_DIR:  return -21;                           /* EISDIR */
    case KF_MEM: {
        uint32_t at = mem_claim(f, &n32);
        user_copy(buf, f->mem + at, n32);
        return (long)n32;
    }
#ifdef __x86_64__
    case KF_SHM: {
        long r = kshm_read(f->shm, f->pos, buf, n32);
        if (r > 0) f->pos += (uint32_t)r;
        return r;
    }
#endif
    }
    long r = file_read(p, f, (uint8_t*)buf, n32);
    if (r >= 0) breathe(p, 0);
    return r;
}

static long fd_write(app_proc_t* p, int fd, const void* buf, unsigned long len) {
    HOLD(f, fd);
    if (!f) return -9;
    uint32_t n32 = len > 0x7FFFFFFFul ? 0x7FFFFFFFu : (uint32_t)len;
    switch (f->type) {
    case KF_CONS: return cons_write(p, buf, len);
    case KF_SOCK: return usock_send(f->sock, buf, n32, 0, NULL, 0);
    case KF_PIPE: return (f->flags & KF_WRITE) ? pipe_io(p, f, (void*)buf, n32, 1) : -9;
    case KF_UNIX: return is_msgs(f) ? msgs_send(p, f, buf, n32, NULL, 0, 0, NULL, 0) : -107;
    case KF_PTS:  return (f->flags & KF_WRITE) ? pts_write(p, f, buf, n32) : -9;
    case KF_PTM:  return ptm_write(p, f, buf, n32);
    case KF_DEV:  return dev_write(f, n32);
#ifdef __x86_64__
    case KF_PHONE: return phone_io(p, f, (void*)buf, n32, 1);
    case KF_DHCP: return dhcp_io(p, f, (void*)buf, n32, 1);
    case KF_REPO: return repo_io(p, f, (void*)buf, n32, 1);
    case KF_FETCH: return fetch_io(p, f, (void*)buf, n32, 1);
    case KF_WEB: return web_io(p, f, (void*)buf, n32, 1);
#endif
    case KF_DIR:  return -9;
    case KF_MEM: {
        if (!(f->flags & KF_WRITE) || !f->path) return -9;
        if (n32 > PROCFS_ORDER) return -22;
        char* b = (char*)kmalloc(n32 + 1);              /* (a copy: the program could change it meanwhile) */
        if (!b) return -12;
        user_copy(b, buf, n32);
        long r = procfs_write(f->path, b, n32);
        kfree(b);
        return r;
    }
#ifdef __x86_64__
    case KF_SHM: {
        if (f->flags & KF_APPEND) f->pos = (uint32_t)kshm_size(f->shm);
        long r = kshm_write(f->shm, f->pos, buf, n32);
        if (r > 0) f->pos += (uint32_t)r;
        return r;
    }
#endif
    }
    if (!(f->flags & (KF_WRITE | KF_APPEND))) return -9;
    long r = file_write(p, f, (const uint8_t*)buf, len);
    if (r >= 0) breathe(p, 0);
    return r;
}

static long a_seek(int fd, long off, int whence) {
    HOLD(f, fd);
    if (f && f->fifo) return -29;                      /* ESPIPE (its fstat works, as a file's) */
    if (!f || (f->type != KF_FILE && f->type != KF_MEM && f->type != KF_SHM)) return -1;
#ifdef __x86_64__
    long size = f->type == KF_SHM ? (long)kshm_size(f->shm) : f->type == KF_MEM ? (long)f->mem_len : (long)fs_file_info(f->fidx)->size;
#else
    long size = f->type == KF_MEM ? (long)f->mem_len : (long)fs_file_info(f->fidx)->size;
#endif
    long base = whence == BANANA_SEEK_CUR ? (long)f->pos : whence == BANANA_SEEK_END ? size : 0;
    long np = base + off;
    if (np < 0) return -1;
    f->pos = (uint32_t)np;
    return np;
}

static int a_close(int fd) {
    return fd_close(cur(), fd) == 0 ? 0 : -1;
}

/* Synchronize root-volume files: RAM is already current; an installed volume
 * also flushes its journal and device cache. Hold across a sleeping flush. */
static int a_web_ipc(int op, const void* in, unsigned int len, void* out, unsigned int cap) {
    app_proc_t* p = cur();
    if (!p || !p->web_restricted || len > 65536u || cap > 65536u) return -1;
#ifdef __x86_64__
    /* Buffer ownership alone is not enough: a hostile worker can protect
     * its own output mapping read-only. Refused before it takes a command
     * that could not be handed over. */
    if (cap && !call_writable(out)) return -1;
#endif
    return web_worker_ipc(p->id, (uint32_t)p->seq, op, in, len, out, cap);
}

/* CPU time comes from the scheduler, so sleeping and network waits do not
 * consume the budget. Enforced at timer preemption and on every syscall. */
static void web_check_budget(app_proc_t* p) {
    if (!p || !p->web_restricted) return;
    uint32_t now = timer_ms(), cpu = 0;
    task_query(p->pid, NULL, &cpu, NULL);
    if(!p->kill_req&&p->web_cpu_limit&&cpu-p->web_cpu_start>p->web_cpu_limit){
        p->web_stop_reason=1;p->web_stop_cpu=cpu-p->web_cpu_start;p->kill_req=1;
    }else if(!p->kill_req&&p->web_deadline&&(int32_t)(now-p->web_deadline)>=0){
        p->web_stop_reason=2;p->kill_req=1;
    }
    if (now - p->web_window >= 1000u) {
        p->web_window = now; p->web_window_cpu = cpu;
    } else if (cpu - p->web_window_cpu >= 500u) {
        task_sleep_ms(1000u - (now - p->web_window));
    }
}

static int a_fd_sync(int fd) {
    HOLD(f, fd);
    if (!f) return -9;                                  /* EBADF */
    int mnt;
#ifdef __x86_64__
    if (f->type == KF_SHM) return 0;
    if (fshare_sync() != 0) return -5;                  /* (what programs wrote to files mapped shared: into them first) */
#endif
    if (f->type == KF_FILE) {
        fs_file_t* ff = fs_file_info(f->fidx);
        if (!ff || !ff->used) return -9;
        mnt = ff->mnt;
    } else if (f->type == KF_DIR) {
        int idx = f->path ? fs_find_dir(f->path) : -1;
        const fs_dir_t* d = idx >= 0 ? fs_get_dir(idx) : NULL;
        if (!d || !d->used) return -9;
        mnt = d->mnt;
    } else return -22;                                  /* EINVAL */
    /* A mounted volume (fs/fat32.c, fs/exfat.c) keeps nothing back: a write
     * reaches the drive before it returns, or fails. The live root is
     * memory-backed: its writes are already current, with no device cache to
     * flush - success here adds no persistence beyond the live session. */
    if (mnt) return 0;
    if (!fsdisk_is_installed()) return 0;
    int rc = fsdisk_sync_durable();
    if (rc == FSDISK_OK) return 0;
    return rc == FSDISK_ERR_FROZEN ? -16 : -5;            /* EBUSY / EIO */
}

/* ── Unix descriptors (version 25) ─────────────────────────────────── */

#define L_O_ACCMODE  3
#define L_O_APPEND   0x400
#define L_O_NONBLOCK 0x800
#define L_O_CLOEXEC  0x80000

/* who p is, for a socket's other end (SO_PEERCRED) */
static kucred_t my_cred(app_proc_t* p) {
    kucred_t c = { p->seq, p->cred.uid, p->cred.gid };
    return c;
}

static int pair_fds(int* fds, int flags, int sock) {
    app_proc_t* p = cur();
    if (!p || !(fds = (int*)call_copy(fds, 2 * sizeof(int)))) return -14;
    int type = sock ? flags & 0xF : 0;                  /* (SOCK_...; 0, what there was before: a stream) */
    if (flags & ~(L_O_NONBLOCK | L_O_CLOEXEC | (sock ? 0xF : 0))) return -22;
    kfile_t* a, * b;
#ifdef __x86_64__
    if (type > 1) {
        if (type != KUNIX_DGRAM && type != KUNIX_SEQ) return -94;        /* ESOCKTNOSUPPORT */
        kucred_t me = my_cred(p);
        int e = kunix_pair(&a, &b, type, flags & L_O_NONBLOCK ? KF_NONBLOCK : 0, &me);
        if (e) return e;
        sock = 0;
    } else
#else
    if (type > 1) return -94;
#endif
    {
    int rc = sock ? kfile_socketpair(&a, &b, flags & L_O_NONBLOCK ? KF_NONBLOCK : 0)
                  : kfile_pipe(&a, &b, flags & L_O_NONBLOCK ? KF_NONBLOCK : 0);
    if (rc) return rc;
    }
    if (sock) a->peer = b->peer = my_cred(p);
    int x = fd_install(p, a, 0, flags & L_O_CLOEXEC);
    if (x < 0) { kfile_put(b); return x; }
    int y = fd_install(p, b, 0, flags & L_O_CLOEXEC);
    if (y < 0) { fd_close(p, x); return y; }
    fds[0] = x;
    fds[1] = y;
    return 0;
}
static int a_fd_pipe(int* fds, int flags) { return pair_fds(fds, flags, 0); }
static int a_fd_socketpair(int* fds, int flags) { return pair_fds(fds, flags, 1); }

static int a_fd_dup(int fd, int to, int flags) {
    app_proc_t* p = cur();
    HOLD(f, fd);
    if (!f) return -9;
    if (to < 0 || to >= APP_FDS || (uint64_t)to >= lim_of(p, LIM_NOFILE)) return (flags & BANANA_DUP_TO) ? -9 : -22;
    int cx = (flags & BANANA_DUP_CLOEXEC) != 0;
    if (!(flags & BANANA_DUP_TO)) return fd_install(p, kfile_ref(f), to, cx);
    if (to == fd) { p->cloexec[to] = (uint8_t)cx; return to; }
    kfile_ref(f);
    uintptr_t fl = spin_lock_irq(&p->fd_lock);
    kfile_t* old = p->fdt[to];
    p->fdt[to] = f;
    p->cloexec[to] = (uint8_t)cx;
    spin_unlock_irq(&p->fd_lock, fl);
    fd_let_go(p, old);
    return to;
}

#ifdef __x86_64__
/* ── file locks (kernel/filelock.h) ── */

static void unix_sleep(app_proc_t* p, uint32_t gen);

/* takes w, waiting for it if asked to: 0, or -errno */
static int lock_take(app_proc_t* p, const flk_t* w, int wait) {
    int by = 0, rc;
    for (;;) {
        uint32_t gen = kpipe_generation();
        rc = flk_set(w, &by);
        if (rc != -11 || !wait) break;
        if (w->pid && by && flk_circle(p->seq, by)) { rc = -35; break; }      /* EDEADLK */
        if (sig_waiting(p)) { rc = -4; break; }
        flk_waits(p->seq, w->pid ? by : 0);
        unix_sleep(p, gen);
    }
    flk_waits(p->seq, 0);
    return rc;
}

/* flock(2): op LOCK_SH 1, LOCK_EX 2 or LOCK_UN 8, and LOCK_NB 4 */
static int file_flock(app_proc_t* p, kfile_t* f, int op) {
    int how = op & ~4;
    if (how != 1 && how != 2 && how != 8) return -22;
    flk_t w = { 0, how == 2, lock_file(f), f, 0, 0, FLK_END }, other = w;
    if (w.file < 0) return 0;
    if (how == 8) { if (f->locks) flk_clear(&w); return 0; }
    /* (shared made exclusive, or back: the old one goes first, as on Linux -
     * two that both have it shared would wait for each other) */
    other.owner = NULL;
    other.excl = 1;
    if (f->locks && !(flk_find(&other, &other) && other.owner == f && other.excl == w.excl)) flk_clear(&w);
    f->locks = 1;
    return lock_take(p, &w, !(op & 4));
}

/* fcntl(2)'s: cmd F_GETLK 5, F_SETLK 6, F_SETLKW 7, F_OFD_* 36, 37, 38 */
static int file_lock(app_proc_t* p, kfile_t* f, int cmd, void* arg) {
    struct { int16_t type, whence; int64_t start, len; int32_t pid; } l;     /* (struct flock) */
    int ofd = cmd >= 36, what = ofd ? cmd - 31 : cmd;
    if (!(arg = call_copy(arg, sizeof(l)))) return -14;
    memcpy(&l, arg, sizeof(l));
    if (l.type < 0 || l.type > 2 || (ofd && l.pid)) return -22;
    if (what != 5 && ((l.type == 0 && !(f->flags & KF_READ)) || (l.type == 1 && !(f->flags & (KF_WRITE | KF_APPEND))))) return -9;
    int64_t base = 0, from, to;
    if (l.whence == 1) base = f->pos;
    else if (l.whence == 2) {
        fs_file_t* ff = f->type == KF_FILE ? fs_file_info(f->fidx) : NULL;
        base = ff ? (int64_t)ff->size : f->type == KF_SHM ? (int64_t)kshm_size(f->shm) : 0;
    } else if (l.whence) return -22;
    if (__builtin_add_overflow(base, l.start, &from)) return -75;
    if (from < 0) return -22;
    if (l.len > 0) { if (__builtin_add_overflow(from, l.len - 1, &to)) return -75; }
    else if (l.len < 0) { to = from - 1; if (__builtin_add_overflow(from, l.len, &from) || from < 0) return -22; }
    else to = (int64_t)FLK_END;
    flk_t w = { 1, l.type == 1, lock_file(f), ofd ? (const void*)f : (const void*)(uintptr_t)p->seq, ofd ? 0 : p->seq, (uint64_t)from, (uint64_t)to }, got;
    if (what == 5) {
        if (l.type == 2) return -22;
        if (w.file < 0 || !flk_find(&w, &got)) l.type = 2;
        else {
            l.type = (int16_t)got.excl;
            l.whence = 0;
            l.start = (int64_t)got.from;
            l.len = got.to == FLK_END ? 0 : (int64_t)(got.to - got.from + 1);
            l.pid = got.pid ? got.pid : -1;
        }
        memcpy(arg, &l, sizeof(l));
        return 0;
    }
    if (w.file < 0) return 0;
    if (l.type == 2) { if (ofd ? f->locks : p->locks) flk_clear(&w); return 0; }
    if (ofd) f->locks = 1; else p->locks = 1;
    return lock_take(p, &w, what == 7);
}
#endif

static int a_fd_fcntl(int fd, int cmd, long arg) {
    app_proc_t* p = cur();
    HOLD(f, fd);
    if (!f) return -9;
    switch (cmd) {
    case 1: return p->cloexec[fd] ? 1 : 0;                      /* F_GETFD */
    case 2: p->cloexec[fd] = (uint8_t)(arg & 1); return 0;      /* F_SETFD */
    case 3: {                                                   /* F_GETFL */
        int rw = f->flags & KF_READ ? (f->flags & (KF_WRITE | KF_APPEND) ? 2 : 0) : 1;
        int nb = f->type == KF_SOCK ? usock_nonblock(f->sock) > 0 : (f->flags & KF_NONBLOCK) != 0;
        return rw | (f->flags & KF_APPEND ? L_O_APPEND : 0) | (nb ? L_O_NONBLOCK : 0);
    }
    case 4:                                                     /* F_SETFL: O_APPEND, O_NONBLOCK */
        if (f->type == KF_SOCK) usock_set_nonblock(f->sock, (arg & L_O_NONBLOCK) != 0);
        f->flags = (f->flags & ~(KF_NONBLOCK | KF_APPEND)) | (arg & L_O_NONBLOCK ? KF_NONBLOCK : 0)
                 | (f->type == KF_FILE && (arg & L_O_APPEND) ? KF_APPEND : 0);
        return 0;
#ifdef __x86_64__
    case 5: case 6: case 7: case 36: case 37: case 38:          /* F_GETLK ... F_OFD_SETLKW */
        return file_lock(p, f, cmd, (void*)arg);
    case 0x4C4B:                                                /* flock(2)'s op; 0: is there such a thing here? */
        return arg ? file_flock(p, f, (int)arg) : 0;
    case 1033:                                                  /* F_ADD_SEALS: a memory file's */
        if (f->type != KF_SHM) return -22;
        if (!(f->flags & KF_WRITE)) return -1;
        return kshm_add_seals(f->shm, (int)arg);
    case 1034:                                                  /* F_GET_SEALS */
        return f->type == KF_SHM ? kshm_seals(f->shm) : -22;
#endif
    }
    return -22;
}

/* a pty's number for programs: /dev/pts/N's N, or a console's (BANANA_TTY_CONSOLE) */
static int tty_num(pty_t* t) {
    int m = vcons_minor(t);
    return m ? BANANA_TTY_CONSOLE | m : pty_index(t);
}

static int a_fd_info(int fd, void* out) {
    app_proc_t* p = cur();
    HOLD(f, fd);
    if (!f) return -9;
    banana_fdinfo_t* o = (banana_fdinfo_t*)out;
    memset(o, 0, sizeof(*o));
    o->type = f->type == KF_MEM || f->type == KF_SHM || f->type == KF_MQ ? KF_FILE : f->type == KF_PHONE || f->type == KF_DHCP || f->type == KF_REPO || f->type == KF_FETCH || f->type == KF_SCREEN || f->type == KF_WEB ? KF_DEV : f->type;   /* (a /proc file: a file, as on Linux - apps of any SDK seek it; a memory file too) */
    o->flags = a_fd_fcntl(fd, 3, 0);
    if (f->type == KF_UNIX) o->type = KF_SOCK;
    o->is_sock = f->type == KF_PIPE && f->is_sock;
    o->cloexec = p->cloexec[fd];
    o->size = f->type == KF_FILE ? fs_file_info(f->fidx)->size : f->type == KF_MEM ? f->mem_len : f->type == KF_PIPE ? (unsigned)kpipe_nread(f)
            : f->type == KF_PTM || f->type == KF_PTS ? (unsigned)tty_num(f->pty) : f->type == KF_DEV ? (unsigned)f->dev : 0;
#ifdef __x86_64__
    if (f->type == KF_PHONE) o->size = 16 + (unsigned)f->dev % ADBDEV_MAX;
    if (f->type == KF_DHCP) o->size = 24;
    if (f->type == KF_REPO) o->size = 25;
    if (f->type == KF_FETCH) o->size = 26 + (f->dev != 0);
    if (f->type == KF_SCREEN) o->size = 28;
    if (f->type == KF_WEB) o->size = 29 + (f->dev != 0);
    if (f->type == KF_SHM) o->size = kshm_size(f->shm);
#endif
    o->id = (uintptr_t)f;
    return 0;
}

/* ── sockets (version 18, kernel/usock.c) ──────────────────────────────
 * In the app's file descriptors, so read / write / close work on them.
 * Errors are negative errno numbers. */

#define SOCK_NONBLOCK_F 04000
#define SOCK_CLOEXEC_F  02000000

/* a socket's address a call is given: *sa a copy of it (NULL stays). in: of
 * len bytes; else *len says how many it has room for, and is copied too: 0,
 * -EINVAL, or -EFAULT */
#define SA_MOST 128                     /* (struct sockaddr_storage) */
static int sa_copy(const void** sa, int len) {
    if (!*sa || !len) return 0;
    if (len < 0 || len > SA_MOST) return -22;
    return (*sa = call_copy(*sa, (size_t)len)) ? 0 : -14;
}
static int sa_room(void** sa, int** len) {
    if (*len && !(*len = (int*)call_copy(*len, sizeof(int)))) return -14;
    if (!*sa) return 0;
    if (!*len || **len < 0) return -14;
    if (**len > SA_MOST) **len = SA_MOST;
    return !**len || (*sa = call_copy(*sa, (size_t)**len)) ? 0 : -14;
}

/* waiting in a socket call: the app can be stopped, the desktop paints */
static void sock_breathe(void) { breathe(cur(), 1); }
static int sig_waiting(app_proc_t* p);
static int sock_intr(void) { app_proc_t* p = cur(); return p && sig_waiting(p); }

/* a descriptor for socket s: its number, or -EMFILE (s closed) */
static int sock_fd(app_proc_t* p, usock_t* s) {
    kfile_t* f = kfile_new(KF_SOCK, KF_READ | KF_WRITE);
    if (!f) { usock_close(s); return -12; }
    f->sock = s;
    return fd_install(p, f, 0, 0);
}

#ifdef __x86_64__
/* an AF_UNIX socket: not connected yet, or an end of a pair (kernel/kunix.c) */
static int is_unix(const kfile_t* h) { return h && (h->type == KF_UNIX || (h->type == KF_PIPE && h->is_sock)); }
#endif

static int a_sock_open(int family, int type, int proto) {
    app_proc_t* p = cur();
    if (!p) return -22;
#ifdef __x86_64__
    if (family == 1) {                                  /* AF_UNIX */
        int kind = type & ~(SOCK_NONBLOCK_F | SOCK_CLOEXEC_F);
        if (kind == 3) kind = KUNIX_DGRAM;              /* (SOCK_RAW: the same, as on Linux) */
        if (kind != KUNIX_STREAM && kind != KUNIX_DGRAM && kind != KUNIX_SEQ) return -94;   /* ESOCKTNOSUPPORT */
        if (proto && proto != 1) return -93;            /* EPROTONOSUPPORT */
        kfile_t* f = kunix_new(type & SOCK_NONBLOCK_F ? KF_NONBLOCK : 0, kind);
        return f ? fd_install(p, f, 0, (type & SOCK_CLOEXEC_F) != 0) : -12;
    }
#endif
    usock_set_wait(sock_breathe);
    usock_set_intr(sock_intr);
    int err = 0;
    usock_t* s = usock_new(family, type & ~(SOCK_NONBLOCK_F | SOCK_CLOEXEC_F), proto, &err);
    if (!s) return err;
    if (type & SOCK_NONBLOCK_F) usock_set_nonblock(s, 1);
    return sock_fd(p, s);
}

static int a_sock_bind(int fd, const void* sa, int len) {
    HOLD(h, fd);
#ifdef __x86_64__
    if (is_unix(h)) return len > 0 && !uok(sa, (size_t)len) ? -14 : kunix_bind(h, sa, len);
#endif
    usock_t* s = h && h->type == KF_SOCK ? h->sock : NULL;
    return s ? usock_bind(s, sa, len) : -88;            /* ENOTSOCK */
}

static int a_sock_listen(int fd, int backlog) {
    HOLD(h, fd);
#ifdef __x86_64__
    if (is_unix(h)) { kucred_t me = my_cred(cur()); return kunix_listen(h, backlog, &me); }
#endif
    usock_t* s = h && h->type == KF_SOCK ? h->sock : NULL;
    return s ? usock_listen(s, backlog) : -88;
}

/* until a pipe or a named socket changed (generation gen: before looking) */
static void unix_sleep(app_proc_t* p, uint32_t gen) {
    if (!p->daemon) kpipe_sleep(gen, 20);
    else if (kpipe_park(gen, 500) < 0) kpipe_sleep(gen, 500);
    breathe(p, 1);
}

/* open() of a named pipe (file idx): over when its other side is open too
 * (kernel/kfile.h), at once with KF_NONBLOCK in flags (mlibc passes it) */
static int fifo_open(app_proc_t* p, int idx, int flags) {
    kfile_t* k;
    int rc = kfifo_open(idx, (flags & (KF_READ | KF_WRITE) ? flags : KF_READ) & (KF_READ | KF_WRITE | KF_NONBLOCK), &k);
    if (rc) return rc;
    __attribute__((cleanup(unhold))) kfile_t* f = held(k);
    while (!(f->flags & KF_NONBLOCK)) {
        uint32_t gen = kpipe_generation();
        if (kfifo_met(f)) break;
        if (sig_waiting(p)) return -4;                  /* EINTR */
        unix_sleep(p, gen);
    }
    return fd_install(p, kfile_ref(f), 0, 0);
}

static int a_sock_accept(int fd, void* sa, int* len) {
    app_proc_t* p = cur();
    HOLD(h, fd);
    usock_t* s = h && h->type == KF_SOCK ? h->sock : NULL;
#ifdef __x86_64__
    int ux = p && is_unix(h);
#else
    int ux = 0;
#endif
    if (!p || (!s && !ux)) return -88;
    int bad = sa_room(&sa, &len);
    if (bad) return bad;
#ifdef __x86_64__
    if (ux) {
        kfile_t* c;
        uint32_t since = timer_ms();
        for (;;) {
            uint32_t gen = kpipe_generation();
            int e = 0;
            if ((c = kunix_accept(h, &e)) != NULL) break;
            if (e != -11 || (h->flags & KF_NONBLOCK)) return e;
            if (sig_waiting(p)) return -4;              /* EINTR */
            if (sock_nap(p, gen, h, 0, since)) return e;
        }
        if (len) kunix_name(c, 1, sa, len);
        return fd_install(p, c, 0, 0);
    }
#endif
    int err = 0;
    usock_t* n = usock_accept(s, sa, len, &err);
    return n ? sock_fd(p, n) : err;
}

static int a_sock_connect(int fd, const void* sa, int len) {
    HOLD(h, fd);
#ifdef __x86_64__
    if (is_unix(h)) {
        app_proc_t* p = cur();
        kucred_t me = my_cred(p);
        if (len > 0 && !uok(sa, (size_t)len)) return -14;
        uint32_t since = timer_ms();
        for (;;) {                                      /* (as many wait there as may: until one is taken) */
            uint32_t gen = kpipe_generation();
            int r = kunix_connect(h, sa, len, &me);
            if (r != -11 || (h->flags & KF_NONBLOCK)) return r;
            if (sig_waiting(p)) return -4;
            if (sock_nap(p, gen, h, 1, since)) return r;
        }
    }
#endif
    usock_t* s = h && h->type == KF_SOCK ? h->sock : NULL;
    return s ? usock_connect(s, sa, len) : -88;
}

static long a_sock_send(int fd, const void* buf, unsigned long len, int flags, const void* sa, int salen) {
    HOLD(h, fd);
    usock_t* s = h && h->type == KF_SOCK ? h->sock : NULL;
    if (!s) {
        if (is_msgs(h)) {
            int bad = sa_copy(&sa, salen);
            if (bad) return bad;
            return msgs_send(cur(), h, buf, len, NULL, 0, flags, sa, salen);
        }
        kfile_t* k = h && h->type == KF_PIPE && h->is_sock ? h : NULL;
        if (!k) return h && h->type == KF_UNIX ? -107 : -88;    /* ENOTCONN, ENOTSOCK */
        if (flags & 0x40) { long r = kpipe_write(k, buf, len); if (r == -32 && !(flags & 0x4000)) SIG_OR(cur()->sig_pending, 1ull << 12); return r; }   /* MSG_DONTWAIT; MSG_NOSIGNAL */
        return pipe_io(cur(), k, (void*)buf, len > 0x7FFFFFFFul ? 0x7FFFFFFFu : (uint32_t)len, 1);
    }
    int bad = sa_copy(&sa, salen);
    if (bad) return bad;
    return usock_send(s, buf, len > 0x7FFFFFFFul ? 0x7FFFFFFFu : (uint32_t)len, flags, sa, salen);
}

/* what a read of a socket pair's end would give, left there */
static long pair_peek(app_proc_t* p, kfile_t* k, void* buf, unsigned long len, int flags) {
    uint32_t since = timer_ms();
    for (;;) {
        uint32_t gen = kpipe_generation();
        long r = kpipe_peek(k, buf, len);
        if (r != -11 || (flags & 0x40) || (k->flags & KF_NONBLOCK)) return r;
        if (p->exit_req || p->kill_req || sig_waiting(p)) return -4;
        if (sock_nap(p, gen, k, 0, since)) return r;
    }
}

static long a_sock_recv(int fd, void* buf, unsigned long len, int flags, void* sa, int* salen) {
    HOLD(h, fd);
    usock_t* s = h && h->type == KF_SOCK ? h->sock : NULL;
    if (!s) {
        if (is_msgs(h)) {
            int bad = sa_room(&sa, &salen);
            if (bad) return bad;
            return msgs_recv(cur(), h, buf, len, flags, NULL, 0, NULL, NULL, sa, salen);
        }
        kfile_t* k = h && h->type == KF_PIPE && h->is_sock ? h : NULL;
        if (!k) return h && h->type == KF_UNIX ? -107 : -88;    /* ENOTCONN, ENOTSOCK */
        if (salen && (salen = (int*)call_copy(salen, sizeof(int)))) *salen = 0;
        if (len > 0x7FFFFFFFul) len = 0x7FFFFFFFul;
        if (flags & 2) return pair_peek(cur(), k, buf, len, flags);                   /* MSG_PEEK */
        unsigned long done = 0;
        do {
            long r = flags & 0x40 ? kpipe_read(k, (uint8_t*)buf + done, len - done)   /* MSG_DONTWAIT */
                                  : pipe_io(cur(), k, (uint8_t*)buf + done, len - done, 0);
            if (r <= 0) return done ? (long)done : r;
            done += (unsigned long)r;
        } while ((flags & 0x100) && done < len);                                      /* MSG_WAITALL */
        return (long)done;
    }
    int bad = sa_room(&sa, &salen);
    if (bad) return bad;
    return usock_recv(s, buf, len > 0x7FFFFFFFul ? 0x7FFFFFFFu : (uint32_t)len, flags, sa, salen);
}

static int a_memfd_create(const char* name, unsigned int flags) {
#ifdef __x86_64__
    app_proc_t* p = cur();
    if (!p) return -1;
    if (flags & ~(unsigned)(BANANA_MFD_CLOEXEC | 2)) return -22;        /* (2: MFD_ALLOW_SEALING) */
    kshm_t* s = kshm_new(name);
    if (s && !(flags & 2)) kshm_add_seals(s, KSHM_SEAL_SEAL);         /* (as Linux: no seals without it) */
    kfile_t* f = s ? kfile_new(KF_SHM, KF_READ | KF_WRITE) : NULL;
    if (!f) { kshm_put(s); return -12; }
    f->shm = s;
    return fd_install(p, f, 0, flags & BANANA_MFD_CLOEXEC);
#else
    (void)name; (void)flags;
    return -38;
#endif
}

#ifdef __x86_64__
static void** xt_get_file(int fi, uintptr_t off, uint32_t n);
static void xt_release(void** hold, uint32_t n);

/* a file mapped read-only (and private): its pages shared, copy-on-write,
 * with every process that maps the same pages of it - the libraries a
 * dynamic linker maps (docs/ABI.md, step 3) are in memory once. -19
 * (ENODEV): the caller reads it in itself. */
static long map_file_shared(app_proc_t* p, kfile_t* f, uintptr_t addr, unsigned long len, int prot, int flags,
                            unsigned long long off) {
    if (!(f->flags & KF_READ)) return -13;
    if ((off & 4095) || (addr & 4095)) return -22;
    if (prot & UVM_WRITE) return -19;               /* (a process with a memory budget: uvm_share_pages says no) */
    if (off >= 0x100000000ull) return -19;
    uint64_t span = ((uint64_t)len + 4095) & ~4095ull;
    if (span > (1ull << 30)) return -19;
    uint32_t n = (uint32_t)(span / 4096u);
    uintptr_t a = uvm_map(p->us, p->mem, addr, span, prot ? prot : UVM_READ, flags & UVM_FIXED);
    if (!a) return -12;
    void** pages = xt_get_file(f->fidx, (uintptr_t)off, n);
    int rc = pages ? uvm_share_pages(p->us, a, pages, n) : -1;
    if (pages) xt_release(pages, n);
    if (rc != 0) {
        uvm_unmap(p->us, p->mem, a, span);
        return rc == -2 ? -12 : -19;
    }
    return (long)a;
}
#endif

/* vm_map_fd's flags: MAP_FIXED, and MAP_SHARED (what is written there is the
 * file's; before, a file was mapped read-only and private only) */
#define MAP_FD_SHARED 2
static long a_vm_map_fd(void* addr, unsigned long len, int prot, int flags, int fd, unsigned long long off) {
#ifdef __x86_64__
    app_proc_t* p = cur();
    if (!p || !len) return -22;
    HOLD(f, fd);
    if (!f) return -9;
    /* a file mapped shared by who may write it, or while somebody else has it
     * mapped so: the very pages (kernel/fshare.c). Only to be read, by a
     * descriptor that may not write: its pages as they are now, copy-on-write */
    int shared = f->type == KF_SHM || (f->type == KF_FILE && (flags & MAP_FD_SHARED) && !p->web_restricted &&
                                       ((prot & UVM_WRITE) || (f->flags & KF_WRITE) || fshare_has(f->fidx)));
    if (f->type == KF_FILE && !shared) return map_file_shared(p, f, (uintptr_t)addr, len, prot, flags, off);
    if (!shared) return -19;                           /* ENODEV: the caller copies the file in */
    if (!(f->flags & KF_READ) || ((prot & UVM_WRITE) && !(f->flags & KF_WRITE))) return -13;
    if (prot & UVM_EXEC) return f->type == KF_SHM ? -1 : -19;     /* EPERM: no code from a memory file */
    if (f->type == KF_SHM && (prot & UVM_WRITE) && (kshm_seals(f->shm) & KSHM_SEAL_WRITE)) return -1;   /* EPERM: sealed */
    uintptr_t at = 0;
    if (flags & UVM_FIXED) {
        at = (uintptr_t)addr;
        if (!at || (at & 4095) || !in_uvm(at)) return -22;
        if (kshm_unmap(p->us, at, len) < 0) return -12;
        uvm_unmap(p->us, p->mem, at, len);
    }
    int ro = !(f->flags & KF_WRITE);
    if (f->type == KF_FILE) return fshare_map(p->us, f->fidx, at, off, len, prot, ro);
    if (off & 4095) return -22;
    uintptr_t a = kshm_map_past(f->shm, p->us, at, off, len, prot, ro);
    return a ? (long)a : -12;
#else
    (void)addr; (void)len; (void)prot; (void)flags; (void)fd; (void)off;
    return -38;
#endif
}

/* sendmsg / recvmsg with SCM_RIGHTS (version 39): a socket pair's, or an
 * AF_UNIX socket of messages. With FDS_NAMED in the flags fds is the
 * beginning of this: a message's address (ports/mlibc's sockets.cpp) */
#define FDS_NAMED 0x20000000
typedef struct { int fds[KFD_MAX]; int salen; uint8_t sa[128]; } fds_named_t;

static long a_fd_sendfds(int fd, const void* buf, unsigned long len, const int* fds, int nfds, int flags) {
    app_proc_t* p = cur();
    HOLD(h, fd);
    if (!h) return -9;
    int msgs = is_msgs(h);
    if (!msgs && (h->type != KF_PIPE || !h->is_sock)) return h->type == KF_SOCK ? -95 : h->type == KF_UNIX ? -107 : -88;   /* EOPNOTSUPP, ENOTCONN, ENOTSOCK */
    if (nfds < 0 || nfds > KFD_MAX || (!len && !msgs)) return -22;
    const fds_named_t* named = NULL;
    if (msgs && (flags & FDS_NAMED)) {
        named = (const fds_named_t*)call_copy(fds, sizeof(*named));
        if (!named || named->salen < 0 || named->salen > (int)sizeof(named->sa)) return -14;
        fds = named->fds;
    } else if (nfds && !(fds = (const int*)call_copy(fds, (size_t)nfds * sizeof(int)))) return -14;
    if (len > 0x7FFFFFFFul) len = 0x7FFFFFFFul;
    kfile_t* send[KFD_MAX];
    for (int i = 0; i < nfds; i++) {
        send[i] = fd_ref(p, fds[i]);
        if (!send[i]) { while (i--) kfile_put(send[i]); return -9; }
    }
    int wait = !(flags & 0x40) && !(h->flags & KF_NONBLOCK);       /* MSG_DONTWAIT */
    long r;
    if (msgs) {
        r = msgs_send(p, h, buf, len, send, nfds, flags, named ? named->sa : NULL, named ? named->salen : 0);
        if (r < 0) for (int i = 0; i < nfds; i++) kfile_put(send[i]);
        return r;
    }
    for (uint32_t since = timer_ms();;) {
        r = kpipe_write_fds(h, buf, len, send, nfds);
        uint32_t left = sock_left(h, 1, since), nap = p->daemon ? 500 : 20;
        if (r != -11 || !wait || !left) break;
        kpipe_wait(h, KF_POLLOUT, left < nap ? left : nap);
        breathe(p, 0);
    }
    if (r <= 0) {
        for (int i = 0; i < nfds; i++) kfile_put(send[i]);
        if (r == -32 && !(flags & 0x4000)) SIG_OR(p->sig_pending, 1ull << 12);   /* MSG_NOSIGNAL */
        return r;
    }
    if ((unsigned long)r < len && wait) {               /* the rest as a write */
        long more = pipe_io(p, h, (uint8_t*)buf + r, len - (unsigned long)r, 1);
        if (more > 0) r += more;
    }
    return r;
}

static long a_fd_recvfds(int fd, void* buf, unsigned long len, int* fds, int* nfds, int flags) {
    app_proc_t* p = cur();
    HOLD(h, fd);
    if (!h) return -9;
    int msgs = is_msgs(h);
    if (!msgs && (h->type != KF_PIPE || !h->is_sock)) return h->type == KF_SOCK ? -95 : h->type == KF_UNIX ? -107 : -88;
    if (!nfds) return -14;
    int cap = *nfds;
    if (cap < 0) return -22;
    if (cap > KFD_MAX) cap = KFD_MAX;
    fds_named_t* named = NULL;
    if (msgs && (flags & FDS_NAMED)) {
        named = (fds_named_t*)call_copy(fds, sizeof(*named));
        if (!named || named->salen < 0 || named->salen > (int)sizeof(named->sa)) return -14;
        fds = named->fds;
    } else if (cap && !(fds = (int*)call_copy(fds, (size_t)cap * sizeof(int)))) return -14;
    if (len > 0x7FFFFFFFul) len = 0x7FFFFFFFul;
    int wait = !(flags & 0x40) && !(h->flags & KF_NONBLOCK);
    kfile_t* got[KFD_MAX];
    int ng = 0, trunc = 0;
    long r;
    if (msgs) {
        r = msgs_recv(p, h, buf, len, flags, got, cap, &ng, &trunc, named ? named->sa : NULL, named ? &named->salen : NULL);
        if (r < 0) return r;
    } else if (flags & 2) r = pair_peek(p, h, buf, len, flags);    /* MSG_PEEK: its descriptors not looked at */
    else for (uint32_t since = timer_ms();;) {
        r = kpipe_read_fds(h, buf, len, got, cap, &ng, &trunc);
        uint32_t left = sock_left(h, 0, since), nap = p->daemon ? 500 : 20;
        if (r != -11 || !wait || !left) break;
        if (p->exit_req || p->kill_req) return -4;     /* EINTR */
        if (sig_waiting(p)) return CUT_READ;
        kpipe_wait(h, KF_POLLIN, left < nap ? left : nap);
        breathe(p, 0);
    }
    int out = 0;
    for (int i = 0; i < ng; i++) {
        int x = fd_install(p, got[i], 0, (flags & 0x40000000) != 0);   /* MSG_CMSG_CLOEXEC */
        if (x < 0) { trunc = 1; continue; }            /* (EMFILE: let go there) */
        fds[out++] = x;
    }
    *nfds = out | (trunc ? BANANA_FDS_TRUNC : 0);
    return r;
}

static int a_sock_shutdown(int fd, int how) {
    HOLD(h, fd);
    usock_t* s = h && h->type == KF_SOCK ? h->sock : NULL;
    if (!s && h && h->type == KF_PIPE) return kpipe_shutdown(h, how);
#ifdef __x86_64__
    if (h && h->type == KF_UNIX) return kunix_shutdown(h, how);
#endif
    return s ? usock_shutdown(s, how) : -88;
}

static int a_sock_opt(int fd, int set, int level, int name, void* val, int* len) {
    HOLD(h, fd);
    if (!h) return -9;                                 /* EBADF */
    if (!len || !(len = (int*)call_copy(len, sizeof(int))) || *len < 0) return -14;
    if (*len > 1024) *len = 1024;                      /* (no option has that much) */
    if (val && *len && !(val = call_copy(val, (size_t)*len))) return -14;
    usock_t* s = h && h->type == KF_SOCK ? h->sock : NULL;
#ifdef __x86_64__
    if (is_unix(h)) return kunix_opt(h, set, level, name, val, len);
#endif
    if (!s) return -88;                                /* ENOTSOCK */
    return usock_opt(s, set, level, name, val, len);
}

static int a_sock_name(int fd, int peer, void* sa, int* len) {
    HOLD(h, fd);
    if (!h) return -9;                                 /* EBADF */
    int bad = !len ? -14 : sa_room(&sa, &len);
    if (!bad && *len < 0) bad = -14;
    if (bad) return bad;
    usock_t* s = h && h->type == KF_SOCK ? h->sock : NULL;
#ifdef __x86_64__
    if (is_unix(h)) return kunix_name(h, peer, sa, len);
#endif
    if (!s) return -88;                                /* ENOTSOCK */
    return usock_name(s, peer, sa, len);
}

/* op 1: non-blocking on (arg 1) / off; 2: is it?; 3: bytes waiting (FIONREAD) */
static int a_sock_ctl(int fd, int op, int arg) {
    HOLD(h, fd);
    usock_t* s = h && h->type == KF_SOCK ? h->sock : NULL;
    if (!s) {                                           /* a pipe or socket pair: the same, on its description */
        kfile_t* k = h;
        if (!k || (k->type != KF_PIPE && k->type != KF_UNIX)) return -88;
        if (op == 1) { if (arg) k->flags |= KF_NONBLOCK; else k->flags &= ~KF_NONBLOCK; return 0; }
        if (op == 2) return (k->flags & KF_NONBLOCK) != 0;
#ifdef __x86_64__
        if (op == 3 && k->type == KF_UNIX) return kunix_nread(k);
#endif
        if (op == 3) return kpipe_nread(k);
        return -22;
    }
    if (op == 1) { usock_set_nonblock(s, arg); return 0; }
    if (op == 2) return usock_nonblock(s);
    if (op == 3) return usock_nread(s);
    return -22;
}

/* poll(): struct pollfd { int fd; short events, revents; } x n; how many
 * are ready, 0 after timeout_ms (-1: no limit) */
typedef struct { int fd; short events, revents; } apollfd_t;
static int sig_waiting(app_proc_t* p);
#define APOLLIN   0x1
#define APOLLOUT  0x4
#define APOLLNVAL 0x20

static int poll_waiter(app_proc_t* p, volatile int* word);
static void poll_waiter_gone(int slot);

/* a word a thread waits on, where the program has it (never a copy: it is
 * its place that says who is woken) */
static int word_now(const volatile int* word) {
    uintptr_t w = user_open();
    int v = *word;
    user_close(w);
    return v;
}

/* word: it ends (0) once *word is no longer val too, looked at after the
 * descriptors and once more as it falls asleep: a_wake(word) ends the sleep */
static int poll_fds(void* fds, int n, int timeout_ms, volatile int* word, int val) {
    app_proc_t* p = cur();
    if (!p || n < 0 || n > 4096 || (n && !(fds = call_copy(fds, (size_t)n * sizeof(apollfd_t))))) return -22;
    apollfd_t* pf = (apollfd_t*)fds;
    uint32_t start = timer_ms();
    for (;;) {
        int ready = 0, socks = 0;
        uint32_t gen = kpipe_generation();
        for (int i = 0; i < n; i++) {
            int fd = pf[i].fd, ev = pf[i].events, r = 0;
            if (fd < 0) { pf[i].revents = 0; continue; }
            kfile_t* f = fd_ref(p, fd);
            if (!f) r = APOLLNVAL;
            else if (f->type == KF_CONS) r = ((f->flags & KF_READ) && p->kq_head != p->kq_tail ? APOLLIN : 0) | APOLLOUT;
            else if (f->type == KF_SOCK) { r = usock_poll(f->sock, ev); socks = 1; }
            else if (f->type == KF_PIPE) r = kpipe_poll(f, ev);
#ifdef __x86_64__
            else if (f->type == KF_UNIX) r = kunix_poll(f, ev);
#endif
            else if (f->type == KF_PTM || f->type == KF_PTS) r = pty_poll(f->pty, f->type == KF_PTM, ev);
#ifdef __x86_64__
            else if (f->type == KF_PHONE) {
                int h = adbdev_of(f->dev), in = h < 0 ? -1 : adbdev_ready(h);
                r = in < 0 ? KF_POLLERR | KF_POLLHUP : APOLLOUT | (in ? APOLLIN : 0);
            }
            else if (f->type == KF_DHCP) r = APOLLOUT | (dhcpdev_news() ? APOLLIN : 0);
            else if (f->type == KF_REPO) r = APOLLOUT | (repodev_news() ? APOLLIN : 0);
            else if (f->type == KF_FETCH) r = APOLLOUT | (fetchdev_news(f->dev) ? APOLLIN : 0);
            else if (f->type == KF_WEB) r = APOLLOUT | (webdev_news(f->dev) ? APOLLIN : 0);
            else if (f->type == KF_MQ) { int k = kmq_ready(f->mq); r = (k & 1 ? APOLLIN : 0) | (k & 2 ? APOLLOUT : 0); }
#endif
            else r = APOLLIN | APOLLOUT;                 /* (a file is always ready) */
            kfile_put(f);
            r &= ev | KF_POLLERR | KF_POLLHUP | APOLLNVAL;
            pf[i].revents = (short)r;
            if (r) ready++;
        }
        if (ready || !timeout_ms) return ready;
        if (word && word_now(word) != val) return 0;
        if (timeout_ms > 0 && timer_ms() - start >= (uint32_t)timeout_ms) return 0;
        if (sig_waiting(p)) return -4;                   /* EINTR, as Linux (even with SA_RESTART) */
        /* (a timeout due sooner: then). A service sleeps until woken: a
         * pipe, a socket (net_wake_waiters moves the pipes' generation
         * too) or a signal (proc_wake) - 500 ms at most */
        uint32_t nap = p->daemon ? 500 : 10;
        if (timeout_ms > 0) {
            uint32_t gone = timer_ms() - start;
            if ((uint32_t)timeout_ms - gone < nap) nap = (uint32_t)timeout_ms - gone;
            if (!nap) nap = 1;
        }
        int slot = word ? poll_waiter(p, word) : -1;
        if (word && word_now(word) != val) { poll_waiter_gone(slot); return 0; }
        if (word && slot < 0 && nap > 10) nap = 10;      /* (no wake can find it) */
        if (p->daemon) { if (kpipe_park(gen, (int)nap) < 0) kpipe_sleep(gen, nap); }
        else if (socks) net_wait_gen(gen, nap);          /* (what came in since it looked ends it at once) */
        else kpipe_sleep(gen, nap);                      /* (a pipe's other end wakes it) */
        poll_waiter_gone(slot);
        breathe(p, 1);
    }
}

static int a_poll(void* fds, int n, int timeout_ms) { return poll_fds(fds, n, timeout_ms, NULL, 0); }
static int a_poll_word(void* fds, int n, int timeout_ms, volatile int* word, int val) { return word ? poll_fds(fds, n, timeout_ms, word, val) : -14; }

/* a host name (or a dotted address, or localhost): its IPv4 address in
 * ip[4] (network order); 0, or -1 if it could not be found */
static int a_resolve(const char* name, unsigned char* ip) {
    if (!name || !(ip = (unsigned char*)call_copy(ip, 4))) return -1;
    ip4_t a = 0;
    if (dns_resolve(name, &a, 5000) != NET_OK) return -1;   /* (dotted and localhost too) */
    ip[0] = (unsigned char)(a >> 24); ip[1] = (unsigned char)(a >> 16);
    ip[2] = (unsigned char)(a >> 8);  ip[3] = (unsigned char)a;
    return 0;
}

static int a_remove(const char* path) {
    if (!path || !*path) return -1;
    if (fs_find_file(path) >= 0) { fs_delete(path, 0); return fs_find_file(path) >= 0 ? -1 : 0; }
    if (fs_find_dir(path) < 0) return -1;
    int d[1], f[1];
    if (fs_list_dirs(path, d, 1) > 0 || fs_list_files(path, f, 1) > 0) return -1;   /* not empty */
    fs_delete(path, 1);
    return fs_find_dir(path) >= 0 ? -1 : 0;
}

static int a_mkdir(const char* path) {
    if (!path || !*path) return path ? -2 : -14;
    if (fs_name_used(path)) return -17;                                   /* EEXIST */
    if (fs_mkdir(path) >= 0) return 0;
    return fs_perm_error() ? perm_errno() : fs_name_used(path) ? -17 : not_there(path, -2);     /* (another program's, just now) */
}
static int a_rename(const char* a, const char* b) { return a && b ? fs_rename(a, b) : -14; }

static int a_stat(const char* path, banana_stat_t* st) {
    if (!path || !st) return -1;
    app_proc_t* sp = cur();
    if (sp && sp->web_restricted && (sp->web_restricted != 2 || !gpu_path_ok(path, 0))) return -1;
    {
        char pp[FS_PATH_LEN];
        if (procfs_path(path, pp, sizeof(pp))) {
            int k = confine_proc(sp, pp, 0) ? procfs_kind(pp) : 0;
            if (!k) return -1;
            st->size = 0;
            st->is_dir = k != 1;
            return 0;
        }
    }
    int f = fs_find_file(path);
    if (f >= 0 && !fs_access_entry(0, f, 0)) return -1;
    if (f >= 0) { st->size = fs_file_info(f)->size; st->is_dir = 0; return 0; }
    if ((f = fs_find_dir(path)) >= 0 && fs_access_entry(1, f, 0)) { st->size = 0; st->is_dir = 1; return 0; }
    return -1;
}

/* ── Unix files (version 28) ───────────────────────────────────────── */

/* why the last fs call failed for path: -EACCES, -ENOTDIR or -ENOENT */
static int fs_errno(const char* path) { return fs_perm_error() ? perm_errno() : not_there(path, -2); }

/* Dates are UTC seconds. A library that knows of it asks for nanoseconds too,
 * with this in atime before the call: they are above the seconds' 32 bits
 * then (fs.h's FS_TIME; setting a date takes them always) */
#define USTAT_NS 0x4E616E6F54696D65LL                    /* "NanoTime" */
/* The same in ctime, for its nanoseconds; this in dev: when it was made, above
 * dev's 32 bits */
#define USTAT_BORN 0x426F726E54696D65ull                 /* "BornTime" */

static void ustat_fill(banana_ustat_t* u, const fs_stat_t* st) {
    int fine = u->atime == USTAT_NS, cfine = u->ctime == USTAT_NS, born = u->dev == USTAT_BORN;
    memset(u, 0, sizeof(*u));
    u->mode = st->mode;
    u->uid = st->uid;
    u->gid = st->gid;
    /* (a FAT / exFAT stick has no owners: it is whoever asks - as fs/fs.c lets them write it) */
    const fs_cred_t* c = fs_cred_current();
    if (st->mnt && c && !fsdisk_image_mount(st->mnt)) { u->uid = c->uid; u->gid = c->gid; }
    u->nlink = st->is_dir ? 2 : st->nlink;       /* (0: deleted, and still open) */
    u->size = st->size;
    u->ino = st->is_dir ? (uint64_t)st->index * 2 + 1 : (uint64_t)st->ino * 2 + 2;
    u->dev = (uint64_t)st->mnt + 1;
    if (born) u->dev |= (uint64_t)st->btime << 32;
    u->atime = fine ? (long long)FS_TIME(st->atime, st->ans) : st->atime;
    u->mtime = fine ? (long long)FS_TIME(st->mtime, st->mns) : st->mtime;
    u->ctime = cfine ? (long long)FS_TIME(st->ctime, st->cns) : st->ctime;
}

/* the terminal a path names (/dev/pts/N; the consoles: tty1..6, tty0, ttyS0), NULL: none */
static pty_t* dev_pty(const char* path) {
    if (!path || strncmp(path, "/dev/", 5)) return NULL;
    const char* n = path + 5;
    if (!strncmp(n, "pts/", 4) && n[4] >= '0' && n[4] <= '9') {
        int idx = 0;
        for (const char* c = n + 4; *c; c++) {
            if (*c < '0' || *c > '9' || idx > 1000000) return NULL;
            idx = idx * 10 + (*c - '0');
        }
        return pty_find(idx);
    }
#ifdef __x86_64__
    if (!strncmp(n, "tty", 3) && n[3]) return vcons_tty(n);
#endif
    return NULL;
}

/* its stat: whose it is, when something was typed (atime) and written (mtime) */
static void pty_ustat(banana_ustat_t* u, pty_t* t) {
    pty_who_t w;
    pty_who(t, &w);
    int m = vcons_minor(t);
    uint32_t now = rtc_now_utc();
    fs_stat_t st;
    memset(&st, 0, sizeof(st));
    st.mode = 0020000u | w.mode;
    st.uid = w.uid;
    st.gid = w.gid;
    st.nlink = 1;
    st.atime = now - w.in_ms / 1000u;
    st.mtime = st.ctime = now - w.out_ms / 1000u;
    ustat_fill(u, &st);
    u->ino = 1000u + (m ? (4u << 8) | (unsigned)m : (136u << 8) | (unsigned)pty_index(t));
    u->dev = 5;
}

/* chmod and chown of one: 0, or -errno */
static int pty_give(pty_t* t, uint32_t uid, uint32_t gid, uint32_t mode) {
    app_proc_t* p = cur();
    pty_who_t w;
    pty_who(t, &w);
    if (!p || (p->cred.uid != UID_ROOT && (p->cred.uid != w.uid || (uid != ~0u && uid != w.uid) || (gid != ~0u && gid != w.gid && gid != p->cred.gid)))) return -1;
    pty_set_who(t, uid, gid, mode);
    return 0;
}

/* a /proc entry's stat: kind 1 a file, 2 a folder, 3 a link */
static void proc_ustat(banana_ustat_t* u, const char* pp, int kind, uint32_t size) {
    memset(u, 0, sizeof(*u));
    u->mode = kind == 2 ? (procfs_fd(pp, NULL) ? 0040500u : 0040555u) : procfs_fd(pp, NULL) ? 0120700u : kind == 3 ? 0120777u : procfs_writable(pp) == 2 ? 0100666u : procfs_writable(pp) ? 0100644u : procfs_environ(pp) ? 0100400u : 0100444u;
    u->nlink = kind == 2 ? 2 : 1;
    u->size = size;
    uint32_t h = 5381;
    for (const char* c = pp; *c; c++) h = h * 33 + (uint8_t)*c;
    u->ino = h;
    u->dev = 0xFFFEu;                                  /* (a filesystem of its own) */
    u->atime = u->mtime = u->ctime = rtc_now_utc();
    procfs_owner(pp, &u->uid, &u->gid);
}

#ifdef __x86_64__
/* /dev/shm: the shared memory that has a name (kernel/fshare.c) */
#define SHM_DEV 0xFFFDu
/* what path names there ("": the folder), NULL: not there */
static const char* shm_name(const char* path) {
    if (strncmp(path, "/dev/shm", 8) || (path[8] && path[8] != '/')) return NULL;
    const char* c = path + 8;
    while (*c == '/' || (*c == '.' && (!c[1] || c[1] == '/'))) c++;
    return c;
}
static void shm_dir_stat(banana_ustat_t* u) {
    memset(u, 0, sizeof(*u));
    u->mode = 0041777u;
    u->nlink = 2;
    u->ino = 1;
    u->dev = SHM_DEV;
    u->atime = u->mtime = u->ctime = rtc_now_utc();
}
static void shm_stat(banana_ustat_t* u, const shmname_t* st) {
    memset(u, 0, sizeof(*u));
    u->mode = 0100000u | st->mode;
    u->uid = st->uid;
    u->gid = st->gid;
    u->nlink = 1;
    u->size = st->size;
    u->ino = kf_ino(st->s);
    u->dev = SHM_DEV;
    u->atime = u->mtime = u->ctime = st->mtime;
}
#endif

static int a_fs_fdstat(int fd, banana_ustat_t* u);
static int a_fs_ustat(const char* path, int follow, banana_ustat_t* u) {
    if (!path || !u || !uok(u, sizeof(*u))) return -14;
#ifdef __x86_64__
    const char* sn = shm_name(path);
    if (sn && !confine_dev(cur(), "/dev/shm", 4)) return -13;
    if (sn && !*sn) { shm_dir_stat(u); return 0; }
    if (sn && !strcmp(sn, "..")) return a_fs_ustat("/dev", 1, u);
    if (sn) {
        shmname_t st;
        int rc = shmname_stat(sn, &st);
        if (rc) return rc;
        shm_stat(u, &st);
        return 0;
    }
#endif
    {
        char pp[FS_PATH_LEN];
        if (procfs_path(path, pp, sizeof(pp))) {
            int k = procfs_kind(pp);
            if (!confine_proc(cur(), pp, 0)) return -13;
            if (k == 3 && follow) {
                char t[FS_PATH_LEN], full[FS_PATH_LEN];
                int fd;
                if (proc_hidden(pp)) return -13;
                if (cur() && procfs_fd(pp, &fd) == cur()->seq && a_fs_fdstat(fd, u) == 0) return 0;
                if (procfs_link(pp, t, sizeof(t)) < 0) return -2;
                if (t[0] == '/') return a_fs_ustat(t, 1, u);
                if (procfs_fd(pp, NULL)) return -2;
                ksnprintf(full, sizeof(full), "/proc/%s", t);
                k = procfs_kind(full);
                if (!k) return -2;
                proc_ustat(u, full, k, 0);
                return 0;
            }
            if (!k) return -2;
            proc_ustat(u, pp, k, 0);                   /* (size 0, as Linux says: read to the end) */
            return 0;
        }
    }
    pty_t* tty = dev_pty(path);
    if (tty) { pty_ustat(u, tty); return 0; }
    fs_stat_t st;
    if (fs_stat(path, follow, &st) != 0) return not_there(path, -2);
    if (!fs_access_entry(st.is_dir, st.index, 0)) return -13;     /* (a folder on the way not searchable) */
    ustat_fill(u, &st);
    return 0;
}

/* the file a description is open on: its own, or a named pipe's; -1 none */
static int kf_fidx(const kfile_t* h) { return h->type == KF_FILE ? h->fidx : kfifo_file(h); }

static int a_fs_fdstat(int fd, banana_ustat_t* u) {
    if (!u || !uok(u, sizeof(*u))) return -14;
    HOLD(h, fd);
    if (!h) return -9;
    if (h->type == KF_MEM) { proc_ustat(u, "mem", 1, h->mem_len); u->ino = kf_ino(h); return 0; }
#ifdef __x86_64__
    if (h->type == KF_MQ) {
        fs_stat_t qs;
        memset(&qs, 0, sizeof(qs));
        kmq_stat(h->mq, &qs);
        ustat_fill(u, &qs);
        u->ino = kf_ino(h->mq);
        return 0;
    }
    if (h->type == KF_SHM) {                           /* (a memory file: a file of its own, the caller's) */
        shmname_t st;
        if (shmname_of(h->shm, &st)) { shm_stat(u, &st); return 0; }
        proc_ustat(u, "memfd", 1, (uint32_t)kshm_size(h->shm));
        u->mode = 0100600u;
        u->uid = cur() ? cur()->cred.uid : 0;
        u->gid = cur() ? cur()->cred.gid : 0;
        u->ino = kf_ino(h->shm);
        u->size = kshm_size(h->shm);
        return 0;
    }
#endif
    if (h->type == KF_DIR && h->path && !strncmp(h->path, "/proc", 5) && (h->path[5] == 0 || h->path[5] == '/')) {
        proc_ustat(u, h->path, 2, 0);
        return 0;
    }
#ifdef __x86_64__
    if (h->type == KF_DIR && !strcmp(h->path, "/dev/shm")) { shm_dir_stat(u); return 0; }
#endif
    if (h->type == KF_DIR) {
        fs_stat_t ds;
        if (fs_stat(h->path, 1, &ds) != 0) return -2;
        ustat_fill(u, &ds);
        return 0;
    }
    int fidx = kf_fidx(h);
    fs_file_t* ff = fidx >= 0 ? fs_file_info(fidx) : NULL;
    if (!ff) return -9;
    fs_stat_t st;
    memset(&st, 0, sizeof(st));
    st.index = fidx;
    st.nlink = fs_nlink(fidx);
    st.ino = fidx;
    for (int j = ff->lnext; j >= 0 && j != fidx; j = fs_file_info(j)->lnext) if (j < st.ino) st.ino = j;
    st.mode = fs_file_mode(fidx);
    st.uid = ff->uid;
    st.gid = ff->gid;
    st.size = ff->size;
    st.atime = ff->atime;
    st.mtime = ff->mtime;
    st.ctime = ff->ctime;
    st.ans = ff->ans;
    st.mns = ff->mns;
    st.cns = ff->cns;
    st.btime = ff->btime;
    st.mnt = ff->mnt;
    ustat_fill(u, &st);
    return 0;
}

static int a_fs_chmod(const char* path, unsigned int mode) {
    if (!path) return -14;
    pty_t* tty = dev_pty(path);
    if (tty) return pty_give(tty, ~0u, ~0u, mode);
    if (fs_chmod(path, mode & 07777u) == 0) return 0;
    if (fs_perm_errno() == -30) return -30;
    fs_stat_t st;
    return fs_stat(path, 1, &st) != 0 ? not_there(path, -2) : !fs_access_entry(st.is_dir, st.index, 0) ? -13 : -1;     /* (not its owner, FAT: no modes - EPERM) */
}

static int a_fs_chown(const char* path, int uid, int gid) {
    if (!path) return -14;
    pty_t* tty = dev_pty(path);
    if (tty) return pty_give(tty, (uint32_t)uid, (uint32_t)gid, ~0u);
    if (fs_chown(path, uid, gid) == 0) return 0;
    if (fs_perm_errno() == -30) return -30;
    fs_stat_t st;
    return fs_stat(path, 1, &st) != 0 ? not_there(path, -2) : !fs_access_entry(st.is_dir, st.index, 0) ? -13 : -1;
}

static int a_fs_symlink(const char* target, const char* linkpath) {
    if (!target || !linkpath) return -14;
    if (!*target || !*linkpath) return -2;
    if (fs_name_used(linkpath)) return -17;                               /* EEXIST */
    if (fs_symlink(target, linkpath) >= 0) return 0;
    if (fs_io_error() == 2) return -1;                                    /* (that volume has none) */
    return fs_perm_error() ? perm_errno() : fs_name_used(linkpath) ? -17 : fs_io_error() ? -5 : not_there(linkpath, -2);
}

static int a_fs_readlink(const char* path, char* buf, int cap) {
    if (!path || !buf || cap <= 0 || !uok(buf, (size_t)cap)) return -14;
    {
        char pp[FS_PATH_LEN], t[FS_PATH_LEN];
        if (procfs_path(path, pp, sizeof(pp))) {
            if (proc_hidden(pp) || !confine_proc(cur(), pp, 4)) return -13;
            int k = procfs_kind(pp);
            if (!k) return -2;
            if (k != 3) return -22;
            int n = procfs_link(pp, t, sizeof(t));
            if (n < 0) return -2;
            if (n > cap) n = cap;
            memcpy(buf, t, (size_t)n);
            return n;
        }
    }
    fs_stat_t st;
    if (fs_stat(path, 0, &st) != 0) return not_there(path, -2);
    if (!fs_access_entry(st.is_dir, st.index, 0)) return -13;
    if (!st.is_link) return -22;                                          /* EINVAL: not a link */
    char t[FS_PATH_LEN];
    int n = fs_readlink(path, t, sizeof(t));
    if (n < 0) return -5;
    if (n > cap) n = cap;                                                 /* (cut, as readlink does) */
    memcpy(buf, t, (size_t)n);
    return n;
}

/* (version 29) -1 now, -2 as it is; else FS_TIME */
static uint64_t utime_of(long long t) { return t == -2 ? ~0u : t < 0 ? fs_time_now() : FS_TIME_NS((uint64_t)t) < 1000000000u ? (uint64_t)t : FS_TIME_S(t); }

static int a_fs_utime(const char* path, int follow, long long mtime) {
    if (!path) return -14;
    int rc = fs_utime(path, follow, ~0u, utime_of(mtime < 0 ? -1 : mtime), mtime < 0);
    return rc == 0 ? 0 : rc == -2 ? -1 : fs_errno(path);
}

/* ── timers (version 30): a process's alarm, a kernel task sends the signal ── */
static int g_alarm_task = -1;
static void proc_signal(app_proc_t* t, int sig);

/* RLIMIT_CPU: SIGXCPU each second past the limit, SIGKILL at the most it may be */
static uint64_t proc_cpu_us(app_proc_t* p);
static void cpu_limit(app_proc_t* t) {
    uint64_t s = proc_cpu_us(t) / 1000000u;
    if (s >= t->lim[LIM_CPU][1]) { proc_signal(t, 9); return; }
    if (s < (t->lim[LIM_CPU][0] ? t->lim[LIM_CPU][0] : 1) || (uint32_t)s == t->cpu_told) return;
    t->cpu_told = (uint32_t)s;
    proc_signal(t, 24);
}

#ifdef __x86_64__
static uint64_t proc_cpu_ns(int pid) { app_proc_t* t = proc_by_pid(pid); return t ? proc_cpu_us(t) * 1000u : 0; }
static void timer_fire(int pid, int thread, const sigq_info_t* i) {
    app_proc_t* t = proc_by_pid(pid);
    if (t && proc_send(t, thread, i) < 0) ktimer_taken(pid, i->status);
}
#endif
static void alarm_entry(void) {
    for (;;) {
        uint32_t now = timer_ms(), nap = 1000;
        for (int i = 0; i < APP_MAX; i++) {
            app_proc_t* t = &g_procs[i];
            if (!t->used || t->zombie) continue;
            if (t->lim_set && t->lim[LIM_CPU][0] != LIM_NONE) { cpu_limit(t); if (nap > 50) nap = 50; }
            if (!t->alarm_at) continue;
            if ((int32_t)(now - t->alarm_at) < 0) { if (t->alarm_at - now < nap) nap = t->alarm_at - now; continue; }
            int sig = t->alarm_sig;
            if (t->alarm_every) {
                t->alarm_at += t->alarm_every;
                if ((int32_t)(now - t->alarm_at) >= 0) t->alarm_at = now + t->alarm_every;   /* (missed ones: not piled up) */
                if (!t->alarm_at) t->alarm_at = 1;
                if (t->alarm_at - now < nap) nap = t->alarm_at - now;
            } else t->alarm_at = 0;
            proc_signal(t, sig);
        }
#ifdef __x86_64__
        uint64_t next = ktimer_run(timer_fire, proc_cpu_ns);
        if (next / 1000000u < nap) nap = (uint32_t)((next + 999999u) / 1000000u);
#endif
        task_sleep_ms(nap ? nap : 1);
    }
}
/* one was set: the task looks again */
static void alarms_changed(void) {
    if (g_alarm_task < 0) g_alarm_task = task_create("alarms", alarm_entry);
    else task_wake(g_alarm_task);
}

/* value_us: from now (0: disarm, -1: only tell), interval_us: then every (0: once); old: what
 * was left and its interval (microseconds) */
static int a_proc_alarm(int sig, long long value_us, long long interval_us, long long* old) {
    app_proc_t* p = cur();
    /* no signal, sig -1: the time (UTC) in ns, in old[0] - one clock for all
     * programs (mlibc's clock_gettime; systems before this one: EINVAL) */
    if (sig == -1 && old) { old[0] = (long long)rtc_now_utc_ns_near(); old[1] = 0; return old[0] ? 0 : -5; }
    if (!p || sig < 1 || sig > 64 || value_us < -1 || interval_us < 0) return -22;
    uint32_t now = timer_ms();
    if (old) {
        old[0] = p->alarm_at && (int32_t)(p->alarm_at - now) > 0 ? (long long)(p->alarm_at - now) * 1000 : p->alarm_at ? 1 : 0;
        old[1] = (long long)p->alarm_every * 1000;
    }
    if (value_us == -1) return 0;                       /* (only asked) */
    if (!value_us) { p->alarm_at = 0; p->alarm_every = 0; return 0; }
    uint64_t ms = (uint64_t)(value_us + 999) / 1000, every = (uint64_t)(interval_us + 999) / 1000;
    if (ms > 0x7FFFFFFFull) ms = 0x7FFFFFFFull;
    if (every > 0x7FFFFFFFull) every = 0x7FFFFFFFull;
    p->alarm_sig = sig;
    p->alarm_every = (uint32_t)every;
    p->alarm_at = now + (uint32_t)ms;
    if (!p->alarm_at) p->alarm_at = 1;
    alarms_changed();
    return 0;
}

static int a_fs_utimes(const char* path, int follow, long long atime, long long mtime) {
    if (!path) return -14;
    int rc = fs_utime(path, follow, utime_of(atime), utime_of(mtime), atime == -1 && mtime == -1);
    return rc == 0 ? 0 : rc == -2 ? -1 : fs_errno(path);                  /* (EPERM: only its owner) */
}

static int a_fs_link(const char* oldpath, const char* newpath) {
    if (!oldpath || !newpath) return -14;
    int rc = fs_link(oldpath, newpath);
    return rc >= 0 ? 0 : rc == -2 ? not_there(oldpath, not_there(newpath, -2)) : rc;
}

static int a_fs_unlink(const char* path, int dir) {
    if (!path || !*path) return -2;
#ifdef __x86_64__
    const char* sn = shm_name(path);
    if (sn && !confine_dev(cur(), "/dev/shm", 6)) return -13;
    if (sn && *sn) return dir ? -20 : cur() ? shmname_unlink(sn, cur()->cred.uid) : -1;
#endif
    fs_stat_t st;
    char p[FS_PATH_LEN];                                                  /* (a slash at the end: not through a link) */
    kstrlcpy(p, path, sizeof(p));
    size_t n = strlen(p), whole = n;
    while (n > 1 && p[n - 1] == '/') p[--n] = 0;
    path = p;
    if (fs_stat(path, 0, &st) != 0) return not_there(path, -2);
    const char* leaf = strrchr(p, '/');
    leaf = leaf ? leaf + 1 : p;
    if (dir) {
        if (!st.is_dir) return -20;                                       /* ENOTDIR */
        if (!strcmp(leaf, "..")) return -39;
        if (!*leaf || !strcmp(leaf, ".")) return *leaf ? -22 : -16;       /* EINVAL, EBUSY (/) */
        int d[1], f[1];
        if (fs_list_dirs(path, d, 1) > 0 || fs_list_files(path, f, 1) > 0) return -39;   /* ENOTEMPTY */
        return fs_rmdir(path);
    } else {
        if (st.is_dir) return -21;                                        /* EISDIR */
        if (n < whole) return -20;                                        /* ("file/") */
        fs_delete(path, 0);
    }
    fs_stat_t again;
    if (fs_stat(path, 0, &again) == 0) return fs_perm_error() ? perm_errno() : -16; /* (EBUSY: still there) */
    return 0;
}

/* a folder descriptor's path (a file's too): its length */
static int a_fs_fdpath(int fd, char* buf, int cap) {
    if (!buf || cap <= 0 || !uok(buf, (size_t)cap)) return -14;
    HOLD(h, fd);
    if (!h) return -9;
    char t[FS_PATH_LEN];
    if (h->type == KF_DIR) kstrlcpy(t, h->path, sizeof(t));
    else if (h->type == KF_FILE) fs_file_path(h->fidx, t, sizeof(t));
    else return -20;                                                      /* ENOTDIR */
    int n = (int)strlen(t);
    if (n >= cap) return -34;                                             /* ERANGE */
    memcpy(buf, t, (size_t)n + 1);
    return n;
}

/* one entry of a folder, laid out as Linux's getdents64 does */
typedef struct {
    uint64_t ino;
    int64_t  off;                  /* where the next one starts */
    uint16_t len;                  /* this one, name and all: a multiple of 8 */
    uint8_t  type;                 /* the mode's type bits, >> 12 (DT_*) */
    char     name[];
} __attribute__((packed)) kdirent_t;

static uint32_t dent_put(char* at, uint32_t pos, const char* name, uint64_t ino, uint32_t type) {
    uint32_t n = (uint32_t)strlen(name), len = (uint32_t)(sizeof(kdirent_t) + n + 1 + 7) & ~7u;
    if (at) {
        kdirent_t* e = (kdirent_t*)(at + pos);
        memset(e, 0, len);
        e->ino = ino;
        e->off = pos + len;
        e->len = (uint16_t)len;
        e->type = (uint8_t)type;
        memcpy(e->name, name, n + 1);
    }
    return pos + len;
}

/* all of an open folder's entries, into f->mem: what is made or deleted while
 * a program goes through them moves none of them. 0 or -errno */
static int dir_read_in(kfile_t* f) {
    uint32_t need = 0;
    char* at = NULL;
    if (!strncmp(f->path, "/proc", 5) && (!f->path[5] || f->path[5] == '/')) {
        char pp[FS_PATH_LEN], nm[256];
        for (int pass = 0; pass < 2; pass++) {
            banana_ustat_t u;
            proc_ustat(&u, f->path, 2, 0);
            uint32_t pos = dent_put(at, dent_put(at, 0, ".", u.ino, 4), "..", 1, 4);
            int is_dir;
            for (int i = 0; procfs_entry(f->path, i, nm, sizeof(nm), &is_dir) == 1; i++) {
                ksnprintf(pp, sizeof(pp), "%s/%s", f->path, nm);
                int k = procfs_kind(pp);
                proc_ustat(&u, pp, k ? k : is_dir ? 2 : 1, 0);
                if (at && dent_put(NULL, pos, nm, 0, 0) > need) break;     /* (a process started since) */
                pos = dent_put(at, pos, nm, u.ino, u.mode >> 12 & 15);
            }
            if (at) { f->mem = at; f->mem_len = pos; return 0; }
            need = pos;
            if (!(at = (char*)kmalloc(need))) return -12;
        }
    }
#ifdef __x86_64__
    if (!strcmp(f->path, "/dev/shm")) {
        for (int pass = 0; pass < 2; pass++) {
            uint32_t pos = dent_put(at, dent_put(at, 0, ".", 1, 4), "..", 1, 4);
            shmname_t st;
            const char* nm;
            for (int i = 0; (nm = shmname_next(&i, &st)) != NULL; ) pos = dent_put(at, pos, nm, kf_ino(st.s), 8);
            if (at) { f->mem = at; f->mem_len = pos; return 0; }
            if (!(at = (char*)kmalloc(pos))) return -12;
        }
    }
#endif
    int d = fs_find_dir(f->path), up;
    if (d < 0) return -2;
    char parent[FS_PATH_LEN];
    ksnprintf(parent, sizeof(parent), "%s/..", f->path);
    if ((up = fs_find_dir(parent)) < 0) up = d;
    int* idx = (int*)kmalloc(FS_LIST_MAX * sizeof(int) * 2);
    if (!idx) return -12;
    int* fi = idx + FS_LIST_MAX;
    int nd = fs_list_dirs(f->path, idx, FS_LIST_MAX), nf = fs_list_files(f->path, fi, FS_LIST_MAX);
    if (nd > FS_LIST_MAX) nd = FS_LIST_MAX;
    if (nf > FS_LIST_MAX) nf = FS_LIST_MAX;
    for (int pass = 0; pass < 2; pass++) {
        uint32_t pos = dent_put(at, dent_put(at, 0, ".", (uint64_t)d * 2 + 1, 4), "..", (uint64_t)up * 2 + 1, 4);
        for (int i = 0; i < nd; i++) pos = dent_put(at, pos, fs_get_dir(idx[i])->name, (uint64_t)idx[i] * 2 + 1, 4);
        for (int i = 0; i < nf; i++) {
            fs_file_t* e = fs_file_info(fi[i]);
            int ino = fi[i];                                 /* (the same for all its names: as a_fs_fdstat) */
            for (int j = at ? e->lnext : -1; j >= 0 && j != fi[i]; j = fs_file_info(j)->lnext) if (j < ino) ino = j;
            pos = dent_put(at, pos, e->name, (uint64_t)ino * 2 + 2, (fs_file_mode(fi[i]) & FS_S_IFMT) >> 12);
        }
        if (at) { f->mem = at; f->mem_len = pos; break; }
        if (!(at = (char*)kmalloc(pos))) break;
    }
    kfree(idx);
    return at ? 0 : -12;
}

/* the next entries of an open folder, as many as fit: their bytes, 0 at its end */
static int dir_entries(kfile_t* f, char* buf, long long cap) {
    if (cap < 0 || !uok(buf, (size_t)cap)) return -14;
    if (cap > 0x100000) cap = 0x100000;
    if (!f->mem) {
        int e = dir_read_in(f);
        if (e) return e;
        f->pos = 0;
    }
    uint32_t at = f->pos, end = at;
    while (end < f->mem_len && end + ((kdirent_t*)(f->mem + end))->len - at <= (uint32_t)cap) end += ((kdirent_t*)(f->mem + end))->len;
    if (end == at) return at < f->mem_len ? -22 : 0;          /* (EINVAL: no room for one) */
    user_copy(buf, f->mem + at, end - at);
    f->pos = end;
    return (int)(end - at);
}

/* back to where an entry said the next one starts (0: from the start, and read again) */
static int dir_seek(kfile_t* f, long long to) {
    if (!to) {
        char* m = f->mem;
        f->mem = NULL;
        f->mem_len = f->pos = 0;
        kfree(m);
        return 0;
    }
    uint32_t at = 0;
    while (f->mem && at < f->mem_len && at < to) at += ((kdirent_t*)(f->mem + at))->len;
    if (at != to) return -22;
    f->pos = at;
    return 0;
}

/* what: 1 mode, 2 owner and group, 3 and 4 times, 5 length; of a folder, 6:
 * its next entries, into the buffer a of b bytes, 7: back to the place a;
 * of no descriptor (-1), 8: a named pipe made, its path a, its mode b (mkfifo) */
static int a_fs_fdattr(int fd, int what, long long a, long long b) {
    if (fd == -1 && what == 8) {
        const char* path = call_str((const char*)(uintptr_t)a);
        if (!path) return -14;
        int rc = fs_mkfifo(path, (uint32_t)b & 07777u);
        return rc == -2 ? not_there(path, -2) : rc;
    }
    HOLD(h, fd);
    if (h && h->type == KF_DIR && what == 6) return dir_entries(h, (char*)(uintptr_t)a, b);
    if (h && h->type == KF_DIR && what == 7) return dir_seek(h, a);
#ifdef __x86_64__
    if (h && h->type == KF_SHM) {
        if (what == 1) shmname_chmod(h->shm, (uint32_t)a, cur() ? cur()->cred.uid : ~0u);
        if (what != 5) return what >= 1 && what <= 4 ? 0 : -22;      /* (its owner, times: none to keep) */
        if (!(h->flags & KF_WRITE) || a < 0) return -22;
        return kshm_resize(h->shm, (uint64_t)a);
    }
#endif
    if (h && h->type == KF_PTS && (what == 1 || what == 2))
        return what == 1 ? pty_give(h->pty, ~0u, ~0u, (uint32_t)a) : pty_give(h->pty, a < 0 ? ~0u : (uint32_t)a, b < 0 ? ~0u : (uint32_t)b, ~0u);
    int fidx = h ? kf_fidx(h) : -1;
    if (fidx < 0) return -9;
    if (what == 1) return fs_file_setattr(fidx, (uint32_t)a & 07777u, ~0u, ~0u) == 0 ? 0 : -1;
    if (what == 2) return fs_file_setattr(fidx, ~0u, a < 0 ? ~0u : (uint32_t)a, b < 0 ? ~0u : (uint32_t)b) == 0 ? 0 : -1;
    if (what == 3 || what == 4) {
        int rc = what == 3 ? fs_file_utime(fidx, ~0u, utime_of(a < 0 ? -1 : a), a < 0) : fs_file_utime(fidx, utime_of(a), utime_of(b), a == -1 && b == -1);
        return rc == 0 ? 0 : rc == -2 ? -1 : -13;
    }
    if (what == 5) {                                                      /* ftruncate: the length a */
        if (!(h->flags & KF_WRITE) || h->fifo) return -22;                /* EINVAL (Linux's) */
        if (a < 0 || a > 0xFFFFFFFFll) return a < 0 ? -22 : -27;          /* EFBIG */
        fs_file_t* had = fs_file_info(h->fidx);
        if (had && (uint64_t)a > had->size && (uint64_t)a > lim_of(cur(), LIM_FSIZE)) { proc_signal(cur(), 25); return -27; }
        return fs_truncate_opened(h->fidx, (uint32_t)a) == 0 ? 0 : -5;    /* EIO */
    }
    return -22;
}

static int a_readdir(const char* path, int index, banana_dirent_t* ent) {
    if (!path || !ent || index < 0) return -1;
    {
        char pp[FS_PATH_LEN];
        if (procfs_path(path, pp, sizeof(pp))) {
            int is_dir = 0;
            if (!confine_proc(cur(), pp, 4)) return -13;
            if (procfs_kind(pp) == 3) {                 /* (/proc/self: its folder) */
                char t[32];
                if (procfs_link(pp, t, sizeof(t)) < 0) return -1;
                ksnprintf(pp, sizeof(pp), "/proc/%s", t);
            }
            int er = procfs_entry(pp, index, ent->name, sizeof(ent->name), &is_dir);
            if (er <= 0) return er ? er : -1;
            ent->size = 0;
            ent->is_dir = is_dir;
            return 0;
        }
    }
    {
        int d = fs_find_dir(path);
        if (d >= 0 && !fs_access_entry(1, d, 5)) return -13;     /* (read and search it) */
    }
    /* (from the heap for the call: apps on several cores may list at once) */
    int* idx = (int*)kmalloc(FS_LIST_MAX * sizeof(int));
    if (!idx) return -1;
    int rc = -1;
    int nd = fs_list_dirs(path, idx, FS_LIST_MAX);
    if (nd >= 0 && index < nd && index < FS_LIST_MAX) {
        const fs_dir_t* d = fs_get_dir(idx[index]);
        if (d) {
            kstrlcpy(ent->name, d->name, sizeof(ent->name));
            ent->size = 0;
            ent->is_dir = 1;
            rc = 0;
        }
    } else if (nd >= 0) {
        index -= nd;
        int nf = fs_list_files(path, idx, FS_LIST_MAX);
        if (index < nf && index < FS_LIST_MAX) {
            fs_file_t* f = fs_file_info(idx[index]);
            kstrlcpy(ent->name, f->name, sizeof(ent->name));
            ent->size = f->size;
            ent->is_dir = 0;
            rc = 0;
        }
    }
    kfree(idx);
    return rc;
}

static int a_getcwd(char* buf, int size) {
    if (!buf || size <= 0) return -1;
    char k[FS_PATH_LEN];                                                  /* (programs give 4 KB for it) */
    fs_cwd_path(k, size < (int)sizeof(k) ? size : (int)sizeof(k));
    if (!give(buf, k, strlen(k) + 1)) return -14;
    return k[0] ? 0 : -2;                                                 /* (ENOENT: it was deleted) */
}

static int a_chdir(const char* path) {
    int d = path ? fs_find_dir(path) : -1;
    if (d < 0) return !path ? -14 : fs_find_file(path) >= 0 ? -20 : not_there(path, -2);
    if (!fs_access_entry(1, d, 1)) return -13;
    fs_cd(path);
    return 0;
}

/* ── time ──────────────────────────────────────────────────────────── */

static unsigned int a_ticks(void) { return timer_ms(); }
/* v33: nanoseconds since boot (any core: the counter is shared) */
static int a_uptime_ns(unsigned long long* out) {
    if (!out) return -14;
    *out = (unsigned long long)timer_counter_near();
    return 0;
}

static int sig_waiting(app_proc_t* p);

static void a_sleep(unsigned int ms) {
    app_proc_t* p = cur();
    uint32_t end = timer_ms_exact() + ms;
    breathe(p, 1);
    for (;;) {
        int32_t left = (int32_t)(end - timer_ms());
        if (left <= 0 && timer_passed(end)) break;
        if (left <= 0) left = 1;                /* (the tick is ahead of the clock: the rest of the ms) */
        /* (a service: in one go - a signal wakes it, proc_wake) */
        uint32_t step = p && p->daemon ? 500 : 10;
        task_sleep_ms((uint32_t)left > step ? step : (uint32_t)left);
        if (p) terminal_vt_set_active(p->vt);
        /* awake at the time asked: back to the app now - breathing first
         * (it yields) would hand the processor to the busy tasks again */
        if (timer_passed(end)) break;
        breathe(p, 0);                      /* (every 20 ms: Ctrl+C, End task, painting) */
        if (p && sig_waiting(p)) break;     /* (a signal ends the sleep, as EINTR does) */
    }
}

static void a_yield(void) { breathe(cur(), 1); }

static void a_localtime(banana_time_t* t) {
    rtc_datetime_t dt;
    memset(t, 0, sizeof(*t));
    if (rtc_read_datetime(&dt) != 0) { t->year = 2026; t->month = 1; t->day = 1; return; }
    t->year = dt.year; t->month = dt.month; t->day = dt.day;
    t->hour = dt.hour; t->minute = dt.minute; t->second = dt.second;
    int y = dt.year, m = dt.month;
    if (m < 3) { m += 12; y--; }
    int k = y % 100, j = y / 100;
    int h = (dt.day + 13 * (m + 1) / 5 + k + k / 4 + j / 4 + 5 * j) % 7;   /* 0 = Saturday */
    t->weekday = (h + 6) % 7;
}

static unsigned int a_time_utc(void) { return rtc_now_utc(); }
static int a_utc_offset(unsigned int utc) { return tz_offset_at(tz_current(), utc ? utc : rtc_now_utc()); }
static int a_language(char* out, int cap) { if (!out || cap < 3) return -1; kstrlcpy(out, i18n_lang(), (size_t)cap); return 0; }

static unsigned int a_random(void) { return random_u32(); }

/* ── windows ───────────────────────────────────────────────────────── */

/* the screen, the clipboard, the microphone and the camera are those of who
 * sits at the computer: another user's process (SSH, su) has none of them */
static int at_desktop(const app_proc_t* p) { return p && (p->cred.uid == UID_ROOT || p->cred.uid == session_uid()); }

static int a_win_open(const char* title, int w, int h) {
    app_proc_t* p = cur();
    if (!at_desktop(p) || !gui_is_enabled()) return -1;
    return appwin_open_app(p->id, title, w, h);
}
static unsigned int* a_win_pixels(int win) { app_proc_t* p = cur(); return p ? appwin_pixels(win, p->id) : NULL; }
static void a_win_update(int win) {
    app_proc_t* p = cur();
    if (!p) return;
    appwin_update(win, p->id);
    breathe(p, 0);
}
static int a_win_event(int win, banana_event_t* ev) {
    app_proc_t* p = cur();
    if (!p || !ev) return 0;
    breathe(p, 0);
    return appwin_event(win, p->id, ev);
}
static void a_win_close(int win) { app_proc_t* p = cur(); if (p) appwin_close(win, p->id); }
static void a_win_set_title(int win, const char* t) { app_proc_t* p = cur(); if (p) appwin_set_title(win, p->id, t); }
static void a_win_size(int win, int* w, int* h) { app_proc_t* p = cur(); appwin_size(win, p ? p->id : -1, w, h); }
static void a_win_media_keys(int win) { app_proc_t* p = cur(); if (p) appwin_set_media(win, p->id); }
static int a_win_capture_mouse(int win, int capture) {
    app_proc_t* p = cur();
    int rc = -1;
    /* (asked right after win_open: the desktop looks at its new windows every frame) */
    for (uint32_t t0 = timer_ms(); p && (rc = appwin_capture_mouse(win, p->id, capture)) == -2 && gui_is_enabled() && timer_ms() - t0 < 200;) breathe(p, 1);
    return rc < 0 ? -1 : rc;
}
static int a_win_mouse_captured(int win) { app_proc_t* p=cur();return p?appwin_mouse_captured(win,p->id):-1; }
static void a_win_wheel(int win) { app_proc_t* p = cur(); if (p) appwin_set_wheel(win, p->id); }
/* the desktop's popups: the Start menu (apps/startmenu) and the network
 * panel (apps/nettray), only the system's programs (their files in
 * /apps/NAME/, which only the package manager writes), as the desktop's
 * user or root */
static int a_win_popup(int w, int h) {
    static const char* const WHO[APPWIN_POPUPS] = { PKG_DIR "/startmenu/", PKG_DIR "/nettray/", PKG_DIR "/calpanel/",
                                                    PKG_DIR "/emojipick/" };
    app_proc_t* p = cur();
    if (!at_desktop(p) || !gui_is_enabled()) return -1;
    for (int k = 0; k < APPWIN_POPUPS; k++)
        if (!strncmp(p->exe, WHO[k], strlen(WHO[k]))) return appwin_open_popup(k, p->id, w, h);
    return -1;
}
static void a_win_popup_done(int win) { app_proc_t* p = cur(); if (p) appwin_popup_done(win, p->id); }
#ifdef __x86_64__
/* a remote desktop server's view of the screen and its input (root only) */
static int a_screen_size(int* w, int* h) {
    app_proc_t* p = cur();
    if (!p || p->cred.uid != 0) return -1;
    if (!(w = (int*)call_copy(w, sizeof(int))) || !(h = (int*)call_copy(h, sizeof(int)))) return -1;
    int stride, fw, fh;
    if (!fb_shown(&stride, &fw, &fh)) return -1;
    *w = fw; *h = fh;
    return 0;
}
static int a_screen_read(int x, int y, int w, int h, void* dst, int stride) {
    app_proc_t* p = cur();
    if (!p || p->cred.uid != 0) return -1;
    int fs, fw, fh;
    const uint32_t* fb = fb_shown(&fs, &fw, &fh);
    /* (compared without sums that could overflow) */
    if (!fb || x < 0 || y < 0 || w <= 0 || h <= 0 || x >= fw || y >= fh || w > fw - x || h > fh - y ||
        stride < 0 || (long)stride < (long)w * 4) return -1;
    if (!dst || !uok(dst, (size_t)stride * (size_t)(h - 1) + (size_t)w * 4)) return -1;
    for (int r = 0; r < h; r++)
        user_copy((uint8_t*)dst + (size_t)r * (size_t)stride, fb + (size_t)(y + r) * (size_t)fs + x, (size_t)w * 4);
    return 0;
}
/* statfs: the file system path is on - "/" (the installed disk, or RAM on
 * the live CD), a mounted volume (the longest mount point that is a prefix
 * of it), or /proc; the figures df shows */
static int a_fs_statfs(const char* path, banana_statfs_t* o) {
    if (!path || !o || !uok(o, sizeof(*o))) return -14;
#ifdef __x86_64__
    const char* sn = shm_name(path);
    if (sn && !confine_dev(cur(), "/dev/shm", 4)) return -13;
    if (sn && strcmp(sn, "..")) {                           /* /dev/shm: in memory */
        shmname_t st;
        int rc = *sn ? shmname_stat(sn, &st) : 0;
        if (rc) return rc;
        meminfo_t mi;
        meminfo_get(&mi);
        memset(o, 0, sizeof(*o));
        o->type = 0x01021994u;                              /* TMPFS_MAGIC */
        o->bsize = 4096;
        o->namelen = 255;
        o->blocks = mi.total_kb / 4;
        o->bfree = o->bavail = mi.free_kb / 4;
        return 0;
    }
#endif
    banana_stat_t st;
    if (a_stat(path, &st) != 0) return not_there(path, -2);
    char abs[FS_PATH_LEN * 2];
    if (path[0] == '/') kstrlcpy(abs, path, sizeof(abs));
    else {
        fs_cwd_path(abs, FS_PATH_LEN);
        kstrlcat(abs, "/", sizeof(abs));
        kstrlcat(abs, path, sizeof(abs));
    }
    memset(o, 0, sizeof(*o));
    o->bsize = 4096;
    o->namelen = 255;
    if (!strncmp(abs, "/proc", 5) && (abs[5] == 0 || abs[5] == '/')) { o->type = 0x9FA0u; return 0; }   /* PROC_SUPER_MAGIC */
    int best = 0;
    size_t bl = 0;
    for (int m = 1; m <= FS_MAX_MOUNTS; m++) {
        const char* p = fs_mount_point(m);
        size_t l = p ? strlen(p) : 0;
        if (l > bl && !strncmp(abs, p, l) && (abs[l] == 0 || abs[l] == '/')) { best = m; bl = l; }
    }
    uint64_t tot = 0, fr = 0;
    if (best) {
        /* (the system's image, /system: read only, no size - df leaves it out) */
        if (!volume_space(best, &tot, &fr)) { o->type = 0x9660u; return 0; }                /* ISOFS_SUPER_MAGIC */
        o->type = !strcmp(volume_fs_name(best), "exfat") ? 0x2011BAB0u : 0x4D44u;          /* EXFAT / MSDOS_SUPER_MAGIC */
    } else if (fsdisk_is_installed()) {
        uint64_t used = 0;
        fsdisk_space(&used, &tot);
        fr = tot > used ? tot - used : 0;
        o->type = !strcmp(fsdisk_fs_type(), "ext4") ? 0xEF53u : 0xBA7Au;
    } else {                                                /* the live CD: the files are in RAM */
        meminfo_t mi;
        meminfo_get(&mi);
        tot = (uint64_t)mi.total_kb << 10;
        fr = (uint64_t)mi.free_kb << 10;
        o->type = 0x858458F6u;                              /* RAMFS_MAGIC */
    }
    if (!best) {
        uint64_t max = FS_MAX_FILES + FS_MAX_DIRS, used = fs_used_files() + fs_used_dirs();
        o->files = max;
        o->ffree = max > used ? max - used : 0;
    }
    o->blocks = tot / 4096;
    o->bfree = o->bavail = fr / 4096;
    return 0;
}

static int a_klog_read(char* buf, int len) {
    if (!buf || len <= 0) return 0;
    if (len > 65536) len = 65536;
    if (!uok(buf, (size_t)len)) return -14;
    return (int)klog_read(buf, (uint32_t)len);
}

/* every task of p (its threads too) at nice n */
static void proc_set_nice(app_proc_t* t, int n) {
    if (t->pid >= 0) task_set_unice(t->pid, n);
    for (int k = 0; k < APP_THREADS; k++)
        if (t->threads[k].used && !t->threads[k].done && t->threads[k].pid >= 0) task_set_unice(t->threads[k].pid, n);
}

static app_proc_t* proc_by_pid(int pid);
static int a_proc_nice(int pid, int set, int nice, int* out) {
    app_proc_t* p = cur();
    if (!p) return -3;
    if (!out) return -14;
    app_proc_t* t = pid == 0 ? p : proc_by_pid(pid);
    if (!t || t->pid < 0 || !confine_sees(p, t)) return -3;
    int old = task_get_unice(t->pid);
    *out = old;
    if (!set) return 0;
    if (nice < TASK_NICE_MIN) nice = TASK_NICE_MIN;
    if (nice > TASK_NICE_MAX) nice = TASK_NICE_MAX;
    if (p->cred.uid != 0) {
        if (t->cred.uid != p->cred.uid && t->cred.uid != p->ruid && t->ruid != p->cred.uid) return -1;
        if (nice < old) return -13;
    }
    proc_set_nice(t, nice);
    *out = task_get_unice(t->pid);
    return 0;
}

static int a_sethostname(const char* name) {
    app_proc_t* p = cur();
    if (!p || p->cred.uid != 0) return -1;
    if (!name) return -22;
    int rc = hostname_set(name);
    return rc == -1 ? -22 : rc ? -5 : 0;
}

static int a_input_inject(int kind, int a, int b, int c) {
    app_proc_t* p = cur();
    if (!p || p->cred.uid != 0) return -1;
    if (kind == BANANA_INJECT_KEY) {
        if (a & 0x100) keyboard_feed_set1(0xE0);
        keyboard_feed_set1((uint8_t)((a & 0x7F) | (b ? 0 : 0x80)));
        return 0;
    }
    if (kind == BANANA_INJECT_MOUSE) {
        int fs, fw, fh;
        if (!fb_target(&fs, &fw, &fh)) return -1;
        if (a < 0) a = 0;
        if (b < 0) b = 0;
        if (a >= fw) a = fw - 1;
        if (b >= fh) b = fh - 1;
        mouse_inject_abs(fw > 1 ? a * 65535 / (fw - 1) : 0, fh > 1 ? b * 65535 / (fh - 1) : 0, c & 7);
        return 0;
    }
    if (kind == BANANA_INJECT_WHEEL) { if (a) mouse_inject_wheel(a); return 0; }
    return -1;
}
#endif

static int a_win_raw_keys(int win, int on) { app_proc_t* p = cur(); return p ? appwin_set_raw_keys(win, p->id, on) : -1; }
static void a_win_set_resizable(int win, int mw, int mh) { app_proc_t* p = cur(); if (p) appwin_set_resizable(win, p->id, mw, mh); }

/* web views (webview.c): each belongs to the app that opened it */
#ifdef __x86_64__
int app_user_rw(const void* ptr, size_t n) {
    app_proc_t* p = cur();
    return p && own(p, ptr, n) && (!n || umem_owns(p->mem, ptr, n) || user_writable(p, (uintptr_t)ptr, n));
}
#endif
static int  owner_id(void) { app_proc_t* p = cur(); return p ? p->id : -1; }
static int  a_web_open(int w, int h) { int o = owner_id(); return o < 0 ? -1 : webview_open(o, w, h); }
static void a_web_close(int v) { if (bview_is(v)) bview_close(owner_id(), v); else webview_close(owner_id(), v); }
static int  a_web_load(int v, const char* url) { return bview_is(v) ? bview_load(owner_id(), v, url) : webview_load(owner_id(), v, url); }
static int  a_web_load_html(int v, const char* h, const char* base) { return webview_load_html(owner_id(), v, h, base); }
static void a_web_resize(int v, int w, int h) { if (bview_is(v)) bview_resize(owner_id(), v, w, h); else webview_resize(owner_id(), v, w, h); }
static int  a_web_poll(int v) { return bview_is(v) ? bview_poll(owner_id(), v) : webview_poll(owner_id(), v); }
static void a_web_draw(int v, unsigned int* px, int stride, int x, int y, int w, int h) {
    if (!px || w <= 0 || h <= 0 || stride < w || !uok(px, (size_t)stride * (size_t)h * 4)) return;
#ifdef __x86_64__
    if (!app_user_rw(px, (size_t)stride * (size_t)h * 4)) return;     /* (copied to with the picture's lock held) */
#endif
    uintptr_t open = user_open();
    if (bview_is(v)) bview_draw(owner_id(), v, px, stride, x, y, w, h); else webview_draw(owner_id(), v, px, stride, x, y, w, h);
    user_close(open);
}
static void a_web_event(int v, const banana_event_t* ev) { if (bview_is(v)) bview_event(owner_id(), v, ev); else webview_event(owner_id(), v, ev); }
static void a_web_scroll(int v, int dy) { if (bview_is(v)) bview_scroll(owner_id(), v, dy); else webview_scroll(owner_id(), v, dy); }
static void a_web_go(int v, int d) { if (bview_is(v)) bview_go(owner_id(), v, d); else webview_go(owner_id(), v, d); }
static int  a_web_info(int v, char* t, int tc, char* u, int uc) { return bview_is(v) ? bview_info(owner_id(), v, t, tc, u, uc) : webview_info(owner_id(), v, t, tc, u, uc); }
/* a browser's tab (web/browser.c): in and out checked by the call's spec */
static int  a_web_ctl(int v, int op, const void* in, unsigned int len, void* out, unsigned int cap) {
    int o = owner_id();
    return o < 0 ? -1 : bview_ctl(o, v, op, in, len, out, cap);
}
static int  a_web_eval(int v, const char* js, char* out, int cap) { return webview_eval(owner_id(), v, js, out, cap); }
static int  a_web_message(int v, char* out, int cap) { return webview_message(owner_id(), v, out, cap); }
static int  a_web_post(int v, const char* m) { return webview_post(owner_id(), v, m); }

static fs_file_t* pin_program(int fi);
/* ── pictures ── */
static unsigned int* a_image_load(const char* path, int* w, int* h, char* err, int ecap) {
    char e[96];
    if (!err || ecap <= 0) { err = e; ecap = sizeof(e); }
    err[0] = 0;
    int idx = path ? fs_find_file(path) : -1;
    if (idx >= 0 && !fs_access_entry(0, idx, 4)) { ksnprintf(err, (uint32_t)ecap, "no permission to read it"); return NULL; }
    fs_file_t* f = pin_program(idx);
    if (!f) { ksnprintf(err, (uint32_t)ecap, "no such file"); return NULL; }
    image_t img;
    int bad = image_decode((const uint8_t*)f->content, f->size, &img, err, (uint32_t)ecap) != 0;
    fs_unhold(idx);
    if (bad) return NULL;
    unsigned int* px = (unsigned int*)a_malloc((unsigned long)img.w * (unsigned long)img.h * 4ul);
    if (!px) { image_free(&img); ksnprintf(err, (uint32_t)ecap, "out of memory"); return NULL; }
    uintptr_t open = user_open();
    for (int i = 0; i < img.w * img.h; i++)
        px[i] = (unsigned int)img.rgb[i * 3] << 16 | (unsigned int)img.rgb[i * 3 + 1] << 8 | img.rgb[i * 3 + 2];
    user_close(open);
    if (w) *w = img.w;
    if (h) *h = img.h;
    image_free(&img);
    return px;
}

static int a_set_wallpaper(const char* path, int mode, char* err, int ecap) {
    char e[96];
    if (!err || ecap <= 0) { err = e; ecap = sizeof(e); }
    if (!path) return -1;
    if (!at_desktop(cur())) { ksnprintf(err, (uint32_t)ecap, "somebody else is at the desktop"); return -1; }
    if (mode < 0 || mode >= IMAGE_MODE_COUNT) mode = IMAGE_FILL;
    char abs[FS_PATH_LEN];
    int idx = fs_find_file(path);
    if (idx < 0) { ksnprintf(err, (uint32_t)ecap, "no such file"); return -1; }
    if (!fs_access_entry(0, idx, 4)) { ksnprintf(err, (uint32_t)ecap, "no permission to read it"); return -1; }
    fs_file_path(idx, abs, sizeof(abs));
    return wallpaper_set_file(abs, (image_mode_t)mode, err, (uint32_t)ecap);
}

/* the system fonts */
static int clamp_size(int s) { return s < 4 ? 4 : s > 200 ? 200 : s; }
static int a_font_draw(unsigned int* px, int stride, int w, int h, int x, int y, int font, int size, const char* text, unsigned int color) {
    if (!px || !text || w <= 0 || h <= 0 || stride < w) return x;
    if (!uok(px, (size_t)stride * (size_t)h * 4)) return x;
    size = clamp_size(size);
    int asc;
    font_metrics(font, size, &asc, NULL, NULL);
    uintptr_t open = user_open();
    int end = font_draw(px, stride, 0, 0, w, h, font, size, x, y + asc, text, (uint32_t)strlen(text), color, 0);
    user_close(open);
    return end;
}
static int a_font_width(int font, int size, const char* text) {
    return text ? font_text_width(font, clamp_size(size), text, (uint32_t)strlen(text)) : 0;
}
static unsigned int a_audio_queued_ms(void) { return audio_queued_ms_for(cur()->seq); }
static void a_audio_stop(void) { audio_stop_for(cur()->seq); }
static int a_audio_volume(int percent) {
    if (percent >= 0) audio_set_volume(percent > 100 ? 100 : percent);
    return audio_get_volume();
}

static void a_font_metrics(int font, int size, int* ascent, int* descent, int* line_h) {
    font_metrics(font, clamp_size(size), ascent, descent, line_h);
}

static void a_draw_text(unsigned int* px, int stride, int w, int h, int x, int y,
                        const char* s, unsigned int fg, unsigned int bg) {
    if (!px || !s || w <= 0 || h <= 0 || stride < w || !uok(px, (size_t)stride * (size_t)h * 4)) return;
    uintptr_t open = user_open();
    for (; *s; s++, x += 8) {
        uint8_t c = (uint8_t)*s;
        if (c >= 128) c = '?';
        const uint8_t* g = font8x8_basic[c];
        for (int gy = 0; gy < 8; gy++) {
            int yy = y + gy;
            if (yy < 0 || yy >= h) continue;
            for (int gx = 0; gx < 8; gx++) {
                int xx = x + gx;
                if (xx < 0 || xx >= w) continue;
                if (g[gy] & (1u << gx)) px[yy * stride + xx] = fg;
                else if (bg != BANANA_TRANSPARENT) px[yy * stride + xx] = bg;
            }
        }
    }
    user_close(open);
}

/* ── network ───────────────────────────────────────────────────────── */

typedef struct { char* buf; uint32_t n, cap; int oom; } hbody_t;

static int h_body(void* ctx, const uint8_t* d, uint32_t n) {
    hbody_t* b = (hbody_t*)ctx;
    if (b->n + n + 1 > (16u << 20)) { b->oom = 1; return -1; }
    if (b->n + n + 1 > b->cap) {
        uint32_t cap = (b->n + n + 1) * 2;
        char* nb = (char*)a_realloc(b->buf, cap);
        if (!nb) { b->oom = 1; return -1; }
        b->buf = nb;
        b->cap = cap;
    }
    user_copy(b->buf + b->n, d, n);
    b->n += n;
    user_copy(b->buf + b->n, "", 1);
    return 0;
}
/* an answer without a body: an empty text of the program's */
static char* h_nothing(void) {
    char* t = (char*)a_malloc(1);
    if (t) user_copy(t, "", 1);
    return t;
}
/* what a request points at, the program's too: in *q, a copy of the request
 * whose pointers are to copies. 0, or -1 */
static int h_copy(const banana_http_req_t* rq, banana_http_req_t* q) {
    if (!(rq = (const banana_http_req_t*)call_copy(rq, sizeof(*rq)))) return -1;
    *q = *rq;
    if (!q->url || !(q->url = call_str(q->url)) || (q->method && !(q->method = call_str(q->method))) ||
        (q->headers && !(q->headers = call_str(q->headers))) || (q->content_type && !(q->content_type = call_str(q->content_type))) ||
        (q->body && !(q->body = (const char*)copy_for_call(q->body, q->body_len ? q->body_len : 1, 0)))) return -1;
    return 0;
}

static int a_http_request(const char* method, const char* url, const char* body, unsigned long blen, const char* btype,
                          char** data, unsigned long* len, char* ctype, int ccap, char* err, int ecap) {
    char e[128];
    hbody_t b = { 0, 0, 0, 0 };
    http_request_t req;
    memset(&req, 0, sizeof(req));
    req.method = method && method[0] ? method : "GET";
    if (body) {
        req.body = body;
        req.body_len = (uint32_t)blen;
        req.content_type = btype && btype[0] ? btype : "application/x-www-form-urlencoded";
    }
    req.follow_redirects = 1;
    req.max_redirects = 10;
    req.timeout_ms = 15000;
    req.user_agent = "BananaOS-App/1.0";
    req.ctx = &b;
    req.on_body = h_body;
    http_response_t* resp = (http_response_t*)kmalloc(sizeof(http_response_t));
    if (!resp) return -1;
    int rc = http_fetch(url, &req, resp, e, sizeof(e));
    if (rc != NET_OK || b.oom) {
        if (err && ecap > 0) kstrlcpy(err, b.oom ? "too big (16 MiB max)" : e, (size_t)ecap);
        if (b.buf) a_free(b.buf);
        kfree(resp);
        return -1;
    }
    if (ctype && ccap > 0) kstrlcpy(ctype, resp->content_type, (size_t)ccap);
    if (resp->status >= 400) {
        if (err && ecap > 0) ksnprintf(err, (size_t)ecap, "HTTP %d %s", resp->status, resp->reason);
        kfree(resp);
        if (b.buf) a_free(b.buf);
        return -1;
    }
    kfree(resp);
    if (!b.buf && !(b.buf = h_nothing())) return -1;
    *data = b.buf;
    if (len) *len = b.n;
    return 0;
}

/* any request, any answer (version 10) */
static int a_http_fetch(const banana_http_req_t* rq, banana_http_resp_t* out) {
    banana_http_req_t q;
    if (h_copy(rq, &q) || !(out = (banana_http_resp_t*)call_copy(out, sizeof(*out)))) return -1;
    rq = &q;
    memset(out, 0, sizeof(*out));
    hbody_t b = { 0, 0, 0, 0 };
    http_request_t req;
    memset(&req, 0, sizeof(req));
    req.method = rq->method && rq->method[0] ? rq->method : "GET";
    if (rq->body) {
        req.body = rq->body;
        req.body_len = (uint32_t)rq->body_len;
        req.content_type = rq->content_type && rq->content_type[0] ? rq->content_type : "application/json";
    }
    req.extra_headers = rq->headers;
    req.follow_redirects = 1;
    req.max_redirects = 10;
    req.timeout_ms = rq->timeout_ms > 0 ? (uint32_t)rq->timeout_ms : 20000;
    req.user_agent = "BananaOS-App/1.0";
    req.ctx = &b;
    req.on_body = h_body;
    http_response_t* resp = (http_response_t*)kmalloc(sizeof(http_response_t));
    if (!resp) { kstrlcpy(out->err, "out of memory", sizeof(out->err)); return -1; }
    char e[128];
    int rc = http_fetch(rq->url, &req, resp, e, sizeof(e));
    if (rc != NET_OK || b.oom) {
        kstrlcpy(out->err, b.oom ? "too big (16 MiB max)" : e, sizeof(out->err));
        if (b.buf) a_free(b.buf);
        kfree(resp);
        return -1;
    }
    out->status = resp->status;
    kstrlcpy(out->content_type, resp->content_type, sizeof(out->content_type));
    kfree(resp);
    if (!b.buf) b.buf = h_nothing();
    out->data = b.buf;
    out->len = b.n;
    return 0;
}

/* a request whose answer's body goes to one of the app's descriptors as it
 * comes (version 38: the browser window's downloads, curl, wget - all in
 * ring 3): the app's thread waits in here; its other threads read prog as
 * it fills and set prog->cancel */
typedef struct {
    app_proc_t* p;
    int fd, flags, trace_fd, werr, binary, cookies, final_ok, follow;
    banana_http_prog_t* pg;                              /* the app's (NULL: none) */
    uint32_t t0;
    uint64_t b0, got;
    char ua[128];
    char extra[2048];                                    /* the app's own header lines */
    char hdr[8192 + 2048];
} hsave_t;

static void hs_out(hsave_t* h, int fd, const char* s, uint32_t n) {
    if (fd >= 0 && n) fd_write(h->p, fd, s, n);
}

/* each line of text, prefixed ("> ", "< "), to the trace descriptor */
static void hs_trace_lines(hsave_t* h, const char* prefix, const char* text) {
    if (h->trace_fd < 0) return;
    for (const char* l = text; l && *l; ) {
        const char* e = strchr(l, '\n');
        uint32_t n = e ? (uint32_t)(e - l) : (uint32_t)strlen(l);
        if (n && l[n - 1] == '\r') n--;
        if (n || e) {
            hs_out(h, h->trace_fd, prefix, (uint32_t)strlen(prefix));
            hs_out(h, h->trace_fd, l, n);
            hs_out(h, h->trace_fd, "\n", 1);
        }
        if (!e) break;
        l = e + 1;
    }
}

static void hs_info(void* ctx, const char* msg) { hs_trace_lines((hsave_t*)ctx, "* ", msg); }
static void hs_request(void* ctx, const char* raw) { hs_trace_lines((hsave_t*)ctx, "> ", raw); }

static const char* hs_headers(void* ctx, const char* url) {
    hsave_t* h = (hsave_t*)ctx;
    bview_cookie_header(url, h->hdr, 8192);
    kstrlcat(h->hdr, h->extra, sizeof(h->hdr));
    return h->hdr[0] ? h->hdr : NULL;
}

static void hs_head(void* ctx, const http_response_t* r, const char* raw) {
    hsave_t* h = (hsave_t*)ctx;
    hs_trace_lines(h, "< ", raw);
    if (h->follow && r->status >= 300 && r->status < 400 && r->location[0]) return;   /* (followed: the next answer counts) */
    h->final_ok = r->status >= 200 && r->status < 300;
    if (h->flags & BANANA_XFER_INCLUDE) {
        hs_out(h, h->fd, raw, (uint32_t)strlen(raw));
        hs_out(h, h->fd, "\n", 1);
    }
    if (!h->pg) return;
    uintptr_t w = user_open();
    h->pg->status = r->status;
    h->pg->total = r->content_length > 0 ? (unsigned long long)r->content_length : 0;
    kstrlcpy(h->pg->reason, r->reason, sizeof(h->pg->reason));
    kstrlcpy(h->pg->content_type, r->content_type, sizeof(h->pg->content_type));
    kstrlcpy(h->pg->location, r->location, sizeof(h->pg->location));
    user_close(w);
}

/* another thread of the program's set pg->cancel */
static int hs_cancelled(hsave_t* h) {
    if (!h->pg) return 0;
    uintptr_t w = user_open();
    int c = h->pg->cancel != 0;
    user_close(w);
    return c;
}

static int hs_body(void* ctx, const uint8_t* d, uint32_t n) {
    hsave_t* h = (hsave_t*)ctx;
    if (hs_cancelled(h) || h->p->kill_req) return -1;
    if (!h->final_ok && !(h->flags & BANANA_XFER_ANY)) return 0;    /* (an error's page: not wanted - read to its end, not written) */
    if (h->flags & BANANA_XFER_TEXT)
        for (uint32_t i = 0; i < n; i++) if (!d[i]) { h->binary = 1; return -1; }
    if (fd_write(h->p, h->fd, d, n) != (long)n) { h->werr = 1; return -1; }
    h->got += n;
    if (!h->pg) return 0;
    uintptr_t w = user_open();
    h->pg->got = h->got;
    uint32_t now = timer_ms();
    if (now - h->t0 >= 1000) {                           /* the speed: over the last second or so */
        uint32_t r = (uint32_t)((h->got - h->b0) * 1000u / (now - h->t0));
        h->pg->rate = h->pg->rate ? (h->pg->rate + r) / 2 : r;
        h->t0 = now;
        h->b0 = h->got;
    }
    user_close(w);
    return 0;
}

static int a_http_save(const banana_http_req_t* rq, int fd, banana_http_prog_t* pg, int cookie_view) {
    app_proc_t* p = cur();
    banana_http_req_t q;
    if (!p || p->web_restricted || h_copy(rq, &q)) return -1;
    rq = &q;
    /* (the program looks at *pg while it fills: it is written where it is,
     * and what it asks for there is read once) */
    banana_http_prog_t ask;
    memset(&ask, 0, sizeof(ask));
    uintptr_t open;
#define PG(what) do { if (pg) { open = user_open(); what; user_close(open); } } while (0)
    if (pg) {
        if (!uok(pg, sizeof(*pg))) return -1;
#ifdef __x86_64__
        if (!user_writable(p, (uintptr_t)pg, sizeof(*pg))) return -1;
#endif
        user_copy(&ask, pg, sizeof(ask));
        if (ask.user_agent && !(ask.user_agent = call_str(ask.user_agent))) return -1;
        open = user_open();
        pg->status = 0;
        pg->code = 0;
        pg->got = 0;
        pg->total = 0;
        pg->rate = 0;
        pg->reason[0] = 0;
        pg->content_type[0] = 0;
        pg->location[0] = 0;
        pg->err[0] = 0;
        user_close(open);
    }
#define HS_FAIL(c, m) PG(pg->code = (c); kstrlcpy(pg->err, (m), sizeof(pg->err)))
    kfile_t* f = fd_ref(p, fd);
    int unwritable = !f || f->type == KF_DIR || ((f->type == KF_FILE || f->type == KF_MEM) && !(f->flags & (KF_WRITE | KF_APPEND)));
    kfile_put(f);
    if (unwritable) {
        HS_FAIL(23, "not open for writing");
        return -1;
    }
    hsave_t* h = (hsave_t*)kmalloc(sizeof(hsave_t));
    http_response_t* resp = (http_response_t*)kmalloc(sizeof(http_response_t));
    if (!h || !resp) {
        kfree(h);
        kfree(resp);
        HS_FAIL(56, "out of memory");
        return -1;
    }
    memset(h, 0, sizeof(*h));
    h->p = p;
    h->fd = fd;
    h->pg = pg;
    h->t0 = timer_ms();
    h->flags = ask.flags;
    h->trace_fd = ask.trace_fd > 0 ? ask.trace_fd : -1;
    h->follow = !(h->flags & BANANA_XFER_NOFOLLOW);
    kstrlcpy(h->ua, ask.user_agent ? ask.user_agent : "Mozilla/5.0 (Banana OS) BananaBrowser/1.0", sizeof(h->ua));
    /* the tab's cookies, only for the address its engine handed this app */
    h->cookies = cookie_view >= 0 && bview_dl_allowed(p->id, cookie_view, rq->url);
    http_request_t req;
    memset(&req, 0, sizeof(req));
    req.method = rq->method && rq->method[0] ? rq->method : "GET";
    if (rq->body) {
        req.body = rq->body;
        req.body_len = (uint32_t)rq->body_len;
        req.content_type = rq->content_type && rq->content_type[0] ? rq->content_type : "application/x-www-form-urlencoded";
    }
    req.follow_redirects = h->follow;
    req.max_redirects = ask.max_redirects > 0 ? (ask.max_redirects > 50 ? 50 : ask.max_redirects) : 10;
    req.timeout_ms = rq->timeout_ms > 0 ? (uint32_t)rq->timeout_ms : 30000;
    req.user_agent = h->ua;
    req.address_family = ask.family == 4 || ask.family == 6 ? ask.family : 0;
    req.tls_ciphers = ask.ciphers >= 0 && ask.ciphers <= 2 ? ask.ciphers : 0;
    if (rq->headers) kstrlcpy(h->extra, rq->headers, sizeof(h->extra));
    if (h->cookies) req.headers_for = hs_headers;      /* (replaces extra_headers: both in it) */
    else req.extra_headers = h->extra[0] ? h->extra : NULL;
    req.ctx = h;
    req.on_headers = hs_head;
    req.on_body = hs_body;
    if (h->trace_fd >= 0) { req.on_info = hs_info; req.on_request = hs_request; }
    char e[160] = "";
    int rc = http_fetch(rq->url, &req, resp, e, sizeof(e));
    int cancelled = hs_cancelled(h) || p->kill_req;
    int ok = rc == NET_OK && !h->werr && !h->binary && !cancelled && (h->final_ok || (h->flags & BANANA_XFER_ANY));
    if (!ok && pg) {
        if (cancelled) HS_FAIL(42, "cancelled");
        else if (h->binary) HS_FAIL(23, "binary");
        else if (h->werr) HS_FAIL(23, "the output could not be written (is the disk full?)");
        else if (rc == NET_OK) {
            ksnprintf(e, sizeof(e), "HTTP %d %s", resp->status, resp->reason);
            HS_FAIL(22, e);
        } else {
            int code = strstr(e, "TLS") ? 35 : rc == NET_ERR_DNS ? 6 : rc == NET_ERR_TIMEOUT ? 28 : rc == NET_ERR_INTR ? 42 :
                       rc == NET_ERR_REFUSED || rc == NET_ERR_NOROUTE || rc == NET_ERR_NOTREADY || rc == NET_ERR_NODEV ? 7 : 56;
            HS_FAIL(code, e[0] ? e : "network error");
        }
    }
#undef HS_FAIL
    if (ok) PG(pg->rate = 0);
#undef PG
    kfree(resp);
    kfree(h);
    return ok ? 0 : -1;
}

/* the modifiers held as the key the app is handling was typed, not as it
 * asks: a slow app (Ladybird) asked after Shift was let go */
static int a_key_mods(void) { int m = appwin_key_mods(owner_id()); return m >= 0 ? m : keyboard_mods(); }

/* ── an administrator's: the system changed on an app's behalf ── */

/* the session key a process's elevation is remembered under: its terminal, or the desktop */
static uint32_t proc_session(const app_proc_t* p) {
    return p && p->ctty ? 0x10000u + (uint32_t)tty_num(p->ctty) : ELEVATE_DESKTOP;
}

/* p may have the system do `what`: root, or allowed (silently or by the
 * desktop's prompt); then the work has the kernel's rights - *saved holds
 * the app's to put back (admin_end). 0 if refused (msg says so) */
static int admin_begin(app_proc_t* p, const char* what, const fs_cred_t** saved, char* msg, int mcap) {
    if (!p) return 0;
    if (p->cred.uid != 0 && !elevate_request(p->cred.uid, proc_session(p), p->name, what)) {
        ksnprintf(msg, (size_t)mcap, "%s: an administrator's permission is needed (refused)", what);
        return 0;
    }
    *saved = fs_cred_swap(NULL);
    return 1;
}
static void admin_end(const fs_cred_t* saved) { fs_cred_swap(saved); }

static int a_pkg_install(const char* path, char* msg, int mcap) {
    char m[160];
    if (!msg || mcap <= 0) { msg = m; mcap = sizeof(m); }
    if (!path) return -1;
    /* (the package is read with the app's rights: it may only install what it can read) */
    int fi = fs_find_file(path);
    if (fi < 0 || !fs_access_entry(0, fi, 4)) { kstrlcpy(msg, "cannot read that package", (size_t)mcap); return -1; }
    const fs_cred_t* sv;
    if (!admin_begin(cur(), "install an app", &sv, msg, mcap)) return -13;
#ifdef __x86_64__
    char whole[FS_PATH_LEN];
    fs_file_path(fi, whole, sizeof(whole));
    int rc = repodev_install(whole, msg, mcap) == 0 ? 0 : -1;
#else
    int rc = pkg_install(path, msg, mcap) == 0 ? 0 : -1;
#endif
    admin_end(sv);
    return rc;
}

/* ── version 11: the package manager ── */
static int a_repo_update(char* msg, int mcap) {
    char m[200];
    if (!msg || mcap <= 0) { msg = m; mcap = sizeof(m); }
    /* (fetching the lists changes nothing installed: the App Store does it
     * whenever it opens - no prompt for that) */
    const fs_cred_t* sv = fs_cred_swap(NULL);
    int rc = repo_update(NULL, NULL, msg, mcap);
    fs_cred_swap(sv);
    return rc;
}

/* the i-th package the repositories have for this computer: 1; 0: not one to
 * show (an older version...); -1: the end */
static int repo_row(int i, banana_pkg_t* o) {
#ifdef __x86_64__
    return repodev_at(i, o) ? 1 : -1;
#else
    if (i >= repo_count()) return -1;
    const repo_pkg_t* p = repo_at(i);
    if (!p || p != repo_candidate(p->name)) return 0;
    memset(o, 0, sizeof(*o));
    kstrlcpy(o->name, p->name, sizeof(o->name));
    kstrlcpy(o->title, p->title, sizeof(o->title));
    kstrlcpy(o->version, p->version, sizeof(o->version));
    kstrlcpy(o->type, p->type, sizeof(o->type));
    kstrlcpy(o->category, p->category, sizeof(o->category));
    kstrlcpy(o->description, p->description, sizeof(o->description));
    kstrlcpy(o->author, p->author, sizeof(o->author));
    kstrlcpy(o->depends, p->depends, sizeof(o->depends));
    o->size = p->size;
    o->flags = BANANA_PKG_AVAILABLE;
    return 1;
#endif
}

/* what is installed of it, added to *o (all 0 but its name: in no repository) */
static void add_installed(banana_pkg_t* o, const pkg_info_t* in) {
    if (!(o->flags & BANANA_PKG_AVAILABLE)) {
        kstrlcpy(o->title, in->title, sizeof(o->title));
        kstrlcpy(o->version, in->version, sizeof(o->version));
        kstrlcpy(o->type, in->type, sizeof(o->type));
        kstrlcpy(o->description, in->description, sizeof(o->description));
        kstrlcpy(o->author, in->author, sizeof(o->author));
        kstrlcpy(o->depends, in->depends, sizeof(o->depends));
    }
    if (!o->category[0]) kstrlcpy(o->category, in->category, sizeof(o->category));
    kstrlcpy(o->installed, in->version[0] ? in->version : "0", sizeof(o->installed));
    o->flags |= BANANA_PKG_INSTALLED;
    if (repo_is_auto(o->name)) o->flags |= BANANA_PKG_AUTO;
    if ((o->flags & BANANA_PKG_AVAILABLE) && repo_vercmp(o->version, in->version) > 0) o->flags |= BANANA_PKG_UPGRADABLE;
}

static int a_repo_list(banana_pkg_t* out, int max) {
    if (!out || max <= 0 || !uok(out, (size_t)max * sizeof(banana_pkg_t))) return 0;     /* (each copied there as it is known) */
    static pkg_info_t inst[256];
    static uint8_t seen[256];
    int ni = pkg_list(inst, 256);
    if (ni > 256) ni = 256;
    memset(seen, 0, sizeof(seen));
    banana_pkg_t o;
    int n = 0;
    for (int i = 0, r; n < max && (r = repo_row(i, &o)) >= 0; i++) {
        if (!r) continue;
        for (int k = 0; k < ni; k++) if (!strcmp(inst[k].name, o.name)) { seen[k] = 1; add_installed(&o, &inst[k]); }
        user_copy(&out[n++], &o, sizeof(o));
    }
    for (int k = 0; k < ni && n < max; k++) {            /* installed, in no repository */
        if (seen[k]) continue;
        memset(&o, 0, sizeof(o));
        kstrlcpy(o.name, inst[k].name, sizeof(o.name));
        add_installed(&o, &inst[k]);
        user_copy(&out[n++], &o, sizeof(o));
    }
    return n;
}

static int a_repo_install(const char* name, char* msg, int mcap) {
    char m[200];
    if (!msg || mcap <= 0) { msg = m; mcap = sizeof(m); }
    if (!name) return -1;
    const fs_cred_t* sv;
    if (!admin_begin(cur(), "install an app", &sv, msg, mcap)) return -13;
    char n[PKG_NAME_MAX + 16];
    kstrlcpy(n, name, sizeof(n));
    char* opt = strstr(n, " --reinstall");              /* (the same version again: apt reinstall, pkg verify) */
    if (opt) *opt = 0;
    int rc = repo_install(n, opt != NULL, NULL, NULL, msg, mcap);
    admin_end(sv);
    return rc;
}

static int a_repo_remove(const char* name, char* msg, int mcap) {
    char m[200];
    if (!msg || mcap <= 0) { msg = m; mcap = sizeof(m); }
    if (!name) return -1;
    const fs_cred_t* sv;
    if (!admin_begin(cur(), "remove an app", &sv, msg, mcap)) return -13;
    int rc = repo_remove(name, msg, mcap);
    admin_end(sv);
    return rc;
}

static int a_repo_status(char* msg, int mcap) { return repo_status(msg, mcap); }

static int a_repo_icon(const char* name, char* path, int pcap) {
    if (!name || !path || pcap <= 0) return -1;
    return repo_icon(name, path, pcap);
}

static int a_repo_upgrade(char* msg, int mcap) {
    char m[200];
    if (!msg || mcap <= 0) { msg = m; mcap = sizeof(m); }
    const fs_cred_t* sv;
    if (!admin_begin(cur(), "update the apps", &sv, msg, mcap)) return -13;
    int rc = repo_upgrade(NULL, NULL, msg, mcap);
    admin_end(sv);
    return rc;
}

static int a_repo_sources(banana_repo_source_t* out, int max) {
    static repo_source_t src[16];
    int n = repo_sources(src, 16);
    if (!out || max <= 0) return n;
    if (!uok(out, (size_t)max * sizeof(banana_repo_source_t))) return -1;
    for (int i = 0; i < n && i < max; i++) {
        banana_repo_source_t o;
        memset(&o, 0, sizeof(o));
        kstrlcpy(o.url, src[i].url, sizeof(o.url));
        o.has_key = src[i].has_key;
        o.trusted = src[i].trusted;
        user_copy(&out[i], &o, sizeof(o));
    }
    return n;
}

static int a_repo_add_source(const char* url, const char* key_hex, int trusted, char* msg, int mcap) {
    char m[200];
    if (!msg || mcap <= 0) { msg = m; mcap = sizeof(m); }
    if (!url) return -1;
    if (key_hex && !key_hex[0]) key_hex = NULL;
    if (!key_hex && !trusted && strncmp(url, "file://", 7) && strcmp(url, "official")) {
        kstrlcpy(msg, "give the server's key, or choose to trust it without one", (size_t)mcap);
        return -1;
    }
    const fs_cred_t* sv;
    if (!admin_begin(cur(), "add an app source", &sv, msg, mcap)) return -13;
    int rc = repo_add_source(url, key_hex, trusted, msg, mcap);
    admin_end(sv);
    return rc;
}

static int a_repo_remove_source(const char* url, char* msg, int mcap) {
    char m[200];
    if (!msg || mcap <= 0) { msg = m; mcap = sizeof(m); }
    if (!url || !url[0] || (url[0] >= '0' && url[0] <= '9')) return -1;   /* by URL only, not by number */
    const fs_cred_t* sv;
    if (!admin_begin(cur(), "remove an app source", &sv, msg, mcap)) return -13;
    int rc = repo_remove_source(url, msg, mcap);
    admin_end(sv);
    return rc;
}

static int a_win_dropped(int win, int index, char* path, int cap) {
    app_proc_t* p = cur();
    return appwin_dropped(win, p ? p->id : -1, index, path, cap);
}

static int a_gamepad(int index, banana_gamepad_t* out) {
    gamepad_t g;
    int r = gamepad_get(index, &g);
    if (out) {
        memset(out, 0, sizeof(*out));
        out->connected = r;
        kstrlcpy(out->name, g.name, sizeof(out->name));
        out->lx = g.lx; out->ly = g.ly; out->rx = g.rx; out->ry = g.ry;
        out->lt = g.lt; out->rt = g.rt;
        out->buttons = g.buttons;
    }
    return r;
}

/* a key held now, if the app has the keyboard (its terminal or its window in front) */
static int a_key_down(int key) {
    app_proc_t* p = cur();
    if (!p || !(focused(p) || appwin_focused_owner() == p->id)) return 0;
    switch (key) {                      /* the arrows etc.: the E0 keys, or the keypad's */
    case BANANA_KEY_UP:     return keyboard_held(0xC8) || keyboard_held(0x48);
    case BANANA_KEY_DOWN:   return keyboard_held(0xD0) || keyboard_held(0x50);
    case BANANA_KEY_LEFT:   return keyboard_held(0xCB) || keyboard_held(0x4B);
    case BANANA_KEY_RIGHT:  return keyboard_held(0xCD) || keyboard_held(0x4D);
    case BANANA_KEY_HOME:   return keyboard_held(0xC7) || keyboard_held(0x47);
    case BANANA_KEY_END:    return keyboard_held(0xCF) || keyboard_held(0x4F);
    case BANANA_KEY_PGUP:   return keyboard_held(0xC9) || keyboard_held(0x49);
    case BANANA_KEY_PGDN:   return keyboard_held(0xD1) || keyboard_held(0x51);
    case BANANA_KEY_DELETE: return keyboard_held(0xD3) || keyboard_held(0x53);
    case BANANA_KEY_SHIFT:  return keyboard_held(0x2A) || keyboard_held(0x36);
    case BANANA_KEY_CTRL:   return keyboard_held(0x1D) || keyboard_held(0x9D);
    case BANANA_KEY_ALT:    return keyboard_held(0x38) || keyboard_held(0xB8);
    }
    if (key >= BANANA_KEY_F1 && key <= BANANA_KEY_F12) {
        int i = key - BANANA_KEY_F1;
        return keyboard_held(i < 10 ? 0x3B + i : 0x57 + (i - 10));
    }
    return keyboard_held_char(key);
}

#ifdef __x86_64__
static int copy_strv(char* const* v, int most, char*** out, int* n);
#endif
static int a_app_run(const char* name, int argc, char** argv, char* err, int ecap) {
    char e[128];
    if (!err || ecap <= 0) { err = e; ecap = sizeof(e); }
    if (!name || argc < 0 || argc > 256 || (argc && !argv)) return -1;
#ifdef __x86_64__
    char** kargv = NULL;
    if (copy_strv(argv, argc, &kargv, &argc) != 0) return -1;
    if (!callmem_keep(callmem(), kargv)) return -1;
    argv = kargv;
#endif
    return pkg_run(name, argc, argv, 1, err, ecap) < 0 ? -1 : 0;
}

static int a_http_get(const char* url, char** data, unsigned long* len, char* ctype, int ccap, char* err, int ecap) {
    return a_http_request("GET", url, NULL, 0, NULL, data, len, ctype, ccap, err, ecap);
}

/* ── sound / clipboard ─────────────────────────────────────────────── */

/* ── the microphone and the camera (version 34) ── */
static void av_release(app_proc_t* p) {
    audio_end(p->seq, p->term_sig != 0);                 /* (what one that ended by itself queued is still heard) */
    if (p->mic_on) { p->mic_on = 0; audio_in_close(); }
    if (p->cam_on) { p->cam_on = 0; camera_close(); }
}

static int a_mic(int op, void* buf, unsigned int len) {
    app_proc_t* p = cur();
    if (!p) return -1;
    switch (op) {
    case BANANA_MIC_OPEN:
        if (p->mic_on) return AUDIO_IN_RATE;
        if (!at_desktop(p)) return -13;
        if (!audio_in_available()) return -19;
        if (audio_in_open(&p->mic_cursor) != 0) return -5;
        p->mic_on = 1;
        return AUDIO_IN_RATE;
    case BANANA_MIC_READ: case BANANA_MIC_READ_MONO: {
        if (!p->mic_on) return -9;
        int ch = op == BANANA_MIC_READ ? 2 : 1;
        if (!buf) return -14;
        int n = audio_in_read(&p->mic_cursor, (int16_t*)buf, len / (uint32_t)(ch * 2), ch);
        return n < 0 ? -5 : n;
    }
    case BANANA_MIC_LEVEL: return p->mic_on ? audio_in_level() : -9;
    case BANANA_MIC_NAME:
        if (!buf || !len) return -14;
        kstrlcpy((char*)buf, audio_in_name(), len);
        return 0;
    case BANANA_MIC_CLOSE:
        if (p->mic_on) { p->mic_on = 0; audio_in_close(); }
        return 0;
    }
    return -22;
}

static int a_camera(int op, void* buf, unsigned int len, banana_camframe_t* info) {
    app_proc_t* p = cur();
    if (!p) return -1;
    switch (op) {
    case BANANA_CAM_OPEN: {
        if (!p->cam_on) {
            if (!at_desktop(p)) return -13;
            if (!camera_available()) return -19;
            if (camera_open(&p->cam_w, &p->cam_h) != 0) return -5;
            p->cam_on = 1;
            p->cam_seq = 0;
        }
        if (info) {
            memset(info, 0, sizeof(*info));
            info->width = p->cam_w;
            info->height = p->cam_h;
            info->bytes = camera_frame_bytes();
        }
        return 0;
    }
    case BANANA_CAM_FRAME: {
        if (!p->cam_on) return -9;
        if (!buf) return -14;
        camera_frame_t f;
        memset(&f, 0, sizeof(f));
        int rc = camera_frame(buf, len, &f, &p->cam_seq);
        if (rc < 0) return len < camera_frame_bytes() ? -22 : -5;
        if (info) {
            memset(info, 0, sizeof(*info));
            if (rc == 1) {
                info->width = f.width;
                info->height = f.height;
                info->format = f.format;
                info->seq = f.seq;
                info->bytes = f.bytes;
            }
        }
        return rc;
    }
    case BANANA_CAM_NAME:
        if (!buf || !len) return -14;
        kstrlcpy((char*)buf, camera_name(), len);
        return 0;
    case BANANA_CAM_CLOSE:
        if (p->cam_on) { p->cam_on = 0; camera_close(); }
        return 0;
    }
    return -22;
}

/* (a program that is to end does not wait until its sound has played) */
static int a_audio_on(void) {
    app_proc_t* p = cur();
    return audio_available() && !p->kill_req && !appwin_kill_requested(p->id);
}
static int a_audio_play(const void* pcm, unsigned long bytes, int rate, int ch, int bits) {
    return audio_play_for(cur()->seq, cur()->name, pcm, (uint32_t)bytes, rate, ch, bits, a_audio_on);
}
static void a_audio_beep(int hz, int ms) { audio_beep_for(cur()->seq, cur()->name, hz, ms, a_audio_on); }
static int a_audio_busy(void) { return audio_busy_for(cur()->seq); }
static void a_clip_set(const char* t, unsigned long n) { if (t && at_desktop(cur())) clipboard_set(t, (uint32_t)n); }
static const char* a_clip_get(unsigned long* n) {
    app_proc_t* p = cur();
    uint32_t l;
    const char* s = at_desktop(p) ? clipboard_get(&l) : NULL;
    if (n) *n = s ? l : 0;
    if (!s) return NULL;
    /* the app gets its own copy (the kernel's is not its to read), kept until the next call */
    char* c = (char*)umem_realloc(p->mem, p->clip, (size_t)l + 1);
    if (!c) return NULL;
    user_copy(c, s, l);
    user_copy(c + l, "", 1);
    p->clip = c;
    return c;
}

/* ── threads ───────────────────────────────────────────────────────── */

#ifdef __x86_64__
int app_enter_user(uintptr_t ip, uintptr_t a0, uintptr_t a1, uintptr_t a2, uintptr_t user_sp, uintptr_t* saved_sp);
#else
int app_enter_user(uintptr_t ip, uintptr_t user_sp, uintptr_t* saved_sp);
#endif

/* the kernel stack of an app thread's system calls, a guard page under it:
 * running past its end faults (the app stops) instead of overwriting the heap */
static uint8_t* kstack_new(void) {
    uint8_t* m = (uint8_t*)kmalloc_aligned(APP_KSTACK + 4096, 4096);
    if (m) paging_guard((uintptr_t)m, 4096, 1);
    return m;
}

static void kstack_free(uint8_t* m) {
    if (!m) return;
    paging_guard((uintptr_t)m, 4096, 0);
    kfree(m);
}

static uintptr_t kstack_top(const uint8_t* m) { return (uintptr_t)m + 4096 + APP_KSTACK; }

#ifdef __x86_64__
/* its stack cannot be written to: the app ends, as if it had done so itself */
static int no_stack(app_proc_t* p, uintptr_t at) {
    if (!p->exit_req) { p->exit_req = 1; p->exit_req_code = 139; }
    p->term_sig = 11;
    ksnprintf(p->crash_msg, sizeof(p->crash_msg), "%s: a thread's stack is not memory it can write to (%p)", p->name, (void*)at);
    return 139;
}

/* runs fn(a0, a1, a2) in ring 3 on the stack [stack, stack + size) until
 * it returns or the app ends: its exit code */
static int enter_user(app_proc_t* p, uintptr_t fn, uintptr_t a0, uintptr_t a1, uintptr_t a2,
                      uint8_t* stack, size_t size, uint8_t* kstack, uintptr_t* saved_sp) {
    /* where fn returns to: a system call that ends the thread (at 8 mod 16,
     * as after a call) */
    uintptr_t usp = (((uintptr_t)stack + size) & ~(uintptr_t)15) - 8;
    creds_tell(p);
    task_set_user(uspace_cr3(p->us), uspace_tag(p->us), kstack_top(kstack));
    /* (the stack may be one the app gave - only to be read, or unmapped by
     * another thread since: no fault here, there is nowhere to go back to yet) */
    int rc = user_put(p, usp, &p->ret_stub, sizeof(uintptr_t)) ? app_enter_user(fn, a0, a1, a2, usp, saved_sp) : no_stack(p, usp);
    task_set_user(0, NULL, 0);              /* the kernel's tables: the app's may go now */
    task_set_fs(0);
    return rc;
}

/* ABI 2 (docs/ABI.md, step 2): the program starts at its entry as an ELF
 * program does everywhere - no arguments in registers, the stack holding
 * argc, argv[], NULL, envp[], NULL and the auxiliary vector, 16-byte
 * aligned; its entry never returns. The strings are those load_program put
 * in the program's memory (p->argv: argv, NULL, the environment, NULL). */
#define AUXV_MAX 16
static int enter_user_sysv(app_proc_t* p, uint8_t* kstack, uintptr_t* saved_sp) {
    char** av = p->argv;
    int argc = p->argc, envc = 0;
    /* (the pointers are the program's: read through its tables) */
    uintptr_t probe;
    while (av && uvm_peek(p->us, (uintptr_t)(av + argc + 1 + envc), &probe, sizeof(probe)) == 0 && probe) envc++;
    uintptr_t top = ((uintptr_t)p->stack + p->stack_bytes) & ~(uintptr_t)15;
    uintptr_t rnd = top - 16;                           /* AT_RANDOM's 16 bytes */
    size_t words = 1 + (size_t)argc + 1 + (size_t)envc + 1 + 2 * AUXV_MAX;
    uintptr_t sp = (rnd - words * 8) & ~(uintptr_t)15;
    size_t len = top - sp;
    uint64_t* w = (uint64_t*)kzalloc(len);
    if (!w) return 137;
    size_t k = 0;
    w[k++] = (uint64_t)argc;
    for (int i = 0; i < argc + 1 + envc + 1; i++) {   /* argv, NULL, envp, NULL - as they are */
        uintptr_t v = 0;
        if (av) uvm_peek(p->us, (uintptr_t)(av + i), &v, sizeof(v));
        w[k++] = (i == argc || i == argc + 1 + envc) ? 0 : v;
    }
    uintptr_t execfn = 0;
    if (av && argc > 0) uvm_peek(p->us, (uintptr_t)av, &execfn, sizeof(execfn));
#define AUX(a, b) do { w[k++] = (uint64_t)(a); w[k++] = (uint64_t)(b); } while (0)
    AUX(3, p->at_phdr);                                 /* AT_PHDR */
    AUX(4, 56);                                         /* AT_PHENT: an Elf64_Phdr */
    AUX(5, p->at_phnum);                                /* AT_PHNUM */
    AUX(6, 4096);                                       /* AT_PAGESZ */
    AUX(7, p->interp_base);                             /* AT_BASE: its dynamic linker's (0: none) */
    AUX(9, (uintptr_t)p->entry);                        /* AT_ENTRY */
    AUX(11, p->ruid);                                   /* AT_UID */
    AUX(12, p->cred.uid);                               /* AT_EUID */
    AUX(13, p->rgid);                                   /* AT_GID */
    AUX(14, p->cred.gid);                               /* AT_EGID */
    AUX(23, p->cred.uid != p->ruid || p->cred.gid != p->rgid);   /* AT_SECURE */
    AUX(25, rnd);                                       /* AT_RANDOM */
    AUX(31, execfn);                                    /* AT_EXECFN */
    AUX(0, 0);                                          /* AT_NULL */
#undef AUX
    random_bytes((uint8_t*)w + (rnd - sp), 16);
    int bad = uvm_write(p->us, sp, w, len);
    kfree(w);
    if (bad) return 137;
    creds_tell(p);
    task_set_user(uspace_cr3(p->us), uspace_tag(p->us), kstack_top(kstack));
    /* (a dynamically linked program: its dynamic linker first - AT_ENTRY
     * says where the program starts) */
    int rc = app_enter_user(p->interp_entry ? p->interp_entry : (uintptr_t)p->entry, 0, 0, 0, sp, saved_sp);
    task_set_user(0, NULL, 0);
    task_set_fs(0);
    return rc;
}
#else
/* 32-bit (an app with an address space of its own, kernel/uspace.c): the
 * same - cdecl, the arguments on its stack above the return address */
static int enter_user(app_proc_t* p, uintptr_t fn, uintptr_t a0, uintptr_t a1, uintptr_t a2,
                      uint8_t* stack, size_t size, uint8_t* kstack, uintptr_t* saved_sp) {
    uintptr_t usp = (((uintptr_t)stack + size) & ~(uintptr_t)15) - 20;    /* (esp + 4 at 16, as after a call) */
    uint32_t* u = (uint32_t*)usp;
    if (!own(p, u, 20)) {                       /* (a stack the app gave, and freed since) */
        if (!p->exit_req) { p->exit_req = 1; p->exit_req_code = 139; }
        p->term_sig = 11;
        return 139;
    }
    u[0] = (uint32_t)p->ret_stub;
    u[1] = (uint32_t)a0; u[2] = (uint32_t)a1; u[3] = (uint32_t)a2;
    creds_tell(p);
    task_set_user(uspace_cr3(p->us), uspace_tag(p->us), kstack_top(kstack));
    int rc = app_enter_user(fn, usp, saved_sp);
    task_set_user(0, NULL, 0);
    return rc;
}

static int thread_tramp(void* arg) {
    athread_t* t = (athread_t*)arg;
    return t->fn(t->arg);
}
#endif

/* a thread's stacks back to the app / the kernel */
static void thread_free(app_proc_t* p, athread_t* t) {
#ifdef __x86_64__
    if (!t->own_stack) stack_unmap(p, t->stack, t->stack_size, APP_GUARD);
#else
    if (!t->own_stack && t->stack) {
        if (p->us) uspace_guard(p->us, (uintptr_t)t->stack - APP_GUARD, APP_GUARD, 0);
        umem_free_pages(p->mem, t->stack, APP_GUARD);
    }
#endif
    kstack_free(t->kstack);
    t->stack = NULL;
    t->kstack = NULL;
}

static void thread_entry(void) {
    app_proc_t* p = cur();
    athread_t* t = cur_thread(p);
    if (!p || !t) return;
    if (p->has_term) terminal_vt_set_active(p->vt);
    else task_set_background();
    t->running = 1;
#ifdef __x86_64__
    t->ret = enter_user(p, (uintptr_t)t->fn, (uintptr_t)t->arg, 0, 0, t->stack, t->stack_size, t->kstack, &t->saved_sp);
#else
    if (p->us) t->ret = enter_user(p, (uintptr_t)t->fn, (uintptr_t)t->arg, 0, 0, t->stack, t->stack_size, t->kstack, &t->saved_sp);
    else t->ret = app_enter(thread_tramp, t, t->stack + t->stack_size, &t->saved_sp);
#endif
    t->running = 0;
    /* The task ends now and its slot (and pid) goes to the next task
     * created - another app's thread, a kernel task. The record stays
     * for banana_thread_join, but must no longer answer to that pid:
     * it did, and a new thread of another app was taken for this one
     * (cur() found this app first) and ran this thread's code again on
     * its old stack - both apps crashed, and then the kernel. */
    __sync_fetch_and_add(&p->cpu_done_us, task_cpu_us(t->pid));
    pid_clear(t->pid, p->id);
    t->pid = -1;
    uintptr_t f;
    __asm__ volatile("pushf; pop %0; cli" : "=r"(f) :: "memory");
    t->done = 1;
    int gone = t->detached;                 /* nobody will join it: its record goes now */
    int joiner = t->joiner;
    __asm__ volatile("push %0; popf" :: "r"(f) : "memory", "cc");
    if (joiner) task_wake(joiner - 1);
    if (gone) { thread_free(p, t); t->used = 0; }
}

/* a new thread running fn(arg): on stack [stack, stack + size) if the app
 * gives one (its memory, kept by it), else on size bytes (0: APP_STACK)
 * of new memory with guard pages under it; its id, or -1 */
static int thread_new(int (*fn)(void*), void* arg, void* stack, unsigned long size) {
    app_proc_t* p = cur();
    if (!p || !fn || p->exit_req || !uok((const void*)fn, 1)) return -1;
    if (stack ? (size < 16384 || !uok(stack, size)) : size > (256ul << 20)) return -1;
    athread_t* t = NULL;
    int id = -1;
    for (int i = 0; i < APP_THREADS; i++) if (!p->threads[i].used) { t = &p->threads[i]; id = i; break; }
    if (!t) return -1;
    memset(t, 0, sizeof(*t));
    t->sig.blocked = sig_state(p)->blocked;     /* (a new thread starts with its creator's mask) */
    if (stack) {
        t->stack = (uint8_t*)stack;
        t->stack_size = size;
        t->own_stack = 1;
    } else {
        t->stack_size = size ? (size + 4095) & ~4095ul : APP_STACK;
#ifdef __x86_64__
        t->stack = stack_map(p, t->stack_size, APP_GUARD);  /* (its mmap region: a fork copies it) */
#else
        t->stack = (uint8_t*)umem_alloc_pages(p->mem, t->stack_size, APP_GUARD);
        if (t->stack && p->us) uspace_guard(p->us, (uintptr_t)t->stack - APP_GUARD, APP_GUARD, 1);
#endif
    }
#ifndef __x86_64__
    if (p->us)                                  /* (in ring 3: calls run on a kernel stack) */
#endif
    {
        t->kstack = kstack_new();
        if (!t->kstack) { thread_free(p, t); return -1; }
    }
    if (!t->stack) { thread_free(p, t); return -1; }
    t->fn = fn;
    t->arg = arg;
    t->pid = -1;
    t->used = 1;
    char name[24];
    char base[15];                          /* (ksnprintf has no %.14s) */
    kstrlcpy(base, p->name, sizeof(base));
    ksnprintf(name, sizeof(name), "%s/t%d", base, id + 1);
    int pid = task_create(name, thread_entry);
    if (pid < 0) { thread_free(p, t); t->used = 0; return -1; }
    /* (no record of an ended thread may still answer to this pid) */
    for (int i = 0; i < APP_MAX; i++) {
        if (!g_procs[i].used) continue;
        for (int k = 0; k < APP_THREADS; k++)
            if (&g_procs[i].threads[k] != t && g_procs[i].threads[k].used && g_procs[i].threads[k].pid == pid)
                g_procs[i].threads[k].pid = -1;
    }
    t->pid = pid;                           /* it runs once we yield (no preemption in here) */
    pid_set(pid, p->id, id);
    return id + 1;
}

static int a_thread_create(int (*fn)(void*), void* arg) { return thread_new(fn, arg, NULL, 0); }

static int a_thread_start(int (*fn)(void*), void* arg, void* stack, unsigned long size) {
    return thread_new(fn, arg, stack, size);
}

/* nobody will thread_join it: its record (and stack) go when it ends */
static int a_thread_detach(int id) {
    app_proc_t* p = cur();
    if (!p || id < 1 || id > APP_THREADS) return -1;
    athread_t* t = &p->threads[id - 1];
    if (!t->used || t->detached) return -1;
    uintptr_t f;
    __asm__ volatile("pushf; pop %0; cli" : "=r"(f) :: "memory");
    t->detached = 1;
    int done = t->done;
    __asm__ volatile("push %0; popf" :: "r"(f) : "memory", "cc");
    if (done) { thread_free(p, t); t->used = 0; }
    return 0;
}

/* the calling thread's thread pointer: FS base (64-bit TLS, <pthread.h>) */
static int a_tls_set(void* tp) {
#ifdef __x86_64__
    /* (one that is no address: loading it faults, in the kernel and again at
     * every switch to this thread) */
    if (!cur() || (uintptr_t)tp >> 47) return -1;
    task_set_fs((uintptr_t)tp);
    return 0;
#else
    (void)tp;
    return -1;
#endif
}

/* ── signals (version 19): the calls ──────────────────────────────────── */

static sigstate_t* sig_state(app_proc_t* p) {
    athread_t* t = cur_thread(p);
    return t ? &t->sig : &p->msig;
}

static int a_sig_entry(void (*entry)(int, void*, void*)) {
    app_proc_t* p = cur();
    if (!p || (entry && !uok((const void*)entry, 1))) return -1;
    p->sig_entry = (uintptr_t)entry;
    return 0;
}

static void sig_bit(uint64_t* w, int sig, int on) {
    if (on) __sync_fetch_and_or(w, 1ull << (sig - 1));
    else __sync_fetch_and_and(w, ~(1ull << (sig - 1)));
}

/* how: 1 on the alternate stack; 4 with 2 (SA_RESTART) or without it: what
 * becomes of a call its handler cut short (CUT_READ); 8 and 16, SIGCHLD's:
 * SA_NOCLDSTOP, SA_NOCLDWAIT */
static int a_sig_action(int sig, int disp, int how) {
    app_proc_t* p = cur();
    if (!p || sig < 1 || sig > 64 || disp < 0 || disp > 2) return -1;
    if ((sig == 9 || sig == 19) && disp) return -1;             /* SIGKILL, SIGSTOP: never */
    p->sig_disp[sig] = (uint8_t)disp;
#ifdef __x86_64__
    if (disp == BANANA_SIG_IGNORE || (disp == BANANA_SIG_DEFAULT && SIG_QUIET(sig))) {     /* (POSIX: a pending one is dropped) */
        uint64_t bit = 1ull << (sig - 1);
        if ((sig_state(p)->pending | p->sig_pending) & bit) {
            SIG_AND(p->sig_pending, ~bit);
            SIG_AND(p->msig.pending, ~bit);
            for (int t = 0; t < APP_THREADS; t++) if (p->threads[t].used) SIG_AND(p->threads[t].sig.pending, ~bit);
            sigq_forget(p->seq, sig);
        }
    }
#endif
    sig_bit(&p->sig_onstack, sig, how & 1);
    sig_bit(&p->sig_again, sig, how & 2);
    sig_bit(&p->sig_told, sig, how & 4);
    if (sig == 17) p->chld_how = (uint8_t)(how & (8 | 16));
    return 0;
}

/* the mask `how` makes of the thread's (0 block, 1 unblock, 2 set); -1 bad how */
static int sig_mask_new(uint64_t blocked, int how, uint64_t set, uint64_t* out) {
    uint64_t s = set & ~((1ull << 8) | (1ull << 18));          /* (SIGKILL, SIGSTOP) */
    if (how == 0) *out = blocked | s;
    else if (how == 1) *out = blocked & ~s;
    else if (how == 2) *out = s;
    else return -1;
    return 0;
}

static int a_sig_mask(int how, const unsigned long long* set, unsigned long long* old) {
    app_proc_t* p = cur();
    if (!p || (set && !uok(set, 8)) || (old && !uok(old, 8))) return -1;
    sigstate_t* st = sig_state(p);
    if (old) *old = st->blocked;
    if (!set) return 0;
    uint64_t nb;
    if (sig_mask_new(st->blocked, how, *set, &nb) != 0) return -1;
    st->blocked = nb;
    return 0;
}

/* ── the system's commands as programs (version 30: kcmd) ─────────────
 * /bin/startx, /bin/install... (apps/kcmd) give their command line here: the
 * old built-in shell's command runs in the calling task, what it writes
 * going to the program's stdout (a terminal: with its colours and cursor
 * moves as escapes) and the keys it reads coming from its stdin */
/* the command runs in a kernel task of its own, the program waiting for it:
 * one that starts an app itself (selftest, run) gives that app its task -
 * in the program's own, the app would take the program's place. What it
 * writes and the keys it reads go through two rings here; the program's
 * task (a_kcmd) moves them to and from its stdout and stdin - only a
 * process's own task may use its descriptors */
#define KJ_OUT 4096
#define KJ_IN  256
typedef struct {
    char*        line;
    int          redirect, ansi, cols, rows;
    char         out[KJ_OUT];
    volatile uint32_t oh, ot;           /* (the command adds at oh, the program takes at ot) */
    char         in[KJ_IN];
    volatile uint32_t ih, it;
    volatile int want_in;               /* it asked for keys */
    volatile int cancel;                /* the program is gone or cannot take more: keys read as ^C, then the end */
    volatile int in_end;                /* stdin ended */
    volatile int done, rc;
    fs_cred_t   cred;                                /* the caller's rights (an administrator's command: elevated in the shell) */
    uint32_t    session;                             /* its terminal (elevation remembered there) */
} kjob_t;
static kjob_t* g_kjob[TASK_MAX];

static void kcmd_put(void* ctx, const char* s, uint32_t n) {
    kjob_t* j = (kjob_t*)ctx;
    for (uint32_t i = 0; i < n; i++) {
        while ((j->oh + 1) % KJ_OUT == j->ot) {
            if (j->cancel) return;
            task_sleep_ms(1);
        }
        j->out[j->oh] = s[i];
        j->oh = (j->oh + 1) % KJ_OUT;
    }
}

static int kcmd_get(void* ctx, int wait) {
    kjob_t* j = (kjob_t*)ctx;
    for (;;) {
        if (j->it != j->ih) {
            int c = (unsigned char)j->in[j->it];
            j->it = (j->it + 1) % KJ_IN;
            return c;
        }
        if (j->cancel == 1) { j->cancel = 2; return 3; }     /* (as a dead SSH session: ^C, so it gives up) */
        if (j->cancel || j->in_end) return -1;
        j->want_in = 1;
        if (!wait) return 0;
        task_sleep_ms(2);
    }
}

static void kcmd_entry(void) {
    int me = task_current_pid();
    kjob_t* j = me >= 0 && me < TASK_MAX ? g_kjob[me] : NULL;
    if (!j) return;
    fs_cred_swap(&j->cred);                              /* (the command has the caller's rights) */
    int ok = !j->redirect || terminal_redirect_begin(kcmd_put, j, j->ansi, j->cols, j->rows) == 0;
    if (ok && j->redirect) keyboard_redirect_begin(kcmd_get, j);
    j->rc = ok ? shell_exec_line(j->line) : -12;
    if (ok && j->redirect) {
        keyboard_redirect_end();
        terminal_redirect_end();
    }
    g_kjob[me] = NULL;
    j->done = 1;
}

static long a_read(int fd, void* buf, unsigned long len);

/* the program's side: what the command wrote, to stdout (1 if there was some) */
static int kcmd_out(app_proc_t* p, kjob_t* j) {
    char tmp[512];
    uint32_t n = 0;
    while (n < sizeof(tmp) && j->ot != j->oh) {
        tmp[n++] = j->out[j->ot];
        j->ot = (j->ot + 1) % KJ_OUT;
    }
    for (uint32_t d = 0; d < n && !j->cancel; ) {
        long r = fd_write(p, 1, tmp + d, n - d);
        if (r == -11) { task_sleep_ms(2); continue; }
        if (r <= 0) { j->cancel = 1; break; }         /* (a pipe nobody reads...) */
        d += (uint32_t)r;
    }
    return n != 0;
}

/* Once the producer is done, drain every remaining chunk before freeing
 * its job. One kcmd_out call moves at most 512 of the ring's 4095 bytes. */
static void kcmd_drain(app_proc_t* p, kjob_t* j) {
    while (!j->cancel && kcmd_out(p, j)) {}
}

/* ... and keys from stdin, while it wants some */
static int kcmd_in(app_proc_t* p, kjob_t* j) {
    int got = 0;
    while (j->want_in && !j->in_end && (j->ih + 1) % KJ_IN != j->it) {
        kfile_t* f = fd_ref(p, 0);
        if (!f) { j->in_end = 1; break; }
        int ready = f->type == KF_PTS ? (pty_poll(f->pty, 0, KF_POLLIN) & (KF_POLLIN | KF_POLLHUP)) != 0
                  : f->type == KF_PIPE ? (kpipe_poll(f, KF_POLLIN) & (KF_POLLIN | KF_POLLHUP)) != 0 : 1;
        kfile_put(f);
        if (!ready) break;
        uint8_t c;
        long r = a_read(0, &c, 1);
        if (r == -11) break;
        if (r != 1) { j->in_end = 1; break; }          /* (the end, an error) */
        j->in[j->ih] = (char)c;
        j->ih = (j->ih + 1) % KJ_IN;
        got = 1;
    }
    return got;
}

/* a signal that ends the program waits (SIGHUP, SIGINT, SIGQUIT, SIGTERM - not a SIGWINCH) */
static int kcmd_stopping(app_proc_t* p) {
#ifdef __x86_64__
    sigstate_t* st = sig_state(p);
    uint64_t pend = (st->pending | p->sig_pending) & ~st->blocked;
    return (pend & ((1ull << 0) | (1ull << 1) | (1ull << 2) | (1ull << 14))) != 0;
#else
    (void)p;
    return 0;
#endif
}

/* ── users (version 35) ──────────────────────────────────────────────── */

static void creds_become(app_proc_t* p, uint32_t uid);

/* ... and op 7: ids[0] is its umask from now on (~0: only asked), the old one is returned */
/* RLIMIT_AS and RLIMIT_DATA: what it maps (kernel/uspace.c) */
static void lim_memory(app_proc_t* t) {
    uint64_t a = lim_of(t, LIM_AS), d = lim_of(t, LIM_DATA);
    if (d < a) a = d;
    uvm_as_limit(t->us, a == LIM_NONE ? 0 : a ? a : 1);
}
int app_proc_limit(int pid, int res, uint64_t out[2]) {
    app_proc_t* p = proc_by_pid(pid);
    if (!p || res < 0 || res >= LIM_N) return 0;
    for (int k = 0; k < 2; k++) out[k] = p->lim_set ? p->lim[res][k] : lim_default(res, k);
    return 1;
}
/* confine(): see banana_api.h, kernel/confined.h */
static int a_confine(unsigned int keep, const char* rules, unsigned long len) {
#ifdef __x86_64__
    app_proc_t* p = cur();
    if (!p) return -22;
    if (len > CONFINE_TEXT) return -7;                  /* E2BIG */
    const char* r = len ? (const char*)copy_for_call(rules, len, 0) : "";
    if (!r) return -14;
    for (;;) {
        confine_t* up = (confine_t*)p->cred.only;
        int err;
        confine_t* c = confine_new(up, keep, r, (uint32_t)len, &err);
        if (!c) return err;
        if (p->cred.only == up) { p->cred.only = c; creds_tell(p); return 0; }
        c->up = NULL;                                   /* (another thread gave up something while the disk was read: on top of that) */
        confine_put(c);
    }
#else
    (void)keep; (void)rules; (void)len;
    return -38;                                          /* ENOSYS: the 32-bit kernel has no address spaces */
#endif
}

static int a_proc_cred(int op, unsigned int* ids, unsigned long bytes) {
    app_proc_t* p = cur();
    if (!p) return -1;
    unsigned int n = (unsigned int)(bytes / sizeof(unsigned int));
    if (n && !ids) return -14;
    int root = p->cred.uid == 0;
    switch (op) {
    case BANANA_CRED_GET:
        if (n < 6) return -22;
        ids[0] = p->ruid; ids[1] = p->cred.uid; ids[2] = p->suid;
        ids[3] = p->rgid; ids[4] = p->cred.gid; ids[5] = p->sgid;
        return 0;
    case 7: {
        if (!n) return -22;
        uint32_t was = p->umask;
        if (ids[0] != ~0u) p->umask = ids[0] & 0777u;
        return (int)was;
    }
    case 8: {                                           /* a resource limit (ids: whose, which, set it?; from 4: now, at most) */
        if (n < 8 || ids[1] >= LIM_N) return -22;
        app_proc_t* t = ids[0] && (int)ids[0] != p->seq ? proc_by_pid((int)ids[0]) : p;
        int res = (int)ids[1];
        if (!t || t->zombie || !confine_sees(p, t)) return -3;
        if (t != p && !root && (p->ruid != t->ruid || p->ruid != t->cred.uid || p->ruid != t->suid)) return -1;
        uint64_t want[2] = { ids[4] | (uint64_t)ids[5] << 32, ids[6] | (uint64_t)ids[7] << 32 }, was[2];
        for (int k = 0; k < 2; k++) {
            was[k] = t->lim_set ? t->lim[res][k] : lim_default(res, k);
            ids[4 + 2 * k] = (unsigned int)was[k];
            ids[5 + 2 * k] = (unsigned int)(was[k] >> 32);
        }
        if (!ids[2]) return 0;
        if (want[0] > want[1]) return -22;
        if ((want[1] > was[1] && !root) || (res == LIM_NOFILE && want[1] > APP_FDS)) return -1;
        if (!t->lim_set) {
            for (int k = 0; k < LIM_N; k++) { t->lim[k][0] = lim_default(k, 0); t->lim[k][1] = lim_default(k, 1); }
            t->lim_set = 1;
        }
        t->lim[res][0] = want[0];
        t->lim[res][1] = want[1];
        if (res == LIM_CPU && want[0] != LIM_NONE) alarms_changed();
        if (res == LIM_AS || res == LIM_DATA) lim_memory(t);
        return 0;
    }
    case BANANA_CRED_GROUPS: {
        int k = 0;
        for (int i = 0; i < p->cred.ngroups; i++) { if ((unsigned)k < n) ids[k] = p->cred.groups[i]; k++; }
        return k;
    }
    case BANANA_CRED_SETRESUID: case BANANA_CRED_SETRESGID: {
        if (n < 3) return -22;
        int u = op == BANANA_CRED_SETRESUID;
        uint32_t have[3] = { u ? p->ruid : p->rgid, u ? p->cred.uid : p->cred.gid, u ? p->suid : p->sgid };
        for (int i = 0; i < 3; i++) {
            if (ids[i] == 0xFFFFFFFFu || root) continue;
            if (ids[i] != have[0] && ids[i] != have[1] && ids[i] != have[2]) return -1;   /* EPERM */
        }
        if (u) {
            if (ids[0] != 0xFFFFFFFFu) p->ruid = ids[0];
            if (ids[2] != 0xFFFFFFFFu) p->suid = ids[2];
            if (ids[1] != 0xFFFFFFFFu && ids[1] != p->cred.uid) {
                /* (another effective user: its rights - root keeps its groups as they were set) */
                p->cred.uid = ids[1];
                creds_tell(p);
            }
        } else {
            if (ids[0] != 0xFFFFFFFFu) p->rgid = ids[0];
            if (ids[2] != 0xFFFFFFFFu) p->sgid = ids[2];
            if (ids[1] != 0xFFFFFFFFu) p->cred.gid = ids[1];
        }
        return 0;
    }
    case BANANA_CRED_NEWGRP: {                          /* (newgrp: on Linux a program that runs as root) */
        if (n < 1) return -22;
        uint32_t g = ids[0], was = p->cred.gid;
        int kept = was == g;
        if (!root && (p->web_restricted || p->ruid != p->cred.uid || (g != p->rgid && !user_in_group(p->ruid, g)))) return -1;
        for (int i = 0; i < p->cred.ngroups; i++) kept |= p->cred.groups[i] == was;
        if (!kept && p->cred.ngroups < FS_CRED_GROUPS) p->cred.groups[p->cred.ngroups++] = was;     /* (its files stay open to it) */
        p->rgid = p->sgid = p->cred.gid = g;
        return 0;
    }
    case BANANA_CRED_SETUID: case BANANA_CRED_SETGID: {
        if (n < 1) return -22;
        int u = op == BANANA_CRED_SETUID;
        uint32_t id = ids[0];
        if (root) {
            if (u) { p->ruid = p->suid = p->cred.uid = id; creds_tell(p); }
            else { p->rgid = p->sgid = p->cred.gid = id; }
            return 0;
        }
        if (u ? (id != p->ruid && id != p->suid) : (id != p->rgid && id != p->sgid)) return -1;
        if (u) { p->cred.uid = id; creds_tell(p); } else p->cred.gid = id;
        return 0;
    }
    case BANANA_CRED_SETGROUPS:
        if (!root) return -1;
        if (n > FS_CRED_GROUPS) n = FS_CRED_GROUPS;
        p->cred.ngroups = (int)n;
        for (unsigned int i = 0; i < n; i++) p->cred.groups[i] = ids[i];
        return 0;
    }
    return -22;
}

/* A wrong password costs a second, and whoever asks has one try at a time for
 * each user: many programs at once guess no faster than one. (By asker and
 * user: nobody can keep somebody else from their own password.) */
static int pw_try(uint32_t asker, const char* name, const char* secret) {
    static struct { uint32_t asker, uid, free_at; } turn[16];
    static spinlock_t lock = SPINLOCK_INIT;
    if (!secret) { task_sleep_ms(1000); return 0; }
    const user_t* u = user_by_name(name);
    uint32_t uid = u ? u->uid : ~0u, now = timer_ms(), at = now;
    int k = -1, old = 0;
    uintptr_t f = spin_lock_irq(&lock);
    for (int i = 0; i < 16; i++) {
        if (turn[i].free_at && turn[i].asker == asker && turn[i].uid == uid) k = i;
        if ((int32_t)(turn[i].free_at - turn[old].free_at) < 0) old = i;
    }
    if (k < 0) { k = old; turn[k].asker = asker; turn[k].uid = uid; turn[k].free_at = now; }
    if ((int32_t)(turn[k].free_at - now) > 0) at = turn[k].free_at;
    int full = at - now > 10000;                        /* (ten in the queue already: not even looked at) */
    if (!full) turn[k].free_at = (at + 1000) | 1;
    spin_unlock_irq(&lock, f);
    if (full) { task_sleep_ms(1000); return 0; }
    if (at != now) task_sleep_ms(at - now);
    if (passwd_check(name, secret)) {
        f = spin_lock_irq(&lock);                       /* (right: the next one need not wait) */
        if (turn[k].asker == asker && turn[k].uid == uid && turn[k].free_at == ((at + 1000) | 1)) turn[k].free_at = at | 1;
        spin_unlock_irq(&lock, f);
        return 1;
    }
    task_sleep_ms(1000);
    return 0;
}

static int a_auth(int op, const char* user, const char* secret, const char* cmd) {
    app_proc_t* p = cur();
    if (!p) return -1;
    uint32_t me = p->cred.uid;
    uint32_t session = proc_session(p);
    char myname[USER_NAME_MAX];
    user_name_of(p->ruid, myname, sizeof(myname));
    const user_t* t = user ? user_by_name(user) : user_by_uid(UID_ROOT);
    switch (op) {
    case BANANA_AUTH_DOAS_CHECK: case BANANA_AUTH_DOAS: {
        if (!t) return -2;
        uint32_t target = t->uid;
        /* (doas asks for the password of who is behind it: the real user) */
        uint32_t who = p->ruid;
        if (me == 0) who = 0;
        if (!elevate_permitted(who, target, cmd, NULL, NULL)) return -1;
        int silent = elevate_silent(who, target, session, cmd);
        if (op == BANANA_AUTH_DOAS_CHECK) return silent ? 0 : 1;
        if (!silent) {
            if (!pw_try(p->ruid, myname, secret)) return -13;
            int np, persist;
            elevate_permitted(who, target, cmd, &np, &persist);
            if (persist) elevate_remember(who, session);
        }
        klog("doas: %s -> %s (%s)\n", myname, t->name, cmd ? cmd : "");
#ifdef __x86_64__
        /* (a rule for one command: that command becomes target when it starts, not whoever asked) */
        doas_once_t* once = (doas_once_t*)kzalloc(sizeof(doas_once_t));
        if (!once) return -12;
        if (elevate_only(who, target, cmd, &once->only)) {
            once->uid = target;
            kstrlcpy(once->by, myname, sizeof(once->by));
            kfree(p->once);
            p->once = once;
            return 0;
        }
        kfree(once);
#endif
        creds_become(p, target);
        return 0;
    }
    case BANANA_AUTH_SU:
        if (!t) return -2;
        if (me != 0) {
            if (passwd_locked(t->name)) return -1;
            if (passwd_is_set(t->name) && !pw_try(p->ruid, t->name, secret)) return -13;
        }
        klog("su: %s -> %s\n", myname, t->name);
        creds_become(p, t->uid);
        return 0;
    case BANANA_AUTH_FORGET:
        elevate_forget(p->ruid, session);
        return 0;
    case BANANA_AUTH_CHECK: {
        const user_t* u = user ? t : user_by_uid(p->ruid);
        if (!u) return 0;
        if (u->uid != p->ruid && me != 0) return -1;
        return pw_try(p->ruid, u->name, secret);
    }
    case BANANA_AUTH_PASSWD: {
        const user_t* u = user ? t : user_by_uid(p->ruid);
        if (!u) return -2;
        if (u->uid != p->ruid && me != 0) return -1;
        if (me != 0 && passwd_is_set(u->name) && !pw_try(p->ruid, u->name, cmd)) return -13;
        if (secret && secret[0] && strlen(secret) < PASSWD_MIN) return -22;
        int r = secret && secret[0] ? passwd_set(u->name, secret) : passwd_clear(u->name);
        return r == 0 ? 0 : -1;
    }
    case BANANA_AUTH_MODERN:
        p->modern = 1;
        return 0;
    case BANANA_AUTH_KCMD: {
        if (!cmd || me == 0) return 0;
        char buf[256];
        kstrlcpy(buf, cmd, sizeof(buf));
        char* argv[12];
        int argc = shell_split_args(buf, argv, 12);
        if (!elevate_cmd_privileged(argc, argv)) return 0;
        return elevate_silent(me, UID_ROOT, session, argv[0]) ? 0 : 1;
    }
    }
    return -22;
}

/* the calling process is root, or a desktop app whose user (asked there) lets
 * it do that. In a terminal nobody is asked: doas is for that. */
int app_may_administer(const char* what) {
    app_proc_t* p = cur();
    return p && (p->cred.uid == 0 || (!p->ctty && elevate_request(p->cred.uid, proc_session(p), p->name, what)));
}

/* the elevation session of the command running now (shell/shell.c): its terminal's */
uint32_t app_kcmd_session(void) {
    int me = task_current_pid();
    kjob_t* j = me >= 0 && me < TASK_MAX ? g_kjob[me] : NULL;
    return j ? j->session : ELEVATE_DESKTOP;
}

#ifdef __x86_64__
uint32_t app_caller_uid(void) { app_proc_t* p = cur(); return p ? p->cred.uid : 0; }
int app_caller_seq(void) { app_proc_t* p = cur(); return p ? (int)p->seq : 0; }

/* a line of the system's (kernel/deskctl.c), run for the calling process
 * with its rights: its status, what it wrote in out. It reads no keys */
int app_kcmd_text(const char* line, char* out, uint32_t cap) {
    app_proc_t* p = cur();
    if (!p || !line || !cap) return -14;
    kjob_t* j = (kjob_t*)kzalloc(sizeof(kjob_t));
    size_t len = strlen(line);
    char* l = (char*)kmalloc(len + 1);
    if (!j || !l) { kfree(j); kfree(l); return -12; }
    memcpy(l, line, len + 1);
    j->line = l;
    j->cred = p->cred;
    j->session = proc_session(p);
    j->redirect = 1;
    j->cols = 200;
    j->rows = 24;
    j->in_end = 1;
    int pid = task_create_stack("deskctl", kcmd_entry, 256u << 10);
    if (pid < 0 || pid >= TASK_MAX) { kfree(l); kfree(j); return -12; }
    g_kjob[pid] = j;                                            /* (before it runs: once we yield) */
    uint32_t n = 0;
    for (;;) {
        int over = j->done;                                     /* (read first: all it wrote is in the ring by then) */
        while (j->ot != j->oh) {
            if (n + 1 < cap) out[n++] = j->out[j->ot];
            j->ot = (j->ot + 1) % KJ_OUT;
        }
        if (over) break;
        if (!j->cancel && (p->kill_req || p->exit_req || kcmd_stopping(p))) j->cancel = 1;
        task_sleep_ms(1);
    }
    out[n] = 0;
    int rc = j->rc;
    kfree(l);
    kfree(j);
    return rc;
}
#endif

static int a_kcmd(const char* line) {
    app_proc_t* p = cur();
    if (!p || !line) return -14;
    int otype = fd_type(p, 1);
    kjob_t* j = (kjob_t*)kzalloc(sizeof(kjob_t));
    size_t len = strlen(line);
    char* l = (char*)kmalloc(len + 1);
    if (!j || !l) { kfree(j); kfree(l); return -12; }
    memcpy(l, line, len + 1);
    j->line = l;
    j->cred = p->cred;
    j->session = proc_session(p);
    j->redirect = otype != KF_CONS;                             /* (the console's own: as it was) */
    j->ansi = otype == KF_PTS;
    j->cols = 80;
    j->rows = 24;
    kfile_t* o = otype == KF_PTS ? fd_ref(p, 1) : NULL;
    if (o && o->type == KF_PTS) {
        pty_winsize_t ws;
        pty_get_winsize(o->pty, &ws);
        if (ws.ws_col) j->cols = ws.ws_col;
        if (ws.ws_row) j->rows = ws.ws_row;
    }
    kfile_put(o);
    int pid = task_create_stack("kcmd", kcmd_entry, 256u << 10);   /* (guarded; the console shell had 64 KiB: selftest needs it) */
    if (pid < 0 || pid >= TASK_MAX) { kfree(l); kfree(j); return -12; }
    g_kjob[pid] = j;                                            /* (before it runs: once we yield) */
    while (!j->done) {
        int busy = kcmd_out(p, j);
        busy |= kcmd_in(p, j);
        /* killed, interrupted: it is told (its keys end) - the program goes
         * once it has returned, never while it runs for it */
        if (!j->cancel && (p->kill_req || p->exit_req || kcmd_stopping(p))) j->cancel = 1;
        if (!busy) task_sleep_ms(2);
    }
    kcmd_drain(p, j);
    int rc = j->rc;
    kfree(l);
    kfree(j);
    return rc;
}

/* sigsuspend (version 30): the mask set and the wait begun at once - no
 * signal taken between the two (the SDK did them as two calls: a SIGCHLD
 * handled at the first one's return, then a wait for ever - zsh) */
static int a_sig_suspend(const unsigned long long* mask) {
    app_proc_t* p = cur();
    if (!p || !mask) return -14;
    sigstate_t* st = sig_state(p);
    st->blocked = *mask & ~((1ull << 8) | (1ull << 18));         /* (SIGKILL, SIGSTOP) */
    breathe(p, 1);
    while (!sig_waiting(p) && !p->exit_req && !p->kill_req) {
        task_sleep_ms(p->daemon ? 500 : 10);                     /* (a signal sent wakes it: proc_wake) */
        breathe(p, 0);
    }
    return -4;                                                    /* EINTR: its handler runs now */
}

/* pselect / ppoll (version 30): the mask set and the wait begun at once,
 * like sigsuspend - bash's readline waits in pselect with SIGCHLD let in
 * only there: done in two calls, a child's stop or end was taken before
 * the wait began and readline never heard (jobs said Running) */
static int a_poll_mask(void* fds, int n, int timeout_ms, const unsigned long long* mask) {
    app_proc_t* p = cur();
    if (!p || !mask) return -14;
    sig_state(p)->blocked = *mask & ~((1ull << 8) | (1ull << 18));
    return a_poll(fds, n, timeout_ms);                            /* (the caller puts its mask back) */
}

/* to thread id (thread_id()'s numbering), or the app (-1); it is
 * delivered when that thread next goes back to its code */
static int a_sig_send(int thread, int sig) {
    app_proc_t* p = cur();
    if (!p || sig < 0 || sig > 64) return -1;
    if (thread < -1 || thread > APP_THREADS) return -1;
    sigstate_t* st = thread == -1 ? NULL : thread == 0 ? &p->msig : &p->threads[thread - 1].sig;
    if (thread > 0 && (!p->threads[thread - 1].used || p->threads[thread - 1].done)) return -1;
    if (!sig) return 0;                                          /* (only: does it exist?) */
#ifdef __x86_64__
    sigq_info_t i = { sig, SIGQ_TKILL, p->seq, p->ruid, 0, 0 };
    if (sigq_add(p->seq, thread, &i) < 0 && sig >= 32) return -1;
    if (st) SIG_OR(st->pending, 1ull << (sig - 1));
    else SIG_OR(p->sig_pending, 1ull << (sig - 1));
    /* a thread sleeping in wait() looks at its signals (EINTR-like wake) */
    if (thread > 0 && p->threads[thread - 1].pid >= 0) task_wake(p->threads[thread - 1].pid);
    else if (thread == 0 || thread == -1) task_wake(p->pid);
    return 0;
#else
    (void)st;
    return -1;                                                   /* (32-bit: raise() only, in the SDK) */
#endif
}

static int a_sig_altstack(const void* ss, void* old) {
    app_proc_t* p = cur();
    if (!p || (ss && !(ss = call_copy(ss, sizeof(banana_stack_t)))) || (old && !(old = call_copy(old, sizeof(banana_stack_t))))) return -1;
    sigstate_t* st = sig_state(p);
    if (old) {
        banana_stack_t* o = (banana_stack_t*)old;
        o->ss_sp = (void*)st->alt_sp;
        o->ss_size = st->alt_size;
        o->ss_flags = st->alt_size ? 0 : 2;                      /* SS_DISABLE */
    }
    if (ss) {
        const banana_stack_t* n = (const banana_stack_t*)ss;
        if (n->ss_flags & 2) { st->alt_sp = 0; st->alt_size = 0; return 0; }
        if (n->ss_size < 2048 || !uok(n->ss_sp, n->ss_size)) return -1;
        st->alt_sp = (uintptr_t)n->ss_sp;
        st->alt_size = n->ss_size;
    }
    return 0;
}

static unsigned long long a_sig_pending(void) {
    app_proc_t* p = cur();
    if (!p) return 0;
    return sig_state(p)->pending | p->sig_pending;
}

/* 1 if the calling thread has a signal to take now (a wait should end) */
static int sig_ready(app_proc_t* p, sigstate_t* st);

static int sig_waiting(app_proc_t* p) {
#ifdef __x86_64__
    return sig_ready(p, sig_state(p));
#else
    (void)p;
    return 0;                                   /* (32-bit: nothing is delivered) */
#endif
}

/* (64-bit) a signal for the thread with state st that would do something */
__attribute__((unused)) static int sig_ready(app_proc_t* p, sigstate_t* st) {
#ifdef __x86_64__
    uint64_t ready = (st->pending | p->sig_pending) & ~st->blocked;
    /* (one that would be dropped - ignored, or CHLD CONT URG WINCH left as
     * they are - wakes nothing: a sleep goes on after a ^Z and fg) */
    for (uint64_t r = ready; r; r &= r - 1) {
        int sig = __builtin_ctzll(r) + 1;
        int d = p->sig_disp[sig];
        if (d == BANANA_SIG_IGNORE || (d != BANANA_SIG_CATCH && (sig == 17 || sig == 18 || sig == 23 || sig == 28)))
            ready &= ~(1ull << (sig - 1));
    }
    return ready != 0;
#else
    (void)p; (void)st;
    return 0;
#endif
}

/* (any core, the tick's interrupt too: flags only) what the boot core has
 * for task pid's app thread, running on another core (kernel/task.h) */
int app_wants_home(int pid) {
    if (pid < 0 || pid >= TASK_MAX || !g_pid_app[pid]) return 1;
    app_proc_t* p = &g_procs[g_pid_app[pid] - 1];
    if (!p->used) return 1;
    if (p->exit_req || p->kill_req || appwin_kill_requested(p->id)) return 2;
#ifdef __x86_64__
    int ti = g_pid_thr[pid] - 1;
    sigstate_t* st = ti >= 0 && ti < APP_THREADS ? &p->threads[ti].sig : &p->msig;
    if (sig_ready(p, st)) return 2;
#endif
    /* a web page's app has its CPU budget checked on the boot core; keys
     * for the focused terminal app (Ctrl+C) are read there too (breathe:
     * the keyboard is polled) - by any of its threads, so its main thread
     * goes now and then (and often is there already, waiting) */
    if (p->web_restricted || (focused(p) && !g_pid_thr[pid])) return 1;
    return 0;
}

/* the computer's memory for apps, in bytes: what there is and what is free
 * (sysconf(_SC_PHYS_PAGES) - a Java heap is sized from it) */
static void a_mem_info(unsigned long long* total, unsigned long long* avail) {
    meminfo_t mi;
    meminfo_get(&mi);
    uint64_t ht = hmem_total_bytes(), hu = hmem_used_bytes();
    if (total) *total = (uint64_t)mi.total_kb * 1024 + ht;
    if (avail) *avail = (uint64_t)mi.avail_kb * 1024 + (ht > hu ? ht - hu : 0);
}

static int a_app_id(void) { app_proc_t* p = cur(); return p ? p->seq : -1; }

static int a_thread_join(int id) {
    app_proc_t* p = cur();
    if (!p || id < 1 || id > APP_THREADS) return -1;
    athread_t* t = &p->threads[id - 1];
    if (!t->used || t == cur_thread(p)) return -1;
    while (!t->done) {
        breathe(p, 0);
        t->joiner = task_current_pid() + 1;
        task_sleep_if(&t->done, 0, 10);                 /* (woken as it ends: thread_entry) */
    }
    int r = t->ret;
    thread_free(p, t);
    t->used = 0;
    return r;
}

#define AFF_PROC 0x40000000
static int a_sched_affinity(int id, int set, unsigned long long* mask) {
    app_proc_t* p = cur();
    if (!p || !mask) return -22;
    int pid;
    if (id < 0) pid = task_current_pid();
    else if (id == 0) pid = p->pid;
    else if (id >= AFF_PROC) {
        /* another process's main thread (an older system: no such thread): anybody
         * may look, who runs it or root may change it - as proc_nice */
        app_proc_t* t = proc_by_pid(id - AFF_PROC);
        if (!t || t->pid < 0 || !confine_sees(p, t)) return -3;
        if (set && p->cred.uid != 0 && t->cred.uid != p->cred.uid && t->cred.uid != p->ruid && t->ruid != p->cred.uid) return -1;
        pid = t->pid;
    }
    else {
        if (id > APP_THREADS || !p->threads[id - 1].used || p->threads[id - 1].done) return -3;
        pid = p->threads[id - 1].pid;
    }
    if (set) return task_set_affinity(pid, (uint64_t)*mask);
    *mask = task_get_affinity(pid);
    return 0;
}

static int a_thread_id(void) {
    app_proc_t* p = cur();
    athread_t* t = cur_thread(p);
    return t ? (int)(t - p->threads) + 1 : 0;
}

static void a_thread_exit(int ret) {
    app_proc_t* p = cur();
    athread_t* t = cur_thread(p);
    if (t) leave_thread(p, t, ret);
    if (p) leave(p, ret);                   /* the main thread: the app ends */
    for (;;) task_sleep_ms(1000);
}

/* A graphics driver's requests are structures that point at more. Each
 * piece is copied once, here, and it is the copy that is checked and used:
 * what another thread of the program's writes meanwhile changes nothing. 1,
 * or 0: [from, from + n) is not the program's */
int app_user_read(void* k, uint64_t from, uint64_t n) {
    if (!n) return 1;
    if (!from || n > 0xFFFFFFFFull) return 0;
#ifdef __x86_64__
    app_proc_t* p = cur();
    return p && own(p, (const void*)(uintptr_t)from, (size_t)n) && user_get(p, k, (uintptr_t)from, (uint32_t)n);
#else
    memcpy(k, (const void*)(uintptr_t)from, (size_t)n);
    return 1;
#endif
}
int app_user_write(uint64_t to, const void* k, uint64_t n) {
    if (!n) return 1;
    return to && n <= 0xFFFFFFFFull && give((void*)(uintptr_t)to, k, (size_t)n);
}

static int a_gpu_call(unsigned op, const void* request, unsigned request_size, void* data, unsigned size) {
    app_proc_t* p = cur();
    return p ? gpu_virgl_call(p->id + 1, op, request, request_size, data, size) : -1;
}
static int a_cpu_count(void) { return cpu_count(); }

/* v24: an Intel GPU's 3D - Linux's i915 requests (gpu/gpu_gem.c, which
 * copies what they point at with app_user_read) */
static int a_drm_ioctl(unsigned long req, void* arg) {
    app_proc_t* p = cur();
    return p ? gem_ioctl(p->id + 1, req, arg) : -19;
}

#ifdef __x86_64__
int app_user_ok(const void* ptr, uint64_t n) {
    app_proc_t* p = cur();
    return p && own(p, ptr, (size_t)n);
}
uspace_t* app_user_space(void) {
    app_proc_t* p = cur();
    return p ? p->us : NULL;
}
#endif

/* wait / wake: a thread sleeps while *addr == expected, until another one
 * changes it and calls wake (or the timeout passes) - what the SDK builds
 * condition variables and semaphores on */
/* The word is known by its address - in memory that other processes may have
 * too (mmap MAP_SHARED), where each has an address of its own for it, by the
 * page's own */
static volatile int* wait_key(app_proc_t* p, volatile int* addr) {
#ifdef __x86_64__
    int shared = 0;
    if (in_uvm((uintptr_t)addr)) {
        volatile int* w = uvm_int_now(p->us, (uintptr_t)addr, &shared);
        if (w && shared) return w;
    }
#else
    (void)p;
#endif
    return addr;
}

/* whose wait it is, for a_wake's count: the process's - or, on a word in memory
 * they share, anybody's */
#define IN_SHARED (-2)
#define IN_POLL   (-3)                      /* a poll_word: asleep for its descriptors too, by the pipes' generation */

#define WAITERS 256
static struct { volatile int* addr; int pid, proc; } g_waiters[WAITERS];

static int waiter_add(volatile int* addr, int proc) {
    for (int i = 0; i < WAITERS; i++)
        if (!g_waiters[i].addr) { g_waiters[i].addr = addr; g_waiters[i].pid = task_current_pid(); g_waiters[i].proc = proc; return i; }
    return -1;
}

static int a_wait(volatile int* addr, int expected, int timeout_ms) {
    app_proc_t* p = cur();
    if (!p || !addr) return -1;
    uint32_t end = timer_ms_exact() + (uint32_t)(timeout_ms > 0 ? timeout_ms : 0);
    volatile int* key = wait_key(p, addr);
    breathe(p, 1);                          /* paints, notices Ctrl+C / End task (may not return) */
    for (;;) {
        /* woken: straight back to the app (breathing first would yield) */
        if (word_now(addr) != expected) return 0;
        if (timeout_ms >= 0 && timer_passed(end)) return 1;
        breathe(p, 0);                      /* (every 20 ms) */
        if (sig_waiting(p)) return 0;       /* a signal for it: it goes to the handler first */
        if (word_now(addr) != expected) return 0;
        /* registered only while asleep: if the app is stopped in breathe()
         * no stale entry is left behind; a wake in between costs <= 10 ms.
         * A timeout due sooner ends the sleep then: a 1 ms wait (Java's
         * Thread.sleep(1), parkNanos) once took 10 ms */
        /* (a service: until woken - task_sleep_if loses no wake - or 500 ms) */
        uint32_t nap = p->daemon ? 500 : 10;
        if (timeout_ms >= 0) {
            int32_t left = (int32_t)(end - timer_ms());
            if (left < (int32_t)nap) nap = left > 0 ? (uint32_t)left : 1;
        }
        int slot = waiter_add(key, key == addr ? p->id : IN_SHARED);
        /* (its last look at the word is with interrupts off: where the page
         * is, not through the program's address - it may just have gone) */
        volatile int* w = addr;
#ifdef __x86_64__
        if (in_uvm((uintptr_t)addr)) w = uvm_int_now(p->us, (uintptr_t)addr, NULL);
#endif
        if (w) task_sleep_if(w, expected, slot >= 0 ? nap : 1);
        if (slot >= 0) g_waiters[slot].addr = NULL;
    }
}

static int poll_waiter(app_proc_t* p, volatile int* word) {
    int slot = waiter_add(wait_key(p, word), IN_POLL);
    __sync_synchronize();                   /* (then the word again: a change is seen there, or its a_wake sees us) */
    return slot;
}
static void poll_waiter_gone(int slot) { if (slot >= 0) g_waiters[slot].addr = NULL; }

/* (the programs' addresses are the same in every process: one woken in
 * another - it looks at its own word there and sleeps on - is not one of the count.
 * The browser's processes took each other's wakes, and the thread meant
 * slept until its nap was over) */
static int a_wake(volatile int* addr, int count) {
    app_proc_t* p = cur();
    int n = 0, me = p ? p->id : -1;
    if (p) {
        volatile int* key = wait_key(p, addr);
        if (key != addr) { addr = key; me = IN_SHARED; }
    }
    __sync_synchronize();                   /* (the caller's change to the word first: task_sleep_if) */
    for (int i = 0; i < WAITERS; i++)
        if (g_waiters[i].addr == addr && g_waiters[i].proc == IN_POLL) { kfile_changed(); break; }
    for (int i = 0; i < WAITERS; i++) {
        if (g_waiters[i].addr != addr || g_waiters[i].proc == IN_POLL) continue;
        task_wake(g_waiters[i].pid);
        if (g_waiters[i].proc == me && ++n >= count && count > 0) return n;
    }
    /* and the ones parked on other cores (task_park) */
    return n + task_unpark(addr, me, count > 0 ? count - n : 0);
}

/* kernel/idt.c, on every hardware interrupt: if it came while an app's
 * own code was running (not inside the kernel), switching to another task
 * is safe - so a busy app or thread cannot freeze the desktop, and the
 * threads of an app share the CPU. An app asked to stop is stopped here. */
#ifdef __x86_64__
static void sig_preempt(app_proc_t* p, void* regs);
#endif

#ifdef __x86_64__
/* It waited for a core (task_offload), and signals may have come meanwhile:
 * they are taken before it goes on in app code. Interrupts are off, and stay so. */
static void after_wait(app_proc_t* p, void* regs) {
    int me = task_current_pid();
    if (me < 0 || app_wants_home(me) < 2) return;
    if (cpu_id() != 0) task_ap_go_home();
    __asm__ volatile("sti");
    if (p->exit_req || p->kill_req) leave(p, p->exit_req ? p->exit_req_code : 137);
    sig_preempt(p, regs);
    __asm__ volatile("cli");
}
void app_told(uintptr_t ip, void* regs) {
    int me = task_current_pid();
    if (me < 0 || !cur() || app_wants_home(me) < 2) return;
    if (cpu_id() != 0) task_ap_go_home();               /* (it waited for this core: task_ipi looked before that) */
    app_preempt(ip, 1, regs);
}
#endif
void app_preempt(uintptr_t ip, int from_user, void* regs) {
    app_proc_t* p = cur();
#ifdef __x86_64__
    /* (anything in ring 3 is the app's: its code, and code it made - tcc, OpenCL) */
    if (!p || !from_user) return;
    { int me = task_current_pid(); if (me >= 0 && me < TASK_MAX) g_lastip[me] = ip; }
#else
    /* (in ring 3: anything there is the app's; in ring 0 its code only) */
    if (!p || !(p->us ? from_user : (ip >= p->code_lo && ip < p->code_hi))) return;
#endif
    athread_t* t = cur_thread(p);
    if (t ? !t->running : !p->running) return;
    __asm__ volatile("sti");
    web_check_budget(p);
    if (p->exit_req || p->kill_req) leave(p, p->exit_req ? p->exit_req_code : 137);
    /* what an app call does: paint the desktop (the app may run in the task
     * that draws it), notice Ctrl+C / End task, let the other tasks run */
    breathe(p, 0);
    task_maybe_yield();                     /* slice over, or a woken task waits (task_should_yield) */
#ifdef __x86_64__
    sig_preempt(p, regs);                   /* signals sent to it: to their handlers */
#else
    (void)regs;
#endif
    if (p->has_term) terminal_vt_set_active(p->vt);
    /* a free processor core takes the app code from here (kernel/task.h):
     * nothing of the kernel may run after this - it may be on that core now */
    task_offload();
    __asm__ volatile("cli");
#ifdef __x86_64__
    after_wait(p, regs);
#endif
}

uintptr_t app_fault_stack(int pid) {
    for (int i = 0; i < APP_MAX; i++) {
        app_proc_t* p = &g_procs[i];
        if (!p->used) continue;
        if (p->pid == pid && p->running) return p->saved_sp;
        for (int t = 0; t < APP_THREADS; t++)
            if (p->threads[t].used && p->threads[t].pid == pid && p->threads[t].running) return p->threads[t].saved_sp;
    }
    return 0;
}

static void a_exit(int code) {
    app_proc_t* p = cur();
    if (p) leave(p, code);
    for (;;) task_sleep_ms(1000);    /* not an app: cannot happen */
}

/* ── system calls (64-bit) ─────────────────────────────────────────────
 * An app runs in ring 3 and reaches the kernel only through int 0x80:
 * every function entry of the table it gets is a stub "mov eax, slot;
 * int 0x80; ret" in its own memory (make_uapi), so apps built for the
 * table of function pointers work unchanged. Before a call runs, every
 * pointer it was given is checked to be the app's memory (the kernel
 * would otherwise read or write anywhere on its behalf); a call that
 * fails the check stops the app, like a bad memory access would. */

#define API_SLOTS  (sizeof(banana_api_t) / sizeof(void*))
#define API_SLOTS_MAX 640                   /* (/proc/syscalls' table: _Static_assert below) */
_Static_assert(API_SLOTS <= API_SLOTS_MAX, "API_SLOTS_MAX too small");
/* the kernel's own stubs' calls (ret_stub, sigret_stub): numbers no table
 * field will reach, so they do not move when calls are added (abi/syscalls.list) */
#define SYS_RETURN 0x7F00u             /* the entry or a thread's function returned (ret_stub) */
#define SYS_ARGS   12                   /* the most a call takes (http_request: 11) */

/* What each argument is, one letter per argument:
 *   i  a number (or a pointer the call checks itself)
 *   s  a string            b / C  a buffer, its size the next argument (int / unsigned long)
 *   R  as C, only read     B  as C, not copied: the call copies it itself
 *   I  int*   L  a pointer or unsigned long out   o  a struct of the slot's osize
 *   W  a word the call waits on: checked, never copied
 * (64-bit: the call gets a copy of what they point at, but for B and W -
 * "the pointers of a call") */
typedef struct { const char* args; uint16_t osize; const char* name; } sysspec_t;
static sysspec_t g_spec[API_SLOTS];

/* the processor time process p has had, in us: its threads' together */
static uint64_t proc_cpu_us(app_proc_t* p) {
    uint64_t us = p->cpu_done_us;
    if (p->cpu_end) return us;
    if (p->pid >= 0) us += task_cpu_us(p->pid) - p->cpu_base_us;
    for (int k = 0; k < APP_THREADS; k++)
        if (p->threads[k].used && !p->threads[k].done && p->threads[k].pid >= 0) us += task_cpu_us(p->threads[k].pid);
    return us;
}

/* /proc/PID/cputime: the process's, its children's (waited for), the calling
 * thread's if it is its own (0: no such process) */
int app_cpu_times(int pid, uint64_t* own, uint64_t* kids, uint64_t* thread) {
    app_proc_t* p = proc_by_pid(pid);
    if (!p) return 0;
    *own = proc_cpu_us(p);
    *kids = p->cpu_kids_us;
    *thread = 0;
    if (p == cur()) *thread = task_cpu_us(task_current_pid()) - (cur_thread(p) ? 0 : p->cpu_base_us);
    return 1;
}

/* calls that have the window on the program's memory open for their whole
 * length (64-bit: "the pointers of a call") */
static uint8_t g_open[API_SLOTS];
#define OPEN(f) (g_open[__builtin_offsetof(banana_api_t, f) / sizeof(void*)] = 1)
#define SPEC(f, a, o) (g_spec[__builtin_offsetof(banana_api_t, f) / sizeof(void*)] = (sysspec_t){ a, o, #f })

/* ── ps (version 30): the processes as the system sees them ── */
#ifdef __x86_64__
static uint32_t app_mem_bytes(app_proc_t* p);
static void procinfo_fill(banana_procinfo_t* o, app_proc_t* t) {
        memset(o, 0, sizeof(*o));
        o->pid = t->seq;
        o->ppid = t->ppid;
        o->pgid = t->pgid;
        o->sid = t->sid;
        o->tty = t->ctty ? tty_num(t->ctty) : t->has_term ? -2 : -1;
        o->tpgid = t->ctty ? pty_fg(t->ctty) : 0;
        int sys = t->pid >= 0 && t->pid < TASK_MAX ? g_insys[t->pid] : 0;
        o->state = t->zombie ? 'Z' : t->stopped ? 'T' : sys || (t->pid >= 0 && task_parked(t->pid)) ? 'S' : 'R';
        int th = 1;
        for (int k = 0; k < APP_THREADS; k++) if (t->threads[k].used && !t->threads[k].done) th++;
        o->threads = (unsigned)th;
        o->mem = t->zombie ? 0 : app_mem_bytes(t);
        o->start_ms = t->start_ms;
        o->sigpending = t->sig_pending;
        int ts = 0;
        uint32_t pct = 0;
        if (t->pid >= 0 && !task_query(t->pid, &ts, NULL, &pct)) {
            o->sched = ts == TASK_RUNNING ? 'R' : ts == TASK_READY ? 'r' : ts == TASK_SLEEPING ? 'S' : ts == TASK_AWAY ? (task_parked(t->pid) ? 'S' : 'A') : '?';
            o->cpu_pct = pct;
        }
        for (int k = 0; k < APP_THREADS; k++)
            if (t->threads[k].used && !t->threads[k].done && !task_query(t->threads[k].pid, NULL, NULL, &pct)) o->cpu_pct += pct;
        o->cpu_ms = proc_cpu_us(t) / 1000;
        if (t->pid >= 0 && t->pid < TASK_MAX && g_lastip[t->pid]) o->uip = g_lastip[t->pid] - t->base;
        kstrlcpy(o->name, t->name, sizeof(o->name));
        if (sys && g_spec[sys - 1].name) kstrlcpy(o->wchan, g_spec[sys - 1].name, sizeof(o->wchan));
        kstrlcpy(o->cmdline, t->cmdline[0] ? t->cmdline : t->name, sizeof(o->cmdline));
}

static int a_proc_list(banana_procinfo_t* out, int max) {
    if (!out || max <= 0 || max > 4096) return -22;
    if (!uok(out, (size_t)max * sizeof(*out))) return -14;
    int n = 0;
    for (int i = 0; i < APP_MAX && n < max; i++) {
        app_proc_t* t = &g_procs[i];
        if (!t->used || !confine_sees(cur(), t)) continue;
        banana_procinfo_t o;
        procinfo_fill(&o, t);
        user_copy(&out[n++], &o, sizeof(o));
    }
    return n;
}

/* the processes as /proc shows them (kernel/procfs.c) */
int app_proc_snapshot(procfs_proc_t* out, int max) {
    int n = 0;
    for (int i = 0; i < APP_MAX && n < max; i++) {
        app_proc_t* t = &g_procs[i];
        if (!t->used) continue;
        procfs_proc_t* o = &out[n++];
        procinfo_fill(&o->i, t);
        o->ruid = t->ruid;
        o->euid = t->cred.uid;
        o->rgid = t->rgid;
        o->egid = t->cred.gid;
        kstrlcpy(o->exe, t->exe, sizeof(o->exe));
        o->nice = !t->zombie && t->pid >= 0 ? task_get_unice(t->pid) : 0;
        o->kids_us = t->cpu_kids_us;
        o->sigblk = t->msig.blocked;
        o->sigign = o->sigcgt = 0;
        o->umask = t->umask;
        o->confined = t->cred.only != NULL;
        for (int s = 1; s <= 64; s++) {
            if (t->sig_disp[s] == BANANA_SIG_IGNORE) o->sigign |= 1ull << (s - 1);
            else if (t->sig_disp[s] == BANANA_SIG_CATCH) o->sigcgt |= 1ull << (s - 1);
        }
    }
    return n;
}
int app_current_pid(void) { app_proc_t* p = cur(); return p ? p->seq : 0; }
#endif


/* Calls that may run on whichever core the app thread makes them on - they
 * touch only the app's own state and what has locks of its own (its
 * memory: kernel/umem.c, the heap) and never wait or switch tasks. Every
 * other call first takes the thread back to the boot core, where the rest
 * of the kernel runs. wait has a quick case here and goes home only
 * when it really has to sleep (LOCAL_WAIT). */
enum { LOCAL_NO = 0, LOCAL_YES, LOCAL_WAIT };
static uint8_t g_local[API_SLOTS];
#define LOCAL(f, how) (g_local[__builtin_offsetof(banana_api_t, f) / sizeof(void*)] = (how))

#ifdef __x86_64__
static void confine_table(void);
#endif
static void spec_init(void) {
#ifdef __x86_64__
    confine_table();
#endif
    SPEC(exit, "i", 0);
    SPEC(write, "iBi", 0);
    SPEC(getchar, "", 0);
    SPEC(trygetchar, "", 0);
    SPEC(readline, "bi", 0);
    SPEC(set_color, "ii", 0);
    SPEC(clear_screen, "", 0);
    SPEC(term_size, "II", 0);
    SPEC(set_cursor, "ii", 0);
    SPEC(malloc, "i", 0);
    SPEC(free, "i", 0);                 /* (umem knows its own blocks) */
    SPEC(realloc, "ii", 0);
    SPEC(open, "si", 0);
    SPEC(read, "iBi", 0);
    SPEC(seek, "iii", 0);
    SPEC(close, "i", 0);
    SPEC(remove, "s", 0);
    SPEC(mkdir, "s", 0);
    SPEC(rename, "ss", 0);
    SPEC(stat, "so", sizeof(banana_stat_t));
    SPEC(readdir, "sio", sizeof(banana_dirent_t));
    SPEC(getcwd, "ii", 0);                /* (buf: given it in there) */
    SPEC(chdir, "s", 0);
    SPEC(ticks_ms, "", 0);
    SPEC(sleep_ms, "i", 0);
    SPEC(yield, "", 0);
    SPEC(localtime, "o", sizeof(banana_time_t));
    SPEC(random, "", 0);
    SPEC(win_open, "sii", 0);
    SPEC(win_pixels, "i", 0);
    SPEC(win_update, "i", 0);
    SPEC(win_event, "io", sizeof(banana_event_t));
    SPEC(win_close, "i", 0);
    SPEC(win_set_title, "is", 0);
    SPEC(win_size, "iII", 0);
    SPEC(draw_text, "iiiiiisii", 0);    /* px: checked in it */
    SPEC(http_get, "sLLbibi", 0);
    SPEC(audio_play, "Riiii", 0);
    SPEC(audio_beep, "ii", 0);
    SPEC(audio_busy, "", 0);
    SPEC(clipboard_set, "Ri", 0);
    SPEC(clipboard_get, "L", 0);
    SPEC(interrupted, "", 0);
    SPEC(win_set_resizable, "iii", 0);
    SPEC(thread_create, "ii", 0);       /* fn: checked in it; arg: the app's business */
    SPEC(thread_join, "i", 0);
    SPEC(thread_id, "", 0);
    SPEC(thread_exit, "i", 0);
    SPEC(cpu_count, "", 0);
    SPEC(gpu_call, "iiiii", 0);          /* (its request, its data: copied in gpu/gpu_virgl.c) */
    SPEC(wait, "Wii", 0);
    SPEC(wake, "ii", 0);                /* (addr is only compared) */
    SPEC(web_open, "ii", 0);
    SPEC(web_close, "i", 0);
    SPEC(web_load, "is", 0);
    SPEC(web_load_html, "iss", 0);
    SPEC(web_resize, "iii", 0);
    SPEC(web_poll, "i", 0);
    SPEC(web_draw, "iiiiiii", 0);       /* px: checked in it */
    SPEC(web_event, "io", sizeof(banana_event_t));
    SPEC(web_scroll, "ii", 0);
    SPEC(web_go, "ii", 0);
    SPEC(web_info, "ibibi", 0);
    SPEC(web_eval, "isbi", 0);
    SPEC(web_message, "ibi", 0);
    SPEC(web_post, "is", 0);
    SPEC(font_draw, "iiiiiiiisi", 0);   /* px: checked in it */
    SPEC(font_width, "iis", 0);
    SPEC(font_metrics, "iiIII", 0);
    SPEC(audio_queued_ms, "", 0);
    SPEC(audio_stop, "", 0);
    SPEC(audio_volume, "i", 0);
    SPEC(win_media_keys, "i", 0);
    SPEC(http_request, "ssRisLLbibi", 0);
    SPEC(image_load, "sIIbi", 0);
    SPEC(set_wallpaper, "sibi", 0);
    SPEC(http_fetch, "ii", 0);          /* checked in it (the request points at more) */
    SPEC(key_mods, "", 0);
    SPEC(win_wheel, "i", 0);
    SPEC(win_capture_mouse, "ii", 0);
    SPEC(win_mouse_captured, "i", 0);
    SPEC(time_utc, "", 0);
    SPEC(utc_offset, "i", 0);
    SPEC(language, "bi", 0);
    SPEC(drm_ioctl, "ii", 0);            /* (its structure: copied in gpu/gpu_gem.c, by its size) */
    SPEC(fd_pipe, "i", 0);              /* fds: checked in it */
    SPEC(fd_socketpair, "i", 0);
    SPEC(fd_dup, "iii", 0);
    SPEC(fd_fcntl, "iii", 0);
    SPEC(fd_info, "io", sizeof(banana_fdinfo_t));
    SPEC(proc_fork, "", 0);
    SPEC(proc_exec, "sii", 0);           /* argv, envp: checked in it */
    SPEC(proc_wait, "iIio", 144);        /* (struct rusage) */
    SPEC(proc_ids, "io", 16);
    SPEC(proc_setpgid, "ii", 0);
    SPEC(proc_setsid, "", 0);
    SPEC(proc_kill, "ii", 0);
    SPEC(tty_ioctl, "iii", 0);            /* arg: checked in it, by the request */
    SPEC(fs_ustat, "sio", sizeof(banana_ustat_t));
    SPEC(fs_fdstat, "io", sizeof(banana_ustat_t));
    SPEC(fs_chmod, "si", 0);
    SPEC(fs_chown, "sii", 0);
    SPEC(fs_symlink, "ss", 0);
    SPEC(fs_readlink, "sbi", 0);
    SPEC(fs_utime, "sii", 0);
    SPEC(fs_unlink, "si", 0);
    SPEC(fs_fdattr, "iiii", 0);
    SPEC(fs_fdpath, "ibi", 0);
    SPEC(fs_link, "ss", 0); SPEC(fs_utimes, "siii", 0);
    SPEC(proc_alarm, "iiio", 2 * sizeof(long long));
    SPEC(proc_list, "ii", 0);
    SPEC(sig_suspend, "L", 0);
    SPEC(kcmd, "s", 0);
    SPEC(fd_sync, "i", 0);
    SPEC(web_ipc, "ibibi", 0);
    SPEC(poll_mask, "iiiL", 0);           /* fds: checked in a_poll */
    SPEC(uptime_ns, "o", sizeof(unsigned long long));
    SPEC(mic, "iCi", 0);
    SPEC(proc_cred, "iC", 0);
    SPEC(auth, "isss", 0);
    SPEC(sched_affinity, "iiL", 0);
    SPEC(drv_call, "iiiiii", 0);        /* (its pointers: checked in drivers/drvhost.c) */
    SPEC(web_ctl, "iiRiCi", 0);
    SPEC(http_save, "iiii", 0);         /* checked in it (the request and prog) */
    SPEC(win_popup, "ii", 0);
    SPEC(win_popup_done, "i", 0);
    SPEC(win_raw_keys, "ii", 0);
#ifdef __x86_64__
    SPEC(screen_size, "", 0);             /* (checked in the call) */
    SPEC(screen_read, "iiii", 0);
    SPEC(input_inject, "iiii", 0);
    SPEC(fs_statfs, "so", sizeof(banana_statfs_t));
    SPEC(sethostname, "s", 0);
    SPEC(klog_read, "bi", 0);
    SPEC(proc_nice, "iiiI", 0);
#endif
    SPEC(fd_sendfds, "iBiiii", 0);       /* fds: checked in it */
    SPEC(fd_recvfds, "iBiiIi", 0);
    SPEC(memfd_create, "si", 0);
    SPEC(vm_map_fd, "iiiiii", 0);
    SPEC(camera, "iCio", sizeof(banana_camframe_t));
    SPEC(pkg_install, "sbi", 0);
    SPEC(app_run, "siibi", 0);          /* argv: checked in it */
    SPEC(repo_update, "bi", 0);
    SPEC(repo_list, "ii", 0);           /* out: checked in it */
    SPEC(repo_install, "sbi", 0);
    SPEC(repo_remove, "sbi", 0);
    SPEC(repo_status, "bi", 0);
    SPEC(repo_icon, "sbi", 0);
    SPEC(repo_upgrade, "bi", 0);
    SPEC(gamepad, "io", sizeof(banana_gamepad_t));
    SPEC(win_dropped, "iibi", 0);
    SPEC(key_down, "i", 0);
    SPEC(repo_sources, "ii", 0);        /* out: checked in it */
    SPEC(repo_add_source, "ssibi", 0);
    SPEC(repo_remove_source, "sbi", 0);
    SPEC(vm_map, "iiii", 0);            /* (addresses: checked in uvm) */
    SPEC(vm_unmap, "ii", 0);
    SPEC(vm_protect, "iii", 0);
    SPEC(thread_start, "iiii", 0);      /* fn, stack: checked in it */
    SPEC(thread_detach, "i", 0);
    SPEC(tls_set, "i", 0);              /* (only loaded into FS: the app's own business) */
    SPEC(mem_info, "LL", 0);
    SPEC(app_id, "", 0);
    SPEC(sock_open, "iii", 0);
    SPEC(sock_bind, "ibi", 0);
    SPEC(sock_listen, "ii", 0);
    SPEC(sock_accept, "iii", 0);          /* sa, len: checked in it */
    SPEC(sock_connect, "ibi", 0);
    SPEC(sock_send, "iBiiii", 0);         /* sa: checked in it */
    SPEC(sock_recv, "iBiiii", 0);         /* sa, salen: checked in it */
    SPEC(sock_shutdown, "ii", 0);
    SPEC(sock_opt, "iiiiii", 0);          /* val, len: checked in it */
    SPEC(sock_name, "iiii", 0);           /* sa, len: checked in it */
    SPEC(sock_ctl, "iii", 0);
    SPEC(poll, "iii", 0);                 /* fds: checked in it */
    SPEC(poll_word, "iiiWi", 0);
    SPEC(ipc, "io", sizeof(banana_ipc_t));
    SPEC(confine, "iii", 0);
    SPEC(resolve, "si", 0);               /* ip: checked in it */
    SPEC(sig_entry, "i", 0);              /* checked in it */
    SPEC(sig_action, "iii", 0);
    SPEC(sig_mask, "iLL", 0);             /* (also checked in it) */
    SPEC(sig_send, "ii", 0);
    SPEC(sig_altstack, "ii", 0);          /* checked in it */
    SPEC(sig_pending, "", 0);

    /* A driver host's requests are structures of pointers to more, all
     * checked as they are followed (drivers/drvhost.c) */
    OPEN(drv_call);

    LOCAL(ticks_ms, LOCAL_YES);
    LOCAL(uptime_ns, LOCAL_YES);
    LOCAL(cpu_count, LOCAL_YES);
    LOCAL(thread_id, LOCAL_YES);
    LOCAL(key_mods, LOCAL_YES);
    LOCAL(malloc, LOCAL_YES);
    LOCAL(free, LOCAL_YES);
    LOCAL(realloc, LOCAL_YES);
    LOCAL(draw_text, LOCAL_YES);
    LOCAL(wake, LOCAL_YES);             /* (task_wake only moves a deadline: any core may) */
    LOCAL(wait, LOCAL_WAIT);
    LOCAL(vm_map, LOCAL_YES);           /* (its own tables and memory, under their locks) */
    LOCAL(vm_unmap, LOCAL_YES);
    LOCAL(vm_protect, LOCAL_YES);
    LOCAL(app_id, LOCAL_YES);
    LOCAL(sig_mask, LOCAL_YES);           /* (the calling thread's own state) */
    LOCAL(sig_pending, LOCAL_YES);
    LOCAL(win_update, LOCAL_YES);         /* (syscall_here: the copy only, under winsrv.c's lock) */
    LOCAL(win_event, LOCAL_YES);        /* (syscall_here: the queue under that lock; a resize: the boot core) */
    LOCAL(time_utc, LOCAL_YES);         /* (syscall_here: the cached reading; a CMOS read: the boot core) */
    LOCAL(proc_alarm, LOCAL_YES);       /* (syscall_here: the time, likewise; a timer: the boot core) */
    LOCAL(read, LOCAL_YES);               /* (pipe_here: a pipe, at once; anything else: home) */
    LOCAL(write, LOCAL_YES);
    LOCAL(fs_ustat, LOCAL_YES);           /* (fs_here: what the file tree has in memory; anything else: home) */
    LOCAL(readdir, LOCAL_YES);
    LOCAL(yield, LOCAL_YES);
    LOCAL(sig_action, LOCAL_YES);         /* (the process's dispositions: a byte and a bit) */
    LOCAL(tls_set, LOCAL_YES);            /* (the thread's FS base, loaded on its core) */
    LOCAL(close, LOCAL_YES);              /* (call_here: a pipe's end; anything else: home) */
    LOCAL(fd_info, LOCAL_YES);            /* (call_here: a pipe or a file, under fd_lock) */
    LOCAL(fd_pipe, LOCAL_YES);            /* (call_here: the new ends; fds through this core's copy) */
    LOCAL(fd_dup, LOCAL_YES);             /* (call_here: under fd_lock; replacing only a pipe's end) */
    LOCAL(fd_fcntl, LOCAL_YES);           /* (call_here: anything but a socket) */
    LOCAL(sock_send, LOCAL_YES);          /* (sock_here: a connected TCP socket's, finishing now; else home) */
    LOCAL(sock_recv, LOCAL_YES);
    LOCAL(fs_fdstat, LOCAL_YES);          /* (call_here: a file's, read under fd_lock) */              /* (call_here: behind the threads waiting for a core, if any) */
    LOCAL(open, LOCAL_YES);               /* (call_here: /dev/null, zero, full; anything else: home) */
    LOCAL(seek, LOCAL_YES);               /* (call_here: a file's or a /proc text's place, under fd_lock) */
    LOCAL(fs_fdpath, LOCAL_YES);          /* (call_here: a folder descriptor's path, under fd_lock) */
    LOCAL(stat, LOCAL_YES);               /* (call_here: as fs_ustat - fs_stat_now) */
    LOCAL(ipc, LOCAL_YES);                /* (call_here: the processor time of a program with one thread; else home) */
}

/* the pointers of a call, against the app's memory (NULL is left to the
 * call). later: not those that are copied, which is where they are looked at (call_in) */
static int args_ok(app_proc_t* p, const sysspec_t* sp, const uint64_t* a, int later) {
    for (int i = 0; sp->args[i]; i++) {
        const void* ptr = (const void*)(uintptr_t)a[i];
        if (!ptr) continue;
        size_t n;
        switch (sp->args[i]) {
#ifdef __x86_64__
        case 's': continue;                             /* (as it is copied: call_in, here_str) */
#else
        case 's': if (!own_str(p, (const char*)ptr)) return 0; continue;
#endif
        case 'b': n = (int32_t)a[i + 1] > 0 ? (size_t)(int32_t)a[i + 1] : 1; break;
        case 'B': case 'C': case 'R': n = a[i + 1] ? (size_t)a[i + 1] : 1; if (a[i + 1] >> 32) return 0; break;
        case 'I': case 'W': n = 4; break;
        case 'L': n = 8; break;
        case 'o': n = sp->osize; break;
        default: continue;
        }
        if (later && sp->args[i] != 'B' && sp->args[i] != 'W') continue;
        if (!own(p, ptr, n)) return 0;
    }
    return 1;
}

#ifdef __x86_64__
/* what the arguments point at, copied for the call ("the pointers of a
 * call"): 1; 0: it is not the program's; -14 (EFAULT): it is, but cannot be
 * read. *open: the call needs the window on the program's memory for its
 * whole length - one of g_open, or no memory for the copies */
static int call_in(app_proc_t* p, const sysspec_t* sp, uint64_t* a, int* open) {
    for (int i = 0; sp->args[i] && i < SYS_ARGS; i++) {
        const void* ptr = (const void*)(uintptr_t)a[i];
        if (!ptr) continue;
        size_t n;
        void* k;
        int back = 1;
        switch (sp->args[i]) {
        case 's':
            if (!*open && (k = call_str((const char*)ptr)) != NULL) { a[i] = (uint64_t)(uintptr_t)k; continue; }
            if (!own_str(p, (const char*)ptr)) return 0;
            *open = 1;
            continue;
        case 'b': n = (int32_t)a[i + 1] > 0 ? (size_t)(int32_t)a[i + 1] : 1; break;
        case 'R': back = 0;                             /* fall through */
        case 'C': n = a[i + 1] ? (size_t)a[i + 1] : 1; break;
        case 'I': n = 4; break;
        case 'L': n = 8; break;
        case 'o': n = sp->osize; break;
        default: continue;
        }
        if (!*open && (k = copy_for_call(ptr, n, back)) != NULL) { a[i] = (uint64_t)(uintptr_t)k; continue; }
        if (!own(p, ptr, n)) return 0;
        if (*open) continue;
        if (n <= 4096) return -14;
        *open = 1;                                      /* (no memory: as it was done before) */
    }
    return 1;
}
#endif

/* ── older programs and other users (users.h: home_redirect_wanted) ──
 * A program built before users (its start-up never said BANANA_AUTH_MODERN)
 * may have /home/banana written into it - or its old C library tells it
 * so. Run by another user, its path arguments under /home/banana are
 * moved to that user's home, unless Settings > Users says not to (for all,
 * or for that app). The strings are the kernel's copies for the call. */
#ifdef __x86_64__
static void home_redirect(app_proc_t* p, const sysspec_t* sp, uint64_t* a) {
    if (p->ruid == UID_FIRST || p->web_restricted) return;
    const user_t* u = NULL;
    int asked = 0;
    for (int i = 0; sp->args[i] && i < SYS_ARGS; i++) {
        if (sp->args[i] != 's' || !a[i]) continue;
        const char* s = (const char*)(uintptr_t)a[i];
        if (strncmp(s, "/home/banana", 12) || (s[12] && s[12] != '/')) continue;
        if (!asked) {                                   /* (only now: the settings are read) */
            asked = 1;
            u = user_by_uid(p->ruid);
            if (!u || !u->home[0] || !strcmp(u->home, "/home/banana") || !home_redirect_wanted(p->name)) u = NULL;
        }
        if (!u) return;
        size_t need = strlen(u->home) + strlen(s + 12) + 1;
        if (need > FS_PATH_LEN) continue;
        char* c = (char*)kmalloc(need);
        if (!c) continue;
        ksnprintf(c, need, "%s%s", u->home, s + 12);
        if (callmem_keep(callmem(), c)) a[i] = (uint64_t)(uintptr_t)c;
    }
}

/* what kernel/isr64.asm saved (the layout of idt.c's registers_t) */
typedef struct {
    uint64_t r15, r14, r13, r12, r11, r10, r9, r8;
    uint64_t rbp, rdi, rsi, rdx, rcx, rbx, rax;
    uint64_t int_no, err_code;
    uint64_t rip, cs, rflags, rsp, ss;
} sysframe_t;

/* ── signals (64-bit delivery) ─────────────────────────────────────────
 * A signal for a handler is delivered by changing the registers a thread
 * goes back to ring 3 with: a frame (siginfo, the registers it had in a
 * ucontext, its FPU/SSE state) is put on its stack - or its alternate
 * stack - and it resumes at the SDK's entry point, which calls the handler
 * and returns to the sigreturn stub: the kernel then takes the registers
 * back from the frame (maybe changed by the handler). */

#define SYS_SIGRETURN 0x7F01u
#define SIG_WIDE 0x46505853u            /* (FP_XSTATE_MAGIC1) */
#define STUB 16                         /* bytes per call stub in the app's table (make_uapi) */

static void __attribute__((noreturn)) bad_call(app_proc_t* p, uint64_t slot, const char* why);

/* Linux's register order in mcontext gregs */
enum { G_R8, G_R9, G_R10, G_R11, G_R12, G_R13, G_R14, G_R15, G_RDI, G_RSI, G_RBP, G_RBX, G_RDX,
       G_RAX, G_RCX, G_RSP, G_RIP, G_EFL, G_CSGSFS, G_ERR, G_TRAPNO, G_OLDMASK, G_CR2 };

typedef struct {
    banana_siginfo_t  info;
    banana_ucontext_t uc;
} sigbody_t;

static sigstate_t* sigst(app_proc_t* p) {
    athread_t* t = cur_thread(p);
    return t ? &t->sig : &p->msig;
}

/* sig for a handler now (the thread's registers in r): 1 if delivered */
static void sig_info_out(const sigq_info_t* i, banana_siginfo_t* o) {
    memset(o, 0, sizeof(*o));
    o->si_signo = i->sig;
    o->si_code = i->code;
    o->si_pid = i->pid;
    o->si_uid = (int)i->uid;
    o->si_value = (long)i->value;
    o->__pad1[0] = i->status;
}
static int sig_deliver(app_proc_t* p, sysframe_t* r, const sigq_info_t* i, uintptr_t addr, uint32_t trapno) {
    int sig = i->sig;
    sigstate_t* st = sigst(p);
    if (!p->sig_entry || p->sig_disp[sig] != BANANA_SIG_CATCH) return 0;
    uint64_t sp = r->rsp;
    int on_alt = st->alt_size && sp - st->alt_sp < st->alt_size;
    if (((p->sig_onstack >> (sig - 1)) & 1) && st->alt_size && !on_alt) sp = st->alt_sp + st->alt_size;
    else sp -= 128;                                      /* (past any red zone) */
    /* the wide halves of its registers (kernel/fpu.h), above the rest: at the
     * next multiple of 64 after it, sig_return finds them there */
    uint32_t wide = fpu_wide();
    if (sp == st->alt_sp + st->alt_size && st->alt_size < wide + sizeof(sigbody_t) + 1024) wide = 0;     /* (a stack too small for them) */
    uint64_t wide_at = wide ? (sp - wide) & ~63ull : sp;
    uint64_t body_at = (wide_at - sizeof(sigbody_t)) & ~15ull;
    uint64_t top = body_at - 8;                          /* the return address: as after a call */
    /* (made here, then put on its stack whole: that may have to come back
     * from the disk first - a program was ended by a signal it handles) */
    struct { uint8_t pad[8]; uint64_t ret; sigbody_t b; } __attribute__((aligned(16))) k;
    sigbody_t *b = &k.b, *ub = (sigbody_t*)(uintptr_t)body_at;
    memset(&k, 0, sizeof(k));
    sig_info_out(i, &b->info);
    b->info.si_addr = (void*)addr;
    long long* g = b->uc.uc_mcontext.gregs;
    g[G_R8] = (long long)r->r8;   g[G_R9] = (long long)r->r9;   g[G_R10] = (long long)r->r10; g[G_R11] = (long long)r->r11;
    g[G_R12] = (long long)r->r12; g[G_R13] = (long long)r->r13; g[G_R14] = (long long)r->r14; g[G_R15] = (long long)r->r15;
    g[G_RDI] = (long long)r->rdi; g[G_RSI] = (long long)r->rsi; g[G_RBP] = (long long)r->rbp; g[G_RBX] = (long long)r->rbx;
    g[G_RDX] = (long long)r->rdx; g[G_RAX] = (long long)r->rax; g[G_RCX] = (long long)r->rcx; g[G_RSP] = (long long)r->rsp;
    g[G_RIP] = (long long)r->rip; g[G_EFL] = (long long)r->rflags; g[G_CSGSFS] = (long long)r->cs;
    g[G_ERR] = (long long)r->err_code; g[G_TRAPNO] = trapno; g[G_CR2] = (long long)addr;
    b->uc.uc_mcontext.fpregs = (void*)ub->uc.fpregs_mem;
    b->uc.uc_sigmask[0] = st->blocked;
    b->uc.uc_stack.ss_sp = (void*)st->alt_sp;
    b->uc.uc_stack.ss_size = st->alt_size;
    b->uc.uc_stack.ss_flags = st->alt_size ? (on_alt ? 1 : 0) : 2;     /* SS_ONSTACK / SS_DISABLE */
    __asm__ volatile("fxsave64 (%0)" :: "r"(b->uc.fpregs_mem) : "memory");   /* (the app's: the kernel has no FPU code) */
    if (wide) {
        uint8_t area[FPU_AREA] __attribute__((aligned(64)));
        memset(area, 0, wide);
        fpu_wide_save(area);
        if (!user_put(p, (uintptr_t)wide_at, area, wide)) return 0;
        /* (where Linux says so, for who reads a frame) */
        *(uint32_t*)(b->uc.fpregs_mem + 464) = SIG_WIDE;
        *(uint32_t*)(b->uc.fpregs_mem + 468) = wide;
        *(uint64_t*)(b->uc.fpregs_mem + 472) = *(uint64_t*)(area + 512);
        *(uint32_t*)(b->uc.fpregs_mem + 480) = wide;
    } else memset(b->uc.fpregs_mem + 464, 0, 48);
    k.ret = p->sigret_stub;
    if (!user_put(p, (uintptr_t)top, &k.ret, sizeof(sigbody_t) + 8)) return 0;
    st->blocked |= 1ull << (sig - 1);                    /* (the SDK's entry sets sa_mask) */
    r->rip = p->sig_entry;
    r->rsp = top;
    r->rdi = (uint64_t)sig;
    r->rsi = (uint64_t)(uintptr_t)&ub->info;
    r->rdx = (uint64_t)(uintptr_t)&ub->uc;
    r->rax = 0;
    r->rflags &= ~0x500ull;                              /* TF and DF off, as the ABI wants */
    return 1;
}

/* the registers back from a handler's frame (sigreturn) */
static void sig_return(app_proc_t* p, sysframe_t* r) {
    /* (a copy: another thread could change it once it was looked at) */
    sigbody_t k __attribute__((aligned(16))), *b = &k;   /* (the handler's ret popped the stub's address) */
    if (!own(p, (const void*)(uintptr_t)r->rsp, sizeof(k)) || !user_get(p, &k, (uintptr_t)r->rsp, sizeof(k)))
        bad_call(p, SYS_SIGRETURN, "a signal frame that is not its own");
    const uint64_t body_sp = r->rsp;
    const long long* g = b->uc.uc_mcontext.gregs;
    /* (iretq to an address no program has faults in the kernel) */
    if ((uint64_t)g[G_RIP] >> 47) bad_call(p, SYS_SIGRETURN, "a signal frame that goes back to no address of its own");
    r->r8 = (uint64_t)g[G_R8];   r->r9 = (uint64_t)g[G_R9];   r->r10 = (uint64_t)g[G_R10]; r->r11 = (uint64_t)g[G_R11];
    r->r12 = (uint64_t)g[G_R12]; r->r13 = (uint64_t)g[G_R13]; r->r14 = (uint64_t)g[G_R14]; r->r15 = (uint64_t)g[G_R15];
    r->rdi = (uint64_t)g[G_RDI]; r->rsi = (uint64_t)g[G_RSI]; r->rbp = (uint64_t)g[G_RBP]; r->rbx = (uint64_t)g[G_RBX];
    r->rdx = (uint64_t)g[G_RDX]; r->rax = (uint64_t)g[G_RAX]; r->rcx = (uint64_t)g[G_RCX]; r->rsp = (uint64_t)g[G_RSP];
    r->rip = (uint64_t)g[G_RIP];
    /* only the arithmetic flags, DF, TF and AC are the app's to set */
    const uint64_t user = 0x40DD5ull;
    r->rflags = (r->rflags & ~user) | ((uint64_t)g[G_EFL] & user);
    uint8_t area[FPU_AREA] __attribute__((aligned(64)));
    uint32_t wide = *(uint32_t*)(b->uc.fpregs_mem + 464) == SIG_WIDE ? *(uint32_t*)(b->uc.fpregs_mem + 468) : 0;
    uintptr_t wide_at = ((uintptr_t)body_sp + sizeof(sigbody_t) + 63) & ~(uintptr_t)63;
    if (wide > FPU_AREA || (wide && (!own(p, (const void*)wide_at, wide) || !user_get(p, area, wide_at, wide)))) wide = 0;
    fpu_signal_back(b->uc.fpregs_mem, wide ? area : NULL, wide);
    sigstate_t* st = sigst(p);
    st->blocked = b->uc.uc_sigmask[0] & ~((1ull << 8) | (1ull << 18));    /* (never SIGKILL, SIGSTOP) */
}

/* a pending signal of set, taken off the list, and what came with it: 0 if
 * none. Real-time ones (32 and up) come as often as they were sent */
static int sig_take(app_proc_t* p, sigstate_t* st, uint64_t set, sigq_info_t* i) {
    for (;;) {
        uint64_t mine = st->pending & set, ready = mine | (p->sig_pending & set);
        if (!ready) return 0;
        int sig = __builtin_ctzll(ready) + 1;
        uint64_t bit = 1ull << (sig - 1), *from = mine & bit ? &st->pending : &p->sig_pending;
        if (!(__atomic_fetch_and(from, ~bit, __ATOMIC_SEQ_CST) & bit)) continue;      /* (another thread was faster) */
        int thread = -1;
        if (mine & bit) thread = st == &p->msig ? 0 : (int)((athread_t*)((uint8_t*)st - __builtin_offsetof(athread_t, sig)) - p->threads) + 1;
        int left = sigq_take(p->seq, thread, sig, i);
        if (left > 0) SIG_OR(*from, bit);
        if (left < 0) {
            if (sig >= 32) continue;                   /* (its note went with another) */
            *i = (sigq_info_t){ sig, SIGQ_USER, p->seq, p->ruid, 0, 0 };     /* (the system's own: SIGPIPE...) */
        }
        if (i->code == SIGQ_TIMER) ktimer_taken(p->seq, i->status);
        return sig;
    }
}

/* the call in r once more: back at its instruction (syscall or int 0x80, two bytes) */
static void call_again(sysframe_t* r, uint64_t slot) { r->rip -= 2; r->rax = slot; }

/* the thread goes back to ring 3 with registers r: its pending signals now
 * (cut: the call that ends here was cut short by one - cut_short) */
static void sig_check(app_proc_t* p, sysframe_t* r, int cut, uint64_t slot) {
    for (int guard = 0; guard < 64; guard++) {
        if (p->stopped) stop_wait(p);                  /* (stopped: not back to its code until SIGCONT) */
        sigstate_t* st = sigst(p);
        sigq_info_t i;
        int sig = sig_take(p, st, ~st->blocked, &i);
        if (!sig) {                                    /* (stopped and gone on, or another thread took it: no handler ran) */
            if (cut == 2 || (cut && guard)) call_again(r, slot);
            return;
        }
        int d = p->sig_disp[sig];
        if (d == BANANA_SIG_CATCH && cut && ((p->sig_told >> (sig - 1)) & 1 ? (p->sig_again >> (sig - 1)) & 1 : cut == 2)) {
            call_again(r, slot);
            cut = 0;
        }
        if (d == BANANA_SIG_CATCH && sig_deliver(p, r, &i, 0, 0)) return;
        if (d == BANANA_SIG_IGNORE) continue;
        /* the default: these are ignored, the rest end the app */
        if (sig == 17 || sig == 18 || sig == 23 || sig == 28) continue;   /* CHLD CONT URG WINCH */
        if (sig >= 19 && sig <= 22) {                  /* STOP TSTP TTIN TTOU: it stops */
            proc_stop(p, sig);
            stop_wait(p);
            continue;
        }
        if (sig == 31 || sig == 11 || (sig >= 4 && sig <= 8))   /* SYS SEGV, ILL TRAP ABRT BUS FPE: it crashed (the others are asked for, or a limit: a shell says so) */
            ksnprintf(p->crash_msg, sizeof(p->crash_msg), "%s: ended by signal %d", p->name, sig);
        p->term_sig = sig;
        leave(p, 128 + sig);
    }
}

/* the calling app ends as soon as its call comes back: killed, its window
 * closed for good, or by a signal it does not handle (sig_check) */
int app_ending(void) {
    app_proc_t* p = cur();
    if (!p) return 0;
    if (p->exit_req || p->kill_req || appwin_kill_requested(p->id)) return 1;
    sigstate_t* st = sigst(p);
    for (uint64_t s = (st->pending | p->sig_pending) & ~st->blocked; s; s &= s - 1) {
        int sig = __builtin_ctzll(s) + 1;
        if (p->sig_disp[sig] == BANANA_SIG_DEFAULT && sig != 23 && sig != 28 && (sig < 17 || sig > 22)) return 1;
    }
    return 0;
}

/* kernel/idt.c, a CPU exception in app code (ring 3): 1 if it went to the
 * app's handler as a signal (the CPU resumes there), 0 to stop the app */
int app_signal_fault(void* regs) {
    sysframe_t* r = (sysframe_t*)regs;
    app_proc_t* p = cur();
    if (!p || !p->sig_entry || (r->cs & 3) != 3) return 0;
    athread_t* t = cur_thread(p);
    if (t ? !t->running : !p->running) return 0;
    uint32_t v = (uint32_t)r->int_no;
    uintptr_t addr = 0;
    int sig, code;
    switch (v) {
    case 14:
        __asm__ volatile("mov %%cr2, %0" : "=r"(addr));
        sig = 11; code = (r->err_code & 1) ? 2 /* SEGV_ACCERR */ : 1 /* SEGV_MAPERR */;
        {
            int past = kshm_past(p->us, addr, (r->err_code & 2) != 0);             /* (a file mapped, past its end) */
            if (past > 0) { sig = 7; code = 2 /* BUS_ADRERR */; }
            else if (past < 0) code = 2;
        }
        break;
    case 13: case 12: sig = 11; code = 128 /* SI_KERNEL */; break;
    case 0:  sig = 8; code = 1 /* FPE_INTDIV */; break;
    case 16: case 19: sig = 8; code = 0; break;
    case 6:  sig = 4; code = 2 /* ILL_ILLOPN */; addr = (uintptr_t)r->rip; break;
    case 1: case 3: sig = 5; code = 1 /* TRAP_BRKPT */; break;
    case 17: sig = 7; code = 1 /* BUS_ADRALN */; break;
    default: return 0;
    }
    if ((sigst(p)->blocked >> (sig - 1)) & 1) return 0;  /* a fault it blocks: it cannot go on */
    sigq_info_t i = { sig, code, p->seq, p->ruid, 0, 0 };
    return sig_deliver(p, r, &i, addr, v);
}

/* the timer interrupted app code (kernel/idt.c via app_preempt) */
static void sig_preempt(app_proc_t* p, void* regs) {
    sysframe_t* r = (sysframe_t*)regs;
    if (!r || (r->cs & 3) != 3) return;
    sigstate_t* st = sigst(p);
    if ((st->pending | p->sig_pending) & ~st->blocked) sig_check(p, r, 0, 0);
}

typedef uint64_t (*sysfn_t)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                            uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);

static void __attribute__((noreturn)) bad_call(app_proc_t* p, uint64_t slot, const char* why) {
    ksnprintf(p->crash_msg, sizeof(p->crash_msg), "%s: %s (system call %u) - it was stopped",
              p->name, why, (uint32_t)slot);
    leave(p, 139);
}

/* the arguments of a call: the first six from the registers, the rest
 * from the app's stack; 0 if they are not what its spec says */
static int gather_args(app_proc_t* p, const sysspec_t* sp, const sysframe_t* r, uint64_t* a, int later) {
    a[0] = r->rdi; a[1] = r->rsi; a[2] = r->rdx; a[3] = r->rcx; a[4] = r->r8; a[5] = r->r9;
    for (int i = 6; i < SYS_ARGS; i++) a[i] = 0;
    uint32_t nargs = (uint32_t)strlen(sp->args);
    if (nargs > 6) {
        /* above the return address of the app's call */
        const uint64_t* st = (const uint64_t*)(uintptr_t)(r->rsp + 8);
        if (!own(p, st, (nargs - 6) * 8)) return 0;
        if (!user_get(p, &a[6], (uintptr_t)st, (nargs - 6) * 8)) return 0;
    }
    return args_ok(p, sp, a, later);
}

#define API_SLOT(f) (__builtin_offsetof(banana_api_t, f) / sizeof(void*))
/* a GPU worker (web_restricted 2, apps/webgl) may also load Mesa and reach
 * the GPU: open/read/seek/close/stat - read-only, and only in gpu_path_ok's
 * folders (a_open, a_stat check) - the GPU calls, threads, cpu_count */
static int gpu_syscall_allowed(uint64_t slot) {
    switch (slot) {
    case API_SLOT(open): case API_SLOT(read): case API_SLOT(seek): case API_SLOT(close):
    case API_SLOT(stat): case API_SLOT(fd_info): case API_SLOT(gpu_call): case API_SLOT(drm_ioctl):
    case API_SLOT(vm_map_fd):   /* (ld.so maps the libraries it may read) */
    case API_SLOT(thread_create): case API_SLOT(thread_join): case API_SLOT(thread_exit):
    case API_SLOT(thread_start): case API_SLOT(thread_detach): case API_SLOT(wait): case API_SLOT(wake):
    case API_SLOT(cpu_count):
        return 1;
    default: return 0;
    }
}
/* ── what a confined program may call ──
 * Only what is named here: a call added later is refused until somebody
 * thought of it. CF_LOOK: it depends on what it asks (confine_denies); CF_BIT + n:
 * with bit n of what it keeps */
enum { CF_NO = 0, CF_YES, CF_LOOK, CF_BIT };
static uint8_t g_cf[API_SLOTS];
static void confine_table(void) {
#define CF(f) g_cf[__builtin_offsetof(banana_api_t, f) / sizeof(void*)]
#define MAY(f) CF(f) = CF_YES
#define WITH(bit, f) CF(f) = (uint8_t)(CF_BIT + __builtin_ctz(bit))
    /* itself: its memory, threads, time, signals */
    MAY(exit); MAY(malloc); MAY(free); MAY(realloc); MAY(vm_unmap); MAY(mem_info); MAY(memfd_create);
    MAY(thread_create); MAY(thread_join); MAY(thread_id); MAY(thread_exit); MAY(thread_start); MAY(thread_detach);
    MAY(tls_set); MAY(wait); MAY(wake); MAY(cpu_count); MAY(sched_affinity); MAY(proc_nice);
    MAY(ticks_ms); MAY(sleep_ms); MAY(yield); MAY(localtime); MAY(time_utc); MAY(utc_offset); MAY(uptime_ns); MAY(proc_alarm);
    MAY(random); MAY(language); MAY(app_id); MAY(interrupted); MAY(confine);
    MAY(sig_entry); MAY(sig_action); MAY(sig_mask); MAY(sig_send); MAY(sig_altstack); MAY(sig_pending); MAY(sig_suspend);
    /* who is confined with it (confine_sees) */
    MAY(proc_fork); MAY(proc_wait); MAY(proc_ids); MAY(proc_setpgid); MAY(proc_setsid); MAY(proc_kill); MAY(proc_list);
    /* its descriptors, its terminal */
    MAY(read); MAY(write); MAY(seek); MAY(close); MAY(poll); MAY(poll_mask); MAY(poll_word);
    MAY(fd_pipe); MAY(fd_socketpair); MAY(fd_dup); MAY(fd_fcntl); MAY(fd_info); MAY(fd_sync); MAY(fd_sendfds); MAY(fd_recvfds);
    MAY(sock_bind); MAY(sock_listen); MAY(sock_accept); MAY(sock_connect); MAY(sock_send); MAY(sock_recv);
    MAY(sock_shutdown); MAY(sock_opt); MAY(sock_name); MAY(sock_ctl);
    MAY(getchar); MAY(trygetchar); MAY(readline); MAY(set_color); MAY(clear_screen); MAY(term_size); MAY(set_cursor); MAY(tty_ioctl);
    /* files: where its paths say (fs/fs.c within()) */
    MAY(open); MAY(remove); MAY(mkdir); MAY(rename); MAY(getcwd); MAY(chdir);
    MAY(fs_fdstat); MAY(fs_chmod); MAY(fs_chown); MAY(fs_symlink); MAY(fs_readlink); MAY(fs_utime); MAY(fs_utimes);
    MAY(fs_unlink); MAY(fs_fdattr); MAY(fs_fdpath); MAY(fs_link); MAY(fs_statfs);
    /* drawing into its own memory */
    MAY(draw_text); MAY(font_draw); MAY(font_width); MAY(font_metrics);
    CF(stat) = CF(readdir) = CF(fs_ustat) = CF_LOOK;    /* (as open, but never on another core: syscall_here) */
    CF(vm_map) = CF(vm_protect) = CF(vm_map_fd) = CF_LOOK;
    CF(sock_open) = CF(resolve) = CF(proc_cred) = CF(ipc) = CF(auth) = CF_LOOK;
    WITH(BANANA_KEEP_EXEC, proc_exec);
    WITH(BANANA_KEEP_NET, http_get); WITH(BANANA_KEEP_NET, http_request); WITH(BANANA_KEEP_NET, http_fetch); WITH(BANANA_KEEP_NET, http_save);
    WITH(BANANA_KEEP_WINDOW, win_open); WITH(BANANA_KEEP_WINDOW, win_pixels); WITH(BANANA_KEEP_WINDOW, win_update);
    WITH(BANANA_KEEP_WINDOW, win_event); WITH(BANANA_KEEP_WINDOW, win_close); WITH(BANANA_KEEP_WINDOW, win_set_title);
    WITH(BANANA_KEEP_WINDOW, win_size); WITH(BANANA_KEEP_WINDOW, win_set_resizable); WITH(BANANA_KEEP_WINDOW, win_media_keys);
    WITH(BANANA_KEEP_WINDOW, win_wheel); WITH(BANANA_KEEP_WINDOW, win_dropped); WITH(BANANA_KEEP_WINDOW, win_capture_mouse);
    WITH(BANANA_KEEP_WINDOW, win_mouse_captured); WITH(BANANA_KEEP_WINDOW, win_popup); WITH(BANANA_KEEP_WINDOW, win_popup_done);
    WITH(BANANA_KEEP_WINDOW, win_raw_keys); WITH(BANANA_KEEP_WINDOW, key_mods); WITH(BANANA_KEEP_WINDOW, key_down);
    WITH(BANANA_KEEP_WINDOW, gamepad); WITH(BANANA_KEEP_WINDOW, screen_size); WITH(BANANA_KEEP_WINDOW, image_load);      /* (decoded in the kernel) */
    WITH(BANANA_KEEP_CLIPBOARD, clipboard_set); WITH(BANANA_KEEP_CLIPBOARD, clipboard_get);
    WITH(BANANA_KEEP_AUDIO, audio_play); WITH(BANANA_KEEP_AUDIO, audio_beep); WITH(BANANA_KEEP_AUDIO, audio_busy);
    WITH(BANANA_KEEP_AUDIO, audio_queued_ms); WITH(BANANA_KEEP_AUDIO, audio_stop); WITH(BANANA_KEEP_AUDIO, audio_volume);
    WITH(BANANA_KEEP_MIC, mic); WITH(BANANA_KEEP_CAMERA, camera);
    WITH(BANANA_KEEP_GPU, gpu_call); WITH(BANANA_KEEP_GPU, drm_ioctl);
#undef CF
#undef MAY
#undef WITH
}

/* p, confined, makes call slot with these arguments: 0 it may; else what the
 * call gives back (EPERM, or no pointer) in *no */
static int confine_denies(const app_proc_t* p, uint64_t slot, const uint64_t* a, int64_t* no) {
    confine_t* c = (confine_t*)p->cred.only;
    uint32_t how = g_cf[slot], keep = c->keep;
    int ok = how == CF_YES || (how >= CF_BIT && (keep >> (how - CF_BIT) & 1u));
    if (how == CF_LOOK) {
        if (slot == API_SLOT(sock_open))
            ok = a[0] == 1 || (keep & BANANA_KEEP_NET) || ((keep & BANANA_KEEP_UDP) && (a[1] & 0xFu) == 2);      /* (AF_UNIX; SOCK_DGRAM) */
        else if (slot == API_SLOT(resolve)) ok = (keep & (BANANA_KEEP_NET | BANANA_KEEP_UDP)) != 0;
        else if (slot == API_SLOT(vm_map) || slot == API_SLOT(vm_protect) || slot == API_SLOT(vm_map_fd))
            ok = !(a[2] & UVM_EXEC) || (keep & (BANANA_KEEP_JIT | BANANA_KEEP_EXEC));
        else if (slot == API_SLOT(auth)) ok = a[0] == BANANA_AUTH_MODERN;           /* (what every program says as it starts) */
        else if (slot == API_SLOT(proc_cred)) ok = a[0] == BANANA_CRED_GET || a[0] == BANANA_CRED_GROUPS || a[0] == 7 || a[0] == 8;     /* (the umask, limits) */
        else if (slot == API_SLOT(ipc))                 /* (signals, timers, the clock; the rest is found by its name) */
            ok = (keep & BANANA_KEEP_IPC) || a[0] == BANANA_IPC_NONE || (a[0] >= BANANA_IPC_SIGSEND && a[0] <= BANANA_IPC_CPUTIME);
        else ok = 1;
    }
    if (ok) return 0;
    /* (-13, EACCES, where a call says why; -1 is some other error there) */
    *no = slot == API_SLOT(vm_map) || slot == API_SLOT(win_pixels) ? 0
        : slot == API_SLOT(sock_open) || slot == API_SLOT(proc_exec) || slot == API_SLOT(ipc) || slot == API_SLOT(proc_cred) ? -13 : -1;
    if (c->said < 8) {
        c->said++;
        klog("confine: %s (%d) may not call %s\n", p->name, p->seq, g_spec[slot].name);
    }
    return 1;
}

/* ... and made it, without success: an error that would tell it of a file
 * that is none of its business (EEXIST, ENOENT, ENOTDIR) is EACCES */
static int confine_hides(uint64_t slot, const uint64_t* a) {
    if (slot == API_SLOT(fs_fdattr)) return (int)a[0] == -1;
    if (slot == API_SLOT(fs_symlink)) return !fs_known((const char*)(uintptr_t)a[1]);
    if (slot != API_SLOT(open) && slot != API_SLOT(stat) && slot != API_SLOT(readdir) && slot != API_SLOT(remove) && slot != API_SLOT(mkdir) &&
        slot != API_SLOT(rename) && slot != API_SLOT(chdir) && slot != API_SLOT(fs_ustat) && slot != API_SLOT(fs_chmod) && slot != API_SLOT(fs_chown) &&
        slot != API_SLOT(fs_readlink) && slot != API_SLOT(fs_utime) && slot != API_SLOT(fs_utimes) && slot != API_SLOT(fs_unlink) &&
        slot != API_SLOT(fs_link) && slot != API_SLOT(fs_statfs) && slot != API_SLOT(proc_exec)) return 0;
    for (int i = 0; g_spec[slot].args[i] == 's'; i++) {
        const char* s = (const char*)(uintptr_t)a[i];
        if (s && strncmp(s, "/dev/", 5) && strncmp(s, "/proc/", 6) && !fs_known(s)) return 1;      /* (those two said so themselves) */
    }
    return 0;
}

static int web_syscall_allowed(uint64_t slot) {
    switch (slot) {
    case API_SLOT(exit): case API_SLOT(malloc): case API_SLOT(free):
    case API_SLOT(realloc): case API_SLOT(ticks_ms): case API_SLOT(uptime_ns): case API_SLOT(sleep_ms):
    case API_SLOT(yield): case API_SLOT(vm_map): case API_SLOT(vm_unmap):
    case API_SLOT(vm_protect): case API_SLOT(tls_set): case API_SLOT(thread_id):
    /* Read-only UTC/timezone queries back Date/Intl in the SDK runtime. */
    case API_SLOT(time_utc): case API_SLOT(utc_offset):
    case API_SLOT(localtime): case API_SLOT(random): case API_SLOT(web_ipc):
        return 1;
    default: return 0;
    }
}

/* ── a call's typed pointers into the mapped region, on another core ──
 * copied into this core's buffer before the call (only if every page is
 * there and writable - the call may write any of them), the call given
 * the buffer, copied back after. Interrupts are off for the whole call:
 * the buffer is this core's alone. */
#define HERE_BUF 1024
#define HERE_MAX 4
typedef struct { int n; uint64_t va[HERE_MAX]; uint32_t len[HERE_MAX]; uint8_t* k[HERE_MAX]; } here_buf_t;
static uint8_t g_here_buf[SMP_MAX_CPUS][HERE_BUF] __attribute__((aligned(64)));

static int here_typed(char c) { return c == 'I' || c == 'L' || c == 'o' || c == 'b' || c == 'B' || c == 'C'; }

/* n bytes of the program's at va into k (NULL: only looked at - are they
 * there, and with wr may they be written?), now: 0, or -1 when that has to
 * wait. Its older heap is always there (kernel/umem.c): only looked at whose
 * it is */
static int now_in(app_proc_t* p, uint64_t va, void* k, uint32_t n, int wr) {
    if (in_uvm(va)) return uvm_copy_in_now(p->us, (uintptr_t)va, k, n, wr);
    if (!umem_owns(p->mem, (const void*)(uintptr_t)va, n)) return -1;
    if (k) user_copy(k, (const void*)(uintptr_t)va, n);
    return 0;
}
static int now_out(app_proc_t* p, uint64_t va, const void* k, uint32_t n) {
    if (in_uvm(va)) return uvm_copy_out_now(p->us, (uintptr_t)va, k, n);
    if (!umem_owns(p->mem, (const void*)(uintptr_t)va, n)) return -1;
    user_copy((void*)(uintptr_t)va, k, n);
    return 0;
}

/* a string argument (a path) in the mapped region - the app's image, a
 * thread's stack: copied into this core's string buffer k, a page at a
 * time up to its end, if every page is there; NULL: the boot core reads it
 * (not there, too long, a third string) */
#define HERE_STRS 2
static char g_here_str[SMP_MAX_CPUS][HERE_STRS][FS_PATH_LEN] __attribute__((aligned(64)));

static char* here_str(app_proc_t* p, int c, int k, uint64_t va) {
    if (k >= HERE_STRS || c <= 0 || c >= SMP_MAX_CPUS) return NULL;
    char* d = g_here_str[c][k];
    uint32_t got = 0;
    while (got < FS_PATH_LEN) {
        uint32_t n = 4096u - (uint32_t)((va + got) & 4095u);
        if (n > FS_PATH_LEN - got) n = FS_PATH_LEN - got;
        if (now_in(p, va + got, d + got, n, 0) != 0) return NULL;
        for (uint32_t i = got; i < got + n; i++) if (!d[i]) return d;
        got += n;
    }
    return NULL;
}

static int here_in(app_proc_t* p, const sysspec_t* sp, uint64_t* a, here_buf_t* hb) {
    hb->n = 0;
    uint32_t off = 0;
    int c = cpu_id();
    if (c <= 0 || c >= SMP_MAX_CPUS) return 0;
    for (int i = 0; sp->args[i] && i < SYS_ARGS; i++) {
        if (!a[i] || !here_typed(sp->args[i])) continue;
        uint64_t n;
        switch (sp->args[i]) {
        case 'b': n = (int32_t)a[i + 1] > 0 ? (uint64_t)(int32_t)a[i + 1] : 1; break;
        case 'B': case 'C': n = a[i + 1] ? a[i + 1] : 1; break;
        case 'I': n = 4; break;
        case 'L': n = 8; break;
        default:  n = sp->osize; break;
        }
        if (hb->n == HERE_MAX || n > HERE_BUF - off) return 0;
        uint8_t* k = g_here_buf[c] + off;
        if (now_in(p, a[i], k, (uint32_t)n, 1) != 0) return 0;
        hb->va[hb->n] = a[i]; hb->len[hb->n] = (uint32_t)n; hb->k[hb->n] = k; hb->n++;
        a[i] = (uint64_t)(uintptr_t)k;
        off += ((uint32_t)n + 15u) & ~15u;
    }
    return 1;
}
/* A page that was there before the call may be gone after it: moved,
 * compressed, shared by a fork another thread made. It is brought back then,
 * which may wait on the boot core - so what is written must not be in this
 * core's buffer any more: the next call here has that one. 1, or 0: the
 * program has no such memory now */
static __attribute__((noinline)) int here_out_wait(app_proc_t* p, here_buf_t* hb, int from) {
    uint8_t mine[HERE_BUF];
    const uint8_t* core = hb->k[0];
    memcpy(mine, core, HERE_BUF);
    int ok = 1;
    for (int i = from; i < hb->n; i++) ok &= user_put(p, (uintptr_t)hb->va[i], mine + (hb->k[i] - core), hb->len[i]);
    return ok;
}
static int here_out(app_proc_t* p, here_buf_t* hb) {
    for (int i = 0; i < hb->n; i++)
        if (now_out(p, hb->va[i], hb->k[i], hb->len[i]) != 0) return here_out_wait(p, hb, i);
    return 1;
}
/* ... and what is in core c's pipe buffer (pipe_here) */
static uint8_t* g_pipe_buf[SMP_MAX_CPUS];
static int pipe_out(app_proc_t* p, int c, uintptr_t to, uint32_t n) {
    uint8_t* k = g_pipe_buf[c];
    if (now_out(p, to, k, n) == 0) return 1;
    g_pipe_buf[c] = NULL;                                  /* (the next one makes another) */
    int ok = user_put(p, to, k, n);
    kfree(k);
    return ok;
}

/* a wait on another core: it sleeps there (task_park). The word is read
 * through the kernel's address of it (a page of the mapped region: by the
 * tables - not there now, the boot core waits) */
static int wait_here(app_proc_t* p, sysframe_t* r, uint64_t* a) {
    if (!a[0]) return 0;
    int to = (int)a[2];
    /* its end on the clock, rounded up, as a_wait's: the tick's whole ms
     * (timer_ms, task_park's timeout) ended a 1 ms wait begun at x.7 ms at
     * x+1 - 0.3 ms on (posixtest: "shortest 280 us") */
    uint32_t end = to > 0 ? timer_ms_exact() + (uint32_t)to : 0;
    for (;;) {
        /* what is left of its timeout: also what the boot core waits, if it
         * goes there (its third argument, rdx) */
        int left = to;
        if (to > 0) {
            left = (int)(int32_t)(end - timer_ms());
            if (timer_passed(end)) left = 0;
            else if (left <= 0) left = 1;   /* (the tick is ahead of the clock: the rest of the ms) */
        }
        r->rdx = (uint64_t)(int64_t)left;
        if (p->exit_req || p->kill_req) return 0;
        /* (looked up each time: while it was parked the page may have gone) */
        int shared = 0;
        volatile int* w = in_uvm(a[0]) ? uvm_int_now(p->us, (uintptr_t)a[0], &shared) : (volatile int*)(uintptr_t)a[0];
        if (!w) return 0;
        /* the value changed already: nothing to wait for */
        if (word_now(w) != (int)a[1]) { r->rax = 0; return 1; }
        if (to > 0 && left == 0) { r->rax = 1; return 1; }
        /* it sleeps here, on this core (a signal for it: the boot core
         * delivers that first) */
        if (sig_waiting(p)) return 0;
        int rc = task_park(shared ? w : (volatile int*)(uintptr_t)a[0], w, shared ? IN_SHARED : p->id, (int)a[1], left);
        if (rc < 0) return 0;
        if (rc == 1 && to > 0 && !timer_passed(end)) continue;   /* (timed out by the tick: the rest) */
        if (rc != 2) {
            /* (a signal too: its handler runs before the program goes on. It
             * went back without, looked whether one had run, waited again -
             * and slept on, the handler run just before: sem_timedwait was
             * not EINTR now and then) */
            if (sig_waiting(p)) {
                if (rc == 1) r->rdx = 0;        /* (its time is over: no second wait there) */
                return 0;
            }
            r->rax = (uint64_t)rc;
            return 1;
        }
        /* only let go: look again (a wake lost in between shows in the word) */
    }
}

static int call_here(app_proc_t* p, uint64_t slot, sysframe_t* r, uint64_t* a);
static long ipc_call(app_proc_t* p, int op, banana_ipc_t* q);       /* (further down) */

/* ── read / write of a pipe, on another core ──────────────────────────
 * Done here: a read with something waiting (or the end), a write with room
 * for all of it (up to PIPE_HERE bytes); one that must wait sleeps here
 * (kpipe_park: any change to a pipe wakes it, and it tries again - maybe on
 * another core, so from the start). Anything else - another kind of file, a
 * write with no reader (SIGPIPE), a pipe not written yet (its buffer is
 * made there), a signal waiting - goes home before
 * anything changed. The
 * pipe has its own lock, shared by its two ends (kernel/kfile.c); the descriptor is taken under the
 * process's fd_lock, so a close by another thread cannot free it under us.
 * The program's memory goes through this core's buffer, by the page tables
 * (it may be swapped out: then home too). */
#define PIPE_HERE (16u << 10)
typedef struct { uint64_t n[2]; } __attribute__((aligned(64))) here_n_t;   /* (a core's own cache line) */
static here_n_t g_pipe_here[SMP_MAX_CPUS];   /* reads, writes done here */

static here_n_t g_sock_here[SMP_MAX_CPUS];   /* socket reads, writes done here */
void app_sock_here(uint64_t* rd, uint64_t* wrn) {
    *rd = *wrn = 0;
    for (int c = 0; c < SMP_MAX_CPUS; c++) { *rd += g_sock_here[c].n[0]; *wrn += g_sock_here[c].n[1]; }
}

/* a read or write of f may be done on any core: a pipe's, a socket's
 * (sock: the caller's), a /proc text's read, /dev/null's, zero's, full's -
 * memory and locks only */
static int rw_anywhere(const kfile_t* f, int wr, int sock) {
    if (!f) return 0;
    if (f->type == KF_PIPE) return 1;
    if (f->type == KF_SOCK) return sock && f->sock;
    if (f->type == KF_MEM) return !wr;
    return f->type == KF_DEV && f->dev < KF_DEV_RANDOM;      /* (random: its pool is the boot core's; a drive waits) */
}

/* sock: send() or recv(), now: with MSG_DONTWAIT */
static int pipe_here(app_proc_t* p, sysframe_t* r, int wr, int sock, int now) {
    int c = cpu_id();
    if (c <= 0 || c >= SMP_MAX_CPUS) return 0;
    int fd = (int)r->rdi;
    uintptr_t buf = (uintptr_t)r->rsi;
    uint64_t len = r->rdx;
    if (fd < 0 || fd >= APP_FDS || !buf || !len || len > PIPE_HERE) return 0;
    fd = (int)spec_index((uint32_t)fd, APP_FDS);
    kfile_t* f = NULL;
    uintptr_t fl = spin_lock_irq(&p->fd_lock);
    f = p->fdt[fd];
    if (sock && f && f->type != KF_SOCK && !(f->type == KF_PIPE && f->is_sock)) f = NULL;     /* (ENOTSOCK: home) */
    f = rw_anywhere(f, wr, 1) ? kfile_ref(f) : NULL;
    spin_unlock_irq(&p->fd_lock, fl);
    if (!f) return 0;
    int done = 0;
    long rc = 0;
    uint32_t n = (uint32_t)len;
    if (f->type == KF_DEV || f->type == KF_MEM) {
        /* a device's, a /proc text's: as a_read / fd_write do it (the
         * app's buffer looked at first: what is taken must reach it) */
        if (!(f->flags & (wr ? KF_WRITE : KF_READ))) goto out;
        if (wr ? !own(p, (const void*)buf, n) : now_in(p, buf, NULL, n, 1) != 0) goto out;     /* (a write: nothing of it is read) */
        if (wr) rc = f->dev == KF_DEV_FULL ? -28 : (long)n;
        else if (f->type == KF_DEV && f->dev == KF_DEV_NULL) rc = 0;
        else if (f->type == KF_DEV) {
            if (!g_pipe_buf[c]) g_pipe_buf[c] = (uint8_t*)kmalloc(PIPE_HERE);
            if (!g_pipe_buf[c]) goto out;
            memset(g_pipe_buf[c], 0, n);
            rc = pipe_out(p, c, buf, n) ? (long)n : -14;
        } else {
            uint32_t at = mem_claim(f, &n);
            rc = (long)n;
            if (n && !user_put(p, buf, f->mem + at, n)) rc = -14;
        }
        done = 1;
        goto out;
    }
    if (f->type == KF_SOCK) {
        /* a socket: what finishes now (kernel/usock.c), else home */
        if (!g_pipe_buf[c]) g_pipe_buf[c] = (uint8_t*)kmalloc(PIPE_HERE);
        uint8_t* k = g_pipe_buf[c];
        if (!k || (wr ? now_in(p, buf, k, n, 0) : now_in(p, buf, NULL, n, 1)) != 0) goto out;
        rc = wr ? usock_send_now(f->sock, k, n, usock_nonblock(f->sock) || (f->flags & KF_NONBLOCK)) : usock_recv_now(f->sock, k, n);
        if (rc < 0) goto out;
        if (!wr && rc > 0 && !pipe_out(p, c, buf, (uint32_t)rc)) rc = -14;
        g_sock_here[c].n[wr]++;
        done = 1;
        goto out;
    }
    if (!(f->flags & (wr ? KF_WRITE : KF_READ))) goto out;
    for (;;) {
        c = cpu_id();                                /* (after a sleep: maybe another core) */
        if (c <= 0 || c >= SMP_MAX_CPUS) goto out;
        uint32_t gen = kpipe_generation();
        if (!g_pipe_buf[c]) g_pipe_buf[c] = (uint8_t*)kmalloc(PIPE_HERE);
        uint8_t* k = g_pipe_buf[c];
        /* (a read: every page there and writable first - what is taken
         * from the pipe must reach the app) */
        if (!k || (wr ? now_in(p, buf, k, n, 0) : now_in(p, buf, NULL, n, 1)) != 0) goto out;
        if (wr) rc = kpipe_write_all_now(f, k, n);
        else {
            rc = kpipe_read_now(f, k, n);
            if (rc == -1000) goto out;                  /* (descriptors come with it: the boot core's) */
            if (rc > 0 && !pipe_out(p, c, buf, (uint32_t)rc)) rc = -14;
        }
        if (rc != -11 || now || (f->flags & KF_NONBLOCK)) {
            if (rc == -32 || (rc < 0 && rc != -11 && wr)) goto out;     /* (SIGPIPE and the like: home) */
            break;
        }
        /* it must wait: here, unless something is for the boot core */
        if (p->exit_req || p->kill_req || sig_waiting(p) || f->tmo[wr]) goto out;     /* (SO_RCVTIMEO: home, pipe_io) */
        int pr = kpipe_park(gen, -1);
        if (pr < 0) goto out;
        /* (woken or only let go, every PARK_SLICE_MS: look again) */
    }
    done = 1;
    g_pipe_here[c].n[wr]++;
out:
    kfile_put(f);
    if (done) r->rax = (uint64_t)rc;
    return done;
}

/* a call on another core, interrupts off: 1 if it was done here, 0 if it
 * must go to the boot core (where everything is checked again) */
static int syscall_here(sysframe_t* r) {
    uint64_t slot = r->rax;
    if (slot >= API_SLOTS) return 0;
    slot = spec_index(slot, API_SLOTS);
    if (!g_local[slot] || !g_spec[slot].args) return 0;
    app_proc_t* p = cur();
    if (!p || p->web_restricted || p->exit_req || p->kill_req) return 0;     /* (the boot core ends it) */
    if (p->cred.only && g_cf[slot] != CF_YES) return 0;  /* (confined: looked at there) */
    if (slot == API_SLOT(read) || slot == API_SLOT(write)) return pipe_here(p, r, slot == API_SLOT(write), 0, 0);
    /* send()/recv() with no flags but MSG_DONTWAIT and no address: a
     * connected TCP socket's, a pair's, as read/write (pipe_here) */
    if (slot == API_SLOT(sock_send) || slot == API_SLOT(sock_recv)) {
        if ((r->rcx & ~0x60ull) || r->r8 || r->r9) return 0;     /* (MSG_TRUNC, the C library's recvmsg: nothing to a stream) */
        return pipe_here(p, r, slot == API_SLOT(sock_send), 1, (r->rcx & 0x40) != 0);
    }
    uint64_t a[SYS_ARGS];
    /* App memory in its mmap region (thread stacks, big mallocs) may be in
     * the swap area on the disk, and a fault may not happen here (interrupts
     * off). Numbers: never looked at (the vm_* calls' addresses, tls_set's, wake's and
     * wait's). Strings and typed pointers (I L o b B C): through this core's
     * buffers, copied in and out by the tables (here_str, here_in / here_out).
     * Anything else there - pointers a call checks itself - goes to the boot
     * core, where a fault may wait. Checked before the arguments are read
     * (that reads the stack) */
    const char* sp = g_spec[slot].args;
    int numbers = slot == API_SLOT(vm_map) || slot == API_SLOT(vm_unmap) || slot == API_SLOT(vm_protect) ||
                  slot == API_SLOT(wake) || slot == API_SLOT(wait) || slot == API_SLOT(tls_set) ||
                  slot == API_SLOT(fd_pipe);   /* (its fds: call_here writes them, through the copy) */
    uint32_t nargs = (uint32_t)strlen(sp);
    if (nargs > 6 && in_uvm(r->rsp)) return 0;
    uint64_t reg[6] = { r->rdi, r->rsi, r->rdx, r->rcx, r->r8, r->r9 };
    char* str[6] = { 0 };
    int nstr = 0;
    for (uint32_t i = 0; i < nargs && i < 6; i++) {
        if (reg[i] && sp[i] == 's') {
            if (!(str[i] = here_str(p, cpu_id(), nstr++, reg[i]))) return 0;
            continue;
        }
        if (in_uvm(reg[i]) && !here_typed(sp[i]) && !(numbers && (sp[i] == 'i' || sp[i] == 'W'))) return 0;
    }
    /* the copied strings: not checked again (no app memory is read for them) */
    sysframe_t rr = *r;
    uint64_t* rp[6] = { &rr.rdi, &rr.rsi, &rr.rdx, &rr.rcx, &rr.r8, &rr.r9 };
    for (int i = 0; i < 6; i++) if (str[i]) *rp[i] = 0;
    if (!gather_args(p, &g_spec[slot], &rr, a, 0)) return 0;
    for (int i = 0; i < 6; i++) if (str[i]) a[i] = (uint64_t)(uintptr_t)str[i];
    for (uint32_t i = 6; i < nargs && i < SYS_ARGS; i++)
        if (a[i] && sp[i] == 's') { if (!(a[i] = (uint64_t)(uintptr_t)here_str(p, cpu_id(), nstr++, a[i]))) return 0; }
        else if (in_uvm(a[i]) && !here_typed(sp[i]) && !(numbers && sp[i] == 'i')) return 0;
    if (g_local[slot] == LOCAL_WAIT) return wait_here(p, r, a);
    if ((slot == API_SLOT(vm_unmap) || (slot == API_SLOT(vm_map) && (a[3] & UVM_FIXED))) && kshm_tracked_at(p->us, (uintptr_t)a[0], a[1])) return 0;
    here_buf_t hb;
    if (!here_in(p, &g_spec[slot], a, &hb)) return 0;
    int done = call_here(p, slot, r, a);
    if (done && !here_out(p, &hb)) r->rax = (uint64_t)-14;     /* EFAULT */
    return done;
}

/* fd_lock held: may the descriptor table's reference to f be let go on
 * this core? 1: yes, kfile_put(f) after the lock (its release takes only
 * memory and locks - a pipe's, a device's, a /proc text's, a folder's
 * path); 2: let go here already (others hold it: the last release, a
 * file's or a terminal's, stays where they are - the boot core); 0: no,
 * home */
static int drop_here(kfile_t* f) {
    /* (a socket pair's last end may close descriptors in flight - any kind: home) */
    if ((f->type == KF_PIPE && !f->is_sock && !f->fifo) || f->type == KF_DEV || f->type == KF_MEM || f->type == KF_DIR) return 1;
    for (;;) {
        int n = f->refs;
        if (n <= 1) return 0;
        if (__sync_bool_compare_and_swap(&f->refs, n, n - 1)) return 2;
    }
}

static int call_here(app_proc_t* p, uint64_t slot, sysframe_t* r, uint64_t* a) {
    if (slot == API_SLOT(fs_ustat) || slot == API_SLOT(readdir)) {
        /* the file tree, looked up here (fs/fs.c fs_stat_now): what it
         * already has in memory, with the app's rights. Anything else -
         * /proc, a folder not read from the disk yet, a link, no right, not
         * there, an older program's /home/banana - goes home first */
        const char* path = (const char*)(uintptr_t)a[0];
        char pp[FS_PATH_LEN];
        if (!path || !p->modern || procfs_path(path, pp, sizeof(pp)) || !strncmp(path, "/dev/", 5)) return 0;
        const fs_cred_t* oc = fs_cred_swap(&p->cred);
        int done = 0;
        if (slot == API_SLOT(fs_ustat)) {
            fs_stat_t st;
            int k = fs_stat_now(path, (int)a[1], &st);
            if (k == 1) {
                ustat_fill((banana_ustat_t*)(uintptr_t)a[2], &st);
                r->rax = 0;
                done = 1;
            } else if (k) {                          /* (not there: what a_fs_ustat says) */
                r->rax = (uint64_t)(k == 3 ? -20 : k == 4 ? -40 : -2);
                done = 1;
            }
        } else {
            banana_dirent_t* ent = (banana_dirent_t*)(uintptr_t)a[2];
            int is_dir = 0;
            uint64_t size = 0;
            int k = fs_readdir_now(path, (int)a[1], ent->name, (int)sizeof(ent->name), &is_dir, &size);
            if (k == 1) { ent->size = (unsigned int)size; ent->is_dir = is_dir; r->rax = 0; done = 1; }
            else if (k == 2) { r->rax = (uint64_t)-1; done = 1; }
        }
        fs_cred_swap(oc);
        return done;
    }
    if (slot == API_SLOT(ipc)) {
        /* clock(): some programs read it in a loop. Threads that end move
         * their time into the process's on the boot core: with some, there */
        banana_ipc_t* q = (banana_ipc_t*)(uintptr_t)a[1];
        if (!q || (int)a[0] != BANANA_IPC_CPUTIME) return 0;
        for (int k = 0; k < APP_THREADS; k++) if (p->threads[k].used) return 0;
        r->rax = (uint64_t)ipc_call(p, BANANA_IPC_CPUTIME, q);
        return 1;
    }
    if (slot == API_SLOT(win_update)) {
        /* the frame copied into what the desktop shows, here (kernel/winsrv.c
         * keeps it apart from the desktop drawing it); the desktop draws it
         * on its next frame. End task: the tick sends the thread home at
         * once (app_wants_home) */
        appwin_update((int)a[0], p->id);
        r->rax = 0;
        return 1;
    }
    if (slot == API_SLOT(yield)) {
        /* (on the boot core it also paints and looks for Ctrl+C - here the
         * tick sends a focused terminal app's thread home every AP_HOME_MS
         * for that) */
        task_ap_yield();
        r->rax = 0;
        return 1;
    }
    if (slot == API_SLOT(sig_mask)) {
        /* the thread's own mask (a[1] a[2]: the app's, checked, or this
         * core's copy of them). One that lets a waiting signal through goes
         * home: it is delivered before the call returns */
        const uint64_t* set = (const uint64_t*)(uintptr_t)a[1];
        uint64_t* old = (uint64_t*)(uintptr_t)a[2];
        int c = cpu_id();
        const uint8_t* hb0 = (c > 0 && c < SMP_MAX_CPUS) ? g_here_buf[c] : NULL;
        #define HERE_PTR(x) (hb0 && (const uint8_t*)(x) >= hb0 && (const uint8_t*)(x) < hb0 + HERE_BUF)
        if ((set && !HERE_PTR(set) && !own(p, set, 8)) || (old && !HERE_PTR(old) && !own(p, old, 8))) return 0;
        #undef HERE_PTR
        sigstate_t* st = sig_state(p);
        uint64_t nb = st->blocked;
        if (set) {
            if (sig_mask_new(st->blocked, (int)a[0], *set, &nb) != 0) return 0;
            if ((st->pending | p->sig_pending) & ~nb) return 0;
        }
        if (old) *old = st->blocked;
        st->blocked = nb;
        r->rax = 0;
        return 1;
    }
    if (slot == API_SLOT(close)) {
        /* what drop_here lets go here: a pipe's end (its release takes the
         * pipe lock), a device's, a /proc text's, or one others still hold.
         * A call on the boot core using it holds a reference of its own
         * (HOLD). A file's, a terminal's, a socket's last one: home (their
         * release is the boot core's) */
        int fd = (int)a[0];
        if (fd < 0 || fd >= APP_FDS) return 0;
        uintptr_t fl = spin_lock_irq(&p->fd_lock);
        kfile_t* f = p->fdt[fd];
        int ok = f && !p->locks ? drop_here(f) : 0;        /* (its locks on the file go too: home) */
        if (ok) { p->fdt[fd] = NULL; p->cloexec[fd] = 0; }
        spin_unlock_irq(&p->fd_lock, fl);
        if (!ok) return 0;
        if (ok == 1) kfile_put(f);
        r->rax = 0;
        return 1;
    }
    if (slot == API_SLOT(fd_info)) {
        /* a pipe, a file, a device, a /proc text, a folder: read under
         * fd_lock as a_fd_info does (no reference taken - none to let go
         * here, which for a file would be the boot core's) */
        int fd = (int)a[0];
        banana_fdinfo_t* o = (banana_fdinfo_t*)(uintptr_t)a[1];
        if (fd < 0 || fd >= APP_FDS || !o) return 0;
        int done = 0;
        uintptr_t fl = spin_lock_irq(&p->fd_lock);
        kfile_t* f = p->fdt[fd];
        fs_file_t* ff = f && f->type == KF_FILE ? fs_file_info(f->fidx) : NULL;
        if (f && (f->type == KF_PIPE || f->type == KF_DEV || f->type == KF_MEM || f->type == KF_DIR || (ff && ff->used))) {
            memset(o, 0, sizeof(*o));
            o->type = f->type == KF_MEM ? KF_FILE : f->type;   /* (as a_fd_info: a /proc file is a file) */
            int rw = f->flags & KF_READ ? (f->flags & (KF_WRITE | KF_APPEND) ? 2 : 0) : 1;
            o->flags = rw | (f->flags & KF_APPEND ? L_O_APPEND : 0) | (f->flags & KF_NONBLOCK ? L_O_NONBLOCK : 0);
            o->is_sock = f->type == KF_PIPE && f->is_sock;
            o->cloexec = p->cloexec[fd];
            o->size = ff ? ff->size : f->type == KF_PIPE ? (unsigned)kpipe_nread(f) : f->type == KF_MEM ? f->mem_len
                    : f->type == KF_DEV ? (unsigned)f->dev : 0;
            o->id = (uintptr_t)f;
            done = 1;
        }
        spin_unlock_irq(&p->fd_lock, fl);
        if (done) r->rax = 0;
        return done;
    }
    if (slot == API_SLOT(fd_pipe)) {
        /* a pipe's two new ends: made and installed here (the release of
         * one, if the second does not fit, takes the pipe lock too) */
        uintptr_t fds = (uintptr_t)a[0];
        int flags = (int)a[1];
        if (!fds || (flags & ~(L_O_NONBLOCK | L_O_CLOEXEC))) return 0;
        if (now_in(p, fds, NULL, 2 * sizeof(int), 1) != 0) return 0;
        kfile_t* rd, * wr;
        if (kfile_pipe(&rd, &wr, flags & L_O_NONBLOCK ? KF_NONBLOCK : 0) != 0) return 0;
        int v[2];
        v[0] = fd_install(p, rd, 0, flags & L_O_CLOEXEC);
        if (v[0] < 0) { kfile_put(wr); r->rax = (uint64_t)(int64_t)v[0]; return 1; }
        v[1] = fd_install(p, wr, 0, flags & L_O_CLOEXEC);
        if (v[1] < 0) { fd_close(p, v[0]); r->rax = (uint64_t)(int64_t)v[1]; return 1; }
        r->rax = 0;
        if (!user_put(p, fds, v, sizeof(v))) {
            fd_close(p, v[0]);
            fd_close(p, v[1]);
            r->rax = (uint64_t)-14;
        }
        return 1;
    }
    if (slot == API_SLOT(fd_dup)) {
        /* another descriptor for a description, all under fd_lock: the
         * reference taken only when a slot is had (none to let go here).
         * Replacing (BANANA_DUP_TO) an empty slot or what drop_here lets go
         * here - a file's or a terminal's last release is the boot core's */
        int fd = (int)a[0], to = (int)a[1], flags = (int)a[2];
        uint64_t most = lim_of(p, LIM_NOFILE);
        if (fd < 0 || fd >= APP_FDS || to < 0 || to >= APP_FDS || (uint64_t)to >= most || to == fd) return 0;
        int cx = (flags & BANANA_DUP_CLOEXEC) != 0;
        int rc = -1, drop = 0;
        kfile_t* old = NULL;
        uintptr_t fl = spin_lock_irq(&p->fd_lock);
        kfile_t* f = p->fdt[fd];
        fs_file_t* ff = f && f->type == KF_FILE ? fs_file_info(f->fidx) : NULL;
        if (f && (f->type != KF_FILE || (ff && ff->used))) {
            if (flags & BANANA_DUP_TO) {
                old = p->fdt[to];
                if (!old || (!p->locks && (drop = drop_here(old)) != 0)) { p->fdt[to] = kfile_ref(f); p->cloexec[to] = (uint8_t)cx; rc = to; }
                else old = NULL;
            } else {
                rc = -24;
                for (int i = to; i < APP_FDS && (uint64_t)i < most; i++)
                    if (!p->fdt[i]) { p->fdt[i] = kfile_ref(f); p->cloexec[i] = (uint8_t)cx; rc = i; break; }
            }
        }
        spin_unlock_irq(&p->fd_lock, fl);
        if (rc == -1) return 0;
        if (drop == 1) kfile_put(old);
        r->rax = (uint64_t)(int64_t)rc;
        return 1;
    }
    if (slot == API_SLOT(fd_fcntl)) {
        /* the close-on-exec flag and the description's flags, under fd_lock
         * (a socket's non-blocking flag is the socket's: home) */
        int fd = (int)a[0], cmd = (int)a[1];
        long arg = (long)a[2];
        if (fd < 0 || fd >= APP_FDS || cmd < 1 || cmd > 4) return 0;
        int done = 0;
        long rc = 0;
        uintptr_t fl = spin_lock_irq(&p->fd_lock);
        kfile_t* f = p->fdt[fd];
        fs_file_t* ff = f && f->type == KF_FILE ? fs_file_info(f->fidx) : NULL;
        if (f && f->type != KF_SOCK && (f->type != KF_FILE || (ff && ff->used))) {
            done = 1;
            if (cmd == 1) rc = p->cloexec[fd] ? 1 : 0;
            else if (cmd == 2) p->cloexec[fd] = (uint8_t)(arg & 1);
            else if (cmd == 3) {
                int rw = f->flags & KF_READ ? (f->flags & (KF_WRITE | KF_APPEND) ? 2 : 0) : 1;
                rc = rw | (f->flags & KF_APPEND ? L_O_APPEND : 0) | (f->flags & KF_NONBLOCK ? L_O_NONBLOCK : 0);
            } else
                f->flags = (f->flags & ~(KF_NONBLOCK | KF_APPEND)) | (arg & L_O_NONBLOCK ? KF_NONBLOCK : 0)
                         | (f->type == KF_FILE && (arg & L_O_APPEND) ? KF_APPEND : 0);
        }
        spin_unlock_irq(&p->fd_lock, fl);
        if (done) r->rax = (uint64_t)rc;
        return done;
    }
    if (slot == API_SLOT(open)) {
        /* /dev/null, zero, full: as dev_open makes them (a description and
         * its descriptor: memory and fd_lock). Anything else: home */
        const char* path = (const char*)(uintptr_t)a[0];
        static const struct { const char* name; int dev; } devs[] = {
            { "/dev/null", KF_DEV_NULL }, { "/dev/zero", KF_DEV_ZERO }, { "/dev/full", KF_DEV_FULL },
        };
        for (unsigned i = 0; path && i < sizeof(devs) / sizeof(devs[0]); i++) {
            if (strcmp(path, devs[i].name)) continue;
            kfile_t* f = kfile_new(KF_DEV, KF_READ | KF_WRITE);
            if (!f) return 0;
            f->dev = devs[i].dev;
            r->rax = (uint64_t)(int64_t)fd_install(p, f, 0, 0);
            return 1;
        }
        return 0;
    }
    if (slot == API_SLOT(seek)) {
        /* a file's or a /proc text's place, as a_seek moves it (fd_lock held:
         * the table's reference keeps the description) */
        int fd = (int)a[0], whence = (int)a[2];
        long off = (long)a[1];
        if (fd < 0 || fd >= APP_FDS) return 0;
        long np = -2;
        uintptr_t fl = spin_lock_irq(&p->fd_lock);
        kfile_t* f = p->fdt[fd];
        fs_file_t* ff = f && f->type == KF_FILE ? fs_file_info(f->fidx) : NULL;
        if (f && (f->type == KF_MEM || (ff && ff->used))) {
            long size = f->type == KF_MEM ? (long)f->mem_len : (long)ff->size;
            long base = whence == BANANA_SEEK_CUR ? (long)f->pos : whence == BANANA_SEEK_END ? size : 0;
            np = base + off;
            if (np < 0) np = -1;
            else f->pos = (uint32_t)np;
        }
        spin_unlock_irq(&p->fd_lock, fl);
        if (np == -2) return 0;
        r->rax = (uint64_t)(int64_t)np;
        return 1;
    }
    if (slot == API_SLOT(fs_fdpath)) {
        /* a folder descriptor's path (openat's): copied under fd_lock - the
         * table's reference keeps it. A file's (the tree walked): home */
        int fd = (int)a[0], cap = (int)a[2];
        char* buf = (char*)(uintptr_t)a[1];
        if (fd < 0 || fd >= APP_FDS || !buf || cap <= 0) return 0;
        int n = -1;
        uintptr_t fl = spin_lock_irq(&p->fd_lock);
        kfile_t* f = p->fdt[fd];
        if (f && f->type == KF_DIR && f->path) {
            n = (int)strlen(f->path);
            if (n >= cap) n = -34;                                    /* ERANGE */
            else memcpy(buf, f->path, (size_t)n + 1);
        }
        spin_unlock_irq(&p->fd_lock, fl);
        if (n == -1) return 0;
        r->rax = (uint64_t)(int64_t)n;
        return 1;
    }
    if (slot == API_SLOT(stat)) {
        /* the older stat (size, folder or not): what the file tree has in
         * memory, as fs_ustat above - /proc and the rest: home */
        const char* path = (const char*)(uintptr_t)a[0];
        banana_stat_t* st = (banana_stat_t*)(uintptr_t)a[1];
        char pp[FS_PATH_LEN];
        if (!path || !st || !p->modern || procfs_path(path, pp, sizeof(pp))) return 0;
        const fs_cred_t* oc = fs_cred_swap(&p->cred);
        fs_stat_t fst;
        int k = fs_stat_now(path, 1, &fst);
        fs_cred_swap(oc);
        if (k == 1) { st->size = fst.is_dir ? 0 : (unsigned)fst.size; st->is_dir = fst.is_dir; r->rax = 0; }
        else if (k) r->rax = (uint64_t)-1;
        return k != 0;
    }
    if (slot == API_SLOT(fs_fdstat)) {
        /* a file's (fs_fdstat_now; fd_lock held: the table's reference
         * keeps it). /proc, folders, memory files...: home */
        int fd = (int)a[0];
        banana_ustat_t* u = (banana_ustat_t*)(uintptr_t)a[1];
        if (fd < 0 || fd >= APP_FDS || !u) return 0;
        fs_stat_t st;
        int ok = 0;
        uintptr_t fl = spin_lock_irq(&p->fd_lock);
        kfile_t* f = p->fdt[fd];
        if (f && f->type == KF_FILE) ok = fs_fdstat_now(f->fidx, &st);
        spin_unlock_irq(&p->fd_lock, fl);
        if (!ok) return 0;
        const fs_cred_t* oc = fs_cred_swap(&p->cred);    /* (ustat_fill: a FAT stick's owner is the caller) */
        ustat_fill(u, &st);
        fs_cred_swap(oc);
        r->rax = 0;
        return 1;
    }
    if (slot == API_SLOT(proc_alarm)) {                              /* (the time, as a_proc_alarm; a timer: home) */
        uint64_t t;
        long long* out = (long long*)(uintptr_t)a[3];
        if ((int)a[0] != -1 || !out || !rtc_now_utc_ns_cached(&t)) return 0;
        out[0] = (long long)t;
        out[1] = 0;
        r->rax = 0;
        return 1;
    }
    if (slot == API_SLOT(time_utc)) {
        uint32_t t;
        if (!rtc_now_utc_cached(&t)) return 0;
        r->rax = t;
        return 1;
    }
    if (slot == API_SLOT(win_event)) {
        /* (a game polls it every frame: it need not visit the boot core) */
        int rc = appwin_event_here((int)a[0], p->id, (banana_event_t*)(uintptr_t)a[1]);
        if (rc < 0) return 0;
        r->rax = (uint64_t)rc;
        return 1;
    }
    sysfn_t fn = (sysfn_t)((void* const*)&g_api)[slot];
    r->rax = fn(a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7], a[8], a[9], a[10], a[11]);
    return 1;
}

/* In a virtual machine, a core that runs app code may never leave the
 * guest: system calls made there stay there, and a busy app thread gives
 * the hypervisor no exit for seconds. VirtualBox on Hyper-V (its "NEM"
 * mode - every Windows PC with WSL 2) runs the machine's timers on such a
 * busy virtual CPU when the others halt: they waited for it, the boot
 * core's tick stopped, and the whole system froze while Minecraft ran.
 * So a core running app code exits to the hypervisor at least once a
 * millisecond, by a write to port 0x80 (the classic I/O delay: no device). */
static int      g_vm_exits = -1;                 /* -1: not known yet */
/* TSC ticks per millisecond, once measured (sys_stamp; 0 before) */
static uint64_t g_tsc_per_ms;
/* (written by every call on its core: each core's on a cache line of its
 * own - packed, four to eight cores wrote one line on every call) */
static struct {
    uint64_t exit_at, probe_at;
    unsigned probe_calls;
} __attribute__((aligned(64))) g_vmx[SMP_MAX_CPUS];

static void vm_exit_now_and_then(int cpu) {
    if (g_vm_exits < 0) {
        uint32_t a, b, c, d;
        __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(1), "c"(0));
        g_vm_exits = (c >> 31) & 1;              /* (a hypervisor) */
    }
    uint64_t per = timer_counter_per_ms();
    if (!g_vm_exits || !per || cpu <= 0 || cpu >= SMP_MAX_CPUS) return;
    /* Reading HPET/PM itself exits the VM - and to the hypervisor's
     * device model: QEMU's HPET is behind its one global lock, so cores
     * reading it every 32 calls queued there (KVM, 16 CPUs: `systest calls`
     * 22 M calls/s with these reads, 101 M without). Once the TSC's rate
     * is known, it alone says when a millisecond has passed; a backwards
     * or jumping TSC only exits early, and every 4,096 calls the clock is
     * read anyway, should the TSC stand still. Before that: the clock,
     * sampled every 32 calls or ~0.03-0.1 ms of TSC. Raw TSC is never a
     * clock or deadline here. */
    uint32_t lo,hi;
    __asm__ volatile("rdtsc":"=a"(lo),"=d"(hi));
    uint64_t stamp=(uint64_t)hi<<32 | lo;
    uint64_t per_ms = g_tsc_per_ms;
    if (per_ms) {
        if (stamp - g_vmx[cpu].probe_at >= per_ms) {
            g_vmx[cpu].probe_at = stamp; g_vmx[cpu].probe_calls = 0;
            __asm__ volatile("outb %%al, $0x80" : : "a"(0));
            return;
        }
        if (++g_vmx[cpu].probe_calls < 4096) return;
        g_vmx[cpu].probe_calls = 0;
        uint64_t now = timer_counter();
        if (now - g_vmx[cpu].exit_at < per) return;
        g_vmx[cpu].exit_at = now;
        g_vmx[cpu].probe_at = stamp;
        __asm__ volatile("outb %%al, $0x80" : : "a"(0));
        return;
    }
    if(stamp-g_vmx[cpu].probe_at<100000 && ++g_vmx[cpu].probe_calls<32)return;
    g_vmx[cpu].probe_at=stamp;g_vmx[cpu].probe_calls=0;
    uint64_t now = timer_counter();
    if (now - g_vmx[cpu].exit_at < per) return;
    g_vmx[cpu].exit_at = now;
    __asm__ volatile("outb %%al, $0x80" : : "a"(0));
}

/* app system calls by where they ran (/proc/syscalls): done on the core
 * the app was on, sent home to the boot core from another core, made on
 * the boot core. Per core, each writes only its own row */
#define SC_LOCAL 0
#define SC_HOME  1
#define SC_BOOT  2
static struct { uint32_t n[3][API_SLOTS_MAX]; } __attribute__((aligned(64))) g_scstat[SMP_MAX_CPUS];
static inline void sc_count(int c, int how, uint64_t slot) {
    if (c >= 0 && c < SMP_MAX_CPUS && slot < API_SLOTS_MAX) g_scstat[c].n[how][slot]++;
}
int app_syscall_stats(char* out, int cap) {
    int len = 0;
    len += ksnprintf(out + len, (size_t)(cap - len), "%-24s %12s %12s %12s\n", "call", "local", "sent-home", "boot-core");
    for (uint64_t s = 0; s < API_SLOTS && s < API_SLOTS_MAX && len < cap - 80; s++) {
        uint64_t t[3] = { 0, 0, 0 };
        for (int c = 0; c < cpu_count() && c < SMP_MAX_CPUS; c++)
            for (int h = 0; h < 3; h++) t[h] += g_scstat[c].n[h][s];
        if (!t[0] && !t[1] && !t[2]) continue;
        len += ksnprintf(out + len, (size_t)(cap - len), "%-24s %12llu %12llu %12llu\n",
                         g_spec[s].name ? g_spec[s].name : "?", (unsigned long long)t[0],
                         (unsigned long long)t[1], (unsigned long long)t[2]);
    }
    return len;
}

/* when each task last left a call made on the boot core (the TSC: see
 * sys_stamp) */
static uint64_t g_sysexit_at[TASK_MAX];
/* calls in a row on the boot core that could have run where the task was
 * (g_local): see the end of app_syscall */
static uint8_t g_anyrun[TASK_MAX];
#define SYSCALL_OFFLOAD_NS 200000ull       /* 0.2 ms of app code between calls */
/* The time stamps of app_syscall only decide whether a thread leaves the
 * boot core: a hint, not a clock. Reading the shared clock (HPET / PM
 * timer) twice a call made every call on the boot core slow in a VM, where
 * each read exits to the hypervisor (KVM: 59 k calls/s at 1 CPU against
 * 1.3 M per core on the others). The TSC serves: the entry stamp is the
 * boot core's, the exit one is taken where the call ends (after an
 * offload, another core's - in step with the boot core's on processors
 * with an invariant TSC and in VMs). Its rate is measured against the
 * clock once 10 ms have passed, until then the clock itself is read. A
 * TSC that stops, drifts or changes speed only makes the hint less exact:
 * nothing that keeps time uses it. */
static uint64_t g_stamp_tsc0, g_stamp_ns0, g_offload_tsc;
static inline uint64_t tsc_now(void) {
    uint32_t lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    return (uint64_t)hi << 32 | lo;
}
/* a stamp, and how much it has to grow for SYSCALL_OFFLOAD_NS */
static uint64_t sys_stamp(uint64_t* offload) {
    if (g_offload_tsc) { *offload = g_offload_tsc; return tsc_now(); }
    uint64_t ns = timer_counter(), tsc = tsc_now();
    if (!g_stamp_ns0) { g_stamp_ns0 = ns; g_stamp_tsc0 = tsc; }
    else if (ns - g_stamp_ns0 >= 10000000ull && tsc > g_stamp_tsc0) {
        uint64_t per = (tsc - g_stamp_tsc0) / ((ns - g_stamp_ns0) / 1000ull);   /* per us */
        if (per) {
            g_offload_tsc = per * (SYSCALL_OFFLOAD_NS / 1000ull);
            g_tsc_per_ms = per * 1000ull;
            for (int k = 0; k < TASK_MAX; k++) g_sysexit_at[k] = 0;   /* (they were ns) */
            *offload = g_offload_tsc;
            return tsc;
        }
    }
    *offload = SYSCALL_OFFLOAD_NS;
    return ns;
}

/* kernel/isr64.asm: int 0x80 (or syscall) from an app, on its thread's kernel stack */
/* A signal cut the call short (it says EINTR, or CUT_READ): 1 if it is one
 * SA_RESTART makes again, 2 for CUT_READ, 0 if not. As on Linux: not one
 * with a time limit (that would begin again too), nor poll() and the sleeps */
static int cut_short(app_proc_t* p, uint64_t slot, sysframe_t* r, int fd) {
    int64_t rc = (int64_t)r->rax;
    int cut = rc == CUT_READ ? 2 : 0;
    if (cut) r->rax = (uint64_t)-4;
    else if (rc != -4 && r->rax != 0xFFFFFFFCull) return 0;     /* (a long, an int) */
    if (p->exit_req || p->kill_req) return 0;
    if (slot == API_SLOT(proc_wait) || slot == API_SLOT(fd_fcntl) || slot == API_SLOT(open)) return 1;
    if (slot == API_SLOT(ipc)) return cut;             /* (a message queue's; the rest is not made again) */
    if (!cut && slot != API_SLOT(read) && slot != API_SLOT(write) && slot != API_SLOT(sock_accept) &&
        slot != API_SLOT(sock_send) && slot != API_SLOT(sock_recv) && slot != API_SLOT(fd_sendfds) &&
        slot != API_SLOT(fd_recvfds)) return 0;
    uintptr_t fl = spin_lock_irq(&p->fd_lock);
    kfile_t* f = fd >= 0 && fd < APP_FDS ? p->fdt[fd] : NULL;
    int timed = f && (f->type == KF_SOCK ? f->sock && usock_timed(f->sock) : f->tmo[0] || f->tmo[1]);
    spin_unlock_irq(&p->fd_lock, fl);
    return timed ? 0 : cut ? cut : 1;
}

void app_syscall(sysframe_t* r) {
    /* the kernel runs on the boot core: a call made elsewhere moves there,
     * unless it may run where it was made (interrupts are still off, as the
     * gate left them - and stay off for those) */
    int here = cpu_id();
    if (here != 0) {
        vm_exit_now_and_then(here);
        uint64_t slot0 = r->rax;
        if ((r->cs & 3) == 3 && syscall_here(r)) { sc_count(here, SC_LOCAL, slot0); return; }
        sc_count(here, SC_HOME, r->rax);
        task_ap_go_home();
    } else sc_count(0, SC_BOOT, r->rax);
    uint32_t tick = timer_ms();
    __asm__ volatile("sti");
    app_proc_t* p = cur();
    uint64_t slot = r->rax;
    int fd0 = (int)r->rdi;                      /* (read / write: runs elsewhere only on a pipe) */
    if (!p || (r->cs & 3) != 3) {               /* (only apps get here: a kernel bug otherwise) */
        r->rax = (uint64_t)-1;
        __asm__ volatile("cli");
        return;
    }
    web_check_budget(p);
    if (p->web_restricted && (slot != SYS_RETURN && !web_syscall_allowed(slot) &&
                              !(p->web_restricted == 2 && gpu_syscall_allowed(slot)))) {
        r->rax = (uint64_t)-1;
        __asm__ volatile("cli");
        return;
    }
    if (p->kill_req) leave(p, 137);
    if (slot == SYS_RETURN) {                   /* returned: what exit(ret) / thread_exit(ret) do */
        athread_t* t = cur_thread(p);
        if (t) leave_thread(p, t, (int)r->rdi);
        leave(p, (int)r->rdi);
    }
    if (slot == SYS_SIGRETURN) {                /* a signal handler returned */
        sig_return(p, r);
        r->int_no = 0x81;                       /* back by iretq: rcx / r11 too (sysret would not) */
        sig_check(p, r, 0, 0);
        __asm__ volatile("cli");
        return;
    }
    if (slot >= API_SLOTS || !g_spec[slot].args) {
        if (p->abi) {                           /* (docs/ABI.md: a number it does not have) */
            r->rax = (uint64_t)-38;             /* -ENOSYS */
            __asm__ volatile("cli");
            return;
        }
        bad_call(p, slot, "an unknown system call");
    }
    slot = spec_index(slot, API_SLOTS);         /* (nor is one past the end tried ahead of the check) */
    int me = task_current_pid();
    int mine = me >= 0 && me < TASK_MAX;
    if (mine) g_sysframe[me] = r;                   /* (fork copies it) */
    /* the app code it ran since its last call here (ns, or TSC ticks once
     * measured - sys_stamp): see the end */
    uint64_t offload_at = SYSCALL_OFFLOAD_NS;
    uint64_t ran_user = mine ? sys_stamp(&offload_at) - g_sysexit_at[me] : 0;
    uint64_t a[SYS_ARGS];
    if (!gather_args(p, &g_spec[slot], r, a, 1)) bad_call(p, slot, "it passed memory that is not its own to the system");
    if(p->web_restricted && slot==API_SLOT(localtime) &&
       !user_writable(p,(uintptr_t)a[0],sizeof(banana_time_t))){
        r->rax=(uint64_t)-1;
        __asm__ volatile("cli");
        return;
    }
    /* what they point at, copied ("the pointers of a call") */
    callmem_t cm;
    cm.n = 0;
    cm.used = 0;
    if (mine) g_callmem[me] = &cm;
    int open = g_open[slot], in = call_in(p, &g_spec[slot], a, &open);
    if (!in) bad_call(p, slot, "it passed memory that is not its own to the system");
    sysfn_t fn = (sysfn_t)((void* const*)&g_api)[slot];
    if (mine) { g_insys[me] = (uint16_t)(slot + 1); g_lastip[me] = r->rip; }     /* (ps: what it is in, where) */
    /* an older program run by another user: /home/banana in its paths is that user's home */
    if (!p->modern && !open) home_redirect(p, &g_spec[slot], a);
    /* the call has the app's rights: its files, its user's (fs/fs.c) */
    const fs_cred_t* oc = fs_cred_swap(&p->cred);
    int64_t no;
    if (in < 0) r->rax = (uint64_t)(int64_t)in;
    else if (p->cred.only && confine_denies(p, slot, a, &no)) r->rax = (uint64_t)no;
    else {
        uintptr_t w = open ? user_open() : 0;
        r->rax = fn(a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7], a[8], a[9], a[10], a[11]);
        if (open) user_close(w);
        if (cm.n && !call_out(p, &cm)) r->rax = (uint64_t)-14;     /* EFAULT */
        if (p->cred.only && (int)r->rax < 0 && confine_hides(slot, a)) r->rax = (uint64_t)-13;
    }
    callmem_drop();
    fs_cred_swap(oc);
    if (mine) g_insys[me] = 0;
    sig_check(p, r, cut_short(p, slot, r, fd0), slot);     /* signals sent to it go to their handlers now */
    /* The timer came during the call: it lets another task run only where it
     * finds app code (app_preempt), so a thread that does little but call -
     * looks at the clock until something changes - kept the others waiting
     * for the next one, or the one after */
    if (timer_ms() != tick) task_maybe_yield();
    /* Back to a free core now if it ran app code for a while before this
     * call: the timer only moves app code it catches in user mode (app_preempt),
     * and a thread that makes many calls is mostly caught in the kernel - it
     * stayed on the boot core while the others sat idle (/proc/syscalls showed
     * nearly every call made there). So does a call that runs on any core
     * anyway (g_local) - the third in a row: the next one runs where it
     * lands, and the first two after one that came here for the boot core
     * likely belong to it (open, its fcntl, its read: the read would come
     * back). One making other calls back to back stays: it would only
     * bounce between the cores. */
    if (mine) {
        int anywhere = slot < API_SLOTS && g_local[slot];
        /* (these run elsewhere only for some files - one made here was for
         * a file of the boot core's, and the next call, its read, likely is
         * too: it stays) */
        if (slot == API_SLOT(open) || slot == API_SLOT(seek) || slot == API_SLOT(stat) || slot == API_SLOT(fs_fdpath)) anywhere = 0;
        if (anywhere && (slot == API_SLOT(read) || slot == API_SLOT(write))) {
            uintptr_t fl = spin_lock_irq(&p->fd_lock);   /* (a terminal's, a file's: home again) */
            anywhere = fd0 >= 0 && fd0 < APP_FDS && rw_anywhere(p->fdt[fd0], slot == API_SLOT(write), 0);
            spin_unlock_irq(&p->fd_lock, fl);
        }
        /* Some say nothing about the next call: a wake (a program with threads
         * may make one at every condition it signals), and what is done with a
         * file between its open and the next one's - fstat, fcntl, close: a
         * program that opens many files went to and fro between the cores */
        int silent = slot == API_SLOT(wake) || slot == API_SLOT(close);
        if (slot == API_SLOT(fd_fcntl) || slot == API_SLOT(fs_fdstat)) {
            uintptr_t fl = spin_lock_irq(&p->fd_lock);
            silent = fd0 >= 0 && fd0 < APP_FDS && p->fdt[fd0] && p->fdt[fd0]->type == KF_FILE;
            spin_unlock_irq(&p->fd_lock, fl);
        }
        if (silent) anywhere = 0;
        else if (anywhere) anywhere = ++g_anyrun[me] >= 3;
        else g_anyrun[me] = 0;
        /* (a thread kept off this core - sched_setaffinity - always goes) */
        if (ran_user >= offload_at || anywhere || task_boot_barred()) {
            g_anyrun[me] = 0;
            if (task_offload()) {
                __asm__ volatile("cli");
                after_wait(p, r);
                __asm__ volatile("sti");
            }
        }
        uint64_t unused;
        g_sysexit_at[me] = sys_stamp(&unused);
    }
    __asm__ volatile("cli");
}

/* the call table an app gets, in its memory: the system's, every function
 * a stub; the font and the strings copied; the return stub after them -
 * built here and copied into its mmap region (with the rest of its memory,
 * a fork copies it: the same address in the child) */
static int make_uapi(app_proc_t* p) {
    size_t tab = (sizeof(banana_api_t) + 15) & ~(size_t)15;
    size_t stubs = API_SLOTS * STUB + 2 * STUB;     /* (+ the return and sigreturn stubs) */
    size_t total = tab + stubs + sizeof(font8x8_basic) + 64;
    uint8_t* m = (uint8_t*)kzalloc(total);
    uintptr_t at = m ? uvm_map(p->us, p->mem, 0, total, UVM_READ | UVM_WRITE | UVM_EXEC, 0) : 0;
    if (!at) { kfree(m); return -1; }
#define RT(x) (at + (uintptr_t)((const uint8_t*)(x) - m))     /* where it is in the app */
    banana_api_t* ua = (banana_api_t*)m;
    memcpy(ua, &g_api, sizeof(g_api));
    void** slot = (void**)ua;
    uint8_t* st = m + tab;
    int sc = idt_has_syscall();
    for (uint32_t k = 0; k < API_SLOTS; k++, st += STUB) {
        memset(st, 0xCC, STUB);                         /* (int3 in the gaps) */
        if (sc) {
            /* mov r10, rcx; mov eax, k; syscall; ret - syscall keeps the
             * return address in rcx, so the 4th argument goes in r10 */
            st[0] = 0x49; st[1] = 0x89; st[2] = 0xCA;
            st[3] = 0xB8; memcpy(st + 4, &k, 4);
            st[8] = 0x0F; st[9] = 0x05;
            st[10] = 0xC3;
        } else {
            st[0] = 0xB8;                               /* mov eax, k */
            memcpy(st + 1, &k, 4);
            st[5] = 0xCD; st[6] = SYSCALL_VECTOR;       /* int 0x80 */
            st[7] = 0xC3;                               /* ret */
        }
        if (g_spec[k].args) slot[k] = (void*)RT(st);
    }
    p->ret_stub = RT(m + tab) + API_SLOTS * STUB;
    /* A C function returns its int in eax. Preserve it as the syscall's
     * first argument BEFORE loading the syscall number into eax. Ordinary
     * call stubs leave rdi alone; it is not the function's return value. */
    memset(st, 0xCC, 2 * STUB);
    st[0] = 0x89; st[1] = 0xC7;                         /* mov edi, eax */
    st[2] = 0xB8;                                      /* mov eax, SYS_RETURN */
    uint32_t ret_slot = SYS_RETURN;
    memcpy(st + 3, &ret_slot, 4);
    if (sc) { st[7] = 0x0F; st[8] = 0x05; }            /* syscall */
    else { st[7] = 0xCD; st[8] = SYSCALL_VECTOR; }      /* int 0x80 */
    st[9] = 0x0F; st[10] = 0x0B;                        /* ud2: must not return */
    /* where a signal handler returns to (sig_deliver): the frame is under rsp
     * (rcx and r11, which syscall overwrites, come back from it: iretq) */
    st += STUB;
    st[0] = 0xB8;                                       /* mov eax, SYS_SIGRETURN */
    uint32_t sr_slot = SYS_SIGRETURN;
    memcpy(st + 1, &sr_slot, 4);
    if (sc) { st[5] = 0x0F; st[6] = 0x05; }
    else { st[5] = 0xCD; st[6] = SYSCALL_VECTOR; }
    st[7] = 0x0F; st[8] = 0x0B;                         /* ud2: does not return here */
    p->sigret_stub = RT(st);
    uint8_t* font = m + tab + stubs;
    memcpy(font, font8x8_basic, sizeof(font8x8_basic));
    ua->font8x8 = (__typeof__(ua->font8x8))RT(font);
    char* str = (char*)font + sizeof(font8x8_basic);
    kstrlcpy(str, g_api.arch, 16);
    ua->arch = (const char*)RT(str);
    kstrlcpy(str + 16, g_api.os_version, 16);
    ua->os_version = (const char*)RT(str + 16);
#undef RT
    if (p->abi) memset(m, 0, tab);                     /* (calls by number: no table) */
    int rc = uvm_write(p->us, at, m, total);
    kfree(m);
    if (rc) return -1;
    p->uapi = (banana_api_t*)at;
    return 0;
}
#endif

#ifndef __x86_64__
/* ── system calls (32-bit) ─────────────────────────────────────────────
 * As on the 64-bit kernel: an app in ring 3 (an address space of its own,
 * kernel/uspace.c) gets a call table whose every function is a stub
 * "mov eax, slot; int 0x80; ret" in its memory. The arguments stay where
 * cdecl put them, on the app's stack above the stub's return address:
 * they are copied from there as they are (a long long is two of them) and
 * the function called with them; a 64-bit result goes back in edx:eax.
 * Every pointer a call is given is checked against the app's memory first
 * (g_spec, as on 64-bit). */

#define SYS_WORDS  12                   /* the most a call takes, in 4-byte words */
#define STUB 16                         /* bytes per call stub */
#define API_SLOT(f) (__builtin_offsetof(banana_api_t, f) / sizeof(void*))

/* what kernel/isr.asm saved (idt.c's registers_t) */
typedef struct {
    uint32_t gs, fs, es, ds;
    uint32_t edi, esi, ebp, esp_unused, ebx, edx, ecx, eax;
    uint32_t int_no, err_code;
    uint32_t eip, cs, eflags, useresp, ss;
} sysframe_t;

typedef uint64_t (*sysfn_t)(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t,
                            uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t);

/* the arguments of a call that are long long (two words on the stack) */
static uint32_t wide_args(uint32_t slot) {
    if (slot == API_SLOT(fs_utime)) return 1u << 2;
    if (slot == API_SLOT(fs_fdattr) || slot == API_SLOT(fs_utimes)) return 3u << 2;
    if (slot == API_SLOT(proc_alarm)) return 3u << 1;
    return 0;
}

static void __attribute__((noreturn)) bad_call(app_proc_t* p, uint32_t slot, const char* why) {
    ksnprintf(p->crash_msg, sizeof(p->crash_msg), "%s: %s (system call %u) - it was stopped", p->name, why, slot);
    leave(p, 139);
}

void app_syscall(sysframe_t* r);
void app_syscall(sysframe_t* r) {
    __asm__ volatile("sti");
    app_proc_t* p = cur();
    uint32_t slot = r->eax;
    if (!p || (r->cs & 3) != 3) {               /* (only apps get here: a kernel bug otherwise) */
        r->eax = (uint32_t)-1;
        __asm__ volatile("cli");
        return;
    }
    web_check_budget(p);
    if (p->kill_req) leave(p, 137);
    if (slot == SYS_RETURN) {                   /* returned: what exit(ret) / thread_exit(ret) do */
        athread_t* t = cur_thread(p);
        if (t) leave_thread(p, t, (int)r->ebx);
        leave(p, (int)r->ebx);
    }
    const sysspec_t* sp = slot < API_SLOTS ? &g_spec[slot] : NULL;
    void* f = sp && sp->args ? ((void* const*)&g_api)[slot] : NULL;
    if (!f) bad_call(p, slot, "an unknown system call");
    /* its arguments: above the stub's return address on its stack */
    uint32_t w[SYS_WORDS];
    const uint32_t* src = (const uint32_t*)(uintptr_t)(r->useresp + 4);
    if (umem_owns(p->mem, src, sizeof(w))) memcpy(w, src, sizeof(w));
    else                                        /* (near the top of its stack: what is its) */
        for (int k = 0; k < SYS_WORDS; k++) w[k] = umem_owns(p->mem, src + k, 4) ? src[k] : 0;
    /* the pointers among them: the app's memory, or it is stopped */
    uint64_t a[SYS_ARGS];
    uint32_t wide = wide_args(slot);
    for (int i = 0, k = 0; sp->args[i] && i < SYS_ARGS && k < SYS_WORDS; i++) {
        a[i] = w[k++];
        if ((wide >> i) & 1) a[i] |= (uint64_t)w[k++] << 32;
    }
    if (!args_ok(p, sp, a, 0)) bad_call(p, slot, "it passed memory that is not its own to the system");
    const fs_cred_t* oc = fs_cred_swap(&p->cred);   /* the call has the app's rights */
    uint64_t v = ((sysfn_t)f)(w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7], w[8], w[9], w[10], w[11]);
    fs_cred_swap(oc);
    r->eax = (uint32_t)v;
    r->edx = (uint32_t)(v >> 32);
    /* (an app that makes calls back to back is mostly caught in the kernel,
     * where the timer leaves it be: its slice ends here - looked at once a
     * timer tick, the clock is slow to read) */
    static uint32_t tick;
    if (timer_irq_count() != tick) { tick = timer_irq_count(); task_maybe_yield(); }
    __asm__ volatile("cli");
}

/* the call table an app gets, in its memory: the system's, every function
 * a stub; the font and the strings copied; the return stub after them */
static int make_uapi(app_proc_t* p) {
    size_t tab = (sizeof(banana_api_t) + 15) & ~(size_t)15;
    size_t stubs = (API_SLOTS + 1) * STUB;
    size_t total = tab + stubs + sizeof(font8x8_basic) + 64;
    uint8_t* m = (uint8_t*)umem_alloc(p->mem, total);
    if (!m) return -1;
    memset(m, 0, total);
    banana_api_t* ua = (banana_api_t*)m;
    memcpy(ua, &g_api, sizeof(g_api));
    void** slot = (void**)ua;
    uint8_t* st = m + tab;
    for (uint32_t k = 0; k < API_SLOTS; k++, st += STUB) {
        memset(st, 0xCC, STUB);                         /* (int3 in the gaps) */
        st[0] = 0xB8; memcpy(st + 1, &k, 4);            /* mov eax, k */
        st[5] = 0xCD; st[6] = SYSCALL_VECTOR;           /* int 0x80 */
        st[7] = 0xC3;                                   /* ret */
        if (g_spec[k].args) slot[k] = st;
    }
    /* where the entry (or a thread's function) returns to: its result, kept
     * as the call's argument, then the call that ends it */
    p->ret_stub = (uintptr_t)st;
    memset(st, 0xCC, STUB);
    st[0] = 0x89; st[1] = 0xC3;                         /* mov ebx, eax */
    st[2] = 0xB8;                                       /* mov eax, SYS_RETURN */
    uint32_t ret_slot = SYS_RETURN;
    memcpy(st + 3, &ret_slot, 4);
    st[7] = 0xCD; st[8] = SYSCALL_VECTOR;               /* int 0x80 */
    st[9] = 0x0F; st[10] = 0x0B;                        /* ud2: must not return */
    uint8_t* font = m + tab + stubs;
    memcpy(font, font8x8_basic, sizeof(font8x8_basic));
    ua->font8x8 = (__typeof__(ua->font8x8))font;
    char* str = (char*)font + sizeof(font8x8_basic);
    kstrlcpy(str, g_api.arch, 16);
    ua->arch = str;
    kstrlcpy(str + 16, g_api.os_version, 16);
    ua->os_version = str + 16;
    p->uapi = ua;
    return 0;
}

/* the processes for /proc on the 32-bit kernel: what it keeps of them */
int app_proc_snapshot(procfs_proc_t* out, int max) {
    int n = 0;
    for (int i = 0; i < APP_MAX && n < max; i++) {
        app_proc_t* t = &g_procs[i];
        if (!t->used) continue;
        procfs_proc_t* o = &out[n++];
        memset(o, 0, sizeof(*o));
        o->i.pid = t->seq;
        o->i.ppid = t->ppid;
        o->i.pgid = t->pgid;
        o->i.sid = t->sid;
        o->i.tty = -1;
        o->i.state = t->zombie ? 'Z' : 'R';
        o->i.sched = 'S';
        o->i.threads = 1;
        o->i.start_ms = t->start_ms;
        o->i.cpu_ms = proc_cpu_us(t) / 1000;
        kstrlcpy(o->i.name, t->name, sizeof(o->i.name));
        kstrlcpy(o->i.cmdline, t->cmdline[0] ? t->cmdline : t->name, sizeof(o->i.cmdline));
        o->ruid = t->ruid;
        o->euid = t->cred.uid;
        o->rgid = t->rgid;
        o->egid = t->cred.gid;
        kstrlcpy(o->exe, t->exe, sizeof(o->exe));
        o->nice = !t->zombie && t->pid >= 0 ? task_get_unice(t->pid) : 0;
        o->kids_us = t->cpu_kids_us;
    }
    return n;
}
int app_current_pid(void) { app_proc_t* p = cur(); return p ? p->seq : 0; }
#endif

/* ── Unix processes (version 26) ───────────────────────────────────────
 * fork, execve, waitpid, process groups and sessions, kill. A process is an
 * app slot: its pid is seq. fork (64-bit) gives the child a new address
 * space sharing every page copy-on-write (kernel/uspace.c), the same
 * descriptors, a task of its own that goes back to ring 3 from the same
 * system call with 0. execve loads the new program into a new space while
 * the old one runs the call; run() then frees the old one and starts it.
 * A process that ends while its parent lives stays as a zombie - its exit
 * status - until the parent waits for it. */

#define WNOHANG_F 1
#define WNOWAIT_F 0x01000000                            /* the child stays to be waited for again (waitid) */


static void teardown(app_proc_t* p);
static void stop_threads(app_proc_t* p);
#ifdef __x86_64__
struct prog;
static int  load_program(app_proc_t* p, struct prog* s, int argc, char** argv, char** envp, char* err, int ecap);
static uint64_t elf_span(const uint8_t* f, uint32_t size);
#endif

static app_proc_t* proc_by_pid(int pid) {
    for (int i = 0; i < APP_MAX; i++)
        if (g_procs[i].used && !g_procs[i].zombie && g_procs[i].seq == pid) return &g_procs[i];
    return NULL;
}

/* every task of p looks again (a wait, a sleep it is in) */
static void wake_one(int pid) {
    task_wake(pid);
    if (app_wants_home(pid) >= 2) task_tell(pid);       /* (it computes on another core: it stops for it now) */
}
static void proc_wake(app_proc_t* p) {
    if (p->pid >= 0) wake_one(p->pid);
    for (int t = 0; t < APP_THREADS; t++)
        if (p->threads[t].used && !p->threads[t].done && p->threads[t].pid >= 0) wake_one(p->threads[t].pid);
}

/* a child stopped, went on or ended: its parent's SIGCHLD says so (CLD_*) */
static void tell_parent(app_proc_t* parent, const app_proc_t* c, int code, int status) {
    if (!parent) return;
    if ((code == 5 || code == 6) && (parent->chld_how & 8)) { proc_wake(parent); return; }     /* (a waitpid of its still sees it) */
    sigq_info_t i = { 17, code, c->seq, c->ruid, status, 0 };
    proc_send(parent, -1, &i);
}

static void proc_signal(app_proc_t* t, int sig) {
    sigq_info_t i = { sig, 0x80 /* SI_KERNEL */, 0, 0, 0, 0 };
    proc_send(t, -1, &i);
}

/* a signal for t (thread: one of its threads, -1: any) with what it says of
 * itself; -11: a real-time one, and too many wait already */
static int proc_send(app_proc_t* t, int thread, const sigq_info_t* i) {
    int sig = i->sig;
    if (sig < 1 || sig > 64) return 0;
    if (t->seq == 1 && t->sig_disp[sig] != BANANA_SIG_CATCH) return 0;   /* (init: only what it handles) */
    if (sig == 18) {                                    /* SIGCONT: it goes on, whatever it does with the signal */
        if (t->stopped) {
            t->stopped = 0;
            t->cont_report = 1;
            tell_parent(t->ppid ? proc_by_pid(t->ppid) : NULL, t, 6 /* CLD_CONTINUED */, 18);
        }
        SIG_AND(t->sig_pending, ~(0xFull << 18));             /* (stops sent before: dropped) */
    } else if (sig >= 19 && sig <= 22) {
        SIG_AND(t->sig_pending, ~(1ull << 17));               /* (a SIGCONT not taken yet: dropped) */
    }
#ifdef __x86_64__
    if (sig == 18) for (int s = 19; s <= 22; s++) sigq_forget(t->seq, s);
    else if (sig >= 19 && sig <= 22) sigq_forget(t->seq, 18);
    if (sigq_add(t->seq, thread, i) < 0 && sig >= 32) return -11;
    if (thread > 0) SIG_OR(t->threads[thread - 1].sig.pending, 1ull << (sig - 1));
    else if (!thread) SIG_OR(t->msig.pending, 1ull << (sig - 1));
    else SIG_OR(t->sig_pending, 1ull << (sig - 1));
#else
    (void)thread;
    if (sig == 9 || sig == 15 || sig == 2) t->kill_req = 1;   /* (no signals here: the ones that end it) */
#endif
    proc_wake(t);
    return 0;
}

/* the last processes that ended, with their exit codes (128 + a signal):
 * one with no parent to wait for it (an SSH session's bash) */
typedef struct { int pid, code; } ended_t;
static ended_t g_ended[16];
static int g_ended_at;

int app_exit_code(int pid) {
    for (int i = 0; i < 16; i++) if (g_ended[i].pid == pid && pid) return g_ended[i].code;
    return -1;
}

/* whose child a process is, and who takes a zombie's status: one answer at a
 * time. (A child that ended while its parent did was left to the parent, gone
 * a moment later: a zombie nobody could wait for, its slot never free again) */
static spinlock_t g_kin = SPINLOCK_INIT;

/* the process ended: what it held goes back; with a parent that may wait
 * for it, it stays as a zombie (its status) and the parent gets SIGCHLD */
static void proc_finish(app_proc_t* p) {
    int sig = p->term_sig;
    p->cpu_done_us = proc_cpu_us(p);
    p->cpu_end = 1;
    pty_t* tty = p->ctty;
    if (tty && p->sid == p->seq && pty_session(tty) == p->sid) {   /* the session's leader: it loses the terminal */
        pgrp_signal(pty_fg(tty), 1);
        pgrp_signal(pty_fg(tty), 18);
        pty_set_session(tty, 0);
        pty_set_fg(tty, 0);
        for (int i = 0; i < APP_MAX; i++)
            if (g_procs[i].used && &g_procs[i] != p && g_procs[i].sid == p->sid && g_procs[i].ctty == tty)
                ctty_set(&g_procs[i], NULL);
    }
    ctty_set(p, NULL);
    p->stopped = 0;
    p->wstatus = sig ? (sig & 0x7F) : ((p->exit_code & 0xFF) << 8);
    g_ended[g_ended_at] = (ended_t){ p->seq, sig ? 128 + sig : p->exit_code & 0xFF };
    g_ended_at = (g_ended_at + 1) % 16;
    teardown(p);
    /* (now, not before: until its threads have stopped they can make children,
     * and the parent may have ended while this waited for them or its files) */
    uintptr_t fl = spin_lock_irq(&g_kin);
    app_proc_t* init = proc_by_pid(1);
    int orphans = 0;
    for (int i = 0; i < APP_MAX; i++) {                 /* its children: init's now (without one, nobody's) */
        app_proc_t* c = &g_procs[i];
        if (!c->used || c == p || c->ppid != p->seq) continue;
        if (p->seq == 1) continue;                      /* (init ended: the next one's, with their statuses) */
        if (init) { c->ppid = 1; if (c->zombie) orphans = 1; }
        else if (c->zombie) { c->zombie = 0; c->used = 0; }
        else c->ppid = 0;
    }
    app_proc_t* parent = p->ppid ? proc_by_pid(p->ppid) : NULL;
    int tell = parent && parent->sig_disp[17] != BANANA_SIG_IGNORE, of = p->ppid;
    sigq_info_t news = { 17, sig ? 2 : 1 /* CLD_KILLED, CLD_EXITED */, p->seq, p->ruid, sig ? sig : p->exit_code & 0xFF, 0 };
    if (tell && !(parent->chld_how & 16)) p->zombie = 1;      /* (used stays: the slot is its status) */
    else p->used = 0;
    spin_unlock_irq(&g_kin, fl);                        /* (from here the slot may be another's) */
    if (orphans) proc_signal(init, 17);
    parent = parent ? proc_by_pid(of) : NULL;           /* (ended meanwhile: init was told, above, on its way) */
    if (parent && tell) proc_send(parent, -1, &news);   /* SIGCHLD - and a waitpid wakes */
    else if (parent) proc_wake(parent);                 /* (a waitpid: ECHILD, if that was the last) */
}

#ifdef __x86_64__
/* the registers of the system call a fork's child goes on from (on top of
 * its kernel stack), then ring 3 - until it ends (app_leave) */
int app_resume_user(void* frame, uintptr_t* saved_sp);
static int resume_user(app_proc_t* p) {
    sysframe_t* fr = (sysframe_t*)((kstack_top(p->kstack) - sizeof(sysframe_t)) & ~(uintptr_t)15);
    memcpy(fr, p->fork_frame, sizeof(sysframe_t));
    kfree(p->fork_frame);
    p->fork_frame = NULL;
    creds_tell(p);
    task_set_user(uspace_cr3(p->us), uspace_tag(p->us), kstack_top(p->kstack));
    task_set_fs(p->fork_fs);
    int rc = app_resume_user(fr, &p->saved_sp);
    task_set_user(0, NULL, 0);
    task_set_fs(0);
    return rc;
}

/* execve done: the old program's space goes (the kernel's tables are loaded) */
static void exec_switch(app_proc_t* p) {
    p->exec_next = 0;
    p->modern = 0;                          /* (the new program says it again at its start, or is an older one) */
    av_release(p);                          /* (the old program's sound, microphone and camera) */
    gpu_virgl_release(p->id + 1);
    gem_release(p->id + 1);
    appwin_close_owner(p->id);              /* (their pictures were the old program's memory) */
    webview_close_owner(p->id);
    bview_close_owner(p->id);
    kshm_leaving(p->old_us);
    umem_destroy(p->old_mem);
    uspace_destroy(p->old_us);
    kshm_release(p->old_us);                /* (its memory files' mappings) */
    sv_sweep();
    fshare_idle();
    p->old_mem = NULL;
    p->old_us = NULL;
}
#endif

static int run(app_proc_t* p);

#ifdef __x86_64__
static void fork_entry(void) {
    app_proc_t* p = cur();
    if (!p) return;
    if (p->has_term) terminal_vt_set_active(p->vt);
    else task_set_background();
    run(p);
    proc_finish(p);
}
#endif

static int a_proc_fork(void) {
#ifdef __x86_64__
    app_proc_t* p = cur();
    int me = task_current_pid();
    sysframe_t* r = me >= 0 && me < TASK_MAX ? (sysframe_t*)g_sysframe[me] : NULL;
    if (!p || !r || !p->us) return -38;
    if (p->cred.uid && p->lim_set && p->lim[LIM_NPROC][0] < APP_MAX) {
        uint64_t n = 0;
        for (int i = 0; i < APP_MAX; i++) if (g_procs[i].used && g_procs[i].ruid == p->ruid) n++;
        if (n >= p->lim[LIM_NPROC][0]) return -11;
    }
    int id = claim_slot();
    if (id < 0) return -11;                              /* EAGAIN: too many processes */
    app_proc_t* c = &g_procs[id];
    memset(c, 0, sizeof(*c));
    c->id = id;
    c->used = 1;
    c->zombie = 1;                                      /* (being made: nobody's yet - waits, lists skip it) */
    __sync_synchronize();
    g_claim[id] = 0;
    c->pid = -1;
    c->seq = ++g_seq;
    kstrlcpy(c->name, p->name, sizeof(c->name));
    c->entry = p->entry; c->base = p->base; c->code_lo = p->code_lo; c->code_hi = p->code_hi;
    c->stack = p->stack; c->stack_bytes = p->stack_bytes; c->guard = p->guard; c->guarded = 1;
    c->argc = p->argc; c->argv = p->argv;
    c->args_at = p->args_at; c->args_len = p->args_len; c->env_at = p->env_at; c->env_len = p->env_len;
    c->uapi = p->uapi; c->ret_stub = p->ret_stub; c->sigret_stub = p->sigret_stub;
    c->vt = p->vt; c->has_term = p->has_term; c->handles_int = p->handles_int;
    c->own_task = 1;
    c->cred = p->cred;
    confine_ref((confine_t*)c->cred.only);
    c->ruid = p->ruid; c->suid = p->suid; c->rgid = p->rgid; c->sgid = p->sgid;
    c->umask = p->umask;
    c->lim_set = p->lim_set;
    memcpy(c->lim, p->lim, sizeof(c->lim));
    c->modern = p->modern;
    c->abi = p->abi;
    c->daemon = p->daemon;
    memcpy(c->sig_disp, p->sig_disp, sizeof(c->sig_disp));
    c->sig_onstack = p->sig_onstack; c->sig_told = p->sig_told; c->sig_again = p->sig_again;
    c->chld_how = p->chld_how;
    c->sig_entry = p->sig_entry;
    sigstate_t* st = sig_state(p);
    c->msig.blocked = st->blocked;
    c->msig.alt_sp = st->alt_sp; c->msig.alt_size = st->alt_size; c->msig.alt_flags = st->alt_flags;
    int rc = -12;
    c->us = uspace_create();
    c->mem = c->us ? umem_create(c->us) : NULL;
    c->kstack = kstack_new();
    c->fork_frame = kmalloc(sizeof(sysframe_t));
    if (c->us && c->mem && c->kstack && c->fork_frame)
        for (int tries = 0; tries < 8; tries++) {
            rc = uvm_fork(p->us, c->us);
            if (rc == 0 || !zswap_reclaim()) break;       /* (no memory for its tables: some made, then again) */
        }
    if (rc == 0 && kshm_fork(p->us, c->us)) rc = -12;     /* (what is mapped shared stays shared) */
    if (c->lim_set) lim_memory(c);
    int pid = rc == 0 ? task_create(c->name, fork_entry) : -1;
    if (pid < 0) {
        teardown(c);
        kfree(c->fork_frame);
        c->fork_frame = NULL;
        c->used = 0;
        c->zombie = 0;
        return rc ? -12 : -11;
    }
    uintptr_t ffl = spin_lock_irq(&p->fd_lock);          /* (another thread may close one on another core) */
    for (int i = 0; i < APP_FDS; i++) {
        if (!p->fdt[i]) continue;
        c->fdt[i] = kfile_ref(p->fdt[i]);
        c->cloexec[i] = p->cloexec[i];
    }
    spin_unlock_irq(&p->fd_lock, ffl);
    memcpy(c->fork_frame, r, sizeof(sysframe_t));
    ((sysframe_t*)c->fork_frame)->rax = 0;             /* fork() is 0 in the child */
    ((sysframe_t*)c->fork_frame)->int_no = 0x80;
    c->fork_fs = task_get_fs();
    c->ppid = p->seq;
    c->alarm_at = c->alarm_every = 0;                  /* (a child's timer starts disarmed) */
    c->start_ms = timer_ms();
    c->pgid = p->pgid;
    c->sid = p->sid;
    if (p->ctty) ctty_set(c, p->ctty);
    c->last_breath = timer_ms();
    c->pid = pid;
    pid_set(pid, c->id, -1);
    c->zombie = 0;                                      /* it runs once we yield */
    return c->seq;
#else
    return -38;                                          /* ENOSYS: the 32-bit kernel has no address spaces */
#endif
}

#ifdef __x86_64__
/* n bytes of the calling program's at `from`, or fewer: up to the end of
 * from's page. How many; 0: it has none there */
static uint32_t get_some(app_proc_t* p, void* to, uintptr_t from, uint32_t n) {
    uint32_t left = 4096u - (uint32_t)(from & 4095u);
    if (n > left) n = left;
    return own(p, (const void*)from, n) && user_get(p, to, from, n) ? n : 0;
}
/* an array of strings from the app (argv, envp) into kernel memory - of
 * `most`, all there, or (-1) ended by a NULL: *out (one block: the pointers
 * then the strings), *n; 0 or -errno. It is read once: another thread of the
 * program's may be changing it */
#define STRV_BYTES (2u << 20)
static int copy_strv(char* const* v, int most, char*** out, int* n) {
    app_proc_t* p = cur();
    *out = NULL;
    *n = 0;
    uint32_t cap = 4096, len = 0;                       /* the strings, their places from the block's start */
    char* text = (char*)kmalloc(cap);
    uint32_t room = 64, count = 0;
    uint32_t* at = (uint32_t*)kmalloc(room * sizeof(uint32_t));
    int rc = text && at ? 0 : -12;
    while (!rc && v && (most < 0 || (int)count < most)) {
        uintptr_t s = 0;
        if (count > 65536 || !own(p, &v[count], sizeof(char*)) || !user_get(p, &s, (uintptr_t)&v[count], sizeof(s))) { rc = -14; break; }
        if (!s) { if (most >= 0) rc = -14; break; }
        if (count == room) {
            uint32_t* na = (uint32_t*)krealloc(at, 2 * room * sizeof(uint32_t));
            if (!na) { rc = -12; break; }
            at = na;
            room *= 2;
        }
        at[count] = len;
        for (;;) {                                      /* (a page's part of it at a time) */
            if (len == cap) {
                char* nt = cap >= STRV_BYTES ? NULL : (char*)krealloc(text, cap * 2);
                if (!nt) { rc = cap >= STRV_BYTES ? -7 : -12; break; }       /* E2BIG */
                text = nt;
                cap *= 2;
            }
            uint32_t got = get_some(p, text + len, s, cap - len);
            if (!got) { rc = -14; break; }
            uint32_t l = text_len(text + len, got);
            len += l;
            s += l;
            if (l < got) { len++; break; }              /* (its end) */
        }
        if (!rc) count++;
    }
    size_t head = (size_t)(count + 1) * sizeof(char*);
    char** blk = rc ? NULL : (char**)kmalloc(head + len + 1);
    if (!rc && !blk) rc = -12;
    if (!rc) {
        memcpy((char*)blk + head, text, len);
        for (uint32_t i = 0; i < count; i++) blk[i] = (char*)blk + head + at[i];
        blk[count] = NULL;
        *out = blk;
        *n = (int)count;
    }
    kfree(text);
    kfree(at);
    return rc;
}
#endif

/* Keep the executable's bytes resident before any address-space or heap
 * allocation can reclaim the disk cache. fs_get_file returns an unloaded,
 * zero-filled entry after an I/O error: that is EIO, not a shell script. */
static fs_file_t* pin_program(int fi) {
    return fi >= 0 && fs_hold(fi) == 0 ? fs_get_file(fi) : NULL;
}

/* A program's file, as what starts it reads it: its copy in RAM, if it is
 * there already or not big. A bigger one is read from its volume in pieces -
 * its first PROG_HEAD bytes (the headers and the notes) are kept here, the
 * rest goes to where the program has it. (It was read whole into one block
 * first: 41 MB for GCC's C++ compiler, 134 for Ladybird. With no free block
 * that big it did not start - an I/O error - and it was in RAM twice.) */
#define PROG_HEAD   (64u << 10)
#define PROG_AHEAD  (1u << 20)
#define PROG_PIECES (2u << 20)
typedef struct prog {
    const uint8_t* f;                   /* the file, or (pieces) its first PROG_HEAD bytes */
    uint32_t size;
    int fi, pieces, bad;                /* bad: a piece could not be read (-5), or no memory (-12) */
    uint8_t* ahead;                     /* pieces: `have` bytes of it from `at`, read ahead */
    uint32_t cap, at, have;
    void** pages;                       /* its image's pages as the file has them, np from pg_lo (load_elf_at) */
    uintptr_t pg_lo;
    uint32_t np;
} prog_t;

#ifdef __x86_64__
/* n bytes at off (the caller checked that the file has them): 0, or s->bad */
static int prog_read(prog_t* s, uint32_t off, void* to, uint32_t n) {
    uint8_t* out = (uint8_t*)to;
    if (!s->pieces) { memcpy(out, s->f + off, n); return 0; }
    while (n && !s->bad) {
        uint32_t take = n;
        if (off < PROG_HEAD) {
            if (take > PROG_HEAD - off) take = PROG_HEAD - off;
            memcpy(out, s->f + off, take);
        } else if (off >= s->at && off - s->at < s->have) {
            if (take > s->have - (off - s->at)) take = s->have - (off - s->at);
            memcpy(out, s->ahead + (off - s->at), take);
        } else if (n >= PROG_AHEAD) {
            if (fs_read(s->fi, off, out, take) != (int)take) s->bad = -5;
        } else {
            for (s->cap = s->ahead ? s->cap : PROG_AHEAD; !s->ahead && s->cap >= 4096u; )
                if (!(s->ahead = (uint8_t*)kmalloc(s->cap))) s->cap /= 2;
            if (!s->ahead) { s->bad = -12; break; }
            uint32_t want = s->size - off < s->cap ? s->size - off : s->cap;
            s->have = 0;
            if (fs_read(s->fi, off, s->ahead, want) != (int)want) s->bad = -5;
            else { s->at = off; s->have = want; }
            continue;
        }
        off += take; out += take; n -= take;
    }
    return s->bad;
}
static int prog_head_enough(const uint8_t* f, uint32_t size);
#endif

/* 0, or -2, -5, -12: then nothing to close */
static int prog_open(prog_t* s, int fi) {
    memset(s, 0, sizeof(*s));
    s->fi = fi;
    if (fi < 0) return -2;
#ifdef __x86_64__
    if (fs_hold_on_disk(fi, PROG_PIECES) == 0) {
        s->size = fs_file_info(fi)->size;
        uint8_t* head = (uint8_t*)kmalloc(PROG_HEAD);
        if (head && fs_read(fi, 0, head, PROG_HEAD) == (int)PROG_HEAD && prog_head_enough(head, s->size)) {
            s->f = head;
            s->pieces = 1;
            return 0;
        }
        kfree(head);
        fs_unhold(fi);
    }
#endif
    int rc = fs_hold(fi);
    fs_file_t* f = rc == 0 ? fs_get_file(fi) : NULL;
    if (!f) return rc == -12 ? rc : -5;
    s->f = (const uint8_t*)f->content;
    s->size = f->size;
    return 0;
}
static void prog_close(prog_t* s) {
    if (s->pieces) kfree((void*)s->f);
    kfree(s->ahead);
    s->f = NULL; s->ahead = NULL;
    fs_unhold(s->fi);
}

#ifdef __x86_64__
/* The environment of a command that a doas.conf rule lets somebody run with
 * rights that are not theirs: the target's own, and only what cannot change what the
 * command does (no LD_PRELOAD, no BASH_ENV, no PATH of theirs) */
static char** once_env(const doas_once_t* o, char** env, int envc) {
    static const char* const KEEP[] = { "TERM", "COLORTERM", "LANG", "DISPLAY", "TZ", "COLUMNS", "LINES" };
    const user_t* u = user_by_uid(o->uid);
    enum { ROOM = 2048, MOST = 16 };
    char** v = (char**)kzalloc(MOST * sizeof(char*) + ROOM);
    if (!v || !u) { kfree(v); return NULL; }
    char* s = (char*)(v + MOST);
    size_t at = 0;
    int n = 0;
#define PUT(...) do { v[n++] = s + at; at += (size_t)ksnprintf(s + at, (uint32_t)(ROOM - at), __VA_ARGS__) + 1; } while (0)
    PUT("PATH=/bin:/usr/bin:/sbin:/usr/sbin:/usr/local/bin");
    PUT("HOME=%s", u->home);
    PUT("USER=%s", u->name);
    PUT("LOGNAME=%s", u->name);
    PUT("SHELL=/bin/bash");
    PUT("DOAS_USER=%s", o->by);
    for (int i = 0; i < envc; i++)
        for (unsigned k = 0; k < sizeof(KEEP) / sizeof(KEEP[0]); k++) {
            size_t l = strlen(KEEP[k]);
            if (strncmp(env[i], KEEP[k], l) || env[i][l] != '=' || n >= MOST - 1) continue;
            const char* c = env[i] + l + 1;
            while ((*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9') || (*c && strchr("_.:@-", *c))) c++;
            if (*c || c - env[i] > 64) continue;            /* (a path, or odd) */
            PUT("%s", env[i]);
        }
#undef PUT
    return v;
}
#endif

static int a_proc_exec(const char* path, char* const* argv, char* const* envp) {
#ifdef __x86_64__
    app_proc_t* p = cur();
    if (!p || !path) return -14;
    if (cur_thread(p)) return -38;                      /* (from its main thread only, for now) */
    char** kargv = NULL;
    char** kenv = NULL;
    int argc = 0, envc = 0, rc = copy_strv(argv, -1, &kargv, &argc);
    if (!rc) rc = copy_strv(envp, -1, &kenv, &envc);
    char file[FS_PATH_LEN];
    kstrlcpy(file, path, sizeof(file));
    if (!rc && p->once) {                               /* (doas, a rule for one command: that one, or nothing) */
        if (fs_find_file(file) < 0) rc = -2;            /* (execvp looks on in the next folder) */
        else if (strlen(path) >= sizeof(file) || !argc || !elevate_only_fits(&p->once->only, file, argc, kargv)) rc = -13;
        else {
            char** e = once_env(p->once, kenv, envc);
            const char* base = strrchr(file, '/') + 1;      /* (its name is its own: some programs are several, by it) */
            size_t bytes = strlen(base) + 1;
            for (int i = 1; i < argc; i++) bytes += strlen(kargv[i]) + 1;
            char** v = e ? (char**)kmalloc((size_t)(argc + 1) * sizeof(char*) + bytes) : NULL;
            if (!v) { kfree(e); rc = -12; }
            else {
                char* s = (char*)(v + argc + 1);
                for (int i = 0; i < argc; i++) {
                    size_t l = strlen(i ? kargv[i] : base) + 1;
                    memcpy(s, i ? kargv[i] : base, l);
                    v[i] = s;
                    s += l;
                }
                v[argc] = NULL;
                kfree(kargv); kfree(kenv);
                kargv = v; kenv = e;
            }
        }
    }
    /* #!: the interpreter runs, given the script (up to 4 levels) */
    for (int depth = 0; !rc; depth++) {
        int fi = fs_find_file(file);
        if (fi < 0) { rc = fs_find_dir(file) >= 0 ? -13 : -2; break; }       /* EACCES, ENOENT */
        /* chmod +x - but not asked of a program with the SDK's older library:
         * that gives the files it makes no such right, whatever is asked */
        if ((p->abi || p->cred.only) && !fs_access_entry(0, fi, 1)) { rc = -13; break; }
        char c[320], line[256];                         /* (its first line: not the whole file) */
        int got = fs_read(fi, 0, c, sizeof(c));
        if (got < 0) { rc = -5; break; }
        if (got < 2 || c[0] != '#' || c[1] != '!') break;
        if (depth == 4) { rc = -40; break; }            /* ELOOP */
        uint32_t k = 2, n = 0, size = (uint32_t)got;
        while (k < size && (c[k] == ' ' || c[k] == '\t')) k++;
        while (k < size && c[k] != '\n' && n < sizeof(line) - 1) line[n++] = c[k++];
        line[n] = 0;
        while (n && (line[n - 1] == ' ' || line[n - 1] == '\t' || line[n - 1] == '\r')) line[--n] = 0;
        char* arg = line;
        while (*arg && *arg != ' ' && *arg != '\t') arg++;
        if (*arg) { *arg++ = 0; while (*arg == ' ' || *arg == '\t') arg++; }
        if (!line[0]) { rc = -8; break; }               /* ENOEXEC */
        /* argv: interpreter [arg] script argv[1..] */
        char* nv[4];
        int nn = 0;
        nv[nn++] = line;
        if (*arg) nv[nn++] = arg;
        nv[nn++] = file;
        int newc = nn + (argc > 1 ? argc - 1 : 0);
        uint64_t bytes = 0;
        for (int i = 0; i < nn; i++) bytes += strlen(nv[i]) + 1;
        for (int i = 1; i < argc; i++) bytes += strlen(kargv[i]) + 1;
        char** blk = (char**)kmalloc((size_t)(newc + 1) * sizeof(char*) + (size_t)bytes);
        if (!blk) { rc = -12; break; }
        char* s = (char*)(blk + newc + 1);
        for (int i = 0; i < newc; i++) {
            const char* src = i < nn ? nv[i] : kargv[i - nn + 1];
            size_t l = strlen(src) + 1;
            memcpy(s, src, l);
            blk[i] = s;
            s += l;
        }
        blk[newc] = NULL;
        kfree(kargv);
        kargv = blk;
        argc = newc;
        kstrlcpy(file, kargv[0], sizeof(file));
    }
    if (rc) { kfree(kargv); kfree(kenv); return rc; }
    prog_t prog;
    rc = prog_open(&prog, fs_find_file(file));
    if (!rc && elf_span(prog.f, prog.size) == 0) { prog_close(&prog); rc = -8; }
    if (rc) { kfree(kargv); kfree(kenv); return rc; }
    /* the new program into a new space, the old one kept until it is loaded */
    struct {
        uspace_t* us; umem_t* mem; banana_entry_t entry; uintptr_t base, code_lo, code_hi;
        uint8_t* stack; uint8_t* guard; char** argv; int argc;
        banana_api_t* uapi; uintptr_t ret_stub, sigret_stub; uint32_t stack_bytes;
        uintptr_t args_at, env_at; uint32_t args_len, env_len;
    } old = { p->us, p->mem, p->entry, p->base, p->code_lo, p->code_hi, p->stack, p->guard, p->argv, p->argc,
              p->uapi, p->ret_stub, p->sigret_stub, p->stack_bytes, p->args_at, p->env_at, p->args_len, p->env_len };
    p->us = uspace_create();
    p->mem = p->us ? umem_create(p->us) : NULL;
    p->stack = NULL;
    char err[96];
    int old_abi = p->abi;
    int load_rc = !p->mem ? -12 : load_program(p, &prog, argc, kargv, kenv, err, sizeof(err));
    prog_close(&prog);
    kfree(kenv);
    if (load_rc) {
        umem_destroy(p->mem);
        uspace_destroy(p->us);
        p->us = old.us; p->mem = old.mem; p->entry = old.entry; p->base = old.base;
        p->code_lo = old.code_lo; p->code_hi = old.code_hi; p->stack = old.stack; p->guard = old.guard;
        p->argv = old.argv; p->argc = old.argc; p->uapi = old.uapi; p->ret_stub = old.ret_stub;
        p->sigret_stub = old.sigret_stub; p->stack_bytes = old.stack_bytes;
        p->args_at = old.args_at; p->env_at = old.env_at; p->args_len = old.args_len; p->env_len = old.env_len;
        p->abi = old_abi;
        kfree(kargv);
        return load_rc;
    }
    /* what a new program does not keep: the other threads, descriptors
     * marked close-on-exec, signal handlers (back to the default), its
     * alternate signal stack, the clipboard's copy */
    uspace_t* nus = p->us;                              /* (their stacks are in the old space) */
    umem_t* nmem = p->mem;
    p->us = old.us;
    p->mem = old.mem;
    stop_threads(p);
    p->exit_req = 0;
    p->us = nus;
    p->mem = nmem;
    for (int i = 0; i < APP_FDS; i++) if (p->fdt[i] && p->cloexec[i]) fd_close(p, i);
    for (int s = 1; s <= 64; s++) if (p->sig_disp[s] == BANANA_SIG_CATCH) p->sig_disp[s] = BANANA_SIG_DEFAULT;
    ktimer_drop(p->seq);
    p->sig_entry = 0;
    p->sig_onstack = p->sig_told = p->sig_again = 0;
    p->chld_how = 0;
    p->msig.alt_sp = 0; p->msig.alt_size = 0; p->msig.alt_flags = 0;
    p->clip = NULL;
    name_of(p->name, sizeof(p->name), argc ? kargv[0] : file);
    exe_path(prog.fi, p->exe, sizeof(p->exe));
    kfree(kargv);
    if (p->once) {                                      /* (nothing of the program that asked runs any more) */
        creds_become(p, p->once->uid);
        kfree(p->once);
        p->once = NULL;
    }
    p->old_us = old.us;
    p->old_mem = old.mem;
    p->exec_next = 1;
    leave(p, 0);                                        /* (run() starts the new program) */
#else
    (void)path; (void)argv; (void)envp;
    return -38;
#endif
}

static int a_proc_wait(int pid, int* status, int options, void* ru) {
    app_proc_t* p = cur();
    if (!p) return -10;
    if (ru) memset(ru, 0, 144);                          /* (struct rusage: the processor time is kept) */
    for (;;) {
        int found = 0;
        for (int i = 0; i < APP_MAX; i++) {
            app_proc_t* c = &g_procs[i];
            if (!c->used || c == p || c->ppid != p->seq || c->pid == -1) continue;
            if (!(pid == -1 || (pid > 0 && c->seq == pid) || (pid == 0 && c->pgid == p->pgid) ||
                  (pid < -1 && c->pgid == -pid))) continue;
            found = 1;
            if ((options & 2) && c->stopped && !c->stop_reported && !c->zombie) {     /* WUNTRACED */
                if (!(options & WNOWAIT_F)) c->stop_reported = 1;
                if (status) *status = 0x7F | (c->stopped << 8);
                return c->seq;
            }
            if ((options & 8) && c->cont_report && !c->zombie) {                       /* WCONTINUED */
                if (!(options & WNOWAIT_F)) c->cont_report = 0;
                if (status) *status = 0xFFFF;
                return c->seq;
            }
            if (c->zombie) {
                uintptr_t kfl = spin_lock_irq(&g_kin);   /* (one of its threads only) */
                int mine = c->used && c->zombie && c->ppid == p->seq && c->pid != -1;
                if (!mine) { spin_unlock_irq(&g_kin, kfl); continue; }
                int st = c->wstatus, id = c->seq;
                uint64_t us = c->cpu_done_us + c->cpu_kids_us;
                if (!(options & WNOWAIT_F)) p->cpu_kids_us += us;
#ifdef __x86_64__
                if (ru) { ((uint64_t*)ru)[0] = us / 1000000u; ((uint64_t*)ru)[1] = us % 1000000u; }   /* ru_utime */
#endif
                if (!(options & WNOWAIT_F)) {
                    c->zombie = 0;
                    c->used = 0;
                }
                spin_unlock_irq(&g_kin, kfl);
                if (status) *status = st;
                return id;
            }
        }
        if (!found) return -10;                         /* ECHILD */
        if (options & WNOHANG_F) return 0;
        if (sig_waiting(p)) return -4;                  /* EINTR: a handler runs first */
        p->waiting = 1;
        task_sleep_ms(50);                              /* (a child that ends wakes it) */
        breathe(p, 1);
        p->waiting = 0;
    }
}

static int a_proc_ids(int pid, int* out) {
    app_proc_t* p = cur();
    app_proc_t* t = pid ? proc_by_pid(pid) : p;
    if (!t || !confine_sees(p, t)) return -3;           /* ESRCH */
    out[0] = t->seq; out[1] = t->ppid; out[2] = t->pgid; out[3] = t->sid;
    return 0;
}

static int a_proc_setpgid(int pid, int pgid) {
    app_proc_t* p = cur();
    if (!p || pgid < 0) return -22;
    app_proc_t* t = pid ? proc_by_pid(pid) : p;
    if (!t || (t != p && t->ppid != p->seq)) return -3;
    if (t->sid != p->sid || t->seq == t->sid) return -1;           /* EPERM: another session, or its leader */
    if (!pgid) pgid = t->seq;
    if (pgid != t->seq) {                               /* joining a group: one of its session's */
        int ok = 0;
        for (int i = 0; i < APP_MAX && !ok; i++)
            ok = g_procs[i].used && !g_procs[i].zombie && g_procs[i].pgid == pgid && g_procs[i].sid == p->sid;
        if (!ok) return -1;
    }
    t->pgid = pgid;
    return 0;
}

static int a_proc_setsid(void) {
    app_proc_t* p = cur();
    if (!p) return -1;
    for (int i = 0; i < APP_MAX; i++)                   /* a group's leader may not */
        if (g_procs[i].used && !g_procs[i].zombie && g_procs[i].pgid == p->seq) return -1;
    p->sid = p->pgid = p->seq;
    ctty_set(p, NULL);                                  /* (a new session has no terminal yet) */
    return p->seq;
}

/* another user's: only root - Unix's rule: the real or effective id is the target's real or saved one */
static int may_signal(const app_proc_t* p, const app_proc_t* t) {
    return p->cred.uid == 0 || p->ruid == t->ruid || p->ruid == t->suid || p->cred.uid == t->ruid || p->cred.uid == t->suid;
}
static int a_proc_kill(int pid, int sig) {
    app_proc_t* p = cur();
    if (!p || sig < 0 || sig > 64) return -22;
    int n = 0, others = 0, full = 0;
    sigq_info_t i0 = { sig, SIGQ_USER, p->seq, p->ruid, 0, 0 };
    for (int i = 0; i < APP_MAX; i++) {
        app_proc_t* t = &g_procs[i];
        if (!t->used || t->zombie || t->pid < 0) continue;
        if (!(pid > 0 ? t->seq == pid : pid == 0 ? t->pgid == p->pgid : pid == -1 ? t->seq != 1 : t->pgid == -pid)) continue;
        if (!confine_sees(p, t) || (!may_signal(p, t) && !(sig == 18 && t->sid == p->sid))) {     /* (SIGCONT: to all of its session) */
            others = 1;
            continue;
        }
        n++;
        if (sig && proc_send(t, -1, &i0) < 0) full++;
    }
    return n && full == n ? -11 : n ? 0 : others ? -1 : -3;                    /* EPERM (all of them another user's), ESRCH */
}

/* ── terminals: /dev, ptys, the controlling terminal, job control (version 27)
 * /dev/ptmx gives a pseudo-terminal's master (kernel/pty.c), /dev/pts/N its
 * slave; a session leader opening a slave without O_NOCTTY makes it its
 * session's controlling terminal (/dev/tty then), whose foreground process
 * group gets ^C, ^\, ^Z and SIGWINCH, and alone may read it - another
 * group gets SIGTTIN (and stops) when it tries. */

/* every live process of group pgrp gets sig; how many */
static int pgrp_signal(int pgrp, int sig) {
    int n = 0;
    if (pgrp <= 0) return 0;
    for (int i = 0; i < APP_MAX; i++) {
        app_proc_t* t = &g_procs[i];
        if (!t->used || t->zombie || t->pid < 0 || t->pgid != pgrp) continue;
        proc_signal(t, sig);
        n++;
    }
    return n;
}

/* the controlling terminal: set (a hold kept on it), or let go */
static void ctty_set(app_proc_t* p, pty_t* t) {
    if (p->ctty == t) return;
    if (t) pty_hold(t, 1);
    pty_t* old = p->ctty;
    p->ctty = t;
    if (t) p->daemon = 0;               /* (someone types there: no longer a service) */
    if (old) pty_hold(old, -1);
}

/* what a pty's line discipline raised: signals for its foreground group;
 * its master closed: SIGHUP and SIGCONT to it and its session's leader,
 * and the session loses its terminal */
static void pty_dispatch(pty_t* t) {
    int ev = pty_events(t);
    int fg = pty_fg(t);
    if (ev & PTY_EV_SIGINT) pgrp_signal(fg, 2);
    if (ev & PTY_EV_SIGQUIT) pgrp_signal(fg, 3);
    if (ev & PTY_EV_SIGTSTP) pgrp_signal(fg, 20);
    if (ev & PTY_EV_SIGWINCH) pgrp_signal(fg, 28);
    if (ev & PTY_EV_HANGUP) {
        int sid = pty_session(t);
        pgrp_signal(fg, 1);
        pgrp_signal(fg, 18);
        app_proc_t* leader = sid ? proc_by_pid(sid) : NULL;
        if (leader && leader->pgid != fg) { proc_signal(leader, 1); proc_signal(leader, 18); }
        pty_set_session(t, 0);
        pty_set_fg(t, 0);
        /* (last: the holds let go may free it) */
        for (int i = 0; i < APP_MAX; i++)
            if (g_procs[i].used && g_procs[i].ctty == t) ctty_set(&g_procs[i], NULL);
    }
}

static void pty_closed_hook(struct pty* t) { pty_dispatch(t); }

/* a signal the process can be stopped / interrupted by: not ignored nor blocked */
static int sig_takes(app_proc_t* p, int sig) {
#ifdef __x86_64__
    if (p->sig_disp[sig] == BANANA_SIG_IGNORE) return 0;
    if ((sig_state(p)->blocked >> (sig - 1)) & 1) return 0;
    return 1;
#else
    (void)p; (void)sig;
    return 0;
#endif
}

/* a background process of the terminal's session touching it (reading, or
 * writing with TOSTOP, changing its modes): its group gets sig (SIGTTIN /
 * SIGTTOU) - -4 (EINTR: it stops now); -5 (EIO) when it would never be let
 * in (the signal ignored or blocked: for SIGTTOU that means "go ahead": 0) */
static int bg_check(app_proc_t* p, pty_t* t, int sig) {
    if (!p || p->ctty != t || !pty_fg(t) || p->pgid == pty_fg(t)) return 0;
    if (!sig_takes(p, sig)) return sig == 22 ? 0 : -5;
    pgrp_signal(p->pgid, sig);
    return -4;
}

#define TOSTOP_F 0000400

/* the slave: a read (canonical: a line; raw: VMIN / VTIME) */
static long pts_read(app_proc_t* p, kfile_t* f, void* buf, unsigned long len) {
    pty_t* t = f->pty;
    int r = bg_check(p, t, 21);
    if (r) return r;
    if (!len) return 0;
    int canon, vmin, vtime;
    pty_read_mode(t, &canon, &vmin, &vtime);
    uint32_t start = timer_ms();
    for (;;) {
        long n = pty_slave_read(t, (uint8_t*)buf, len);
        if (n != -11) return n;
        if (f->flags & KF_NONBLOCK) return -11;
        if (!canon && vmin == 0 && (vtime == 0 || timer_ms() - start >= (uint32_t)vtime * 100u)) return 0;
        if (sig_waiting(p)) return -4;
        kpipe_wait(NULL, 0, 20);
        breathe(p, 0);
    }
}

/* A terminal another user lets others write to (mesg y): they write text,
 * nothing more - no control codes, none of its settings changed */
#define PTS_GUEST    1
#define PTS_GUEST_C2 2             /* (... pty_plain's, between two writes) */
static long pts_put(app_proc_t* p, kfile_t* f, const void* buf, unsigned long len);
static long pts_write(app_proc_t* p, kfile_t* f, const void* buf, unsigned long len) {
    if (!f->dev) return pts_put(p, f, buf, len);
    uint8_t in[64], out[2 * sizeof(in)];                 /* (another user's: text only) */
    unsigned long done = 0;
    while (done < len) {
        uint32_t n = len - done < sizeof(in) ? (uint32_t)(len - done) : (uint32_t)sizeof(in);
        user_copy(in, (const uint8_t*)buf + done, n);
        int c2 = f->dev == PTS_GUEST_C2;
        uint32_t m = pty_plain(in, n, out, &c2);
        long r = m ? pts_put(p, f, out, m) : 0;
        if (r < 0) return done ? (long)done : r;
        f->dev = c2 ? PTS_GUEST_C2 : PTS_GUEST;
        done += n;
        if ((uint32_t)r < m) break;                      /* (no room, or a signal: what did not fit is lost) */
    }
    return (long)done;
}

static long pts_put(app_proc_t* p, kfile_t* f, const void* buf, unsigned long len) {
    pty_t* t = f->pty;
    pty_termios_t tio;
    pty_get_termios(t, &tio);
    if (tio.c_lflag & TOSTOP_F) {
        int r = bg_check(p, t, 22);
        if (r) return r;
    }
    unsigned long done = 0;
    while (done < len) {
        long n = pty_slave_write(t, (const uint8_t*)buf + done, len - done);
        if (n > 0) { done += (unsigned long)n; continue; }
        if (n != -11 || (f->flags & KF_NONBLOCK)) return done ? (long)done : n;
        if (sig_waiting(p)) return done ? (long)done : -4;
        kpipe_wait(NULL, 0, 20);
        breathe(p, 0);
    }
    return (long)done;
}

static long ptm_read(app_proc_t* p, kfile_t* f, void* buf, unsigned long len) {
    for (;;) {
        long n = pty_master_read(f->pty, (uint8_t*)buf, len);
        if (n != -11 || (f->flags & KF_NONBLOCK)) return n;
        if (sig_waiting(p)) return -4;
        kpipe_wait(NULL, 0, 20);
        breathe(p, 0);
    }
}

static long ptm_write(app_proc_t* p, kfile_t* f, const void* buf, unsigned long len) {
    unsigned long done = 0;
    while (done < len) {
        long n = pty_master_write(f->pty, (const uint8_t*)buf + done, len - done);
        pty_dispatch(f->pty);                            /* (^C typed: SIGINT now) */
        if (n > 0) { done += (unsigned long)n; continue; }
        if (n != -11 || (f->flags & KF_NONBLOCK)) return done ? (long)done : n;
        if (sig_waiting(p)) return done ? (long)done : -4;
        kpipe_wait(NULL, 0, 20);
        breathe(p, 0);
    }
    return (long)done;
}

/* the system's disk (IDE / SATA): no block device of its own */
static int disk_dev_system(ata_disk_t* d) { return fsdisk_is_installed() && fsdisk_find_installed(d) && !disk_blockdev(d); }

/* /dev/NAME, a whole drive as lsblk names it: read only - who writes there
 * goes through diskmgr, dd's target would be the end of somebody's files */
static int disk_dev_open(app_proc_t* p, const char* name, int flags) {
    int n = -1;
    ata_disk_t sys;
    for (int i = 0; i < BLOCKDEV_MAX && n < 0; i++) {
        blockdev_t* bd = blockdev_get(i);
        if (bd && bd->present && !strcmp(bd->name, name)) n = i;
    }
    if (n < 0 && !strcmp(name, "system") && disk_dev_system(&sys)) n = BLOCKDEV_MAX;
    if (n < 0) return -2;
    if (p->cred.uid) return -13;
    if (flags & (BANANA_O_WRITE | BANANA_O_TRUNC | BANANA_O_APPEND)) return -30;
    kfile_t* f = kfile_new(KF_DEV, KF_READ);
    if (!f) return -12;
    f->dev = KF_DEV_DISK + n;
    f->sector = 0;
    return fd_install(p, f, 0, 0);
}

static long disk_dev_read(kfile_t* f, void* buf, unsigned long len) {
    enum { PIECE = 64 * 1024 };
    int n = f->dev - KF_DEV_DISK;
    blockdev_t* bd = n < BLOCKDEV_MAX ? blockdev_get(n) : NULL;
    ata_disk_t sys;
    if (n < BLOCKDEV_MAX ? !bd || !bd->present : !disk_dev_system(&sys)) return -5;     /* (pulled out) */
    const uint32_t ss = 512;
    const lba_t all = bd ? bd->sectors : sys.size;
    if (len % ss) return -22;
    uint8_t* b = (uint8_t*)kmalloc(PIECE);
    if (!b) return -12;
    unsigned long at = 0;
    while (at < len && f->sector < all) {
        uint32_t c = (uint32_t)((len - at < PIECE ? len - at : PIECE) / ss);
        if (c > all - f->sector) c = (uint32_t)(all - f->sector);
        if (bd && !bd->present) break;
        if (bd ? bd->read(bd, f->sector, c, b) : disk_read(&sys, f->sector, c, b)) { if (!at) { kfree(b); return -5; } break; }
        user_copy((uint8_t*)buf + at, b, c * ss);
        f->sector += c;
        at += c * ss;
        breathe(cur(), 0);
    }
    kfree(b);
    return (long)at;
}

static long dev_read(kfile_t* f, void* buf, unsigned long len) {
    switch (f->dev) {
    case KF_DEV_NULL: return 0;
    case KF_DEV_ZERO: case KF_DEV_FULL: {
        uintptr_t w = user_open();
        memset(buf, 0, len);
        user_close(w);
        return (long)len;
    }
    case KF_DEV_RANDOM:
        /* (a piece at a time: the generator's lock is not held over the program's memory, kernel/ubuf.h) */
        for (unsigned long at = 0; at < len; ) {
            uint8_t k[512];
            uint32_t m = len - at < sizeof(k) ? (uint32_t)(len - at) : (uint32_t)sizeof(k);
            random_bytes(k, m);
            user_copy((uint8_t*)buf + at, k, m);
            at += m;
            if (!(at & 0xFFFFF)) breathe(cur(), 0);
        }
        return (long)len;
    }
    return f->dev >= KF_DEV_DISK ? disk_dev_read(f, buf, len) : -5;
}

static long dev_write(kfile_t* f, unsigned long len) {
    if (f->dev >= KF_DEV_DISK) return -9;
    return f->dev == KF_DEV_FULL ? -28 : (long)len;       /* (/dev/full: ENOSPC) */
}

/* a pty slave description for t, if p may: its own user's, root, the program
 * whose controlling terminal it is (that one can open /dev/tty); another as
 * the mode says. A session leader with no terminal (and no O_NOCTTY) takes
 * it as its controlling terminal */
static int pts_open(app_proc_t* p, pty_t* t, int flags) {
    pty_who_t w;
    pty_who(t, &w);
    uint32_t want = (flags & BANANA_O_READ ? 4u : 0) | (flags & BANANA_O_WRITE ? 2u : 0);
    int own = p->cred.uid == UID_ROOT || p->ctty == t || p->cred.uid == w.uid;
    /* (mesg y gives its group the w: where Linux has a group for it, and a
     *  `write` that runs as that group, anybody is let write here - text) */
    if (p->ctty != t && !(want == 2 && (w.mode & 0020u)) && !fs_cred_may(&p->cred, w.mode, w.uid, w.gid, want ? want : 4u)) return -13;
    kfile_t* f = kfile_new(KF_PTS, own ? KF_READ | KF_WRITE : flags & (KF_READ | KF_WRITE));
    if (!f) return -12;
    f->pty = t;
    f->dev = own ? 0 : PTS_GUEST;
    if (!own) flags |= BANANA_O_NOCTTY;
    pty_slave_ref(t, 1);
    if (!(flags & BANANA_O_NOCTTY) && p->sid == p->seq && !p->ctty && !pty_session(t)) {
        ctty_set(p, t);
        pty_set_session(t, p->sid);
        pty_set_fg(t, p->pgid);
    }
    return fd_install(p, f, 0, 0);
}

/* open() of a path under /dev/: the devices; -errno */
static int dev_open(app_proc_t* p, const char* path, int flags) {
    const char* n = path + 5;
    static const struct { const char* name; int dev; } devs[] = {
        { "null", KF_DEV_NULL }, { "zero", KF_DEV_ZERO }, { "full", KF_DEV_FULL },
        { "random", KF_DEV_RANDOM }, { "urandom", KF_DEV_RANDOM },
    };
    for (unsigned i = 0; i < sizeof(devs) / sizeof(devs[0]); i++) {
        if (strcmp(n, devs[i].name)) continue;
        kfile_t* f = kfile_new(KF_DEV, KF_READ | KF_WRITE);
        if (!f) return -12;
        f->dev = devs[i].dev;
        return fd_install(p, f, 0, 0);
    }
    if (!strcmp(n, "ptmx")) {
        pty_t* t = pty_new();
        if (!t) return -12;
        kfile_t* f = kfile_new(KF_PTM, KF_READ | KF_WRITE);
        if (!f) { pty_master_ref(t, -1); return -12; }
        f->pty = t;
        pty_set_who(t, p->cred.uid, p->cred.gid, 0600);
        return fd_install(p, f, 0, 0);
    }
    if (!strncmp(n, "pts/", 4) && n[4] >= '0' && n[4] <= '9') {
        pty_t* t = dev_pty(path);
        if (!t) return -2;
        if (pty_locked(t)) return -5;                    /* (unlockpt first) */
        return pts_open(p, t, flags | (p->ctty ? BANANA_O_NOCTTY : 0));
    }
#ifdef __x86_64__
    const char* sn = shm_name(path);
    if (sn && !*sn) {                                    /* (the folder: ls /dev/shm) */
        if (flags & (BANANA_O_WRITE | BANANA_O_TRUNC | BANANA_O_APPEND)) return -21;
        kfile_t* d = kfile_new(KF_DIR, KF_READ);
        char* ap = (char*)kmalloc(16);
        if (!d || !ap) { kfree(ap); kfile_put(d); return -12; }
        kstrlcpy(ap, "/dev/shm", 16);
        d->path = ap;
        return fd_install(p, d, 0, (flags & L_O_CLOEXEC) != 0);
    }
    if (sn) {                                            /* shared memory by name (shm_open, sem_open) */
        int how = (flags & BANANA_O_READ ? 1 : 0) | (flags & (BANANA_O_WRITE | BANANA_O_APPEND) ? 2 : 0);
        int lf = (flags & BANANA_O_CREATE ? 0100 : 0) | (flags & L_O_EXCL ? 0200 : 0) | (flags & BANANA_O_TRUNC ? 01000 : 0);
        kshm_t* s = NULL;
        int rc = shmname_open(sn, lf, 0644, p->cred.uid, p->cred.gid, how, &s);
        if (rc) return rc;
        kfile_t* f = kfile_new(KF_SHM, (how & 1 ? KF_READ : 0) | (how & 2 ? KF_WRITE : 0));
        if (!f) { kshm_put(s); return -12; }
        f->shm = s;
        return fd_install(p, f, 0, (flags & L_O_CLOEXEC) != 0);
    }
    if (!strncmp(n, "usb/android", 11) && n[11] >= '0' && n[11] <= '9' && !n[12]) {      /* a phone (adb, fastboot): root, or who sits at the computer */
        if (p->cred.uid != UID_ROOT && p->cred.uid != session_uid()) return -13;
        int h = adbdev_claim(n[11] - '0');
        if (h < 0) return h;
        kfile_t* f = kfile_new(KF_PHONE, KF_READ | KF_WRITE | (flags & L_O_NONBLOCK ? KF_NONBLOCK : 0));
        if (!f) { adbdev_release(h); return -12; }
        f->dev = h;
        return fd_install(p, f, 0, 0);
    }
    if (!strcmp(n, "dhcp")) {                            /* the DHCP client's (apps/dhcpc): root, one at a time */
        if (p->cred.uid != UID_ROOT) return -13;
        int rc = dhcpdev_open();
        if (rc) return rc;
        kfile_t* f = kfile_new(KF_DHCP, KF_READ | KF_WRITE | (flags & L_O_NONBLOCK ? KF_NONBLOCK : 0));
        if (!f) { dhcpdev_close(); return -12; }
        return fd_install(p, f, 0, 0);
    }
    if (!strcmp(n, "repo")) {                            /* the package repositories' (apps/repod): root, one at a time */
        if (p->cred.uid != UID_ROOT) return -13;
        int rc = repodev_open();
        if (rc) return rc;
        kfile_t* f = kfile_new(KF_REPO, KF_READ | KF_WRITE | (flags & L_O_NONBLOCK ? KF_NONBLOCK : 0));
        if (!f) { repodev_close(); return -12; }
        return fd_install(p, f, 0, 0);
    }
    if (!strcmp(n, "fetch/new")) {                       /* a page's web request: the web engine's program (apps/webhost) */
        if (!webdev_holds((uint32_t)p->seq)) return -13;
        int which = fetchdev_call((uint32_t)p->seq);
        if (which < 0) return which;
        kfile_t* f = kfile_new(KF_FETCH, KF_READ | KF_WRITE | (flags & L_O_NONBLOCK ? KF_NONBLOCK : 0));
        if (!f) { fetchdev_close(which); return -12; }
        f->dev = which;
        return fd_install(p, f, 0, (flags & L_O_CLOEXEC) != 0);
    }
    if (!strcmp(n, "webhost") || !strncmp(n, "webhost/", 8)) {   /* the web engine's (apps/webhost): root; its workers' half: any program */
        if (p->web_restricted || (p->cred.uid != UID_ROOT && strcmp(n, "webhost/self"))) return -13;
        int which = webdev_open(n[7] ? n + 8 : NULL, (uint32_t)p->seq);
        if (which < 0) return which;
        kfile_t* f = kfile_new(KF_WEB, KF_READ | KF_WRITE | (flags & L_O_NONBLOCK ? KF_NONBLOCK : 0));
        if (!f) { webdev_close(which); return -12; }
        f->dev = which;
        return fd_install(p, f, 0, 0);
    }
    if (!strcmp(n, "fetch") || !strncmp(n, "fetch/", 6)) {   /* the web requests' (apps/fetchd): root; one at a time each */
        if (p->cred.uid != UID_ROOT) return -13;
        int which = fetchdev_open(n[5] ? n + 6 : NULL);
        if (which < 0) return which;
        kfile_t* f = kfile_new(KF_FETCH, KF_READ | KF_WRITE | (flags & L_O_NONBLOCK ? KF_NONBLOCK : 0));
        if (!f) { fetchdev_close(which); return -12; }
        f->dev = which;
        return fd_install(p, f, 0, 0);
    }
    if (!strcmp(n, "screen")) {                          /* the desktop's program (kernel/screendev.h): only it */
        if (strncmp(p->exe, DESKTOP_APP_DIR, strlen(DESKTOP_APP_DIR)) || !at_desktop(p)) return -13;
        int rc = screendev_open();
        if (rc) return rc;
        kfile_t* f = kfile_new(KF_SCREEN, KF_READ | KF_WRITE);
        if (!f) { screendev_close(); return -12; }
        return fd_install(p, f, 1, 0);
    }
    if (!strncmp(n, "tty", 3) && n[3]) {                /* the consoles: tty1..6, tty0, ttyS0 (kernel/vcons.c) */
        pty_t* t = vcons_tty(n);
        if (!t) return -6;                               /* ENXIO */
        return pts_open(p, t, flags | (p->ctty ? BANANA_O_NOCTTY : 0));
    }
#endif
    if (!strcmp(n, "tty")) {
        if (p->ctty) return pts_open(p, p->ctty, flags | BANANA_O_NOCTTY);
        if (!p->has_term) return -6;                     /* ENXIO: no controlling terminal */
    }
#ifdef __x86_64__
    if (!strcmp(n, "console") && p->cred.uid != UID_ROOT && !p->has_term) return -13;
#endif
    if (!strcmp(n, "tty") || !strcmp(n, "console")) {
        kfile_t* f = kfile_new(KF_CONS, KF_READ | KF_WRITE);
        return f ? fd_install(p, f, 0, 0) : -12;
    }
    int fd = !strcmp(n, "stdin") ? 0 : !strcmp(n, "stdout") ? 1 : !strcmp(n, "stderr") ? 2 : -1;
    if (fd < 0 && !strncmp(n, "fd/", 3) && n[3] >= '0' && n[3] <= '9') {
        fd = 0;
        for (const char* c = n + 3; *c; c++) {
            if (*c < '0' || *c > '9' || fd > 100000) return -2;
            fd = fd * 10 + (*c - '0');
        }
    }
    if (fd >= 0) {                                       /* /dev/fd/N: a new descriptor for N's */
        kfile_t* f = fd_ref(p, fd);                      /* (the reference the new descriptor keeps) */
        return f ? fd_install(p, f, 0, 0) : -9;
    }
    return disk_dev_open(p, n, flags);
}

/* ioctl on a terminal (Linux's request numbers; termios: the SDK's struct) */
#define L_TCGETS     0x5401
#define L_TCSETS     0x5402
#define L_TCSETSW    0x5403
#define L_TCSETSF    0x5404
#define L_TCSBRK     0x5409
#define L_TCXONC     0x540A
#define L_TCFLSH     0x540B
#define L_TIOCSCTTY  0x540E
#define L_TIOCGPGRP  0x540F
#define L_TIOCSPGRP  0x5410
#define L_TIOCOUTQ   0x5411
#define L_TIOCGWINSZ 0x5413
#define L_TIOCSWINSZ 0x5414
#define L_FIONREAD   0x541B
#define L_TIOCNOTTY  0x5422
#define L_TIOCGSID   0x5429
#define L_TIOCGPTN   0x80045430u
#define L_TIOCSPTLCK 0x40045431u

#ifdef __x86_64__
/* /dev/screen: a request (kernel/screendev.h). SD_LOOK waits for something
 * new: the mouse and the keyboard are looked at every 5 ms while the user
 * is at it (10 otherwise), as the console's loop does without a desktop */
static long screen_io(app_proc_t* p, unsigned long req, void* arg) {
    if (!SD_IS(req)) return -25;
    /* (a copy: another thread of the program's cannot change it once it was checked) */
    if (!(arg = call_copy(arg, SD_SIZE(req)))) return -14;
    if (req != SD_LOOK) {
        long rc = screendev_request(req, arg);
        breathe(p, 0);
        return rc;
    }
    sd_look_t* l = (sd_look_t*)arg;
    static uint32_t busy_ms;
    uint32_t t0 = timer_ms(), wait = l->wait_ms;
    for (;;) {
        breathe(p, 1);                                   /* (the others run; it may be told to end) */
        l->wait_ms = wait;
        uint32_t now = timer_ms();
        if (screendev_look(l)) { busy_ms = now; return 0; }
        if (now - t0 >= wait) return 0;
        if (sig_waiting(p)) return -4;
        uint32_t nap = now - busy_ms < 1000 ? 5 : 10, left = wait - (now - t0);
        task_sleep_ms(nap < left ? nap : left);
    }
}

/* /dev/webhost/UID: a request (kernel/webdev.h); WD_WORK and WD_STOP wait */
static long web_ioctl(app_proc_t* p, int dev, unsigned long req, void* arg) {
    union { uint64_t room[40]; wd_work_t work; wd_stop_t stop; } k;
    size_t n = WD_SIZE(req);
    if (!WD_IS(req) || n > sizeof(k)) return -25;
    if (!(arg = call_copy(arg, n))) return -14;
    memcpy(&k, arg, n);
    uint32_t limit = req == WD_WORK ? k.work.wait_ms : req == WD_STOP ? k.stop.wait_ms : 0;
    int worker = req == WD_WORK ? k.work.worker : req == WD_STOP ? k.stop.worker : -1;
    long rc;
    for (uint32_t t0 = timer_ms();;) {
        volatile int* seq = webdev_seq(dev, worker);
        int was = *seq;
        rc = webdev_ioctl(dev, req, &k, p->us);
        if (rc != -11) break;
        if (req == WD_WORK) k.work.give = WD_ONLY_WAIT;
        if (timer_ms() - t0 >= limit) {
            if (req == WD_WORK) { rc = 0; break; }
            k.stop.wait_ms = 0;                      /* (it does not end: let go of) */
            continue;
        }
        if (sig_waiting(p)) { rc = -4; break; }
        task_sleep_if(seq, was, 20);
        breathe(p, 0);
    }
    memcpy(arg, &k, n);
    breathe(p, 0);
    return rc;
}

/* a memory file of the kernel's in the calling program's memory: where, or 0 */
uintptr_t app_map_shared(struct kshm* s, uint64_t len) {
    app_proc_t* p = cur();
    return p ? kshm_map(s, p->us, 0, len, UVM_READ | UVM_WRITE) : 0;
}
#endif

static int a_tty_ioctl(int fd, unsigned long req, void* arg) {
    app_proc_t* p = cur();
    HOLD(f, fd);
    if (!f) return -9;
#ifdef __x86_64__
    if (f->type == KF_SCREEN) return (int)screen_io(p, req, arg);
    if (f->type == KF_WEB) return (int)web_ioctl(p, f->dev, req, arg);
#endif
    if (f->type == KF_CONS) {                            /* the console: a terminal with fixed modes */
        if (req == L_TIOCGWINSZ) {
            if (!(arg = call_copy(arg, sizeof(pty_winsize_t)))) return -14;
            int c = 80, r = 25;
            a_term_size(&c, &r);
            pty_winsize_t* w = (pty_winsize_t*)arg;
            w->ws_row = (uint16_t)r; w->ws_col = (uint16_t)c; w->ws_xpixel = w->ws_ypixel = 0;
            return 0;
        }
        /* a program run in the foreground there (the kernel's shell, selftest):
         * a terminal, or mlibc's stdout would keep what it prints until the
         * end. One of the desktop's or of init's has nobody typing */
        if (p->has_term || !p->own_task) switch (req) {
        case L_TCGETS: {
            if (!(arg = call_copy(arg, sizeof(pty_termios_t)))) return -14;
            pty_termios_t tio;
            pty_default_termios(&tio);
            memcpy(arg, &tio, sizeof(tio));
            return 0;
        }
        case L_TCSETS: case L_TCSETSW: case L_TCSETSF: return uok(arg, sizeof(pty_termios_t)) ? 0 : -14;
        case L_TIOCGPGRP:
            if (!(arg = call_copy(arg, sizeof(int)))) return -14;
            *(int*)arg = p->pgid;
            return 0;
        case L_TIOCSPGRP: return 0;
        }
        return -25;
    }
    if (f->type != KF_PTM && f->type != KF_PTS) return -25;              /* ENOTTY */
    pty_t* t = f->pty;
    int master = f->type == KF_PTM;
    if (!master && f->dev && (req == L_TCSETS || req == L_TCSETSW || req == L_TCSETSF || req == L_TCFLSH || req == L_TCXONC || req == L_TIOCSWINSZ || req == L_TIOCSCTTY))
        return -1;                                       /* (another user's: EPERM) */
    switch (req) {
    case L_TCGETS: {
        if (!(arg = call_copy(arg, sizeof(pty_termios_t)))) return -14;
        pty_termios_t now;                               /* (not arg: the program's memory, kernel/ubuf.h) */
        pty_get_termios(t, &now);
        memcpy(arg, &now, sizeof(now));
        return 0;
    }
    case L_TCSETS: case L_TCSETSW: case L_TCSETSF: {
        if (!(arg = call_copy(arg, sizeof(pty_termios_t)))) return -14;
        int r = master ? 0 : bg_check(p, t, 22);
        if (r) return r;
        pty_termios_t tio;
        memcpy(&tio, arg, sizeof(tio));
        pty_set_termios(t, &tio, req == L_TCSETSF);
        return 0;
    }
    case L_TIOCGWINSZ:
        if (!(arg = call_copy(arg, sizeof(pty_winsize_t)))) return -14;
        pty_get_winsize(t, (pty_winsize_t*)arg);
        return 0;
    case L_TIOCSWINSZ: {
        if (!(arg = call_copy(arg, sizeof(pty_winsize_t)))) return -14;
        pty_winsize_t ws;
        memcpy(&ws, arg, sizeof(ws));
        pty_set_winsize(t, &ws);
        pty_dispatch(t);                                 /* (SIGWINCH) */
        return 0;
    }
    case L_FIONREAD: case L_TIOCOUTQ:
        if (!(arg = call_copy(arg, sizeof(int)))) return -14;
        *(int*)arg = req == L_FIONREAD ? pty_nread(t, master) : 0;
        return 0;
    case L_TCFLSH:
        if ((uintptr_t)arg > 2) return -22;
        pty_flush(t, (int)(uintptr_t)arg);
        return 0;
    case L_TCSBRK: case L_TCXONC:
        return 0;
    case L_TIOCGPTN:
        if (!master) return -25;
        if (!(arg = call_copy(arg, sizeof(int)))) return -14;
        *(int*)arg = pty_index(t);
        return 0;
    case L_TIOCSPTLCK:
        if (!master) return -25;
        if (!(arg = call_copy(arg, sizeof(int)))) return -14;
        pty_set_locked(t, *(int*)arg != 0);
        return 0;
    case L_TIOCSCTTY:                                    /* a session leader takes it */
        if (p->sid != p->seq) return -1;
        if (p->ctty == t) return 0;
        if (p->ctty || (pty_session(t) && pty_session(t) != p->sid && !arg)) return -1;
        ctty_set(p, t);
        pty_set_session(t, p->sid);
        pty_set_fg(t, p->pgid);
        return 0;
    case L_TIOCNOTTY:
        if (p->ctty != t) return -25;
        if (p->sid == p->seq) {                          /* the leader: the session loses it */
            pgrp_signal(pty_fg(t), 1);
            pgrp_signal(pty_fg(t), 18);
            pty_set_session(t, 0);
            pty_set_fg(t, 0);
            for (int i = 0; i < APP_MAX; i++)
                if (g_procs[i].used && g_procs[i].sid == p->sid && g_procs[i].ctty == t) ctty_set(&g_procs[i], NULL);
        } else {
            ctty_set(p, NULL);
        }
        return 0;
    case L_TIOCGPGRP: case L_TIOCGSID:
        if (!(arg = call_copy(arg, sizeof(int)))) return -14;
        if (!master && p->ctty != t) return -25;
        *(int*)arg = req == L_TIOCGPGRP ? pty_fg(t) : pty_session(t);
        return req == L_TIOCGSID && !pty_session(t) ? -25 : 0;
    case L_TIOCSPGRP: {
        if (!(arg = call_copy(arg, sizeof(int)))) return -14;
        if (p->ctty != t || pty_session(t) != p->sid) return -25;
        int pg = *(int*)arg, ok = 0;
        if (pg <= 0) return -22;
        int r = bg_check(p, t, 22);
        if (r) return r;
        for (int i = 0; i < APP_MAX && !ok; i++)
            ok = g_procs[i].used && !g_procs[i].zombie && g_procs[i].pgid == pg && g_procs[i].sid == p->sid;
        if (!ok) return -1;                              /* EPERM: no such group in its session */
        pty_set_fg(t, pg);
        return 0;
    }
    }
    return -22;
}

/* ── job control: stopping and continuing ───────────────────────────── */

#ifdef __x86_64__
/* SIGSTOP, SIGTSTP, SIGTTIN, SIGTTOU with their default: the process stops
 * (every thread, at its next way back to its code) until SIGCONT or
 * SIGKILL; its parent learns it (SIGCHLD, waitpid's WUNTRACED) */
static void proc_stop(app_proc_t* p, int sig) {
    if (!p->stopped) {
        p->stopped = sig;
        p->stop_reported = 0;
        p->cont_report = 0;
        tell_parent(p->ppid ? proc_by_pid(p->ppid) : NULL, p, 5 /* CLD_STOPPED */, sig);
    }
}

/* the calling thread waits while its process is stopped */
static void stop_wait(app_proc_t* p) {
    uintptr_t fl;
    __asm__ volatile("pushf; pop %0" : "=r"(fl));
    __asm__ volatile("sti");
    while (p->stopped && !p->exit_req && !p->kill_req && !((p->sig_pending >> 8) & 1))
        task_sleep_ms(50);
    if (!(fl & 0x200)) __asm__ volatile("cli");
}
#endif

/* ── queues, semaphores and memory by name or by key, signals that carry a
 * number, timers: one call for all of it (BANANA_IPC_*, sdk/include/banana_api.h;
 * kernel/ipc.c, kernel/sigq.c) ─────────────────────────────────────────── */

#ifdef __x86_64__
/* the calling thread waits for something of theirs: until something changed
 * (gen: from before it looked), 0 - or it is over: -EINTR; -ETIMEDOUT at until
 * (timer_counter's ns; ~0: no end) */
static int ipc_nap(app_proc_t* p, uint32_t gen, uint64_t until) {
    if (p->exit_req || p->kill_req || sig_waiting(p)) return -4;
    uint32_t nap = p->daemon ? 500 : 20;
    if (until != ~0ull) {
        uint64_t now = timer_counter();
        if (now >= until) return -110;
        uint64_t left = (until - now + 999999u) / 1000000u;
        if (left < nap) nap = (uint32_t)left;
    }
    kpipe_sleep(gen, nap);
    breathe(p, 1);
    return 0;
}

/* ns from now, in timer_counter's (below 0: for ever) */
static uint64_t ipc_until(long long ns) { uint64_t now = timer_counter(); return ns < 0 || now + (uint64_t)ns < now ? ~0ull : now + (uint64_t)ns; }

static long mq_call(app_proc_t* p, int op, banana_ipc_t* q) {
    int task = task_current_pid();
    HOLD(f, (int)q->a[0]);
    if (!f || f->type != KF_MQ) return -9;
    long long most, size, now;
    kmq_attr(f->mq, &most, &size, &now);
    if (op == BANANA_IPC_MQ_ATTR) {
        int was = f->flags & KF_NONBLOCK;
        if (q->a[1]) f->flags = (f->flags & ~KF_NONBLOCK) | ((int)q->a[2] & KF_NONBLOCK);
        q->a[2] = was; q->a[3] = most; q->a[4] = size; q->a[5] = now;
        return 0;
    }
    if (op == BANANA_IPC_MQ_NOTIFY) return kmq_notify(f->mq, p->seq, (int)q->a[1], (int)q->a[2], (uint64_t)q->a[3]);
    if (op == BANANA_IPC_MQ_NOTED) {
        for (;;) {
            uint32_t gen = kpipe_generation();
            int r = kmq_note_state(f->mq, (int)q->a[1]);
            if (r == -11) r = ipc_nap(p, gen, ~0ull) ? -4 : -11;
            if (r != -11) return r;
        }
    }
    int wr = op == BANANA_IPC_MQ_SEND;
    unsigned long n = q->n;
    if (!(f->flags & (wr ? KF_WRITE : KF_READ))) return -9;
    if (wr ? n > (unsigned long)size : n < (unsigned long)size) return -90;      /* EMSGSIZE */
    if (!wr) n = (unsigned long)size;
    void* b = n ? call_copy(q->p, n) : (void*)"";
    if (!b || (!wr && !call_writable(b))) return -14;
    long long at = q->a[2];                                       /* (a time of day; -1: none; -2: no time at all) */
    uint64_t until = at < 0 ? ~0ull : 0;
    for (;;) {
        uint32_t gen = kpipe_generation(), prio = 0;
        kmq_note_t note = { 0, 0, 0, 0 };
        long r = wr ? kmq_send(f->mq, task, b, n, (uint64_t)q->a[1] >= KMQ_PRIO_MAX ? KMQ_PRIO_MAX : (uint32_t)q->a[1], &note)
                    : kmq_recv(f->mq, task, b, n, &prio);
        if (r >= 0 && !wr) q->a[1] = prio;
        if (note.pid && note.how == KMQ_NOTE_SIGNAL) {
            app_proc_t* t = proc_by_pid(note.pid);
            sigq_info_t i = { note.sig, SIGQ_MESGQ, p->seq, p->ruid, 0, note.value };
            if (t) proc_send(t, -1, &i);
        }
        if (r != -11 || (f->flags & KF_NONBLOCK)) return r;
        if (at == -2) return -22;
        if (!until) {
            uint64_t day = rtc_now_utc_ns();
            until = ipc_until((uint64_t)at > day ? (long long)((uint64_t)at - day) : 0);
        }
        ipc_wait_on(task, f->mq, wr ? IPCW_SEND : IPCW_RECV, 0);
        int over = ipc_nap(p, gen, until);
        if (over) return over == -4 ? CUT_READ : over;     /* (made again after a handler with SA_RESTART) */
    }
}

static long mq_open_call(app_proc_t* p, banana_ipc_t* q, const ipc_who_t* me) {
    const char* name = call_str((const char*)q->p);
    if (!name) return -14;
    int flags = (int)q->a[0];
    kmq_t* m;
    int r = kmq_open(name, flags, (uint32_t)q->a[1] & ~(uint32_t)p->umask, q->a[2], q->a[3], me, &m);
    if (r < 0) return r;
    kfile_t* f = kfile_new(KF_MQ, ((flags & 3) != 1 ? KF_READ : 0) | ((flags & 3) ? KF_WRITE : 0) | (flags & KF_NONBLOCK));
    if (!f) { kmq_put(m); return -12; }
    f->mq = m;
    return fd_install(p, f, 0, 1);                                /* (closed when another program is run) */
}

/* System V's messages: one sent, or one taken, waiting for it */
static long sv_msg_call(app_proc_t* p, int op, banana_ipc_t* q, const ipc_who_t* me) {
    int task = task_current_pid(), id = (int)q->a[0], flags = (int)q->a[2], wr = op == BANANA_IPC_MSGSND, waited = 0;
    unsigned long n = q->n;
    if ((long)n < 0 || (wr && n > 65536)) return -22;
    if (n > 65536) n = 65536;
    void* b = n ? call_copy(q->p, n) : (void*)"";
    if (!b || (!wr && n && !call_writable(b))) return -14;
    for (;; waited = 1) {
        uint32_t gen = kpipe_generation();
        long type = (long)q->a[1];
        long r = wr ? sv_msgsnd(id, task, me, type, b, n) : sv_msgrcv(id, task, me, &type, b, n, flags);
        if (r == -22 && waited && sv_stat(SV_MSG, id, NULL, (long long[SV_STAT_N]){ 0 }) < 0) return -43;    /* EIDRM */
        if (r != -11 || (flags & SV_NOWAIT)) { if (r >= 0 && !wr) q->a[1] = type; return r; }
        if (wr) ipc_wait_on(task, sv_place(SV_MSG, id), IPCW_SEND, 0);
        if (ipc_nap(p, gen, ~0ull)) return -4;
    }
}

static long sv_semop_call(app_proc_t* p, banana_ipc_t* q, const ipc_who_t* me) {
    int task = task_current_pid(), id = (int)q->a[0], waited = 0;
    if (!q->n) return -22;
    if (q->n > 500) return -7;
    const sv_op_t* ops = (const sv_op_t*)call_copy(q->p, q->n * sizeof(sv_op_t));
    if (!ops) return -14;
    uint64_t until = ipc_until(q->a[1]);
    for (;; waited = 1) {
        uint32_t gen = kpipe_generation();
        int r = sv_semop(id, task, me, ops, (unsigned)q->n);
        if (r == -22 && waited) return -43;                       /* (the set was removed) */
        if (r == -1000) return -11;                               /* (IPC_NOWAIT) */
        if (r != -11) return r;
        r = ipc_nap(p, gen, until);
        if (r) return r == -110 ? -11 : r;
    }
}

static long sv_attach(app_proc_t* p, banana_ipc_t* q, const ipc_who_t* me) {
    int flags = (int)q->a[2], rd = flags & 010000;                /* SHM_RDONLY */
    uintptr_t at = (uintptr_t)q->a[1];
    if (at && (flags & 020000)) at &= ~(uintptr_t)4095;           /* SHM_RND */
    if ((at & 4095) || (at && !in_uvm(at)) || (!at && (flags & 040000))) return -22;
    kshm_t* s;
    int r = sv_shm((int)q->a[0], me, !rd, &s);
    if (r < 0) return r;
    uint64_t len = (kshm_size(s) + 4095) & ~4095ull;
    if (at && (flags & 040000)) {                                 /* SHM_REMAP: over what is there */
        if (kshm_unmap(p->us, at, len) < 0) { kshm_put(s); return -12; }
        uvm_unmap(p->us, p->mem, at, len);
    }
    uintptr_t a = kshm_map_past(s, p->us, at, 0, len, UVM_READ | (rd ? 0 : UVM_WRITE), rd);     /* (never to be written, if so) */
    if (a) sv_shm_used(s, p->seq, 1);
    kshm_put(s);
    return a ? (long)a : at ? -22 : -12;
}

static long sv_detach(app_proc_t* p, uintptr_t at) {
    uint64_t off = 0;
    kshm_t* s = at & 4095 ? NULL : kshm_at(p->us, at, 1, &off);
    uint64_t len = s ? sv_shm_bytes(s) : 0;
    long r = !len || off ? -22 : kshm_unmap(p->us, at, (len + 4095) & ~4095ull) < 0 ? -12 : 0;
    if (!r) sv_shm_used(s, p->seq, 0);
    kshm_put(s);
    return r;
}

/* sigtimedwait: a signal of the set taken, blocked or not, without its handler */
static long sig_wait_call(app_proc_t* p, banana_ipc_t* q) {
    banana_siginfo_t* out = NULL;
    if (q->p && !(out = (banana_siginfo_t*)call_copy(q->p, sizeof(*out)))) return -14;
    uint64_t set = (uint64_t)q->a[0] & ~((1ull << 8) | (1ull << 18)), until = ipc_until(q->a[1]);
    for (;;) {
        uint32_t gen = kpipe_generation();
        sigq_info_t i;
        int sig = sig_take(p, sig_state(p), set, &i);
        if (sig) {
            if (out) sig_info_out(&i, out);
            return sig;
        }
        int r = ipc_nap(p, gen, until);
        if (r) return r == -110 ? -11 : r;
    }
}

static long sig_send_call(app_proc_t* p, banana_ipc_t* q) {
    int pid = (int)q->a[0], sig = (int)q->a[1], code = (int)q->a[3], thread = (int)q->a[4];
    if (sig < 0 || sig > 64 || thread < -1 || thread > APP_THREADS) return -22;
    app_proc_t* t = proc_by_pid(pid);
    if (!t) return -3;
    if (t != p && (!may_signal(p, t) || !confine_sees(p, t))) return -1;
    if (t != p && (code >= 0 || code == SIGQ_TKILL || thread != -1)) return -1;      /* (what only the system says of others) */
    if (thread > 0 && (!p->threads[thread - 1].used || p->threads[thread - 1].done)) return -3;
    sigq_info_t i = { sig, code, p->seq, p->ruid, 0, (uint64_t)q->a[2] };
    return sig ? proc_send(t, thread, &i) : 0;
}

static long timer_call(app_proc_t* p, int op, banana_ipc_t* q) {
    int id = (int)q->a[0], r;
    uint64_t left = 0, every = 0;
    switch (op) {
    case BANANA_IPC_TIMER_NEW:
        return ktimer_new(p->seq, (int)q->a[0], (int)q->a[1], (int)q->a[4], (int)q->a[2], (uint64_t)q->a[3]);
    case BANANA_IPC_TIMER_SET:
        if (q->a[2] < 0 || q->a[3] < 0) return -22;
        r = ktimer_set(p->seq, id, q->a[1] != 0, (uint64_t)q->a[2], (uint64_t)q->a[3], &left, &every);
        alarms_changed();
        break;
    case BANANA_IPC_TIMER_GET: r = ktimer_get(p->seq, id, &left, &every); break;
    case BANANA_IPC_TIMER_OVER: return ktimer_overrun(p->seq, id);
    case BANANA_IPC_TIMER_DEL:
        r = ktimer_delete(p->seq, id);
        kfile_changed();                                          /* (a thread waits for it: it is gone) */
        return r;
    default:
        for (;;) {
            uint32_t gen = kpipe_generation();
            r = ktimer_wait(p->seq, id);
            if (r != -11) return r;
            if (ipc_nap(p, gen, ~0ull)) return -4;
        }
    }
    q->a[2] = (long long)left;
    q->a[3] = (long long)every;
    return r;
}

static long ipc_call(app_proc_t* p, int op, banana_ipc_t* q) {
    ipc_who_t me = { p->seq, &p->cred };
    long long* st;
    uint16_t* all = NULL;
    switch (op) {
    case BANANA_IPC_NONE: return 1;                               /* (is it there? its version) */
    case BANANA_IPC_CPUTIME: {
        uint64_t own = 0, kids = 0, thread = 0;
        if (!app_cpu_times(p->seq, &own, &kids, &thread)) return -3;
        q->a[0] = (long long)own;
        q->a[1] = (long long)kids;
        q->a[2] = (long long)thread;
        return 0;
    }
    case BANANA_IPC_MQ_OPEN: return mq_open_call(p, q, &me);
    case BANANA_IPC_MQ_UNLINK: { const char* name = call_str((const char*)q->p); return name ? kmq_unlink(name, &me) : -14; }
    case BANANA_IPC_MQ_SEND: case BANANA_IPC_MQ_RECV: case BANANA_IPC_MQ_ATTR:
    case BANANA_IPC_MQ_NOTIFY: case BANANA_IPC_MQ_NOTED: return mq_call(p, op, q);
    case BANANA_IPC_SV_GET: return sv_get((int)q->a[0], (int)q->a[1], (uint64_t)q->a[2], (int)q->a[3], &me);
    case BANANA_IPC_SV_RM: return sv_rm((int)q->a[0], (int)q->a[1], &me);
    case BANANA_IPC_SV_STAT:
        st = (long long*)call_copy(q->p, SV_STAT_N * sizeof(*st));
        return st ? sv_stat((int)q->a[0], (int)q->a[1], &me, st) : -14;
    case BANANA_IPC_SV_SET: return sv_set((int)q->a[0], (int)q->a[1], &me, (uint32_t)q->a[2], (uint32_t)q->a[3], (uint32_t)q->a[4], q->a[5]);
    case BANANA_IPC_MSGSND: case BANANA_IPC_MSGRCV: return sv_msg_call(p, op, q, &me);
    case BANANA_IPC_SEMOP: return sv_semop_call(p, q, &me);
    case BANANA_IPC_SEMCTL: {
        int cmd = (int)q->a[2], n = sv_sem_count((int)q->a[0]);
        if (n < 0) return n;
        if ((cmd == SV_GETALL || cmd == SV_SETALL) && !(all = (uint16_t*)call_copy(q->p, (size_t)n * sizeof(*all)))) return -14;
        return sv_semctl((int)q->a[0], (int)q->a[1], cmd, &me, (int)q->a[3], all, (unsigned)n);
    }
    case BANANA_IPC_SHMAT: return sv_attach(p, q, &me);
    case BANANA_IPC_SHMDT: return sv_detach(p, (uintptr_t)q->a[0]);
    case BANANA_IPC_SIGSEND: return sig_send_call(p, q);
    case BANANA_IPC_SIGWAIT: return sig_wait_call(p, q);
    default: return op >= BANANA_IPC_TIMER_NEW && op <= BANANA_IPC_TIMER_WAIT ? timer_call(p, op, q) : -38;
    }
}
#endif

static long a_ipc(int op, void* arg) {
#ifdef __x86_64__
    app_proc_t* p = cur();
    if (!p || !arg) return -14;
    long r = ipc_call(p, op, (banana_ipc_t*)arg);
    ipc_wait_over(task_current_pid());
    if (ipc_changed()) kfile_changed();
    return r;
#else
    (void)op; (void)arg;
    return -38;
#endif
}

/* (64-bit: every entry of the app's table is a system call stub instead -
 * app_syscall below; G stays for the 32-bit kernel's direct calls) */
#define G(fn) (fn)

static void api_init(void) {
    if (g_api.magic) return;
    g_api.magic = BANANA_API_MAGIC;
    g_api.version = BANANA_API_VERSION;
    g_api.size = sizeof(banana_api_t);
    g_api.arch = BANANA_ARCH;
    g_api.os_version = "0.6";
    g_api.exit = G(a_exit);
    g_api.write = G(a_write);
    g_api.getchar = G(a_getchar);
    g_api.trygetchar = G(a_trygetchar);
    g_api.readline = G(a_readline);
    g_api.set_color = G(a_set_color);
    g_api.clear_screen = G(a_clear);
    g_api.term_size = G(a_term_size);
    g_api.set_cursor = G(a_set_cursor);
    g_api.malloc = G(a_malloc);
    g_api.free = G(a_free);
    g_api.realloc = G(a_realloc);
    g_api.open = G(a_open);
    g_api.read = G(a_read);
    g_api.seek = G(a_seek);
    g_api.close = G(a_close);
    g_api.remove = G(a_remove);
    g_api.mkdir = G(a_mkdir);
    g_api.rename = G(a_rename);
    g_api.stat = G(a_stat);
    g_api.readdir = G(a_readdir);
    g_api.getcwd = G(a_getcwd);
    g_api.chdir = G(a_chdir);
    g_api.ticks_ms = a_ticks;
    g_api.sleep_ms = G(a_sleep);
    g_api.yield = G(a_yield);
    g_api.localtime = G(a_localtime);
    g_api.random = G(a_random);
    g_api.win_open = G(a_win_open);
    g_api.win_pixels = G(a_win_pixels);
    g_api.win_update = G(a_win_update);
    g_api.win_event = G(a_win_event);
    g_api.win_close = G(a_win_close);
    g_api.win_set_title = G(a_win_set_title);
    g_api.win_size = G(a_win_size);
    g_api.draw_text = a_draw_text;
    g_api.font8x8 = &font8x8_basic[0][0];
    g_api.http_get = G(a_http_get);
    g_api.audio_play = G(a_audio_play);
    g_api.audio_beep = G(a_audio_beep);
    g_api.audio_busy = G(a_audio_busy);
    g_api.clipboard_set = G(a_clip_set);
    g_api.clipboard_get = G(a_clip_get);
    g_api.interrupted = G(a_interrupted);
    g_api.win_set_resizable = G(a_win_set_resizable);
    g_api.thread_create = G(a_thread_create);
    g_api.thread_join = G(a_thread_join);
    g_api.thread_id = G(a_thread_id);
    g_api.thread_exit = G(a_thread_exit);
    g_api.cpu_count = a_cpu_count;
    g_api.gpu_call = a_gpu_call;
    g_api.wait = G(a_wait);
    g_api.wake = G(a_wake);
    g_api.web_open = G(a_web_open);
    g_api.web_close = G(a_web_close);
    g_api.web_load = G(a_web_load);
    g_api.web_load_html = G(a_web_load_html);
    g_api.web_resize = G(a_web_resize);
    g_api.web_poll = G(a_web_poll);
    g_api.web_draw = G(a_web_draw);
    g_api.web_event = G(a_web_event);
    g_api.web_scroll = G(a_web_scroll);
    g_api.web_go = G(a_web_go);
    g_api.web_info = G(a_web_info);
    g_api.web_eval = G(a_web_eval);
    g_api.web_message = G(a_web_message);
    g_api.web_post = G(a_web_post);
    g_api.font_draw = G(a_font_draw);
    g_api.font_width = G(a_font_width);
    g_api.font_metrics = G(a_font_metrics);
    g_api.audio_queued_ms = G(a_audio_queued_ms);
    g_api.audio_stop = G(a_audio_stop);
    g_api.audio_volume = G(a_audio_volume);
    g_api.win_media_keys = G(a_win_media_keys);
    g_api.http_request = G(a_http_request);
    g_api.image_load = G(a_image_load);
    g_api.set_wallpaper = G(a_set_wallpaper);
    g_api.http_fetch = G(a_http_fetch);
    g_api.key_mods = G(a_key_mods);
    g_api.win_wheel = G(a_win_wheel);
    g_api.win_capture_mouse = G(a_win_capture_mouse);
    g_api.win_mouse_captured = G(a_win_mouse_captured);
    g_api.time_utc = G(a_time_utc);
    g_api.utc_offset = G(a_utc_offset);
    g_api.language = G(a_language);
    g_api.drm_ioctl = G(a_drm_ioctl);
    g_api.fd_pipe = G(a_fd_pipe);
    g_api.fd_socketpair = G(a_fd_socketpair);
    g_api.fd_sendfds = G(a_fd_sendfds);
    g_api.fd_recvfds = G(a_fd_recvfds);
    g_api.memfd_create = G(a_memfd_create);
    g_api.vm_map_fd = G(a_vm_map_fd);
    g_api.fd_dup = G(a_fd_dup);
    g_api.fd_fcntl = G(a_fd_fcntl);
    g_api.fd_info = G(a_fd_info);
    g_api.proc_fork = G(a_proc_fork);
    g_api.proc_exec = G(a_proc_exec);
    g_api.proc_wait = G(a_proc_wait);
    g_api.proc_ids = G(a_proc_ids);
    g_api.proc_setpgid = G(a_proc_setpgid);
    g_api.proc_setsid = G(a_proc_setsid);
    g_api.proc_kill = G(a_proc_kill);
    g_api.tty_ioctl = G(a_tty_ioctl);
    g_api.fs_ustat = G(a_fs_ustat);
    g_api.fs_fdstat = G(a_fs_fdstat);
    g_api.fs_chmod = G(a_fs_chmod);
    g_api.fs_chown = G(a_fs_chown);
    g_api.fs_symlink = G(a_fs_symlink);
    g_api.fs_readlink = G(a_fs_readlink);
    g_api.fs_utime = G(a_fs_utime);
    g_api.fs_unlink = G(a_fs_unlink);
    g_api.fs_fdattr = G(a_fs_fdattr);
    g_api.fs_fdpath = G(a_fs_fdpath);
    g_api.fs_link = G(a_fs_link);
    g_api.fs_utimes = G(a_fs_utimes);
    g_api.proc_alarm = G(a_proc_alarm);
    g_api.sig_suspend = G(a_sig_suspend);
    g_api.kcmd = G(a_kcmd);
    g_api.poll_mask = G(a_poll_mask);
    g_api.fd_sync = G(a_fd_sync);
    g_api.web_ipc = G(a_web_ipc);
    g_api.uptime_ns = G(a_uptime_ns);
    g_api.mic = G(a_mic);
    g_api.proc_cred = G(a_proc_cred);
    g_api.auth = G(a_auth);
    g_api.sched_affinity = G(a_sched_affinity);
    g_api.drv_call = G(a_drv_call);
    g_api.web_ctl = G(a_web_ctl);
    g_api.http_save = G(a_http_save);
    g_api.win_popup = G(a_win_popup);
    g_api.win_popup_done = G(a_win_popup_done);
    g_api.win_raw_keys = G(a_win_raw_keys);
#ifdef __x86_64__
    g_api.screen_size = G(a_screen_size);
    g_api.screen_read = G(a_screen_read);
    g_api.input_inject = G(a_input_inject);
    g_api.fs_statfs = G(a_fs_statfs);
    g_api.sethostname = G(a_sethostname);
    g_api.klog_read = G(a_klog_read);
    g_api.proc_nice = G(a_proc_nice);
#endif
    g_api.camera = G(a_camera);
#ifdef __x86_64__
    g_api.proc_list = G(a_proc_list);                  /* (the system calls' table: 64-bit) */
#endif
    kfile_set_pty_hook(pty_closed_hook);
    g_api.pkg_install = G(a_pkg_install);
    g_api.app_run = G(a_app_run);
    g_api.repo_update = G(a_repo_update);
    g_api.repo_list = G(a_repo_list);
    g_api.repo_install = G(a_repo_install);
    g_api.repo_remove = G(a_repo_remove);
    g_api.repo_status = G(a_repo_status);
    g_api.repo_icon = G(a_repo_icon);
    g_api.repo_upgrade = G(a_repo_upgrade);
    g_api.gamepad = G(a_gamepad);
    g_api.win_dropped = G(a_win_dropped);
    g_api.key_down = G(a_key_down);
    g_api.repo_sources = G(a_repo_sources);
    g_api.repo_add_source = G(a_repo_add_source);
    g_api.repo_remove_source = G(a_repo_remove_source);
    g_api.vm_map = G(a_vm_map);
    g_api.vm_unmap = G(a_vm_unmap);
    g_api.vm_protect = G(a_vm_protect);
    g_api.thread_start = G(a_thread_start);
    g_api.thread_detach = G(a_thread_detach);
    g_api.tls_set = G(a_tls_set);
    g_api.mem_info = G(a_mem_info);
    g_api.app_id = G(a_app_id);
    g_api.sock_open = G(a_sock_open);
    g_api.sock_bind = G(a_sock_bind);
    g_api.sock_listen = G(a_sock_listen);
    g_api.sock_accept = G(a_sock_accept);
    g_api.sock_connect = G(a_sock_connect);
    g_api.sock_send = G(a_sock_send);
    g_api.sock_recv = G(a_sock_recv);
    g_api.sock_shutdown = G(a_sock_shutdown);
    g_api.sock_opt = G(a_sock_opt);
    g_api.sock_name = G(a_sock_name);
    g_api.sock_ctl = G(a_sock_ctl);
    g_api.poll = G(a_poll);
    g_api.poll_word = G(a_poll_word);
    g_api.ipc = G(a_ipc);
    g_api.confine = G(a_confine);
    g_api.resolve = G(a_resolve);
    g_api.sig_entry = G(a_sig_entry);
    g_api.sig_action = G(a_sig_action);
    g_api.sig_mask = G(a_sig_mask);
    g_api.sig_send = G(a_sig_send);
    g_api.sig_altstack = G(a_sig_altstack);
    g_api.sig_pending = G(a_sig_pending);
    spec_init();
}

/* ── the ELF loader ────────────────────────────────────────────────── */

#define PT_LOAD    1
#define PT_DYNAMIC 2
#define DT_NULL    0
#define DT_RELA    7
#define DT_RELASZ  8
#define DT_RELAENT 9
#define DT_REL     17
#define DT_RELSZ   18
#define DT_RELENT  19
#define DT_PLTRELSZ 2
#define DT_STRTAB  5
#define DT_SYMTAB  6
#define DT_SYMENT  11
#define DT_PLTREL  20
#define DT_JMPREL  23
#define R_X86_64_NONE     0
#define R_X86_64_RELATIVE 8
#define R_X86_64_TPOFF64  18
#define R_386_NONE        0
#define R_386_RELATIVE    8

#ifdef __x86_64__
#define EM_HOST 62            /* EM_X86_64 */
#define ELF_CLASS 2
typedef struct { uint8_t ident[16]; uint16_t type, machine; uint32_t version; uint64_t entry, phoff, shoff;
                 uint32_t flags; uint16_t ehsize, phentsize, phnum, shentsize, shnum, shstrndx; } ehdr_t;
typedef struct { uint32_t type, flags; uint64_t offset, vaddr, paddr, filesz, memsz, align; } phdr_t;
typedef struct { int64_t tag; uint64_t val; } dyn_t;
#else
#define EM_HOST 3             /* EM_386 */
#define ELF_CLASS 1
typedef struct { uint8_t ident[16]; uint16_t type, machine; uint32_t version, entry, phoff, shoff;
                 uint32_t flags; uint16_t ehsize, phentsize, phnum, shentsize, shnum, shstrndx; } ehdr_t;
typedef struct { uint32_t type, offset, vaddr, paddr, filesz, memsz, flags, align; } phdr_t;
typedef struct { int32_t tag; uint32_t val; } dyn_t;
#endif


/* m: the app's memory to load it into (NULL: the kernel's, for a driver) */
/* run_at: where the program will run (64-bit: in its mmap region, the image
 * built in a kernel buffer and copied there), its lowest page; 0: where it
 * is loaded */

/* Validate offsets with subtraction, never by adding attacker-controlled
 * lengths. Headers are copied so malformed alignment cannot become a
 * kernel unaligned access. This is shared by exec's sizing and loading. */
static int elf_layout(const uint8_t* f, uint32_t size, uintptr_t* low, uintptr_t* high) {
    ehdr_t e;
    if (!f || size < sizeof(e)) return 0;
    memcpy(&e, f, sizeof(e));
    if (memcmp(e.ident, "\177ELF", 4) || e.ident[4] != ELF_CLASS ||
        e.ident[5] != 1 || e.ident[6] != 1 || e.version != 1 ||
        e.machine != EM_HOST || e.type != 3 || e.ehsize != sizeof(e) ||
        e.phentsize != sizeof(phdr_t) || !e.phnum ||
        e.phoff < sizeof(e) || e.phoff > size ||
        e.phnum > (size - e.phoff) / sizeof(phdr_t)) return 0;
    uintptr_t lo = ~(uintptr_t)0, hi = 0;
    int entry_ok = 0, dynamics = 0;
    for (unsigned i = 0; i < e.phnum; i++) {
        phdr_t p;
        memcpy(&p, f + e.phoff + i * sizeof(p), sizeof(p));
        if (p.type == 3) continue; /* PT_INTERP: load_program allows it to ABI 2 programs only */
        if (p.type != PT_LOAD || !p.memsz) {
            if (p.type == PT_LOAD && p.filesz) return 0;
            continue;
        }
        if (p.offset > size || p.filesz > size - p.offset ||
            p.filesz > p.memsz || p.vaddr > ~(uintptr_t)0 ||
            p.memsz > ~(uintptr_t)0 - p.vaddr) return 0;
        uintptr_t end = (uintptr_t)(p.vaddr + p.memsz);
        if (p.vaddr < lo) lo = (uintptr_t)p.vaddr;
        if (end > hi) hi = end;
        if ((p.flags & 1u) && e.entry >= p.vaddr && e.entry - p.vaddr < p.memsz) entry_ok = 1;
    }
    if (hi <= lo || !entry_ok) return 0;
    lo &= ~(uintptr_t)4095;
    if (hi - lo > APP_MAX_IMAGE) return 0;
    for (unsigned i = 0; i < e.phnum; i++) {
        phdr_t p;
        memcpy(&p, f + e.phoff + i * sizeof(p), sizeof(p));
        if (p.type != PT_DYNAMIC) continue;
        if (++dynamics > 1 || p.offset > size || p.filesz > size - p.offset ||
            p.filesz > p.memsz || p.memsz < sizeof(dyn_t) || p.memsz % sizeof(dyn_t) ||
            p.vaddr < lo || p.vaddr > hi || p.memsz > hi - p.vaddr) return 0;
        int covered = 0;
        for (unsigned j = 0; j < e.phnum; j++) {
            phdr_t q;
            memcpy(&q, f + e.phoff + j * sizeof(q), sizeof(q));
            if (q.type == PT_LOAD && p.vaddr >= q.vaddr &&
                p.vaddr - q.vaddr <= q.memsz && p.memsz <= q.memsz - (p.vaddr - q.vaddr))
                covered = 1;
        }
        if (!covered) return 0;
    }
    *low = lo; *high = hi;
    return 1;
}

static int elf_in_image(uintptr_t at, uintptr_t n, uintptr_t lo, uintptr_t span) {
    return at >= lo && at - lo <= span && n <= span - (at - lo);
}

/* An undefined symbol's diagnostic must never scan outside the image,
 * including a corrupt or unterminated string table. */
static void elf_symbol_name(uintptr_t base, uintptr_t lo, uintptr_t span,
                            uintptr_t strtab, uint32_t index, char* out, size_t cap) {
    if (!strtab || index > ~(uintptr_t)0 - strtab ||
        !elf_in_image(strtab + index, 1, lo, span)) {
        kstrlcpy(out, "a missing function", cap);
        return;
    }
    uintptr_t at = strtab + index;
    size_t max = (size_t)(span - (at - lo)), n = 0;
    while (n + 1 < cap && n < max && *(const char*)(base + at + n)) {
        out[n] = *(const char*)(base + at + n);
        n++;
    }
    if (cap) out[n] = 0;
}

/* the interpreter a program names (PT_INTERP) into out: 1; 0: none; -1:
 * damaged (not a NUL-ended path inside the file, or too long) */
static int elf_interp(const uint8_t* f, uint32_t size, char* out, size_t cap) {
    ehdr_t e;
    memcpy(&e, f, sizeof(e));
    for (unsigned i = 0; i < e.phnum; i++) {
        phdr_t ph;
        memcpy(&ph, f + e.phoff + i * sizeof(ph), sizeof(ph));
        if (ph.type != 3u) continue;                                        /* PT_INTERP */
        if (ph.offset >= size || ph.filesz > size - ph.offset || ph.filesz < 2 || ph.filesz > cap) return -1;
        const char* s = (const char*)f + ph.offset;
        if (s[ph.filesz - 1] || s[0] != '/' || strlen(s) != ph.filesz - 1) return -1;
        memcpy(out, s, ph.filesz);
        return 1;
    }
    return 0;
}

static int load_elf(umem_t* m, const uint8_t* f, uint32_t size, uint8_t** image_out, banana_entry_t* entry, uintptr_t* base_out,
                    uintptr_t* lo_out, uintptr_t* hi_out, uintptr_t run_at, char* err, int ecap) {
    ehdr_t eh;
    if (!f || size < sizeof(eh)) { kstrlcpy(err, "not an ELF program", (size_t)ecap); return -8; }
    memcpy(&eh, f, sizeof(eh));
    if (memcmp(eh.ident, "\177ELF", 4)) { kstrlcpy(err, "not an ELF program", (size_t)ecap); return -8; }
    if (eh.ident[4] != ELF_CLASS || eh.machine != EM_HOST) {
        ksnprintf(err, (size_t)ecap, "built for another CPU (this is the %s kernel)", BANANA_ARCH);
        return -8;
    }
    if (eh.type != 3) { kstrlcpy(err, "not position-independent (build it with the Banana OS SDK)", (size_t)ecap); return -8; }
    uintptr_t lo, hi;
    if (!elf_layout(f, size, &lo, &hi)) {
        kstrlcpy(err, "damaged ELF layout (headers, segments or entry)", (size_t)ecap);
        return -8;
    }
    {
        char in[8];
        if (elf_interp(f, size, in, sizeof(in)) != 0) {      /* (only load_program runs a dynamic linker) */
            kstrlcpy(err, "dynamically linked (it needs a dynamic linker)", (size_t)ecap);
            return -8;
        }
    }
    uint32_t span = (uint32_t)(hi - lo);
    uint8_t* raw = m ? (uint8_t*)umem_alloc_pages(m, span, 0) : (uint8_t*)kmalloc(span + 4096);
    if (!raw) { kstrlcpy(err, "out of memory", (size_t)ecap); return -12; }
    uint8_t* mem = (uint8_t*)(((uintptr_t)raw + 4095) & ~(uintptr_t)4095);
    memset(mem, 0, span);
    uintptr_t base = (uintptr_t)mem - lo;
    uintptr_t run = run_at ? run_at - lo : base;
    const uint8_t* dyn = NULL;
    uintptr_t dyn_size = 0;
    for (unsigned i = 0; i < eh.phnum; i++) {
        phdr_t p;
        memcpy(&p, f + eh.phoff + i * sizeof(p), sizeof(p));
        if (p.type == PT_LOAD && p.memsz)
            memcpy((void*)(base + (uintptr_t)p.vaddr), f + p.offset, (size_t)p.filesz);
        if (p.type == PT_DYNAMIC) {
            dyn = (const uint8_t*)(base + (uintptr_t)p.vaddr);
            dyn_size = (uintptr_t)p.memsz;
        }
    }
    if (dyn) {
        uintptr_t rel = 0, relsz = 0, relent = 0, rela = 0, relasz = 0, relaent = 0;
        uintptr_t symtab = 0, syment = 0, strtab = 0, jmprel = 0, pltrelsz = 0, pltrel = 0;
        int terminated = 0;
        for (uintptr_t off = 0; off < dyn_size; off += sizeof(dyn_t)) {
            dyn_t d;
            memcpy(&d, dyn + off, sizeof(d));
            if (d.tag == DT_NULL) { terminated = 1; break; }
            switch (d.tag) {
            case DT_RELA: rela = (uintptr_t)d.val; break;
            case DT_RELASZ: relasz = (uintptr_t)d.val; break;
            case DT_RELAENT: relaent = (uintptr_t)d.val; break;
            case DT_REL: rel = (uintptr_t)d.val; break;
            case DT_RELSZ: relsz = (uintptr_t)d.val; break;
            case DT_RELENT: relent = (uintptr_t)d.val; break;
            case DT_SYMTAB: symtab = (uintptr_t)d.val; break;
            case DT_SYMENT: syment = (uintptr_t)d.val; break;
            case DT_STRTAB: strtab = (uintptr_t)d.val; break;
            case DT_JMPREL: jmprel = (uintptr_t)d.val; break;
            case DT_PLTRELSZ: pltrelsz = (uintptr_t)d.val; break;
            case DT_PLTREL: pltrel = (uintptr_t)d.val; break;
            }
        }
#define IN_IMAGE(a, n) elf_in_image((uintptr_t)(a), (uintptr_t)(n), lo, span)
        int bad = !terminated;
        char why[96] = "";
#ifdef __x86_64__
        (void)relent;
        if (rel || relsz || (syment && syment != 24) ||
            (rela && relaent && relaent != 24) || (relasz && !rela) ||
            (pltrelsz && (!jmprel || pltrel != DT_RELA))) bad = 1;
        syment = 24;
        uintptr_t tabs[2][2] = { { rela, relasz }, { pltrel == DT_RELA ? jmprel : 0, pltrelsz } };
        for (int t = 0; t < 2 && !bad; t++) {
            if (!tabs[t][0]) continue;
            if (tabs[t][1] % 24 || !IN_IMAGE(tabs[t][0], tabs[t][1])) { bad = 1; break; }
            for (uintptr_t o = 0; o < tabs[t][1]; o += 24) {
                uint64_t r[3];
                memcpy(r, (const void*)(base + tabs[t][0] + o), sizeof(r));
                uint32_t type = (uint32_t)r[1], si = (uint32_t)(r[1] >> 32);
                if (type == R_X86_64_NONE) continue;
                if (!IN_IMAGE(r[0], type == 2 ? 4 : 8)) { bad = 1; break; }
                void* P = (void*)(base + r[0]);
                uint64_t value;
                if (type == R_X86_64_RELATIVE) { value = run + r[2]; memcpy(P, &value, 8); continue; }
                if (!symtab || si > (~(uintptr_t)0 - symtab) / syment) { bad = 1; break; }
                uintptr_t sa = symtab + (uintptr_t)si * syment;
                if (!IN_IMAGE(sa, 24)) { bad = 1; break; }
                const uint8_t* sym = (const uint8_t*)(base + sa);
                uint16_t shndx;
                uint64_t val;
                memcpy(&shndx, sym + 6, 2); memcpy(&val, sym + 8, 8);
                if (!shndx) {
                    uint32_t nm; char name[64];
                    memcpy(&nm, sym, 4); elf_symbol_name(base, lo, span, strtab, nm, name, sizeof(name));
                    ksnprintf(why, sizeof(why), "it needs %s, which Banana OS does not have", name);
                    bad = 2; break;
                }
                uint64_t S = run + val;
                if (type == 1) value = S + r[2];
                else if (type == 6 || type == 7) value = S;
                else if (type == 2) {
                    uint32_t v = (uint32_t)(S + r[2] - (run + r[0]));
                    memcpy(P, &v, 4); continue;
                } else { ksnprintf(why, sizeof(why), "unsupported relocation type %u", type); bad = 2; break; }
                memcpy(P, &value, 8);
            }
        }
#else
        (void)relaent;
        if (rela || relasz || (syment && syment != 16) ||
            (rel && relent && relent != 8) || (relsz && !rel) ||
            (pltrelsz && (!jmprel || pltrel != DT_REL))) bad = 1;
        syment = 16;
        uintptr_t tabs[2][2] = { { rel, relsz }, { pltrel == DT_REL ? jmprel : 0, pltrelsz } };
        for (int t = 0; t < 2 && !bad; t++) {
            if (!tabs[t][0]) continue;
            if (tabs[t][1] % 8 || !IN_IMAGE(tabs[t][0], tabs[t][1])) { bad = 1; break; }
            for (uintptr_t o = 0; o < tabs[t][1]; o += 8) {
                uint32_t r[2];
                memcpy(r, (const void*)(base + tabs[t][0] + o), sizeof(r));
                uint32_t type = r[1] & 0xFF, si = r[1] >> 8;
                if (type == R_386_NONE) continue;
                if (!IN_IMAGE(r[0], 4)) { bad = 1; break; }
                void* P = (void*)(base + r[0]);
                uint32_t value;
                memcpy(&value, P, 4);
                if (type == R_386_RELATIVE) { value += run; memcpy(P, &value, 4); continue; }
                if (!symtab || si > (~(uintptr_t)0 - symtab) / syment) { bad = 1; break; }
                uintptr_t sa = symtab + (uintptr_t)si * syment;
                if (!IN_IMAGE(sa, 16)) { bad = 1; break; }
                const uint8_t* sym = (const uint8_t*)(base + sa);
                uint32_t val; uint16_t shndx;
                memcpy(&val, sym + 4, 4); memcpy(&shndx, sym + 14, 2);
                if (!shndx) {
                    uint32_t nm; char name[64];
                    memcpy(&nm, sym, 4); elf_symbol_name(base, lo, span, strtab, nm, name, sizeof(name));
                    ksnprintf(why, sizeof(why), "it needs %s, which Banana OS does not have", name);
                    bad = 2; break;
                }
                uint32_t S = (uint32_t)run + val;
                if (type == 1) value += S;
                else if (type == 2) value += S - (uint32_t)(run + r[0]);
                else if (type == 6 || type == 7) value = S;
                else { ksnprintf(why, sizeof(why), "unsupported relocation type %u", type); bad = 2; break; }
                memcpy(P, &value, 4);
            }
        }
#endif
#undef IN_IMAGE
        if (bad) {
            if (bad == 1) kstrlcpy(err, "damaged relocations (link it with the SDK or tcc)", (size_t)ecap);
            else kstrlcpy(err, why, (size_t)ecap);
            if (m) umem_free_pages(m, raw, 0); else kfree(raw);
            return -8;
        }
    }
    *image_out = raw;
    *entry = (banana_entry_t)(run + (uintptr_t)eh.entry);
    *base_out = run; *lo_out = run + lo; *hi_out = run + lo + span;
    return 0;
}

/* the same loader for driver modules (drivers/driver.c): the image stays loaded */
int app_load_image(const uint8_t* f, uint32_t size, uint8_t** raw, uintptr_t* entry, char* err, int ecap) {
    banana_entry_t e;
    uintptr_t base, lo, hi;
    if (load_elf(NULL, f, size, raw, &e, &base, &lo, &hi, 0, err, ecap) < 0) return -1;
    *entry = (uintptr_t)e;
    return 0;
}

/* ── running ───────────────────────────────────────────────────────── */

#ifndef __x86_64__
static int trampoline(void* arg) {
    app_proc_t* p = (app_proc_t*)arg;
    return p->entry(&g_api, p->argc, p->argv);
}
#endif

/* before an app's memory goes: every thread has to be out of its code */
static void stop_threads(app_proc_t* p) {
    p->exit_req = 1;
    for (;;) {
        int live = 0;
        for (int t = 0; t < APP_THREADS; t++) if (p->threads[t].used && !p->threads[t].done) live++;
        if (!live) break;
        task_sleep_ms(2);                   /* a busy one is stopped by the timer (app_preempt) */
    }
    for (int t = 0; t < APP_THREADS; t++) {
        if (p->threads[t].used) thread_free(p, &p->threads[t]);
        p->threads[t].used = 0;
    }
}

/* everything the app had goes back (no task runs on its tables any more) */
static void discard(app_proc_t* p) {
    for (int i = 0; i < APP_FDS; i++) fd_close(p, i);
    kstack_free(p->kstack);
    p->kstack = NULL;
#ifdef __x86_64__
    uspace_t* gone_us = p->us;
    kshm_leaving(gone_us);
#endif
    if(p->web_restricted){
        /* mmap commitments share p->mem's quota: release their pages first. */
        uspace_destroy(p->us);
        umem_destroy(p->mem);
    }else{
        umem_destroy(p->mem);                  /* its code, stacks, memory, argv */
        uspace_destroy(p->us);
    }
#ifdef __x86_64__
    kshm_release(gone_us);                     /* (its memory files' mappings: their pages let go) */
    fshare_idle();
#endif
    p->mem = NULL;
    p->us = NULL;
}

/* everything the process holds goes (its slot stays: proc_finish decides) */
static void teardown(app_proc_t* p) {
    stop_threads(p);
#ifdef __x86_64__
    ktimer_drop(p->seq);
    ipc_proc_gone(p->seq);                  /* (what it did to semaphores with SEM_UNDO, who it wanted to hear from) */
    if (ipc_changed()) kfile_changed();
    fetchdev_client_gone((uint32_t)p->seq); /* its web requests, and the process that did them */
    fetchdev_client_gone((uint32_t)p->seq | FETCH_RESTRICTED);
    if (p->web_restricted) webdev_worker_gone(p->id, (uint32_t)p->seq);
#endif
    for (int i = 0; i < APP_FDS; i++) fd_close(p, i);   /* its descriptors: sockets close (connections end), pipes too */
    flk_waits(p->seq, 0);
    if (p->locks) flk_drop((void*)(uintptr_t)p->seq, FLK_ANY);
    p->locks = 0;
    gpu_virgl_release(p->id + 1);
    gem_release(p->id + 1);                 /* (its GPU buffers: once the GPU is done with them) */
    av_release(p);                          /* (its microphone and camera: they stop when nobody records) */
    appwin_close_owner(p->id);              /* (their pictures are its memory: before it goes) */
    webview_close_owner(p->id);
    bview_close_owner(p->id);
    discard(p);
    pid_clear(p->pid, p->id);
#ifdef __x86_64__
    kshm_leaving(p->old_us);
    umem_destroy(p->old_mem);              /* (an execve that never ran its program) */
    uspace_destroy(p->old_us);
    kshm_release(p->old_us);
    fshare_idle();
    p->old_mem = NULL;
    p->old_us = NULL;
    kfree(p->fork_frame);
    p->fork_frame = NULL;
    kfree(p->once);
    p->once = NULL;
    confine_t* only = (confine_t*)p->cred.only;
    p->cred.only = NULL;
    confine_put(only);
    sigq_forget(p->seq, 0);
    sv_sweep();                             /* (shared memory that was removed: with its last user) */
#endif
}

static void release(app_proc_t* p) {
    teardown(p);
    p->used = 0;
}


static int run(app_proc_t* p) {
    /* (an app's exit or crash leaves from inside a system call, past the
     * dispatcher's restore: the task's credential goes back here) */
    const fs_cred_t* before = fs_cred_current();
#ifndef __x86_64__
    *(volatile uint32_t*)p->stack = STACK_CANARY;      /* the bottom of the stack: overflow check */
#endif
#ifdef __x86_64__
    p->guarded = 1;                                     /* (its guard pages: stack_map) */
    for (;;) {
        p->running = 1;
        if (p->fork_frame)                              /* a fork's child: from its parent's system call */
            p->exit_code = resume_user(p);
        else if (p->abi >= 2)                           /* the System V start (docs/ABI.md) */
            p->exit_code = enter_user_sysv(p, p->kstack, &p->saved_sp);
        else
            p->exit_code = enter_user(p, (uintptr_t)p->entry, p->abi ? 0 : (uintptr_t)p->uapi, (uintptr_t)p->argc,
                                      (uintptr_t)p->argv, p->stack, p->stack_bytes, p->kstack, &p->saved_sp);
        p->running = 0;
        if (!p->exec_next) break;
        exec_switch(p);                                 /* execve: the new program now */
    }
#else
    p->running = 1;
    if (p->us)
        p->exit_code = enter_user(p, (uintptr_t)p->entry, (uintptr_t)p->uapi, (uintptr_t)p->argc,
                                  (uintptr_t)p->argv, p->stack, APP_STACK, p->kstack, &p->saved_sp);
    else
        p->exit_code = app_enter(trampoline, p, p->stack + APP_STACK, &p->saved_sp);
#endif
    p->running = 0;
    if (p->crash_msg[0]) {                              /* it crashed (app_fault) */
        klog("app crashed: %s\n", p->crash_msg);
        if (p->crash_place[0]) klog("  %s\n", p->crash_place);
        if (p->has_term) {
            terminal_vt_set_active(p->vt);
            terminal_write_color(p->crash_msg, VGA_COLOR_LIGHT_RED, VGA_COLOR_BLACK);
            terminal_putchar('\n');
        }
    }
#ifndef __x86_64__
    if (*(volatile uint32_t*)p->stack != STACK_CANARY)
        klog("app %s: its stack overflowed (256 KiB) - memory may be damaged\n", p->name);
#endif
    fs_cred_swap(before);
    return p->exit_code;
}

#ifdef __x86_64__
/* Which of its mappings a crash's code and address are in, or how far past one:
 * they are at another place each time, so the addresses alone say nothing */
static void crash_place(app_proc_t* p, uintptr_t ip, uintptr_t addr, char* out, int cap) {
    uvm_range_t r[6], code = { 0 }, in = { 0 }, under = { 0 };
    for (int i = 0, k; p->us && (k = uvm_ranges(p->us, i, r, 6)) > 0; i += k)
        for (int j = 0; j < k; j++) {
            if (ip >= r[j].start && ip < r[j].end) code = r[j];
            if (addr >= r[j].start && addr < r[j].end) in = r[j];
            if (r[j].end <= addr && r[j].end > under.end) under = r[j];
        }
    int n = code.end ? ksnprintf(out, (size_t)cap, "code: +%llx of a mapping of %llu KiB; ", (unsigned long long)(ip - code.start),
                                 (unsigned long long)((code.end - code.start) >> 10)) : 0;
    uvm_range_t* q = in.end ? &in : &under;
    if (q->end) ksnprintf(out + n, (size_t)(cap - n), "address: +%llx %s a mapping of %llu KiB (%c%c%c)", (unsigned long long)(addr - (in.end ? q->start : q->end)),
                          in.end ? "of" : "past the end of", (unsigned long long)((q->end - q->start) >> 10),
                          q->prot & UVM_READ ? 'r' : '-', q->prot & UVM_WRITE ? 'w' : '-', q->prot & UVM_EXEC ? 'x' : '-');
}
#endif

/* A CPU exception (kernel/idt.c) while an app runs - in its own code, or
 * in a system call it made with a bad pointer: the app is stopped, the
 * rest of the system goes on. Returns only if no app is running here. */
void app_fault(uint32_t vector, uint32_t err, uintptr_t ip, uintptr_t addr) {
    app_proc_t* p = cur();
    if (!p) return;
    athread_t* ft = cur_thread(p);
    if (ft ? !ft->running || !ft->saved_sp : !p->running || !p->saved_sp) return;     /* (not in its code yet: a fault of the kernel) */
    if (ft) ft->running = 0;
    else p->running = 0;
    /* We came in through an interrupt gate, so interrupts are off - and the
     * terminal output below may yield to other tasks, which must not run
     * with interrupts off (timers, sleeps and hlt would all stop): turn
     * them on first. This exception handler is never returned from. */
    __asm__ volatile("sti");
    static const char* const what[20] = {
        "division by zero", "debug trap", "NMI", "breakpoint", "overflow", "bound range",
        "invalid instruction", "no FPU", "double fault", "", "invalid TSS", "segment not present",
        "stack fault", "general protection fault", "segmentation fault (bad memory access)", "",
        "floating point error", "alignment check", "machine check", "SIMD floating point error",
    };
    const char* w = vector < 20 && what[vector][0] ? what[vector] : "CPU exception";
#ifdef __x86_64__
    if (vector == 14 && (err & 0x10) && paging_nx())    /* an instruction fetch the page refused */
        w = "ran data as code (no-execute: not a code page)";
    int past = vector == 14 && kshm_past(p->us, addr, (err & 2) != 0) > 0;
    if (past) w = "bus error (past the end of a file it has mapped)";
#else
    int past = 0;
#endif
    uintptr_t base = p->base;
    char line[160];
    int overflow = p->guarded && addr >= (uintptr_t)p->guard && addr < (uintptr_t)p->guard + APP_GUARD;
    for (int k = 0; k < APP_THREADS; k++) {
        const athread_t* th = &p->threads[k];
        if (p->guarded && th->used && th->stack && addr >= (uintptr_t)th->stack - APP_GUARD && addr < (uintptr_t)th->stack)
            overflow = 1;
    }
    if (vector == 14 && overflow)
        ksnprintf(line, sizeof(line), "%s: stack overflow - it used more than %u KiB of stack (big local arrays? malloc them)",
                  p->name, (p->stack_bytes ? p->stack_bytes : APP_STACK) >> 10);
    else if (vector == 14)
        ksnprintf(line, sizeof(line), "%s: %s at address %p (ip %p, app+%x, error %x)", p->name, w, (void*)addr,
                  (void*)ip, (uint32_t)(ip - base), err);
    else
        ksnprintf(line, sizeof(line), "%s: %s (ip %p, app+%x)", p->name, w, (void*)ip, (uint32_t)(ip - base));
    /* reported by run(), back on the task's own stack: this may be the
     * dedicated fault stack, which must not be in use when we yield */
    kstrlcpy(p->crash_msg, line, sizeof(p->crash_msg));
    p->crash_place[0] = 0;
#ifdef __x86_64__
    if (vector == 14 && !overflow) crash_place(p, ip, addr, p->crash_place, sizeof(p->crash_place));
#endif
    p->term_sig = vector == 0 || vector == 16 || vector == 19 ? 8 : vector == 6 ? 4 : vector == 17 || past ? 7 : 11;
    athread_t* t = cur_thread(p);
    if (t) {                                /* a crash in a thread ends the whole app */
        if (!p->exit_req) { p->exit_req = 1; p->exit_req_code = 139; }
        t->running = 0;
        held_drop(); app_leave(t->saved_sp, 139);
    }
    held_drop(); app_leave(p->saved_sp, 139);
}

#ifdef __x86_64__
/* a stack in the app's mmap region: size bytes, guard bytes under them that
 * fault (an overflow); its lowest address, NULL */
static uint8_t* stack_map(app_proc_t* p, size_t size, size_t guard) {
    uintptr_t a = uvm_map(p->us, p->mem, 0, guard + size, UVM_READ | UVM_WRITE, 0);
    if (!a) return NULL;
    if (guard && uvm_protect(p->us, a, guard, 0) != 0) {
        uvm_unmap(p->us, p->mem, a, guard + size);
        return NULL;
    }
    return (uint8_t*)(a + guard);
}

static void stack_unmap(app_proc_t* p, uint8_t* stack, size_t size, size_t guard) {
    if (stack) uvm_unmap(p->us, p->mem, (uintptr_t)stack - guard, guard + size);
}

/* the bytes an ELF's loadable segments span (whole pages), 0 if it is not one */
static uint64_t elf_span(const uint8_t* f, uint32_t size) {
    uintptr_t lo, hi;
    if (!elf_layout(f, size, &lo, &hi)) return 0;
    return ((uint64_t)(hi - lo) + 4095) & ~4095ull;
}

static int seg_rights(uint32_t flags) {                 /* (PF_X 1, PF_W 2, PF_R 4; what runs or is written is read too) */
    return UVM_READ | ((flags & 2u) ? UVM_WRITE : 0) | ((flags & 1u) ? UVM_EXEC : 0);
}
/* what the segments that touch the page at link address va allow there */
static int page_rights(const uint8_t* f, const ehdr_t* e, uintptr_t va) {
    int r = 0;
    for (unsigned i = 0; i < e->phnum; i++) {
        phdr_t ph;
        memcpy(&ph, f + e->phoff + i * sizeof(ph), sizeof(ph));
        if (ph.type == PT_LOAD && ph.memsz && va + 4096 > (uintptr_t)ph.vaddr && va < (uintptr_t)(ph.vaddr + ph.memsz)) r |= seg_rights(ph.flags);
    }
    return r;
}
/* The image's pages have the rights of their segments: code runs and is not
 * written, constants are only read, data does not run (a processor without
 * NX: it does). A page of two segments: both's. What no segment covers is
 * not the program's. A program whose code has relocations (p->textrel) has
 * it written by its dynamic linker: that one's stays writable. 0, -1 */
static int elf_protect(app_proc_t* p, const uint8_t* f, uintptr_t at, uintptr_t lo, uint64_t span, int textrel) {
    ehdr_t e;
    memcpy(&e, f, sizeof(e));
    if (uvm_protect(p->us, at, span, 0) != 0) return -1;
    for (unsigned i = 0; i < e.phnum; i++) {
        phdr_t ph;
        memcpy(&ph, f + e.phoff + i * sizeof(ph), sizeof(ph));
        if (ph.type != PT_LOAD || !ph.memsz) continue;
        uintptr_t s = (uintptr_t)ph.vaddr & ~(uintptr_t)4095;
        uintptr_t end = ((uintptr_t)(ph.vaddr + ph.memsz) + 4095) & ~(uintptr_t)4095;
        while (s < end) {                               /* (its first and last pages may be another's too) */
            int r = page_rights(f, &e, s);
            uintptr_t n = s + 4096;
            if (n < end && r == seg_rights(ph.flags)) n = page_rights(f, &e, end - 4096) == r ? end : end - 4096;
            if (uvm_protect(p->us, at + (s - lo), n - s, r | (textrel ? UVM_WRITE : 0)) != 0) return -1;
            s = n;
        }
    }
    return 0;
}

/* the ABI a program says it uses (docs/ABI.md): a PT_NOTE with the note
 * "Banana", type 1, a 4-byte version - 1: it makes its calls by number
 * (abi/syscalls.list) and gets no table; 2: that, and it starts at its
 * entry with the System V stack (enter_user_sysv). 0: none (the table and
 * _banana_start(api, argc, argv), as always). */
static int elf_banana_abi(const uint8_t* f, uint32_t size) {
    ehdr_t e;
    memcpy(&e, f, sizeof(e));                           /* (elf_layout checked the header) */
    for (unsigned i = 0; i < e.phnum; i++) {
        phdr_t ph;
        memcpy(&ph, f + e.phoff + i * sizeof(ph), sizeof(ph));
        if (ph.type != 4u || ph.offset >= size || ph.filesz > size - ph.offset) continue;   /* PT_NOTE */
        const uint8_t* n = f + ph.offset;
        uint64_t left = ph.filesz;
        while (left >= 12) {
            uint32_t nsz, dsz, type;
            memcpy(&nsz, n, 4); memcpy(&dsz, n + 4, 4); memcpy(&type, n + 8, 4);
            uint64_t an = ((uint64_t)nsz + 3) & ~3ull, ad = ((uint64_t)dsz + 3) & ~3ull;
            if (12 + an + ad > left) break;
            if (nsz == 7 && !memcmp(n + 12, "Banana", 7) && type == 1 && dsz >= 4) {
                uint32_t v;
                memcpy(&v, n + 12 + an, 4);
                return v == 1 || v == 2 ? (int)v : 0;   /* (a later ABI: not this kernel's) */
            }
            n += 12 + an + ad;
            left -= 12 + an + ad;
        }
    }
    return 0;
}

/* where the program headers of ELF file f are in its image (a link
 * address): PT_PHDR's, or the loaded segment's that holds them; 0: none */
static uintptr_t elf_phdr_va(const uint8_t* f) {
    ehdr_t e;
    memcpy(&e, f, sizeof(e));
    for (unsigned i = 0; i < e.phnum; i++) {
        phdr_t ph;
        memcpy(&ph, f + e.phoff + i * sizeof(ph), sizeof(ph));
        if (ph.type == 6u) return (uintptr_t)ph.vaddr;                    /* PT_PHDR */
    }
    for (unsigned i = 0; i < e.phnum; i++) {
        phdr_t ph;
        memcpy(&ph, f + e.phoff + i * sizeof(ph), sizeof(ph));
        if (ph.type == 1u && e.phoff >= ph.offset && e.phoff + (uint64_t)e.phnum * sizeof(ph) <= ph.offset + ph.filesz)
            return (uintptr_t)(ph.vaddr + (e.phoff - ph.offset));
    }
    return 0;
}

/* whether the program's main stack must run code: a PT_GNU_STACK with
 * PF_X asks for it, and so does none at all (as on Linux: older tools) */
static int elf_exec_stack(const uint8_t* f) {
    ehdr_t e;
    memcpy(&e, f, sizeof(e));
    for (unsigned i = 0; i < e.phnum; i++) {
        phdr_t ph;
        memcpy(&ph, f + e.phoff + i * sizeof(ph), sizeof(ph));
        if (ph.type == 0x6474e551u) return (ph.flags & 1u) != 0;          /* PT_GNU_STACK */
    }
    return 1;
}

/* the main stack a program asked for: its PT_GNU_STACK size (ld -z
 * stack-size=N), at least APP_STACK and at most APP_STACK_MAX. (The SDK's
 * pthreads read the same header to know the main thread's stack.) */
static uint32_t elf_stack(const uint8_t* f, uint32_t size) {
    ehdr_t e;
    memcpy(&e, f, sizeof(e));                           /* (elf_layout checked the header) */
    uint64_t want = APP_STACK;
    for (unsigned i = 0; i < e.phnum; i++) {
        phdr_t ph;
        memcpy(&ph, f + e.phoff + i * sizeof(ph), sizeof(ph));
        if (ph.type == 0x6474e551u && ph.memsz > want)  /* PT_GNU_STACK */
            want = ph.memsz < APP_STACK_MAX ? ph.memsz : APP_STACK_MAX;
    }
    (void)size;
    return (uint32_t)((want + 4095) & ~4095ull);
}

/* whether what the functions above read of an ELF file is in its first
 * PROG_HEAD bytes: its headers, the interpreter's name, the notes. (Yes for
 * a file that is no program: they see that in its first bytes.) */
static int prog_head_enough(const uint8_t* f, uint32_t size) {
    ehdr_t e;
    memcpy(&e, f, sizeof(e));
    if (memcmp(e.ident, "\177ELF", 4) || e.phoff >= size) return 1;
    if (e.phoff + (uint64_t)e.phnum * sizeof(phdr_t) > PROG_HEAD) return 0;
    for (unsigned i = 0; i < e.phnum; i++) {
        phdr_t ph;
        memcpy(&ph, f + e.phoff + i * sizeof(ph), sizeof(ph));
        if ((ph.type == 3u || ph.type == 4u) && ph.offset < size && ph.filesz <= size - ph.offset &&
            ph.offset + ph.filesz > PROG_HEAD) return 0;
    }
    return 1;
}

/* bytes [va, va + n) of program s's image as load_elf builds it before
 * relocating (va: a link-time address): the segments' file parts, zeros
 * elsewhere (and where the file cannot be read: s->bad). The caller checked
 * that the range is in the image. */
static void elf_image_read(prog_t* s, const ehdr_t* eh, uintptr_t va, uintptr_t n, void* out) {
    const uint8_t* f = s->f;
    memset(out, 0, n);
    if (s->pages) {
        for (uintptr_t a = va, len; a < va + n; a += len) {
            uintptr_t in = a & 4095, k = (a - in - s->pg_lo) / 4096u;
            len = 4096 - in < va + n - a ? 4096 - in : va + n - a;
            if (a - in >= s->pg_lo && k < s->np && s->pages[k])
                memcpy((uint8_t*)out + (a - va), (const uint8_t*)s->pages[k] + in, len);
        }
        return;
    }
    for (unsigned i = 0; i < eh->phnum; i++) {
        phdr_t ph;
        memcpy(&ph, f + eh->phoff + i * sizeof(ph), sizeof(ph));
        if (ph.type != PT_LOAD || !ph.filesz) continue;
        uintptr_t from = va > (uintptr_t)ph.vaddr ? va : (uintptr_t)ph.vaddr;
        uintptr_t fe = (uintptr_t)(ph.vaddr + ph.filesz);
        uintptr_t e = va + n < fe ? va + n : fe;
        if (from < e) prog_read(s, (uint32_t)(ph.offset + (from - (uintptr_t)ph.vaddr)), (uint8_t*)out + (from - va), (uint32_t)(e - from));
    }
}

#define LOAD_WINDOW (4u << 20)

/* ── programs' code, shared ─────────────────────────────────────────────
 * The processes that run a program run the same code: the pages of its image
 * that are not written - no writable segment, no relocation in them - are
 * made once, here, and each process gets them copy-on-write (as a fork's)
 * instead of a copy of its own. A program starts faster for it, and its code
 * is in RAM once (Ladybird's page process has 131 MB of it: a new page copied
 * it all, and held a core while it did). The pages are the program's as it
 * was at its last change (its file's data_gen, with its node and size): a
 * program written again is made anew, and the processes that run the old one
 * keep their pages. A program no process has run for a minute gives its pages
 * back (fs_trim), or at once when memory runs short (the kernel heap's
 * reclaim). The browser's restricted processes have copies of their own:
 * their memory is counted (own_code; "browser loader exceeds memory pool"). */
#define XT_MAX 256
typedef struct {
    int used, fi, mnt, raw;             /* (raw: a file's bytes - map_file_shared; else a program's image) */
    uint32_t node, size, gen, n, last;
    uintptr_t first;                    /* (the first page's link address) */
    void** pages;                       /* (NULL: a page of zeros) */
} xtext_t;
static xtext_t g_xt[XT_MAX];
static spinlock_t g_xt_lock = SPINLOCK_INIT;

static void xt_free(xtext_t* x) {
    for (uint32_t k = 0; x->pages && k < x->n; k++) if (x->pages[k]) upage_free(x->pages[k]);
    kfree(x->pages);
}

/* 1 if no process maps any of x's pages now */
static int xt_unused(const xtext_t* x) {
    for (uint32_t k = 0; k < x->n; k++) if (x->pages[k] && upage_refs(x->pages[k]) > 1) return 0;
    return 1;
}

uint32_t app_code_trim(uint32_t idle_ms) {
    uint32_t now = timer_ms(), freed = 0;
    for (;;) {
        xtext_t gone = { 0 };
        uintptr_t fl = spin_lock_irq(&g_xt_lock);
        for (int i = 0; i < XT_MAX && !gone.used; i++)
            if (g_xt[i].used && now - g_xt[i].last >= idle_ms && xt_unused(&g_xt[i])) { gone = g_xt[i]; g_xt[i].used = 0; }
        spin_unlock_irq(&g_xt_lock, fl);
        if (!gone.used) return freed;
        freed += gone.n * 4096u;
        xt_free(&gone);
    }
}

/* those in memory that is to go back (uvm_compact), to where the processes'
 * tables have them by now */
void app_code_move(void) {
    for (int i = 0; i < XT_MAX; i++)
        for (uint32_t k = 0, more = 1; more; ) {
            void* old[64];
            int n = 0;
            uintptr_t fl = spin_lock_irq(&g_xt_lock);
            xtext_t* x = &g_xt[i];
            uint32_t end = k + 256;
            more = x->used && end < x->n;
            for (; x->used && k < x->n && k < end && n < 64; k++) {
                void* to = x->pages[k] ? upage_move(x->pages[k], 1) : NULL;
                if (to) { old[n++] = x->pages[k]; x->pages[k] = to; }
            }
            if (x->used && k < x->n) more = 1;
            spin_unlock_irq(&g_xt_lock, fl);
            while (n) upage_free(old[--n]);
        }
}

/* [*s, *e) less [qs, qe): the bigger side of it that is left */
static void xt_cut(uintptr_t* s, uintptr_t* e, uintptr_t qs, uintptr_t qe) {
    if (qe <= *s || qs >= *e) return;
    uintptr_t left = qs > *s ? qs - *s : 0, right = *e > qe ? *e - qe : 0;
    if (left >= right) *e = *s + left;
    else *s = qe;
}

/* the caller's hold on a shared table: its own copy of it, a reference on
 * each page (taken under g_xt_lock: the entry may go - pushed out by another
 * program, or trimmed - before the caller has mapped the pages, which then
 * went back to the free pages while it mapped them: another process got
 * them too, and ran someone else's code) */
static void xt_hold(void** hold, void* const* pages, uint32_t n) {
    for (uint32_t k = 0; k < n; k++) { hold[k] = pages[k]; if (hold[k]) upage_ref(hold[k]); }
}

/* the hold given back: after the pages are mapped (each mapping has its own reference) */
static void xt_release(void** hold, uint32_t n) {
    for (uint32_t k = 0; hold && k < n; k++) if (hold[k]) upage_free(hold[k]);
    kfree(hold);
}

/* the pages of file fi's range first..first+n there are already, held in `hold`: 1; else 0 */
static int xt_find(int fi, uintptr_t first, uint32_t n, int raw, void** hold) {
    const fs_file_t* file = fs_file_info(fi);
    uintptr_t fl = spin_lock_irq(&g_xt_lock);
    int found = 0;
    for (int i = 0; file && !found && i < XT_MAX; i++) {
        xtext_t* x = &g_xt[i];
        if (x->used && x->fi == fi && x->mnt == file->mnt && x->node == file->node && x->size == file->size &&
            x->gen == file->data_gen && x->first == first && x->n == n && x->raw == raw) {
            x->last = timer_ms();
            xt_hold(hold, x->pages, n);
            found = 1;
        }
    }
    spin_unlock_irq(&g_xt_lock, fl);
    return found;
}

/* the shared pages of program s's link range first..first+n pages (made now if
 * no process has them; raw: of the file's bytes from `first`): the caller's
 * hold on them (xt_release it), or NULL (then each gets a copy) */
static void** xt_get(prog_t* s, const ehdr_t* eh, uintptr_t first, uint32_t n, int raw) {
    int fi = s->fi;
    void** hold = (void**)kmalloc(n * sizeof(void*));
    if (!hold) return NULL;
    if (xt_find(fi, first, n, raw, hold)) return hold;
    const fs_file_t* file = fs_file_info(fi);
    uintptr_t fl;
    fs_set_code_trim(app_code_trim);                      /* (fs_trim: unused ones give their pages back) */
    xtext_t x = { 1, fi, file->mnt, raw, file->node, file->size, file->data_gen, n, timer_ms(), first, NULL };
    x.pages = (void**)kmalloc(n * sizeof(void*));
    if (!x.pages) { kfree(hold); return NULL; }
    memset(x.pages, 0, n * sizeof(void*));
    for (uint32_t k = 0; k < n; k++) {
        if ((k & 255) == 255) task_yield();               /* (the others get turns while it is made) */
        uint8_t* pg = (uint8_t*)upage_alloc();
        if (!pg) { xt_free(&x); kfree(hold); return NULL; }
        if (raw) {
            uintptr_t at = first + (uintptr_t)k * 4096u;
            uint32_t have = at < s->size ? (s->size - at > 4096u ? 4096u : (uint32_t)(s->size - at)) : 0;
            if (have) prog_read(s, (uint32_t)at, pg, have);
            if (have < 4096u) memset(pg + have, 0, 4096u - have);
        } else elf_image_read(s, eh, first + (uintptr_t)k * 4096u, 4096, pg);
        if (s->bad) { upage_free(pg); xt_free(&x); kfree(hold); return NULL; }
        const uint64_t* q = (const uint64_t*)pg;
        int zero = 1;
        for (int w = 0; w < 512; w++) if (q[w]) { zero = 0; break; }
        if (zero) upage_free(pg);
        else x.pages[k] = pg;
    }
    xtext_t old = { 0 };
    fl = spin_lock_irq(&g_xt_lock);
    int slot = -1;
    for (int i = 0; i < XT_MAX; i++) {
        xtext_t* y = &g_xt[i];
        if (y->used && y->fi == fi && y->mnt == x.mnt && y->node == x.node && y->size == x.size && y->gen == x.gen &&
            y->first == first && y->n == n && y->raw == raw) {
            slot = -2; xt_hold(hold, y->pages, n); break;    /* (another process made it meanwhile) */
        }
        if (!y->used) { if (slot == -1) slot = i; }
    }
    if (slot != -2) xt_hold(hold, x.pages, n);
    if (slot == -1) {                                     /* (full: the one used longest ago goes - its users keep their pages) */
        slot = 0;
        for (int i = 1; i < XT_MAX; i++) if (g_xt[i].last - g_xt[slot].last > 0x80000000u) slot = i;
        old = g_xt[slot];
    }
    if (slot >= 0) g_xt[slot] = x;
    spin_unlock_irq(&g_xt_lock, fl);
    if (slot == -2) xt_free(&x);
    if (old.used) xt_free(&old);
    return hold;
}

/* the shared pages of file fi's bytes off..off+n pages (zeros past its end) */
static void** xt_get_file(int fi, uintptr_t off, uint32_t n) {
    void** hold = (void**)kmalloc(n * sizeof(void*));
    if (hold && xt_find(fi, off, n, 1, hold)) return hold;
    kfree(hold);
    prog_t s;
    if (prog_open(&s, fi) != 0) return NULL;
    hold = xt_get(&s, NULL, off, n, 1);
    prog_close(&s);
    return hold;
}

/* bytes [va, va + n) of program s's image where its file has them in RAM (all
 * in one segment's file part), or NULL */
static const uint8_t* elf_file_at(const prog_t* s, const ehdr_t* eh, uintptr_t va, uintptr_t n) {
    const uint8_t* f = s->f;
    if (s->pieces) return NULL;
    for (unsigned i = 0; i < eh->phnum; i++) {
        phdr_t ph;
        memcpy(&ph, f + eh->phoff + i * sizeof(ph), sizeof(ph));
        if (ph.type == PT_LOAD && va >= (uintptr_t)ph.vaddr && n <= ph.filesz && va - (uintptr_t)ph.vaddr <= ph.filesz - n)
            return f + ph.offset + (va - (uintptr_t)ph.vaddr);
    }
    return NULL;
}

/* 64-bit (load_elf_at): program s into p's space at `at` (where its lowest segment
 * goes), relocated as load_elf does - LOAD_WINDOW bytes of the image at a
 * time, so a big program (the 60 MB LibJS renderer) needs no image-sized
 * block of kernel memory, and pages that stay zero are not written (the
 * space's fresh pages are zero). Sets p's entry, base and code range. */
static int load_elf_image(app_proc_t* p, prog_t* s, uintptr_t at, char* err, int ecap, int relocate) {
    const uint8_t* f = s->f;
    uint32_t size = s->size;
    ehdr_t eh;
    uintptr_t lo, hi;
    if (!f || size < sizeof(eh) || !elf_layout(f, size, &lo, &hi)) {
        kstrlcpy(err, "damaged ELF layout (headers, segments or entry)", (size_t)ecap);
        return -8;
    }
    memcpy(&eh, f, sizeof(eh));
    uintptr_t span = hi - lo, run = at - lo;
#define IN_IMAGE(a, n) elf_in_image((uintptr_t)(a), (uintptr_t)(n), lo, span)
    uintptr_t dyn_va = 0, dyn_size = 0;
    int have_dyn = 0, bad = 0;
    for (unsigned i = 0; i < eh.phnum; i++) {
        phdr_t ph;
        memcpy(&ph, f + eh.phoff + i * sizeof(ph), sizeof(ph));
        if (ph.type == PT_DYNAMIC) { dyn_va = (uintptr_t)ph.vaddr; dyn_size = (uintptr_t)ph.memsz; have_dyn = 1; }
    }
    p->textrel = 0;
    if (!relocate) {                                    /* (its dynamic linker relocates it - and itself) */
        for (uintptr_t off = 0; have_dyn && IN_IMAGE(dyn_va, dyn_size) && off + sizeof(dyn_t) <= dyn_size; off += sizeof(dyn_t)) {
            dyn_t d;
            elf_image_read(s, &eh, dyn_va + off, sizeof(d), &d);
            if (d.tag == DT_NULL) break;
            if (d.tag == 22 || (d.tag == 30 && (d.val & 4u))) p->textrel = 1;       /* DT_TEXTREL, DT_FLAGS with DF_TEXTREL */
        }
        have_dyn = 0;
    }
    uintptr_t rela = 0, relasz = 0, relaent = 0, rel = 0, relsz = 0;
    uintptr_t symtab = 0, syment = 0, jmprel = 0, pltrelsz = 0, pltrel = 0;
    if (have_dyn) {
        int terminated = 0;
        if (!IN_IMAGE(dyn_va, dyn_size)) bad = 1;
        for (uintptr_t off = 0; !bad && off + sizeof(dyn_t) <= dyn_size; off += sizeof(dyn_t)) {
            dyn_t d;
            elf_image_read(s, &eh, dyn_va + off, sizeof(d), &d);
            if (d.tag == DT_NULL) { terminated = 1; break; }
            switch (d.tag) {
            case DT_RELA: rela = (uintptr_t)d.val; break;
            case DT_RELASZ: relasz = (uintptr_t)d.val; break;
            case DT_RELAENT: relaent = (uintptr_t)d.val; break;
            case DT_REL: rel = (uintptr_t)d.val; break;
            case DT_RELSZ: relsz = (uintptr_t)d.val; break;
            case DT_SYMTAB: symtab = (uintptr_t)d.val; break;
            case DT_SYMENT: syment = (uintptr_t)d.val; break;
            case DT_JMPREL: jmprel = (uintptr_t)d.val; break;
            case DT_PLTRELSZ: pltrelsz = (uintptr_t)d.val; break;
            case DT_PLTREL: pltrel = (uintptr_t)d.val; break;
            }
        }
        if (!terminated) bad = 1;
        if (rel || relsz || (syment && syment != 24) ||
            (rela && relaent && relaent != 24) || (relasz && !rela) ||
            (pltrelsz && (!jmprel || pltrel != DT_RELA))) bad = 1;
    }
    syment = 24;
    uintptr_t tabs[2][2] = { { rela, relasz }, { pltrel == DT_RELA ? jmprel : 0, pltrelsz } };
    for (int t = 0; t < 2 && !bad; t++)
        if (tabs[t][0] && (tabs[t][1] % 24 || !IN_IMAGE(tabs[t][0], tabs[t][1]))) bad = 1;
    if (bad) { kstrlcpy(err, "damaged relocations (link it with the SDK or tcc)", (size_t)ecap); return -8; }
    const uint8_t* rtab[2];                             /* (the tables in the file: read there) */
    uint8_t* rcopy[2] = { NULL, NULL };                 /* (read in pieces: a copy of them - they are gone through again and again) */
    for (int t = 0; t < 2; t++) {
        rtab[t] = tabs[t][0] ? elf_file_at(s, &eh, tabs[t][0], tabs[t][1]) : NULL;
        if (!s->pieces || !tabs[t][0] || !tabs[t][1] || !(rcopy[t] = (uint8_t*)kmalloc(tabs[t][1]))) continue;
        elf_image_read(s, &eh, tabs[t][0], tabs[t][1], rcopy[t]);
        rtab[t] = rcopy[t];
    }
#define READ_RELOC(t, o, r, n) do { \
        if (rtab[t]) memcpy((r), rtab[t] + (o), (n)); \
        else elf_image_read(s, &eh, tabs[t][0] + (o), (n), (r)); } while (0)
#define UNREADABLE() (kstrlcpy(err, s->bad == -12 ? "out of memory" : "cannot read it", (size_t)ecap), s->bad)
    /* where the relocations write: a window outside it needs no look at them
     * (they were read again for every window: 35 times over 200,000 of them
     * for Ladybird's 140 MB browser) */
    uintptr_t rlo = ~(uintptr_t)0, rhi = 0;
    for (int t = 0; t < 2 && !bad; t++)
        for (uintptr_t o = 0; tabs[t][0] && o < tabs[t][1]; o += 24) {
            uint64_t r[2];
            READ_RELOC(t, o, r, sizeof(r));
            if ((uint32_t)r[1] == R_X86_64_NONE) continue;
            uintptr_t n = (uint32_t)r[1] == 2 ? 4 : 8;
            if (!IN_IMAGE(r[0], n)) { bad = 1; break; }        /* (each window looked at only its own) */
            if ((uintptr_t)r[0] < rlo) rlo = (uintptr_t)r[0];
            if ((uintptr_t)r[0] + n > rhi) rhi = (uintptr_t)r[0] + n;
        }
    if (bad || s->bad) {
        kfree(rcopy[0]); kfree(rcopy[1]);
        if (s->bad) return UNREADABLE();
        kstrlcpy(err, "damaged relocations (link it with the SDK or tcc)", (size_t)ecap);
        return -8;
    }
    /* the code shared with the other processes running it (xt_get): the
     * image's pages that no writable segment and no relocation touches (the
     * bigger side of them) - put now, and the windows below leave them be */
    uintptr_t sh_lo = 0, sh_hi = 0;
    if (!p->own_code && !((at - lo) & 4095) && !(lo & 4095)) {
        sh_lo = lo; sh_hi = hi & ~(uintptr_t)4095;
        for (unsigned i = 0; i < eh.phnum; i++) {
            phdr_t ph;
            memcpy(&ph, f + eh.phoff + i * sizeof(ph), sizeof(ph));
            if (ph.type != PT_LOAD || !(ph.flags & 2u) || !ph.memsz) continue;
            xt_cut(&sh_lo, &sh_hi, (uintptr_t)ph.vaddr & ~(uintptr_t)4095,
                   ((uintptr_t)(ph.vaddr + ph.memsz) + 4095) & ~(uintptr_t)4095);
        }
        if (rhi > rlo) xt_cut(&sh_lo, &sh_hi, rlo & ~(uintptr_t)4095, (rhi + 4095) & ~(uintptr_t)4095);
        if (s->pages) {
            /* (a big one: all of it, when its dynamic linker does the
             * relocating - a page is copied when that writes to it) */
            uintptr_t end = s->pg_lo + (uintptr_t)s->np * 4096u;
            if (!relocate) { sh_lo = lo; sh_hi = end; }
            else if (sh_hi > end) sh_hi = end;
        }
        if (sh_hi < sh_lo + 4 * 4096u) sh_lo = sh_hi = 0;       /* (a few pages: copied) */
    }
    if (sh_hi > sh_lo) {
        uint32_t n = (uint32_t)((sh_hi - sh_lo) / 4096u);
        void** pages = s->pages ? s->pages + (sh_lo - lo) / 4096u : xt_get(s, &eh, sh_lo, n, 0);
        int rc = pages ? uvm_share_pages(p->us, at + (sh_lo - lo), pages, n) : -1;
        if (!s->pages) xt_release(pages, n);
        if (rc == -2 || s->bad) {
            kfree(rcopy[0]); kfree(rcopy[1]);
            if (s->bad) return UNREADABLE();
            kstrlcpy(err, "out of memory", (size_t)ecap);
            return -12;
        }
        if (rc != 0) sh_lo = sh_hi = 0;                          /* (each process its own copy, as before) */
    }
    /* the program's thread variables lie just below the thread pointer (one
     * module: a static program): variable v of them at v - tls */
    uint64_t tls = 0;
    for (unsigned i = 0; i < eh.phnum; i++) {
        phdr_t ph;
        memcpy(&ph, f + eh.phoff + i * sizeof(ph), sizeof(ph));
        if (ph.type != 7u) continue;                            /* PT_TLS */
        uint64_t al = ph.align && !(ph.align & (ph.align - 1)) && ph.align <= 4096 ? ph.align : 1;
        if (ph.memsz <= span) tls = (ph.memsz + al - 1) & ~(al - 1);
    }
    uintptr_t window = LOAD_WINDOW;
    uint8_t* win;
    while (!(win = (uint8_t*)kmalloc(span < window ? span : window)) && window > 65536) window /= 2;
    if (!win) { kfree(rcopy[0]); kfree(rcopy[1]); kstrlcpy(err, "out of memory", (size_t)ecap); return -12; }
    char why[96] = "";
    int oom = 0;
    for (uintptr_t w = 0, len; w < span && !bad && !oom && !s->bad; w += len) {
        uintptr_t wva = lo + w;
        if (wva >= sh_lo && wva < sh_hi) { len = sh_hi - wva; continue; }      /* (shared: there already) */
        if (s->pages && wva >= s->pg_lo + (uintptr_t)s->np * 4096u && wva >= rhi) break;     /* (zeros from here on) */
        len = span - w < window ? span - w : window;
        if (wva < sh_lo && wva + len > sh_lo) len = sh_lo - wva;
        elf_image_read(s, &eh, wva, len, win);
        int relocs_here = rhi > rlo && rlo < wva + len && rhi > wva;
        for (int t = 0; t < 2 && !bad && relocs_here; t++) {
            for (uintptr_t o = 0; tabs[t][0] && o < tabs[t][1]; o += 24) {
                uint64_t r[3];
                READ_RELOC(t, o, r, sizeof(r));
                uint32_t type = (uint32_t)r[1], si = (uint32_t)(r[1] >> 32);
                if (type == R_X86_64_NONE) continue;
                uintptr_t n = type == 2 ? 4 : 8;
                if (!IN_IMAGE(r[0], n)) { bad = 1; break; }
                if (r[0] + n <= wva || r[0] >= wva + len) continue;     /* (another window's) */
                uint64_t value;
                if (type == R_X86_64_RELATIVE) value = run + r[2];
                else if (type == R_X86_64_TPOFF64 && !si) value = r[2] - tls;
                else {
                    if (!symtab || si > (~(uintptr_t)0 - symtab) / syment) { bad = 1; break; }
                    uintptr_t sa = symtab + (uintptr_t)si * syment;
                    if (!IN_IMAGE(sa, 24)) { bad = 1; break; }
                    uint8_t sym[24];
                    elf_image_read(s, &eh, sa, sizeof(sym), sym);
                    uint16_t shndx; uint64_t val;
                    memcpy(&shndx, sym + 6, 2); memcpy(&val, sym + 8, 8);
                    if (!shndx) {
                        kstrlcpy(why, "it needs a function Banana OS does not have", sizeof(why));
                        bad = 2; break;
                    }
                    uint64_t S = run + val;
                    if (type == 1) value = S + r[2];
                    else if (type == 6 || type == 7) value = S;
                    else if (type == 2) value = (uint32_t)(S + r[2] - (run + r[0]));
                    else if (type == R_X86_64_TPOFF64) value = val + r[2] - tls;      /* (one a program exports: -rdynamic) */
                    else { ksnprintf(why, sizeof(why), "unsupported relocation type %u", type); bad = 2; break; }
                }
                for (uintptr_t k = 0; k < n; k++)                       /* (the part in this window) */
                    if (r[0] + k >= wva && r[0] + k < wva + len) win[r[0] + k - wva] = (uint8_t)(value >> (8 * k));
            }
        }
        for (uintptr_t pg = 0; pg < len && !bad; pg += 4096) {
            uintptr_t take = len - pg < 4096 ? len - pg : 4096;
            const uint64_t* q = (const uint64_t*)(win + pg);
            int zero = 1;
            for (uintptr_t k = 0; k < take / 8; k++) if (q[k]) { zero = 0; break; }
            for (uintptr_t k = take & ~(uintptr_t)7; zero && k < take; k++) if (win[pg + k]) zero = 0;
            if (!zero && uvm_write(p->us, at + w + pg, win + pg, take)) { oom = 1; break; }
        }
    }
#undef IN_IMAGE
#undef READ_RELOC
    kfree(win);
    kfree(rcopy[0]); kfree(rcopy[1]);
    if (s->bad) return UNREADABLE();
#undef UNREADABLE
    if (bad) {
        if (bad == 1) kstrlcpy(err, "damaged relocations (link it with the SDK or tcc)", (size_t)ecap);
        else kstrlcpy(err, why, (size_t)ecap);
        return -8;
    }
    if (oom) { kstrlcpy(err, "out of memory", (size_t)ecap); return -12; }
    p->entry = (banana_entry_t)(run + (uintptr_t)eh.entry);
    p->base = run; p->code_lo = run + lo; p->code_hi = run + lo + span;
    return 0;
}

/* The same, a big program's image first made in pages of its own, as its file
 * has it: they are kept for its next starts (xt_get), so only the first one
 * reads the file. */
static int load_elf_at(app_proc_t* p, prog_t* s, uintptr_t at, char* err, int ecap, int relocate) {
    uintptr_t lo, hi, end = 0;
    if (s->f && s->size >= PROG_PIECES && elf_layout(s->f, s->size, &lo, &hi) && !((at - lo) & 4095)) {
        ehdr_t eh;
        memcpy(&eh, s->f, sizeof(eh));
        for (unsigned i = 0; i < eh.phnum; i++) {
            phdr_t ph;
            memcpy(&ph, s->f + eh.phoff + i * sizeof(ph), sizeof(ph));
            if (ph.type == PT_LOAD && ph.filesz && ph.vaddr + ph.filesz > end) end = (uintptr_t)(ph.vaddr + ph.filesz);
        }
        if (end > lo) {
            s->np = (uint32_t)((end - lo + 4095) / 4096u);
            s->pg_lo = lo;
            void** pages = xt_get(s, &eh, lo, s->np, 0);       /* (NULL, no memory: read from the file, a copy of its own) */
            s->pages = pages;
        }
    }
    int rc = s->bad;
    if (rc) kstrlcpy(err, rc == -12 ? "out of memory" : "cannot read it", (size_t)ecap);
    else rc = load_elf_image(p, s, at, err, ecap, relocate);
    if (s->pages) xt_release(s->pages, s->np);
    s->pages = NULL;
    return rc;
}

/* The next piece of p goes to another place each time, at most a TiB into the
 * mmap region (the garbage collectors that reserve terabytes find them after
 * it): who finds a hole in a program does not know where its code, its
 * libraries and its stack are. `noaslr` on the kernel's command line: always
 * the same places. */
int app_aslr(void) {
    static int on = -1;
    if (on < 0) on = strstr(sysinfo_get()->cmdline, "noaslr") == NULL;
    return on;
}
static void any_place(app_proc_t* p, uint64_t align) {
    if (!app_aslr()) return;
    uint64_t at = (uint64_t)(random_u32() & 0x0FFFFFFFu) << 12;
    if (align > 4096 && align <= (1ull << 30) && !(align & (align - 1))) at &= ~(align - 1);
    uvm_first(p->us, UVM_BASE + at);
}

/* the largest alignment its segments ask for */
static uint64_t elf_align(const uint8_t* f, uint32_t size) {
    ehdr_t eh;
    uint64_t most = 4096;
    if (size < sizeof(eh)) return most;
    memcpy(&eh, f, sizeof(eh));
    for (unsigned i = 0; i < eh.phnum && eh.phoff + (uint64_t)(i + 1) * sizeof(phdr_t) <= size; i++) {
        phdr_t ph;
        memcpy(&ph, f + eh.phoff + i * sizeof(ph), sizeof(ph));
        if (ph.type == PT_LOAD && ph.align > most) most = ph.align;
    }
    return most;
}

/* 64-bit: program s, into p's (new, empty) space - everything
 * its code can point at is in its mmap region, so a fork shares all of it
 * copy-on-write: the image (relocated for where it runs: load_elf_at), its
 * stack, argv, the call table. 0, or -1 with err */
static int load_program(app_proc_t* p, prog_t* s, int argc, char** argv, char** envp, char* err, int ecap) {
    const uint8_t* f = s->f;                            /* (what the elf_ functions read: its headers and notes) */
    uint32_t size = s->size;
    /* a dynamically linked program (docs/ABI.md, step 3): its dynamic
     * linker (PT_INTERP) is loaded beside it and starts first, and
     * relocates it, its libraries and itself; only an ABI 2 program may */
    char interp[FS_PATH_LEN];
    int has_interp = size >= sizeof(ehdr_t) ? elf_interp(f, size, interp, sizeof(interp)) : 0;
    p->interp_entry = p->interp_base = 0;
    if (has_interp < 0) { kstrlcpy(err, "damaged ELF interpreter (PT_INTERP)", (size_t)ecap); return -8; }
    if (has_interp && elf_banana_abi(f, size) < 2) {
        kstrlcpy(err, "it is linked for another system's dynamic linker", (size_t)ecap);
        return -8;
    }
    uint64_t span = elf_span(f, size);
    uint64_t align = elf_align(f, size);
    any_place(p, align);
    uintptr_t at = span ? uvm_map(p->us, p->mem, 0, span, UVM_READ | UVM_WRITE | UVM_EXEC, 0) : 0x1000;
    if (!at) { kstrlcpy(err, "out of memory", (size_t)ecap); return -12; }
    if (!span) { kstrlcpy(err, "no loadable code", (size_t)ecap); return -8; }
    int load_rc = load_elf_at(p, s, at, err, ecap, !has_interp);
    if (load_rc) return load_rc;
    uintptr_t lo = p->code_lo - p->base;                /* (load_elf_at: the image's lowest link address) */
    if (elf_protect(p, f, at, lo, span, p->textrel) != 0) { kstrlcpy(err, "out of memory", (size_t)ecap); return -12; }
    if (has_interp) {
        prog_t in;
        int irc = prog_open(&in, fs_find_file(interp));
        if (irc) {
            ksnprintf(err, (size_t)ecap, irc == -2 ? "its dynamic linker %s is missing" : "its dynamic linker %s cannot be read", interp);
            return irc;
        }
        banana_entry_t pe = p->entry;
        uintptr_t pb = p->base, pl = p->code_lo, ph = p->code_hi;
        uint64_t ispan = elf_span(in.f, in.size);
        any_place(p, elf_align(in.f, in.size));
        uintptr_t iat = ispan ? uvm_map(p->us, p->mem, 0, ispan, UVM_READ | UVM_WRITE | UVM_EXEC, 0) : 0;
        int rc = !ispan ? -8 : !iat ? -12 : load_elf_at(p, &in, iat, err, ecap, 0);
        if (!ispan) ksnprintf(err, (size_t)ecap, "its dynamic linker %s is no program", interp);
        else if (!iat) kstrlcpy(err, "out of memory", (size_t)ecap);
        if (!rc && elf_protect(p, in.f, iat, p->code_lo - p->base, ispan, p->textrel) != 0) {
            kstrlcpy(err, "out of memory", (size_t)ecap);
            rc = -12;
        }
        p->interp_entry = (uintptr_t)p->entry;
        p->interp_base = p->base;
        p->entry = pe; p->base = pb; p->code_lo = pl; p->code_hi = ph;      /* (the program's: AT_ENTRY, crash reports) */
        prog_close(&in);
        if (rc) { p->interp_entry = p->interp_base = 0; return rc; }
    }
    p->stack_bytes = elf_stack(f, size);
    uint64_t sl = lim_of(p, LIM_STACK);                 /* (ulimit -s: more, if it was asked for) */
    if (sl > APP_STACK_MAX) sl = APP_STACK_MAX;
    if (sl > p->stack_bytes) p->stack_bytes = (uint32_t)((sl + 4095) & ~4095ull);
    p->abi = elf_banana_abi(f, size);
    if (p->abi >= 2) {                                  /* (its auxiliary vector: enter_user_sysv) */
        ehdr_t eh2;
        memcpy(&eh2, f, sizeof(eh2));
        uintptr_t va = elf_phdr_va(f);
        p->at_phdr = va ? p->base + va : 0;
        p->at_phnum = eh2.phnum;
    }
    any_place(p, 4096);
    p->stack = stack_map(p, p->stack_bytes, APP_GUARD);
    p->guard = p->stack ? p->stack - APP_GUARD : NULL;
    any_place(p, 4096);                                 /* (argv, and all it maps from now on) */
    if (p->stack && paging_nx() && elf_exec_stack(f) &&
        uvm_protect(p->us, (uintptr_t)p->stack, p->stack_bytes, UVM_READ | UVM_WRITE | UVM_EXEC) != 0) {
        kstrlcpy(err, "out of memory", (size_t)ecap);
        return -12;
    }
    /* argv: its pointers, NULL, the environment's (envp: NULL - the system's
     * default), NULL, then the strings - the C library finds environ after argv */
    if (!envp) envp = (char**)g_default_env;
    int envc = 0;
    while (envp[envc]) envc++;
    uint64_t need = (uint64_t)(argc + 1 + envc + 1) * sizeof(char*);
    for (int i = 0; i < argc; i++) need += strlen(argv[i]) + 1;
    for (int i = 0; i < envc; i++) need += strlen(envp[i]) + 1;
    uint8_t* blk = (uint8_t*)kmalloc(need);
    uintptr_t ua = blk ? uvm_map(p->us, p->mem, 0, need, UVM_READ | UVM_WRITE, 0) : 0;
    if (ua) {
        char** ptrs = (char**)blk;
        uint64_t off = (uint64_t)(argc + 1 + envc + 1) * sizeof(char*);
        p->args_at = p->env_at = ua + off;
        for (int i = 0; i < argc + 1 + envc; i++) {
            if (i == argc) p->env_at = ua + off;
            const char* s = i < argc ? argv[i] : i > argc ? envp[i - argc - 1] : NULL;
            if (!s) { ptrs[i] = NULL; continue; }
            size_t l = strlen(s) + 1;
            ptrs[i] = (char*)(ua + off);
            memcpy(blk + off, s, l);
            off += l;
        }
        ptrs[argc + 1 + envc] = NULL;
        p->args_len = (uint32_t)(p->env_at - p->args_at);
        p->env_len = (uint32_t)(ua + off - p->env_at);
        if (uvm_write(p->us, ua, blk, need) != 0) ua = 0;
    }
    kfree(blk);
    p->argv = (char**)ua;
    p->argc = argc;
    cmdline_set(p, argc, argv);
    if (!p->kstack) p->kstack = kstack_new();
    if (!p->stack || !ua || !p->kstack || make_uapi(p) != 0) { kstrlcpy(err, "out of memory", (size_t)ecap); return -12; }
    return 0;
}
#endif

/* the system's processes run as the logged-in user: HOME, USER, LOGNAME theirs */
static void env_for_session(void) {
    const user_t* u = session_user();
    ksnprintf(g_env_home, sizeof(g_env_home), "HOME=%s", u && u->home[0] ? u->home : "/home/banana");
    ksnprintf(g_env_user, sizeof(g_env_user), "USER=%s", u ? u->name : "banana");
    ksnprintf(g_env_logname, sizeof(g_env_logname), "LOGNAME=%s", u ? u->name : "banana");
}

/* (the processor forgets what one program taught it before another one's
 * runs, unless they are the same user's and neither is confined: kernel/spec.h) */
static void creds_tell(const app_proc_t* p) {
    if (p->cred.only) uspace_owner_alone(p->us);
    else uspace_owner(p->us, p->cred.uid + 1ull);
}

/* a process's ids: all of uid's (a login, the system starting it, su) */
static void creds_become(app_proc_t* p, uint32_t uid) {
    const confine_t* only = p->cred.only;                /* (that stays, whoever it is) */
    users_make_cred(uid, &p->cred);
    p->cred.only = only;
    p->ruid = p->suid = uid;
    p->rgid = p->sgid = p->cred.gid;
    creds_tell(p);
}

/* a new process's ids: its parent's (an app starting it), else the logged-in user's */
static void creds_inherit(app_proc_t* p, const app_proc_t* parent) {
    if (parent) {
        p->cred = parent->cred;
        confine_ref((confine_t*)p->cred.only);
        p->ruid = parent->ruid; p->suid = parent->suid;
        p->rgid = parent->rgid; p->sgid = parent->sgid;
    } else creds_become(p, session_uid());
    p->umask = parent ? parent->umask : 022;
    p->lim_set = parent && parent->lim_set;
    if (p->lim_set) memcpy(p->lim, parent->lim, sizeof(p->lim));
}

/* the slots an app is being prepared in (prepare): not marked used until
 * it is loaded, and loading it waits for the disk when its program is not
 * in RAM - another app started meanwhile took the same slot, and the two ran
 * in each other's memory (the Start menu crashed at the desktop's start when
 * the programs had not been read at boot) */
/* a free slot, claimed: its index, or -1 */
static int claim_slot(void) {
    for (int i = 0; i < APP_MAX; i++)
        if (!g_procs[i].used && __sync_bool_compare_and_swap(&g_claim[i], 0, 1)) {
            if (!g_procs[i].used) return i;
            g_claim[i] = 0;
        }
    return -1;
}

static app_proc_t* prepare_in(int id, const char* path, int argc, char** argv, char** envp, int own_code, char* err, int ecap);

/* reads, loads and prepares an app (slot claimed, not started); own_code:
 * its code is a copy of its own (load_elf_at) */
static app_proc_t* prepare_as(const char* path, int argc, char** argv, char** envp, int own_code, char* err, int ecap) {
    int id = claim_slot();
    if (id < 0) { kstrlcpy(err, "too many apps running", (size_t)ecap); return NULL; }
    app_proc_t* p = prepare_in(id, path, argc, argv, envp, own_code, err, ecap);
    __sync_synchronize();
    g_claim[id] = 0;                                    /* (used now, or given back) */
    return p;
}

static app_proc_t* prepare(const char* path, int argc, char** argv, char** envp, char* err, int ecap) {
    return prepare_as(path, argc, argv, envp, 0, err, ecap);
}

static app_proc_t* prepare_in(int id, const char* path, int argc, char** argv, char** envp, int own_code, char* err, int ecap) {
    api_init();
    app_proc_t* parent = cur();
    if (!envp) env_for_session();
    int fi = fs_find_file(path);
    if (fi < 0) { kstrlcpy(err, "no such program", (size_t)ecap); return NULL; }
    if (!fs_access_entry(0, fi, 1)) { kstrlcpy(err, "permission denied", (size_t)ecap); return NULL; }   /* (x, for who starts it) */
    app_proc_t* p = &g_procs[id];
    memset(p, 0, sizeof(*p));
    p->id = id;
    p->own_code = own_code;
    p->seq = ++g_seq;
    p->pgid = p->sid = p->seq;                          /* (its own group and session; no parent) */
    creds_inherit(p, parent);
    exe_path(fi, p->exe, sizeof(p->exe));
    prog_t prog;
    int rc = prog_open(&prog, fi);
    if (rc) { kstrlcpy(err, rc == -12 ? "out of memory" : "cannot read it", (size_t)ecap); return NULL; }
#ifdef __x86_64__
    p->us = uspace_create();
    if (!p->us) { prog_close(&prog); kstrlcpy(err, "out of memory", (size_t)ecap); return NULL; }
#else
    p->us = uspace_create();                            /* (NULL without paging: ring 0 as before) */
#endif
    p->mem = umem_create(p->us);
    if (!p->mem) { prog_close(&prog); discard(p); kstrlcpy(err, "out of memory", (size_t)ecap); return NULL; }
    if (fd_std(p) != 0) { prog_close(&prog); discard(p); kstrlcpy(err, "out of memory", (size_t)ecap); return NULL; }
#ifdef __x86_64__
    int bad = load_program(p, &prog, argc, argv, envp, err, ecap) != 0;
    prog_close(&prog);
    if (bad) { discard(p); return NULL; }
#else
    (void)envp;
    uint8_t* image;
    int bad = load_elf(p->mem, prog.f, prog.size, &image, &p->entry, &p->base, &p->code_lo, &p->code_hi, 0, err, ecap) != 0;
    prog_close(&prog);
    if (bad) { discard(p); return NULL; }
    /* its stack (a canary at its bottom: the 32-bit kernel has no guard pages) */
    p->stack = (uint8_t*)umem_alloc_pages(p->mem, APP_STACK, APP_GUARD);
    p->guard = p->stack ? p->stack - APP_GUARD : NULL;
    if (p->us && p->stack) {                            /* in ring 3: guard pages under it */
        uspace_guard(p->us, (uintptr_t)p->guard, APP_GUARD, 1);
        p->guarded = 1;
    }
    /* argv: the pointers, NULL, the default environment's pointers, NULL,
     * then the strings - in one block of its memory */
    int envc = 0;
    while (g_default_env[envc]) envc++;
    uint32_t need = (uint32_t)(argc + 1 + envc + 1) * sizeof(char*);
    for (int i = 0; i < argc; i++) need += (uint32_t)strlen(argv[i]) + 1;
    for (int i = 0; i < envc; i++) need += (uint32_t)strlen(g_default_env[i]) + 1;
    p->argv = (char**)umem_alloc(p->mem, need);
    int ok = p->stack && p->argv;
    if (!ok) {
        discard(p);
        kstrlcpy(err, "out of memory", (size_t)ecap);
        return NULL;
    }
    char* s = (char*)(p->argv + argc + 1 + envc + 1);
    for (int i = 0; i < argc + 1 + envc; i++) {
        const char* src = i < argc ? argv[i] : i > argc ? g_default_env[i - argc - 1] : NULL;
        if (!src) { p->argv[i] = NULL; continue; }
        p->argv[i] = s;
        size_t l = strlen(src) + 1;
        memcpy(s, src, l);
        s += l;
    }
    p->argv[argc + 1 + envc] = NULL;
    p->argc = argc;
    cmdline_set(p, argc, argv);
    if (p->us && (!(p->kstack = kstack_new()) || make_uapi(p) != 0)) {
        discard(p);
        kstrlcpy(err, "out of memory", (size_t)ecap);
        return NULL;
    }
#endif
    name_of(p->name, sizeof(p->name), argc ? argv[0] : path);
    p->used = 1;
    return p;
}


int app_exec(const char* path, int argc, char** argv, char* err, int ecap) {
    app_proc_t* p = prepare(path, argc, argv, NULL, err, ecap);
    if (!p) return -1;
    p->pid = task_current_pid();
    p->cpu_base_us = task_cpu_us(p->pid);
    pid_set(p->pid, p->id, -1);
    p->vt = terminal_vt_get_active();
    p->has_term = !task_is_background();
    p->last_breath = timer_ms();
    int rc = run(p);
    terminal_vt_set_active(p->vt);
    terminal_setcolor(VGA_COLOR_LIGHT_GREY, VGA_COLOR_BLACK);
    proc_finish(p);
    return rc;
}

static void spawned_entry(void) {
    app_proc_t* p = cur();
    if (!p) return;
    task_set_background();             /* no terminal: it talks through its windows */
    run(p);
#ifdef __x86_64__
    if (p->drv_mod1) drvhost_exited(p->drv_mod1 - 1, p->exit_code, p->crash_msg);
#endif
    if(!p->web_restricted)klog("app %s exited (%d)\n", p->name, p->exit_code);
    else if(p->web_stop_reason==1)
        klog("browser quota: CPU %u ms exceeded %u ms (app %d)\n",p->web_stop_cpu,p->web_cpu_limit,p->id);
    else if(p->web_stop_reason==2)
        klog("browser quota: wall deadline exceeded (app %d)\n",p->id);
    else if(p->exit_code&&p->exit_code!=137&&!p->crash_msg[0])
        klog("browser worker exited with code %d (app %d)\n",p->exit_code,p->id);
    proc_finish(p);
}

/* ── Driver Kit modules in ring 3 (drivers/drvhost.c) ──────────────────
 * A module runs in a driver host: an app the kernel starts (apps/drvhost),
 * which alone may make the drv_call system call - for its module only. */
#ifdef __x86_64__
static long a_drv_call(int op, long a, long b, long c, long d, long e) {
    app_proc_t* p = cur();
    if (!p || !p->drv_mod1) return -1;
    return drvhost_syscall(p->drv_mod1 - 1, op, a, b, c, d, e);
}
static app_proc_t* drv_host(void) { app_proc_t* p = cur(); return p && p->drv_mod1 ? p : NULL; }
int app_driver_user_ok(const void* ptr, size_t n, int write) {
    app_proc_t* p = drv_host();
    if (!p || !n || !own(p, ptr, n)) return 0;
    return !write || umem_owns(p->mem, ptr, n) || user_writable(p, (uintptr_t)ptr, n);
}
void* app_driver_pages(size_t size) {
    app_proc_t* p = drv_host();
    return p ? umem_alloc_pages(p->mem, (size + 4095) & ~(size_t)4095, 0) : NULL;
}
int app_driver_dma_ok(const void* ptr, size_t n) {
    app_proc_t* p = drv_host();
    return p && umem_owns(p->mem, ptr, n);
}
uintptr_t app_driver_map_phys(uint64_t phys, uint64_t size) {
    app_proc_t* p = drv_host();
    if (!p || (phys & 4095) || !size || (size & 4095) || size > (512ull << 20)) return 0;
    uint32_t n = (uint32_t)(size / 4096);
    uint64_t* fr = kmalloc((size_t)n * sizeof(uint64_t));
    if (!fr) return 0;
    for (uint32_t i = 0; i < n; i++) fr[i] = phys + (uint64_t)i * 4096u;
    uintptr_t va = uvm_map_frames(p->us, fr, n, UVM_READ | UVM_WRITE, UVM_UNCACHED);
    kfree(fr);
    return va;
}
uint64_t app_driver_va_phys(uintptr_t va) {
    app_proc_t* p = drv_host();
    if (!p) return 0;
    if (umem_owns(p->mem, (const void*)va, 1)) return (uint64_t)va;      /* (its blocks: at their physical address) */
    return uvm_phys(p->us, va);
}
int app_driver_load_image(const char* path, uintptr_t* entry, char* err, int ecap) {
    app_proc_t* p = drv_host();
    if (!p) return -1;
    int fi = fs_find_file(path);
    if (fi < 0) { kstrlcpy(err, "no such file", (size_t)ecap); return -1; }
    fs_file_t* f = pin_program(fi);
    if (!f) { kstrlcpy(err, "cannot read it", (size_t)ecap); return -1; }
    uint8_t* image = NULL;
    banana_entry_t e;
    uintptr_t base, lo, hi;
    int r = load_elf(p->mem, (const uint8_t*)f->content, f->size, &image, &e, &base, &lo, &hi, 0, err, ecap);
    fs_unhold(fi);
    if (r < 0) return -1;
    if (uspace_exec(p->us, lo, hi - lo, 1) != 0) { kstrlcpy(err, "cannot make its code runnable", (size_t)ecap); return -1; }
    *entry = (uintptr_t)e;
    return 0;
}
/* the host for module mod: the driver file path and its name are its arguments */
int app_spawn_driver(const char* host, const char* path, const char* name, int mod, char* err, int ecap) {
    char label[48];
    ksnprintf(label, sizeof(label), "driver:%s", name);
    char* argv[] = { label, (char*)path, (char*)name };
    app_proc_t* p = prepare(host, 3, argv, NULL, err, ecap);
    if (!p) return -1;
    p->drv_mod1 = mod + 1;
    kstrlcpy(p->name, label, sizeof(p->name));
    p->pid = -1; p->own_task = 1; p->has_term = 0; p->vt = 0;
    int pid = task_create(p->name, spawned_entry);
    if (pid < 0) { release(p); kstrlcpy(err, "too many tasks", (size_t)ecap); return -1; }
    p->pid = pid;
    pid_set(pid, p->id, -1);
    return p->id;
}
#else
static long a_drv_call(int op, long a, long b, long c, long d, long e) { (void)op; (void)a; (void)b; (void)c; (void)d; (void)e; return -1; }
#endif

int app_spawn(const char* path, int argc, char** argv, char* err, int ecap) {
    app_proc_t* p = prepare(path, argc, argv, NULL, err, ecap);
    if (!p) return -1;
    p->pid = -1;
    p->own_task = 1;
    p->has_term = 0;
    p->vt = 0;
    int pid = task_create(p->name, spawned_entry);
    if (pid < 0) { release(p); kstrlcpy(err, "too many tasks", (size_t)ecap); return -1; }
    p->pid = pid;                      /* the new task runs once we yield */
    pid_set(pid, p->id, -1);
    if (task_get_unice(pid) < 0) task_set_unice(pid, 0);     /* (started by the desktop: its priority is its own) */
    return 0;
}

/* the desktop's program (kernel/desktop.c), as the user who is logged in,
 * nobody's child: its process number, or -1 */
int app_spawn_desktop(uint32_t uid, const char* path, char* err, int ecap) {
    char* argv[1] = { "desktop" };
    app_proc_t* p = prepare(path, 1, argv, NULL, err, ecap);
    if (!p) return -1;
    creds_become(p, uid);
    p->pid = -1;
    p->own_task = 1;
    p->has_term = 0;
    p->vt = 0;
    int pid = task_create(p->name, spawned_entry);
    if (pid < 0) { release(p); kstrlcpy(err, "too many tasks", (size_t)ecap); return -1; }
    p->pid = pid;
    pid_set(pid, p->id, -1);
    task_set_unice(pid, -5);           /* (the windows follow the hand, whatever else runs) */
    return p->seq;
}

static int spawn_daemon(uint32_t uid, int seq, const char* path, int argc, char** argv, char* err, int ecap) {
    app_proc_t* p = prepare(path, argc, argv, NULL, err, ecap);
    if (!p) return -1;
    if (seq) p->seq = p->pgid = p->sid = seq;
    creds_become(p, uid);
    p->pid = -1;
    p->own_task = 1;
    p->has_term = 0;
    p->vt = 0;
    p->daemon = 1;
    int pid = task_create(p->name, spawned_entry);
    if (pid < 0) { release(p); kstrlcpy(err, "too many tasks", (size_t)ecap); return -1; }
    p->pid = pid;
    pid_set(pid, p->id, -1);
    return p->id;
}

/* init: process 1, root's, with no terminal (kernel/svc.c) */
int app_spawn_init(const char* path, int argc, char** argv, char* err, int ecap) {
    return spawn_daemon(0, 1, path, argc, argv, err, ecap);
}

int app_pid_alive(int pid) { return pid > 0 && proc_by_pid(pid) != NULL; }

void app_end_pid(int pid) {
    app_proc_t* p = proc_by_pid(pid);
    if (!p || p->zombie) return;
    p->kill_req = 1;
    proc_wake(p);
}

int app_signal_init(int sig) {
    app_proc_t* p = proc_by_pid(1);
    if (!p) return -1;
    proc_signal(p, sig);
    return 0;
}

int app_seq(int id) {
    if (id < 0 || id >= APP_MAX || !g_procs[id].used || g_procs[id].zombie) return -1;
    return g_procs[id].seq;
}

/* timer_ms() when slot id's program started (its exec or fork); 0: no process */
uint32_t app_started_ms(int id) {
    if (id < 0 || id >= APP_MAX || !g_procs[id].used || g_procs[id].zombie) return 0;
    return g_procs[id].start_ms ? g_procs[id].start_ms : 1;
}

uint32_t app_web_generation(int id) {
    return id>=0 && id<APP_MAX && g_procs[id].used && g_procs[id].web_restricted ? (uint32_t)g_procs[id].seq : 0;
}
int app_web_alive(int id, uint32_t generation) {
    return id>=0 && id<APP_MAX && g_procs[id].used && !g_procs[id].zombie &&
           g_procs[id].web_restricted && (uint32_t)g_procs[id].seq==generation;
}
uint32_t app_web_memory(int id, uint32_t generation) {
    return app_web_alive(id,generation) ? umem_committed(g_procs[id].mem) : 0;
}
int app_web_stop_reason(int id, uint32_t generation) {
    /* Keep the reason after teardown, but never report a reused slot's status. */
    if(id<0||id>=APP_MAX)return 0;
    app_proc_t* p=&g_procs[id];
    return p->web_restricted&&(uint32_t)p->seq==generation?(int)p->web_stop_reason:0;
}
/* how a worker ended, for the log when a page stops: its exit code (or
 * that its slot was reused) and the browser pool then - "renderer
 * terminated unexpectedly" alone told CI nothing */
void app_web_end_note(int id, uint32_t generation, char* out, int cap) {
    if (!out || cap <= 0) return;
    out[0] = 0;
    if (id < 0 || id >= APP_MAX) return;
    app_proc_t* p = &g_procs[id];
    int same = p->web_restricted && (uint32_t)p->seq == generation;
#ifdef __x86_64__
    ksnprintf(out, (size_t)cap, "exit %d%s, pool %llu/%llu KiB, heap %u KiB free",
              same ? p->exit_code : -1, same ? (p->kill_req ? " (killed)" : "") : " (slot reused)",
              (unsigned long long)(upage_used_bytes() >> 10), (unsigned long long)(upage_held_bytes() >> 10),
              (uint32_t)((kheap_total_bytes() - kheap_used_bytes()) >> 10));
#else
    ksnprintf(out, (size_t)cap, "exit %d", same ? p->exit_code : -1);
#endif
}
int app_web_kill(int id, uint32_t generation) {
    return app_web_alive(id,generation) ? app_kill(id) : -1;
}

void app_web_budget(int id, uint32_t generation, uint32_t wall_ms, uint32_t cpu_ms) {
    if (id < 0 || id >= APP_MAX) return;
    app_proc_t* p = &g_procs[id];
    if (!p->used || !p->web_restricted || (uint32_t)p->seq!=generation) return;
    task_query(p->pid, NULL, &p->web_cpu_start, NULL);
    p->web_deadline = wall_ms ? timer_ms() + wall_ms : 0;
    p->web_cpu_limit = cpu_ms;
    p->web_stop_reason=0;p->web_stop_cpu=0;
}

static int spawn_restricted(const char* path, int level, char* err, int cap);
int app_spawn_web_worker(const char* path, char* err, int cap) { return spawn_restricted(path, 1, err, cap); }
/* the browser's GPU process (apps/webgl): restricted as a web worker, but it
 * may read Mesa's files and use the GPU (gpu_syscall_allowed, gpu_path_ok) */
int app_spawn_gpu_worker(const char* path, char* err, int cap) { return spawn_restricted(path, 2, err, cap); }
static int spawn_restricted(const char* path, int level, char* err, int cap) {
#ifdef __x86_64__
    umem_web_pool_init();
    char* argv[] = { "web-worker" };
    app_proc_t* p = prepare_as(path, 1, argv, NULL, 1, err, cap);
    if (!p) return -1;
    p->web_restricted = level;
    p->web_window = timer_ms();
    p->web_deadline = timer_ms() + 90000u;
    p->web_cpu_limit = 30000u;
    if(umem_limit(p->mem,512u<<20)<0){
        release(p);kstrlcpy(err,"browser memory pool is full",(size_t)cap);return -1;
    }
    /* 1 GiB of accessible addresses; reservations (no access) are free, and
     * a garbage collector's committed islands need many ranges */
    if(uvm_limit(p->us,p->mem,1024u<<20,4096)<0){
        release(p);kstrlcpy(err,"browser loader exceeds memory pool",(size_t)cap);return -1;
    }
    p->pid = -1; p->own_task = 1; p->has_term = 0; p->vt = 0;
    int pid = task_create("web-worker", spawned_entry);
    if (pid < 0) { release(p); return -1; }
    p->pid = pid;
    pid_set(pid, p->id, -1);
    return p->id;
#else
    (void)path; (void)level;
    kstrlcpy(err, "Isolated browsing requires the 64-bit kernel", (size_t)cap);
    return -1;
#endif
}

#ifdef __x86_64__
/* ── the kernel's own terminals (kernel/vcons.c: the consoles, the serial
 * line) - it holds the master; the program runs on the slave ── */

static void tty_entry(void) {
    app_proc_t* p = cur();
    if (!p) return;
    task_set_background();             /* (its keys come through the pty, not the keyboard) */
    run(p);
    proc_finish(p);
}

/* path started in a task of its own, a session leader with t as its
 * controlling terminal and stdin / stdout / stderr; its pid, or -1 with err */
static int spawn_tty(const char* path, int argc, char** argv, char** envp, pty_t* t, uint32_t uid, char* err, int ecap);
int app_spawn_tty(const char* path, int argc, char** argv, char** envp, pty_t* t, char* err, int ecap) {
    return spawn_tty(path, argc, argv, envp, t, 0xFFFFFFFFu, err, ecap);
}
int app_spawn_tty_as(uint32_t uid, const char* path, int argc, char** argv, char** envp, pty_t* t, char* err, int ecap) {
    return spawn_tty(path, argc, argv, envp, t, uid, err, ecap);
}
static int spawn_tty(const char* path, int argc, char** argv, char** envp, pty_t* t, uint32_t uid, char* err, int ecap) {
    app_proc_t* p = prepare(path, argc, argv, envp, err, ecap);
    if (!p) return -1;
    if (uid != 0xFFFFFFFFu) creds_become(p, uid);      /* (an SSH login: that user's) */
    p->pid = -1;
    p->own_task = 1;
    p->has_term = 0;
    p->vt = 0;
    for (int fd = 0; fd < 3; fd++) {
        kfile_t* f = kfile_new(KF_PTS, KF_READ | KF_WRITE);
        if (!f) { release(p); kstrlcpy(err, "out of memory", (size_t)ecap); return -1; }
        f->pty = t;
        pty_slave_ref(t, 1);
        kfile_put(p->fdt[fd]);
        p->fdt[fd] = f;
    }
    int pid = task_create(p->name, tty_entry);
    if (pid < 0) { release(p); kstrlcpy(err, "too many tasks", (size_t)ecap); return -1; }
    p->pid = pid;                      /* (it runs once we yield) */
    ctty_set(p, t);
    pty_set_session(t, p->sid);
    pty_set_fg(t, p->pgid);
    pty_set_who(t, p->cred.uid, p->cred.gid, 0600);
    pid_set(pid, p->id, -1);
    return p->seq;
}

/* the process pid is there (not ended) */
int app_alive(int pid) {
    app_proc_t* p = proc_by_pid(pid);
    return p && !p->zombie;
}

/* typed into a terminal the kernel holds: its signals (^C...) sent */
long app_pty_type(pty_t* t, const uint8_t* buf, unsigned long n) {
    long r = pty_master_write(t, buf, n);
    pty_dispatch(t);
    return r;
}

/* the kernel lets go of it: SIGHUP to its session */
void app_pty_close(pty_t* t) {
    if (!pty_master_ref(t, -1)) pty_dispatch(t);
}

/* its size changed: SIGWINCH to its foreground */
void app_pty_resize(pty_t* t, int cols, int rows) {
    pty_winsize_t ws = { (uint16_t)rows, (uint16_t)cols, 0, 0 };
    pty_set_winsize(t, &ws);
    pty_dispatch(t);
}
#endif

/* what an app holds: its blocks' memory, and (64-bit) the pages of its
 * mapped memory in RAM - where its malloc heap is now (sdk/lib/malloc.c) */
static uint32_t app_mem_bytes(app_proc_t* p) {
    uint64_t n = umem_used(p->mem);
#ifdef __x86_64__
    n += uvm_resident(p->us);
#endif
    return n > 0xFFFFFFFFull ? 0xFFFFFFFFu : (uint32_t)n;
}

int app_count(void) {
    int n = 0;
    for (int i = 0; i < APP_MAX; i++) if (g_procs[i].used && !g_procs[i].zombie) n++;
    return n;
}

void app_list(void) {
    char line[96];
    int any = 0;
    for (int i = 0; i < APP_MAX; i++) {
        app_proc_t* p = &g_procs[i];
        if (!p->used || p->zombie) continue;
        uint32_t mem = app_mem_bytes(p);
        ksnprintf(line, sizeof(line), "  %-16s pid %-3d %s  %u KiB allocated", p->name, p->pid,
                  p->own_task ? "desktop " : "terminal", mem / 1024);
        terminal_writeln(line);
        any = 1;
    }
    if (!any) terminal_writeln("  (no app running)");
}

const char* app_name_of(int id) {
    return id >= 0 && id < APP_MAX && g_procs[id].used && !g_procs[id].zombie ? g_procs[id].name : "";
}

int app_snapshot(app_info_t* out, int max) {
    int n = 0;
    for (int i = 0; i < APP_MAX && n < max; i++) {
        app_proc_t* p = &g_procs[i];
        if (!p->used || p->zombie) continue;
        out[n].id = p->id;
        kstrlcpy(out[n].name, p->name, sizeof(out[n].name));
        out[n].pid = p->pid;
        out[n].desktop = p->own_task;
        out[n].mem = app_mem_bytes(p);
        out[n].threads = 1;
        for (int t = 0; t < APP_THREADS; t++) if (p->threads[t].used && !p->threads[t].done) out[n].threads++;
        n++;
    }
    return n;
}

/* every process of the user ends (switching user: the one before's apps) - how many */
int app_end_user(uint32_t uid) {
    int n = 0;
    for (int i = 0; i < APP_MAX; i++) {
        app_proc_t* t = &g_procs[i];
        if (!t->used || t->zombie || t->ruid != uid) continue;
        t->kill_req = 1;
        proc_wake(t);
        n++;
    }
    return n;
}

int app_kill(int id) {
    if (id < 0 || id >= APP_MAX || !g_procs[id].used || g_procs[id].zombie || g_procs[id].seq == 1) return -1;
    g_procs[id].kill_req = 1;
    proc_wake(&g_procs[id]);
    return 0;
}

int app_uid(int id) {
    if (id < 0 || id >= APP_MAX || !g_procs[id].used || g_procs[id].zombie) return -1;
    return (int)g_procs[id].cred.uid;
}

/* the rights app id's file calls have (a browser tab's files: web/browser.c); 0, -1 */
int app_fs_cred(int id, fs_cred_t* out) {
    if (id < 0 || id >= APP_MAX || !g_procs[id].used || g_procs[id].zombie || g_procs[id].cred.only) return -1;
    *out = g_procs[id].cred;
    return 0;
}

int app_console_focused(void) {
    for (int i = 0; i < APP_MAX; i++)
        if (g_procs[i].used && !g_procs[i].zombie && focused(&g_procs[i])) return 1;
    return 0;
}

#ifdef __x86_64__
/* ── the profiler (kernel/prof.c): what an app's task is doing ── */

/* the system call task pid is in (its name), or NULL */
const char* app_prof_syscall(int pid) {
    if (pid < 0 || pid >= TASK_MAX) return NULL;
    int sys = g_insys[pid];
    return sys && g_spec[sys - 1].name ? g_spec[sys - 1].name : NULL;
}

/* (in the timer interrupt: which system call task pid is in, 0 none) */
int app_prof_insys(int pid) { return pid >= 0 && pid < TASK_MAX ? g_insys[pid] : 0; }
const char* app_prof_sysname(int code) { return code > 0 && code <= (int)API_SLOTS && g_spec[code - 1].name ? g_spec[code - 1].name : "?"; }

/* the app name task pid belongs to ("java"), NULL if none */
const char* app_prof_name(int pid) {
    if (pid < 0 || pid >= TASK_MAX || !g_pid_app[pid]) return NULL;
    app_proc_t* p = &g_procs[g_pid_app[pid] - 1];
    return p->used ? p->name : NULL;
}

static uint64_t g_elf_span;
static uintptr_t g_elf_page;
/* (an app's memory read from another task: its own blocks, or what it mapped) */
static int prof_rd(app_proc_t* p, uintptr_t a, void* b, uint32_t n) { return uvm_peek(p->us, a, b, n); }
static int prof_str(app_proc_t* p, uintptr_t a, char* out, int cap) {
    for (int i = 0; i < cap - 1; i++) {
        if (prof_rd(p, a + (uintptr_t)i, out + i, 1)) return -1;
        if (!out[i]) return 0;
    }
    out[cap - 1] = 0;
    return 0;
}

/* a library loaded into p at or under ip: its ELF header found by going down
 * page by page (the SDK's dlopen copies each library whole, header first);
 * its name (DT_SONAME), the span of its segments and its exported symbols */
static int prof_elf_at(app_proc_t* p, uintptr_t ip, uintptr_t* base_out, char* name, int ncap,
                       char* sym, int scap, uint32_t* symoff) {
    uintptr_t page = ip & ~(uintptr_t)0xFFF;
    for (int k = 0; k < 65536; k++, page -= 0x1000) {          /* (256 MB down at most) */
        uint8_t h[64];
        if (prof_rd(p, page, h, 64)) return 0;                    /* (the start of its memory) */
        if (memcmp(h, "\x7f" "ELF", 4) != 0 || h[4] != 2) continue;
        uint64_t phoff; uint16_t phnum, phentsize;
        memcpy(&phoff, h + 32, 8); memcpy(&phentsize, h + 54, 2); memcpy(&phnum, h + 56, 2);
        if (phentsize != 56 || phnum > 64) return 0;
        uint64_t span = 0, dynv = 0;
        for (int i = 0; i < phnum; i++) {
            uint8_t ph[56];
            if (prof_rd(p, page + phoff + (uintptr_t)i * 56, ph, 56)) return 0;
            uint32_t type; uint64_t vaddr, memsz;
            memcpy(&type, ph, 4); memcpy(&vaddr, ph + 16, 8); memcpy(&memsz, ph + 40, 8);
            if (type == 1 && vaddr + memsz > span) span = vaddr + memsz;
            if (type == 2) dynv = vaddr;
        }
        g_elf_span = span;
        g_elf_page = page;
        if (ip >= page + span) return 0;                       /* past its end: memory of its own (JIT code) */
        *base_out = page;
        ksnprintf(name, (size_t)ncap, "lib@%lx", (unsigned long)page);
        if (sym) sym[0] = 0;
        if (!dynv) return 1;
        uint64_t strtab = 0, symtab = 0, soname = 0, have_so = 0;
        for (int i = 0; i < 256; i++) {
            int64_t d[2];
            if (prof_rd(p, page + dynv + (uintptr_t)i * 16, d, 16) || !d[0]) break;
            if (d[0] == 5) strtab = (uint64_t)d[1];
            else if (d[0] == 6) symtab = (uint64_t)d[1];
            else if (d[0] == 14) { soname = (uint64_t)d[1]; have_so = 1; }
        }
        /* (dlopen relocates the dynamic section: an address, or still an offset) */
        if (strtab && strtab < page) strtab += page;
        if (symtab && symtab < page) symtab += page;
        if (strtab && have_so) {
            char so[64];
            if (!prof_str(p, strtab + soname, so, sizeof(so)) && so[0]) kstrlcpy(name, so, (size_t)ncap);
        }
        if (!sym || !strtab || !symtab || strtab <= symtab) return 1;
        uint64_t nsym = (strtab - symtab) / 24, off = ip - page, best = 0, bestsize = 0;
        uint32_t bestname = 0;
        for (uint64_t i = 1; i < nsym && i < 200000; i++) {
            uint8_t e[24];
            if (prof_rd(p, symtab + i * 24, e, 24)) break;
            uint32_t nm; uint64_t val, size;
            memcpy(&nm, e, 4); memcpy(&val, e + 8, 8); memcpy(&size, e + 16, 8);
            if ((e[4] & 0xF) != 2 || !val || val > off || val < best) continue;   /* (functions only) */
            best = val; bestsize = size; bestname = nm;
        }
        char fn[80];
        if (best && !prof_str(p, strtab + bestname, fn, sizeof(fn))) {
            ksnprintf(sym, (size_t)scap, "%s%s", off < best + bestsize ? "" : "~", fn);
            *symoff = (uint32_t)(off - best);
        }
        return 1;
    }
    return 0;
}

/* the library at or under ip: 1 found ([*base, *base + *span), its name);
 * 2 the nearest one under ip ends below it (*base: its end); 0 none */
static int prof_elf_span(app_proc_t* p, uintptr_t ip, uintptr_t* base, char* name, int cap, uint64_t* span) {
    uint32_t so = 0;
    g_elf_span = 0; g_elf_page = 0;
    if (prof_elf_at(p, ip, base, name, cap, NULL, 0, &so)) { *span = g_elf_span; return 1; }
    if (g_elf_page && g_elf_span) { *base = g_elf_page + g_elf_span; return 2; }
    return 0;
}

/* what was found where (prof): one look-up a library or a stretch of JIT
 * code, not one a sample - each walks the app's page tables */
typedef struct { uint32_t seq; uintptr_t lo, hi, base; int kind; char name[64]; } prof_range_t;
#define PROF_RANGES 256
static prof_range_t g_pr[PROF_RANGES];
static int g_npr, g_pr_next;
void app_prof_reset(void) { g_npr = 0; g_pr_next = 0; }
static prof_range_t* pr_find(app_proc_t* p, uintptr_t ip) {
    for (int i = 0; i < g_npr; i++)
        if (g_pr[i].seq == (uint32_t)p->seq && ip >= g_pr[i].lo && ip < g_pr[i].hi) return &g_pr[i];
    return NULL;
}
static prof_range_t* pr_add(app_proc_t* p, uintptr_t lo, uintptr_t hi, uintptr_t base, int kind, const char* name) {
    prof_range_t* r = &g_pr[g_npr < PROF_RANGES ? g_npr++ : (g_pr_next++ % PROF_RANGES)];
    r->seq = (uint32_t)p->seq; r->lo = lo; r->hi = hi; r->base = base; r->kind = kind;
    kstrlcpy(r->name, name, sizeof(r->name));
    return r;
}
/* the range ip is in: a library (2: [base, end)), or no library (3), 0 unknown */
static prof_range_t* pr_lookup(app_proc_t* p, uintptr_t ip) {
    prof_range_t* r = pr_find(p, ip);
    if (r) return r;
    uintptr_t base = 0;
    uint32_t so = 0;
    char name[64];
    uint64_t span = 0;
    int k = prof_elf_span(p, ip, &base, name, sizeof(name), &span);
    if (k == 1) return pr_add(p, base, base + span, base, 2, name);
    uint8_t one;
    if (prof_rd(p, ip, &one, 1)) return NULL;
    (void)so;
    /* no library under it: this 1 MB of it is generated code (JIT) - a
     * library starting inside it would have been found going down */
    uintptr_t lo = ip & ~(uintptr_t)0xFFFFF;
    if (k == 2 && base > lo) lo = base;            /* (just past a library's end) */
    return pr_add(p, lo, (ip | 0xFFFFF) + 1, 0, 3, "JIT / generated code (no library)");
}

/* where ip is in the app task pid runs: "libOSMesa.so+0x1234 (fn+0x10)",
 * "java+0x99", "JIT / generated code"; a group key (one line a function) */
uint64_t app_prof_where(int pid, uintptr_t ip, char* out, int cap) {
    if (pid < 0 || pid >= TASK_MAX || !g_pid_app[pid]) { kstrlcpy(out, "?", (size_t)cap); return 0; }
    app_proc_t* p = &g_procs[g_pid_app[pid] - 1];
    if (!p->used || !p->mem || !p->us) { kstrlcpy(out, "(ended)", (size_t)cap); return 1; }
    if (ip >= p->code_lo && ip < p->code_hi) {
        ksnprintf(out, (size_t)cap, "%s+0x%lx", p->name, (unsigned long)(ip - p->base));
        return 0x1000000000000ull | ((ip - p->base) & ~(uintptr_t)0xFF);
    }
    uintptr_t base = 0;
    char name[64], sym[96];
    uint32_t so = 0;
    if (prof_elf_at(p, ip, &base, name, sizeof(name), sym, sizeof(sym), &so)) {
        if (sym[0]) ksnprintf(out, (size_t)cap, "%s (%s+0x%x)", name, sym, so);
        else ksnprintf(out, (size_t)cap, "%s+0x%lx", name, (unsigned long)(ip - base));
        return sym[0] ? (uint64_t)(ip - so) : (uint64_t)(ip & ~(uintptr_t)0xFF);
    }
    uint8_t one;
    kstrlcpy(out, !prof_rd(p, ip, &one, 1) ? "JIT / generated code (no library)" : "?", (size_t)cap);
    return 2;
}
/* which code ip is (prof): 1 the app's own binary (name = the app, *off from
 * its load address), 2 a library (name = its DT_SONAME), 3 code of no
 * library (JIT), 0 unknown */
int app_prof_lib(int pid, uintptr_t ip, char* name, int cap, uint64_t* off) {
    if (pid < 0 || pid >= TASK_MAX || !g_pid_app[pid]) return 0;
    app_proc_t* p = &g_procs[g_pid_app[pid] - 1];
    if (!p->used || !p->mem || !p->us) return 0;
    if (ip >= p->code_lo && ip < p->code_hi) {
        kstrlcpy(name, p->exe[0] ? p->exe : p->name, (size_t)cap);    /* (a path: prof reads its symbols there) */
        *off = ip - p->base;
        return 1;
    }
    prof_range_t* r = pr_lookup(p, ip);
    if (!r) return 0;
    if (r->kind == 2) { kstrlcpy(name, r->name, (size_t)cap); *off = ip - r->base; return 2; }
    return 3;
}
#else
/* (the 32-bit kernel: apps in ring 0 without the system call table) */
int app_prof_lib(int pid, uintptr_t ip, char* name, int cap, uint64_t* off) { (void)pid; (void)ip; (void)name; (void)cap; (void)off; return 0; }
int app_prof_insys(int pid) { (void)pid; return 0; }
void app_prof_reset(void) {}
const char* app_prof_sysname(int code) { (void)code; return "?"; }
const char* app_prof_syscall(int pid) { (void)pid; return NULL; }
const char* app_prof_name(int pid) { (void)pid; return NULL; }
uint64_t app_prof_where(int pid, uintptr_t ip, char* out, int cap) { (void)pid; (void)ip; kstrlcpy(out, "app", (size_t)cap); return 0; }
#endif

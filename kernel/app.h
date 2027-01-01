/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef APP_H
#define APP_H

#include "types.h"

/*
 * Apps built with the Banana OS SDK (sdk/): position-independent ELF
 * executables that call the system through the table in
 * sdk/include/banana_api.h. kernel/pkg.c installs them from .bpk
 * packages into /apps/<name>/.
 *
 * An app runs on its own 1 MiB stack, with guard pages under it. On the
 * 64-bit kernel it runs in ring 3, in an address space of its own
 * (kernel/uspace.c) where only its memory (kernel/umem.c) is open to it,
 * and calls the system through the syscall instruction (int 0x80 where the
 * processor has none; both end in app_syscall); the 32-bit kernel
 * runs it in ring 0. A CPU exception while it runs stops just the app
 * (app_fault), and everything it allocated, opened or put on screen is
 * released when it exits.
 */

#define APP_MAX 96      /* processes (apps) at once, zombies included */

/* resource limits (getrlimit, setrlimit): Linux's numbers */
enum { LIM_CPU, LIM_FSIZE, LIM_DATA, LIM_STACK, LIM_CORE, LIM_RSS, LIM_NPROC, LIM_NOFILE, LIM_MEMLOCK, LIM_AS, LIM_LOCKS,
       LIM_SIGPENDING, LIM_MSGQUEUE, LIM_NICE, LIM_RTPRIO, LIM_RTTIME, LIM_N };
#define LIM_NONE (~0ull)

/* runs the app at path (an ELF file) in the calling task - a shell's -
 * and returns its exit code once it ends; -1 with err if it cannot start */
int  app_exec(const char* path, int argc, char** argv, char* err, int ecap);

/* starts it in a task of its own (desktop apps); 0, or -1 with err */
int  app_spawn(const char* path, int argc, char** argv, char* err, int ecap);
int  app_cur_daemon(void);   /* the caller is init, a service or a child of one */
int  app_cur_exe(char* out, int cap);   /* the calling program's file; 0: the kernel itself calls */
/* init, process 1 (kernel/svc.c): its slot, or -1; a signal to it; is there a process pid */
int  app_spawn_init(const char* path, int argc, char** argv, char* err, int ecap);
int  app_signal_init(int sig);
/* the number /proc/PID/fd gives an open description that has no file: socket:[N] */
uint32_t app_file_number(const void* kfile);
int  app_pid_alive(int pid);
/* the slot's process number, -1 when it ended (a slot is used again: compare it) */
int  app_seq(int id);
uint32_t app_started_ms(int id);   /* when its program started (0: no process) */

#ifdef __x86_64__
/* the kernel's own terminals (kernel/vcons.c, SSH sessions): path started
 * as a session leader on pty t (envp NULL: the default environment) - its
 * pid, or -1 with err; whether pid still runs; keys typed into t (^C:
 * SIGINT...); t's size changed (SIGWINCH); the master let go (SIGHUP) */
struct pty;
int  app_spawn_tty(const char* path, int argc, char** argv, char** envp, struct pty* t, char* err, int ecap);
/* (64-bit) from a call that waits: the app's window painted, Ctrl+C and its end
 * noticed - then it does not come back */
void app_breathe(void);
int  app_cur_terminal(void);                    /* 1: the app has a terminal */
int  app_ending(void);                          /* 1: it ends once the call comes back (killed, Ctrl+C) */
int  app_alive(int pid);
void app_end_pid(int pid);              /* it is ended the next time it calls the system */
#define DESKTOP_APP_DIR "/apps/desktop/"              /* the desktop's program: the only one that opens /dev/screen */
int  app_spawn_desktop(uint32_t uid, const char* path, char* err, int ecap);   /* its process number, -1 */
struct kshm;
uintptr_t app_map_shared(struct kshm* s, uint64_t len);   /* into the calling program's memory: where, or 0 */
int  app_exit_code(int pid);            /* (one that ended lately: its exit code, -1) */
long app_pty_type(struct pty* t, const uint8_t* buf, unsigned long n);
void app_pty_resize(struct pty* t, int cols, int rows);
void app_pty_close(struct pty* t);
#endif

/* Kernel-only restricted browser workers. Return app ID, never a capability
 * accepted from user space. Unsupported on the unprotected 32-bit kernel. */
int app_spawn_web_worker(const char* path, char* err, int cap);
/* a Driver Kit module's host (drivers/drvhost.c, 64-bit): the app's id */
int app_spawn_driver(const char* host, const char* path, const char* name, int mod, char* err, int ecap);
/* (in the host's system call) its memory: a buffer of its own, pages at their
 * physical address, a device range mapped uncached, an address's physical
 * one, the driver's image loaded */
int       app_driver_user_ok(const void* p, size_t n, int write);
void*     app_driver_pages(size_t size);
int       app_driver_dma_ok(const void* p, size_t n);
uintptr_t app_driver_map_phys(uint64_t phys, uint64_t size);
uint64_t  app_driver_va_phys(uintptr_t va);
int       app_driver_load_image(const char* path, uintptr_t* entry, char* err, int ecap);
int app_spawn_gpu_worker(const char* path, char* err, int cap);   /* + Mesa's files and the GPU */
uint32_t app_web_generation(int id);
uint32_t app_web_memory(int id, uint32_t generation);
void app_web_end_note(int id, uint32_t generation, char* out, int cap);  /* exit code, pool (the log) */
int app_web_stop_reason(int id, uint32_t generation); /* 1: CPU, 2: wall; 0: unknown */
int app_web_alive(int id, uint32_t generation);
int app_user_rw(const void* ptr, size_t n);     /* 64-bit: ... is the calling program's, may be written to, and is there now (app_user_ok: only that it is its own) */
int app_web_kill(int id, uint32_t generation);
void app_web_budget(int id, uint32_t generation, uint32_t wall_ms, uint32_t cpu_ms);

/* running apps (Task Manager) */
typedef struct {
    int      id;
    char     name[32];
    int      pid;
    int      desktop;      /* started from the desktop (its own task) */
    uint32_t mem;          /* bytes it allocated */
    int      threads;      /* its main thread + the ones it started */
} app_info_t;
int  app_snapshot(app_info_t* out, int max);
const char* app_name_of(int id);   /* app slot id's name; "": none there */
/* stops app id the next time it calls the system (its windows close) */
int  app_kill(int id);
/* the user an app runs as (its effective uid), -1 if there is no such app */
int  app_uid(int id);

/* kernel/idt.c: CPU exception `vector` in the current task; if an app is
 * running there it is stopped (this does not return), else it returns */
void app_fault(uint32_t vector, uint32_t err, uintptr_t ip, uintptr_t addr);
/* kernel/idt.c, every page fault: 1 if it was a page of the running app's
 * mmap region touched for the first time (now there: the access goes on) */
int  app_vm_fault(uintptr_t addr, uint32_t err, int from_user, int ints_on);

/* kernel/idt.c: a hardware interrupt came at ip, from ring 3 or not
 * (time-slices app code) */
void app_preempt(uintptr_t ip, int from_user, void* regs);
/* another core said to look (an IPI, app code interrupted): signals sent to it, its end */
void app_told(uintptr_t ip, void* regs);
/* kernel/idt.c, a CPU exception in app code (ring 3): 1 if it went to the
 * app's signal handler (the CPU resumes there), 0 if the app must stop */
int  app_signal_fault(void* regs);

/* memory of app `owner` - what it may write to (its windows' pictures,
 * kernel/winsrv.c); kernel memory on neither */
void* app_mem_alloc(int owner, size_t size);
void  app_mem_free(int owner, void* ptr);

/* kernel/task.c: the kernel stack task pid left to run app code (0 if it
 * is not running any) - a fault on another core is handled below it */
uintptr_t app_fault_stack(int pid);

/* running apps, for `pkg ps` */
void app_list(void);
int  app_count(void);
/* a console app runs in the terminal that has the keyboard (it takes the F-keys) */
int  app_console_focused(void);
/* loads a position-independent ELF (an app or a driver module) into the
 * kernel's memory: 0 with *raw (its allocation) and *entry, or -1 with err */
int  app_load_image(const uint8_t* f, uint32_t size, uint8_t** raw, uintptr_t* entry, char* err, int ecap);

/* the terminal session of the system command running now (elevate.h's key) */
uint32_t app_kcmd_session(void);
/* every process of that user is ended (Switch user); how many */
int app_end_user(uint32_t uid);
struct pty;
/* app_spawn_tty, as user uid (an SSH login) */
int app_spawn_tty_as(uint32_t uid, const char* path, int argc, char** argv, char** envp, struct pty* t, char* err, int ecap);

/* programs' code no process has run for idle_ms gives its pages back
 * (64-bit; kernel/app.c, fs_trim and the heap's reclaim): bytes freed */
uint32_t app_code_trim(uint32_t idle_ms);
/* the programs' shared pages: those in memory that is being emptied, out of it (uvm_compact) */
void     app_code_move(void);

/* the calling process is root, or its user (asked on the desktop: kernel/elevate.c) lets it do that */
int app_may_administer(const char* what);
/* 1: programs are at another place in memory each time they start (64-bit; `noaslr` turns it off) */
int app_aslr(void);
#ifdef __x86_64__
/* the calling process: its user, and a number no other one ever has */
uint32_t app_caller_uid(void);
int app_keeps(uint32_t what);      /* may the calling program still do this (BANANA_KEEP_*; kernel/confined.h)? */
int app_caller_seq(void);
/* a line of the system's shell, run with the calling process's rights: its status, what it wrote in out */
int app_kcmd_text(const char* line, char* out, uint32_t cap);
#endif

#endif

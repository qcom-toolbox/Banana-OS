/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef PROCFS_H
#define PROCFS_H
/* /proc, as Linux has it, made when it is read (kernel/procfs.c): cpuinfo,
 * meminfo, stat, uptime, loadavg, version, mounts, filesystems, cmdline,
 * swaps, sys/kernel/..., self and one folder a process (stat, status,
 * cmdline, comm, statm, exe). Apps open it through kernel/app.c; nothing of
 * it is a file of fs/fs.c (only the empty folder /proc, so that cd and
 * Files find it). /sys/devices/system/cpu is real files, written at the
 * start (procfs_boot). */
#include "types.h"
#include "../sdk/include/banana_api.h"

void procfs_boot(void);

/* a process, as /proc/<pid> shows it (kernel/app.c fills them) */
typedef struct {
    banana_procinfo_t i;
    uint32_t ruid, euid, rgid, egid;
    char     exe[128];
    int      nice;                  /* -20 .. 19 */
    uint64_t sigblk, sigign, sigcgt; /* the main thread's mask; the ignored, caught signals */
    uint32_t umask;
    int      confined;             /* it gave up rights (kernel/confined.h) */
    uint64_t kids_us;               /* processor time of its children that ended (i.cpu_ms: its own) */
} procfs_proc_t;
/* processor times in us: process pid's, its children's (ended and waited
 * for), the calling thread's if it is one of its own; 0: no such process */
int  app_cpu_times(int pid, uint64_t* own, uint64_t* kids, uint64_t* thread);
/* the first open descriptor of process pid from fd on, and what it is in
 * out (a path, "pipe:[N]"...); -1: no more, -13: not for who asks to see */
int  app_fd_next(int pid, int fd, char* out, int cap);
/* apath is /proc/PID/fd/N (*fd: N) or /proc/PID/fd (-1): PID, else 0 */
int  procfs_fd(const char* apath, int* fd);
int  procfs_maps(const char* apath);           /* /proc/PID/maps: PID, else 0 */
char* app_proc_maps(int pid, int* len);        /* (kernel/app.c: its memory's ranges, as Linux lists them) */
int  app_proc_limit(int pid, int res, uint64_t out[2]); /* (its resource limit: now, at most; 0: no such process) */
int  app_proc_cwd(int pid, char* out, int cap); /* (its current folder: 0; -1; -13: not the asker's to see) */
int  procfs_environ(const char* apath);        /* /proc/PID/environ: PID, else 0 */
char* app_proc_strings(int pid, int env, int* len);     /* (kernel/app.c: its arguments, its environment) */
int  app_proc_snapshot(procfs_proc_t* out, int max);   /* how many */
/* app system calls counted by where they ran: a table as text (/proc/syscalls, kernel/app.c) */
int app_syscall_stats(char* out, int cap);
int  app_current_pid(void);                            /* the calling process's (0: none) */

/* path (absolute or from the current folder) is in /proc: its absolute,
 * clean form in out (1), else 0 */
int  procfs_path(const char* path, char* out, int cap);
/* what is there (an absolute /proc path): 0 nothing (ENOENT), 1 a file,
 * 2 a folder, 3 a link (self, exe) */
int  procfs_kind(const char* apath);
/* a file's text, made now (kmalloc'd, *len bytes); NULL if none */
char* procfs_read(const char* apath, uint32_t* len);
/* a file root may write orders to (/proc/net/firewall...): one a write;
 * n, or -errno. Who may is checked when it is opened (kernel/app.c) - but
 * for the writable ones that say 2: anyone, each order is looked at. */
#define PROCFS_ORDER 1023u                 /* (the longest: deskctl's, with paths; the others take 255) */
int  procfs_writable(const char* apath);
long procfs_write(const char* apath, const char* buf, uint32_t n);
/* a folder's index-th entry: 1 (name, is_dir), 0 past the end */
int  procfs_entry(const char* apath, int index, char* name, int cap, int* is_dir);
/* a link's target (self -> 42, exe -> the program): its length, -1 */
int  procfs_link(const char* apath, char* out, int cap);
/* /proc/P...'s owner: the process's user and group (0 elsewhere) */
void procfs_owner(const char* apath, uint32_t* uid, uint32_t* gid);

#endif

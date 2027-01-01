/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef KFILE_H
#define KFILE_H

#include "types.h"

/*
 * Open file descriptions (Unix's "open files"): what a process's file
 * descriptors point at. dup and fork make more descriptors for the same
 * description - they share its position and status flags - and it is
 * closed when the last one goes. kernel/app.c keeps each process's table
 * of descriptors (with their close-on-exec flag) and does the I/O on the
 * kinds below; this file has the descriptions and the kernel's pipes.
 *
 * Pipes and socket pairs live here, in the kernel, so the two ends can
 * be in different processes (a shell's pipelines): 64 KiB each way, a
 * write of up to PIPE_BUF (4096) bytes never mixed with another's.
 */

#define KF_FILE 1          /* a file of fs/fs.c */
#define KF_SOCK 2          /* a socket (kernel/usock.c) */
#define KF_PIPE 3          /* an end of a pipe, or of a socket pair (both ways) */
#define KF_CONS 4          /* the text terminal the process was started on (kernel/app.c) */
#define KF_PTM  5          /* a pseudo-terminal's master (/dev/ptmx: kernel/pty.c) */
#define KF_PTS  6          /* ... its slave (/dev/pts/N, /dev/tty) */
#define KF_DEV  7          /* /dev/null, zero, full, random, urandom (dev: which) */
#define KF_DIR  8          /* a folder (open of one: its path - openat, fchdir, fdopendir) */
#define KF_SHM  10         /* a memory file (memfd_create: kernel/kshm.c) - shm, pos */
#define KF_PHONE 11        /* a phone's adb or fastboot interface (/dev/usb/androidN: usb/adbdev.c) - dev: its handle */
#define KF_DHCP 12         /* what the DHCP client reads and writes (/dev/dhcp: net/dhcpdev.c) */
#define KF_REPO 13         /* what the package repositories' program reads and writes (/dev/repo: kernel/repodev.c) */
#define KF_FETCH 14        /* what the web requests' program reads and writes (/dev/fetch, /dev/fetch/N: net/fetchdev.c) - dev: which */
#define KF_SCREEN 15       /* the screen, the desktop's program's (/dev/screen: kernel/screendev.c) */
#define KF_UNIX 16         /* an AF_UNIX socket not connected yet (kernel/kunix.c); connected, it is a KF_PIPE */
#define KF_WEB  17         /* what the web engine's program reads and writes (/dev/webhost, /dev/webhost/UID: kernel/webdev.c) - dev: which */
#define KF_MQ   18         /* a message queue (mq_open: kernel/ipc.c) */
#define KF_MEM  9          /* a text made when opened: a /proc file (kernel/procfs.c) - mem, mem_len, pos */

#define KF_DEV_NULL   1
#define KF_DEV_ZERO   2
#define KF_DEV_FULL   3
#define KF_DEV_RANDOM 4
#define KF_DEV_DISK   16   /* + n: a whole drive, read from its beginning on, whole sectors (root only) -
                            * blockdev_get(n); n = BLOCKDEV_MAX: the installed system's. pos: the next sector */

/* status flags (BANANA_O_READ / WRITE / APPEND are the same bits) */
#define KF_READ     0x01
#define KF_WRITE    0x02
#define KF_APPEND   0x10
#define KF_NONBLOCK 0x800  /* (Linux's O_NONBLOCK) */
#define KF_O_PATH   0x200000   /* open() only (Linux's O_PATH): the name, not what is behind it */

/* poll events (Linux's numbers) */
#define KF_POLLIN   0x001
#define KF_POLLOUT  0x004
#define KF_POLLERR  0x008
#define KF_POLLHUP  0x010
#define KF_POLLRDHUP 0x2000
#define KF_POLLNVAL 0x020

#define KPIPE_SIZE  65536
#define KPIPE_ATOMIC 4096

struct usock;
struct pty;
struct kunix;
struct kuname;
typedef struct kpipe kpipe_t;
typedef struct kpair kpair_t;

/* who is at a socket's other end (SO_PEERCRED: struct ucred) */
typedef struct { int pid; uint32_t uid, gid; } kucred_t;

typedef struct kfile {
    int           type;
    volatile int  refs;
    int           flags;           /* KF_READ ... KF_NONBLOCK */
    uint32_t      pos;             /* KF_FILE */
    uint64_t      sector;          /* KF_DEV, a whole drive: the one the next read starts at */
    int           pos_task;        /* ... the task that reads or writes there now + 1: the others who have it wait (kernel/app.c) */
    int           fidx;            /* KF_FILE: fs/fs.c's index, pinned while open */
    struct usock* sock;            /* KF_SOCK */
    kpipe_t*      in;              /* KF_PIPE: what reads take from */
    kpipe_t*      out;             /* ... and writes put in (NULL: a pipe's read end) */
    int           is_sock;         /* KF_PIPE: a socket pair's end (shutdown, S_IFSOCK) */
    kpair_t*      pair;            /* KF_PIPE: the lock both ends share (kernel/kfile.c) */
    struct pty*   pty;             /* KF_PTM, KF_PTS */
    int           dev;             /* KF_DEV: KF_DEV_* */
    char*         path;            /* KF_DIR, KF_MEM open for writing: its absolute path (kmalloc'd) */
    char*         mem;             /* KF_MEM: its text; KF_DIR: its entries, as they were when it was first read (kmalloc'd) */
    uint32_t      mem_len;
    struct kshm*  shm;             /* KF_SHM */
    struct kunix* ux;              /* KF_UNIX */
    struct kmq*   mq;              /* KF_MQ */
    kucred_t      peer;            /* a socket pair's end: who has the other (made it, connected, listened) */
    struct kuname* self_name, * peer_name;   /* ... and the two ends' addresses, NULL: none */
    struct kfifo* fifo;            /* KF_PIPE: the named pipe it was opened from, NULL: none */
    uint32_t      seen;            /* ... how often its other side had been opened by then */
    volatile int  locks;           /* it took a file lock (kernel/filelock.h): its last close drops them */
    uint32_t      tmo[2];          /* an AF_UNIX socket: ms a call waits to read [0], to write [1] (SO_RCVTIMEO, SO_SNDTIMEO); 0 for ever */
} kfile_t;

kfile_t* kfile_new(int type, int flags);       /* one reference; NULL if out of memory */
kfile_t* kfile_ref(kfile_t* f);                /* another reference (f) */
void     kfile_put(kfile_t* f);                /* drops one; the last closes it */
/* who is told when a pty's master closed (kernel/app.c: SIGHUP to its session) */
void     kfile_set_pty_hook(void (*fn)(struct pty* t));
int      kfile_count(void);                    /* descriptions open (tests) */

/* a pipe: r reads what w writes; 0, or -errno */
int  kfile_pipe(kfile_t** r, kfile_t** w, int flags);
/* a connected pair of stream sockets (AF_UNIX socketpair); 0, or -errno */
int  kfile_socketpair(kfile_t** a, kfile_t** b, int flags);
/* Named pipes (mkfifo; the file: fs_mkfifo). kfifo_open: file fidx opened
 * (flags KF_READ, KF_WRITE, KF_NONBLOCK) - everyone who has it open shares one
 * pipe, made for the first and gone with the last, and what was in it; 0, or
 * -errno (-6 ENXIO: KF_NONBLOCK, to write only, and no reader). Without
 * KF_NONBLOCK the open is over when kfifo_met says so: the other side is
 * open, or was meanwhile. kfifo_file: its file (fs/fs.c's index; it may be
 * a deleted one).
 * On the boot core only (reads and writes are a pipe's: on any). */
int  kfifo_open(int fidx, int flags, kfile_t** out);
int  kfifo_met(kfile_t* f);
int  kfifo_file(const kfile_t* f);
/* f, a KF_UNIX, connected: it becomes the end of a pair that a is (a's one
 * reference is the caller's; a is no more) */
void kfile_become(kfile_t* f, kfile_t* a);

/* descriptors passed along a socket pair (SCM_RIGHTS): at most KFD_MAX a
 * message. A batch goes with the first byte of the write that carried it; a
 * read stops before the next batch's byte, so two batches never come
 * together. kpipe_write_fds takes the caller's references to files[] only
 * when it returns > 0. kpipe_read_fds gives up to cap of a batch at the
 * start of what it reads (*nf; references for the caller), and *trunc = 1
 * if there were more (closed: Linux's MSG_CTRUNC); a plain kpipe_read over
 * a batch closes its descriptors, as Linux does. */
#define KFD_MAX 32
long kpipe_write_fds(kfile_t* f, const void* buf, unsigned long n, kfile_t** files, int nf);
/* a read on another core (interrupts off): as kpipe_read, but -1000 when
 * descriptors come with its first byte - the boot core reads that */
/* as much as n bytes of what a read would give, left there (MSG_PEEK) */
long kpipe_peek(kfile_t* f, void* buf, unsigned long n);
long kpipe_read_now(kfile_t* f, void* buf, unsigned long n);
long kpipe_read_fds(kfile_t* f, void* buf, unsigned long n, kfile_t** files, int cap, int* nf, int* trunc);

/* I/O on a KF_PIPE. They never wait: bytes moved, 0 at the end (read: no
 * writer left and nothing there), -11 (EAGAIN) when it would have to wait,
 * -32 (EPIPE) writing with no reader left. A write either goes in whole
 * (n <= KPIPE_ATOMIC and room for it) or moves what fits. */
long kpipe_read(kfile_t* f, void* buf, unsigned long n);
long kpipe_write(kfile_t* f, const void* buf, unsigned long n);
long kpipe_write_all_now(kfile_t* f, const void* buf, unsigned long n);   /* all or nothing (-11; -12: no buffer yet, kpipe_write makes it) */
int  kpipe_park(uint32_t gen, int timeout_ms);   /* another core: sleep there until a pipe changes (task_park) */
int  kpipe_poll(kfile_t* f, int events);       /* KF_POLL* ready now */
int  kpipe_nread(kfile_t* f);                  /* FIONREAD */
int  kpipe_shutdown(kfile_t* f, int how);      /* socket pair: SHUT_RD 0, WR 1, RDWR 2 */
/* waits (up to ms) until f may be ready for events: the other end did
 * something, or the time is over. The caller checks again. */
void kpipe_wait(kfile_t* f, int events, uint32_t ms);
/* a pipe changed: whoever waits on it in kpipe_wait / poll wakes up */
uint32_t kpipe_generation(void);
/* something a waiter may want changed (a pty: kernel/pty.c) - wakes them all */
void kfile_changed(void);
/* sleeps up to ms unless a pipe changed since generation gen */
void kpipe_sleep(uint32_t gen, uint32_t ms);

void kfile_tests(void (*report)(const char*, int, const char*));

#endif

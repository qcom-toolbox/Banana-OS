/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "screendev.h"
#include "kfile.h"
#include "ipc.h"
#include "filelock.h"
#include "../usb/adbdev.h"
#include "../net/dhcpdev.h"
#include "repodev.h"
#include "webdev.h"
#include "../net/fetchdev.h"
#include "kheap.h"
#include "kstring.h"
#include "fs.h"
#include "usock.h"
#include "smp.h"
#include "task.h"
#include "spinlock.h"
#include "pty.h"
#include "kshm.h"
#include "kunix.h"
#include "ubuf.h"
#include "uaccess.h"

/* one direction of a pipe or socket pair: a ring of KPIPE_SIZE bytes */
typedef struct kfds {              /* descriptors in flight (a socket pair: SCM_RIGHTS) */
    struct kfds* next;
    uint64_t     at;               /* the byte they go with (counted from the start) */
    int          n;
    kfile_t*     f[KFD_MAX];
} kfds_t;

struct kpipe {
    uint8_t* buf;                  /* made on the first write */
    uint32_t head, len;
    int      readers, writers;     /* descriptions reading / writing it */
    uint64_t wtot, rtot;           /* bytes ever written, read (where a batch of descriptors is) */
    kfds_t*  fds, * fds_last;      /* batches still to be read, in order */
};

/* closes what a list of batches held (no lock held: a pipe's own lock may be taken) */
static void fds_put(kfds_t* b) {
    while (b) {
        kfds_t* nx = b->next;
        for (int i = 0; i < b->n; i++) kfile_put(b->f[i]);
        kfree(b);
        b = nx;
    }
}

/* a pipe's (or socket pair's) lock, shared by its two ends and both
 * directions: one pipe's reads and writes never wait for another's. (The
 * waiters still share g_gen below: a park on the pair's own generation
 * was tried - ping-pong round trips 245 -> 305 us at 2 CPUs, docs/SMP.md.)
 * It holds both directions too (one allocation for a pipe: kfile_pipe
 * is a call apps make often) and goes with the last of its two ends. */
struct kpair {
    spinlock_t        lock;
    volatile int      ends;
    int               pad[2];
    struct kpipe      dir[2];      /* [0]: the pipe; [1]: a socket pair's other way */
};                                 /* (64 bytes on x86-64: two pairs' locks rarely share a line) */

static volatile uint32_t g_gen;    /* bumped by every change: waiters look again */
static volatile int g_open;

#define WAITERS 64
static volatile int g_waiter[WAITERS];   /* tasks in kpipe_wait (pid + 1) */

static volatile int g_parked;      /* app threads parked on g_gen, on other cores (kpipe_park) */

static void changed(void) {
    /* (a locked add: the read of g_parked below cannot pass it - a thread
     * parking now either sees the new number or is seen) */
    __sync_fetch_and_add(&g_gen, 1);
    for (int i = 0; i < WAITERS; i++) {
        int w = g_waiter[i];
        if (w) task_wake(w - 1);
    }
    if (g_parked) task_unpark((volatile int*)&g_gen, -1, 0);
}

/* an app thread on another core waits for the next change (gen: what
 * kpipe_generation said before it looked): task_park's result, -1 not here */
int kpipe_park(uint32_t gen, int timeout_ms) {
    __sync_fetch_and_add(&g_parked, 1);
    int rc = task_park((volatile int*)&g_gen, (volatile int*)&g_gen, -1, (int)gen, timeout_ms);
    __sync_fetch_and_sub(&g_parked, 1);
    return rc;
}

uint32_t kpipe_generation(void) { return g_gen; }


void kfile_changed(void) { changed(); }

static void (*g_pty_hook)(struct pty* t);
void kfile_set_pty_hook(void (*fn)(struct pty* t)) { g_pty_hook = fn; }

kfile_t* kfile_new(int type, int flags) {
    kfile_t* f = (kfile_t*)kmalloc(sizeof(kfile_t));
    if (!f) return NULL;
    memset(f, 0, sizeof(*f));
    f->type = type;
    f->refs = 1;
    f->flags = flags;
    f->fidx = -1;
    __sync_fetch_and_add(&g_open, 1);
    return f;
}

kfile_t* kfile_ref(kfile_t* f) {
    if (f) __sync_fetch_and_add(&f->refs, 1);
    return f;
}

int kfile_count(void) { return g_open; }

/* an end lets go of its directions (lock held); a direction nobody holds
 * gives its ring back (the direction itself is the pair's). Descriptors
 * nobody can read any more go to *gone (closed after the lock: fds_put) */
static void drop_in(kfile_t* f, kfds_t** gone) {
    kpipe_t* p = f->in;
    if (!p) return;
    f->in = NULL;
    if (--p->readers <= 0) {
        if (p->fds) { p->fds_last->next = *gone; *gone = p->fds; p->fds = p->fds_last = NULL; }
        if (p->writers <= 0) { kfree(p->buf); p->buf = NULL; p->head = p->len = 0; }
    }
}
static void drop_out(kfile_t* f) {
    kpipe_t* p = f->out;
    if (!p) return;
    f->out = NULL;
    if (--p->writers <= 0 && p->readers <= 0) { kfree(p->buf); p->buf = NULL; p->head = p->len = 0; }
}

/* A named pipe while someone has it open: found by the mark its file has
 * (fs_socket_id), with a number no bound socket has. */
struct kfifo {
    struct kpair      pair;        /* (dir[0] is the pipe; ends: who has it open) */
    struct kfifo*     next;        /* in g_fifos, or g_fifo_old */
    uint32_t          id;
    int               fidx;
    uint32_t          opened[2];   /* how often it was opened to read, to write (the pair's lock) */
};
#define FIFO_MARK 0x80000000u
static struct kfifo* g_fifos;
static struct kfifo* g_fifo_old;   /* closed on another core: the file's mark goes at the next open */
static uint32_t      g_fifo_id;
static spinlock_t    g_fifo_lock;  /* the two lists, and every fifo's ends */

static void fifo_gone(struct kfifo* q) {
    fs_socket_gone(q->fidx, q->id);
    kfree(q);
}

static void fifo_put(struct kfifo* q) {
    uintptr_t fl = spin_lock_irq(&g_fifo_lock);
    int last = --q->pair.ends == 0;
    if (last) {
        struct kfifo** at = &g_fifos;
        while (*at != q) at = &(*at)->next;
        *at = q->next;
        if (cpu_id() != 0) { q->next = g_fifo_old; g_fifo_old = q; last = 0; }    /* (the file tables are the boot core's) */
    }
    spin_unlock_irq(&g_fifo_lock, fl);
    if (last) fifo_gone(q);
}

int kfifo_open(int fidx, int flags, kfile_t** out) {
    int rd = (flags & KF_READ) != 0, wr = (flags & KF_WRITE) != 0;
    uintptr_t fl = spin_lock_irq(&g_fifo_lock);
    struct kfifo* old = g_fifo_old;
    g_fifo_old = NULL;
    spin_unlock_irq(&g_fifo_lock, fl);
    while (old) { struct kfifo* nx = old->next; fifo_gone(old); old = nx; }

    kfile_t* f = kfile_new(KF_PIPE, flags);
    struct kfifo* n = (struct kfifo*)kmalloc(sizeof(*n));
    if (!f || !n) {
        if (f) __sync_fetch_and_sub(&g_open, 1);
        kfree(f); kfree(n);
        return -12;
    }
    memset(n, 0, sizeof(*n));
    uint32_t id = fs_socket_id(fidx);
    int rc = 0;
    fl = spin_lock_irq(&g_fifo_lock);
    struct kfifo* q = id ? g_fifos : NULL;
    while (q && q->id != id) q = q->next;
    int nobody = wr && !rd && (!q || q->pair.dir[0].readers <= 0);
    if (nobody && (flags & KF_NONBLOCK)) rc = -6;      /* ENXIO */
    else {
        if (!q) {
            q = n;
            n = NULL;
            q->id = FIFO_MARK | ++g_fifo_id;
            q->fidx = fidx;
            q->next = g_fifos;
            g_fifos = q;
        }
        kpipe_t* p = &q->pair.dir[0];
        q->pair.ends++;
        spin_lock(&q->pair.lock);
        /* (the other side open now counts as come after: once it closes, that is the end) */
        f->seen = q->opened[rd] - ((rd ? p->writers : p->readers) > 0);
        if (rd) { f->in = p; p->readers++; q->opened[0]++; }
        if (wr) { f->out = p; p->writers++; q->opened[1]++; }
        spin_unlock(&q->pair.lock);
        f->pair = &q->pair;
        f->fifo = q;
    }
    spin_unlock_irq(&g_fifo_lock, fl);
    if (rc) {
        __sync_fetch_and_sub(&g_open, 1);
        kfree(f);
    } else if (!n) fs_socket_mark(fidx, q->id);
    kfree(n);
    if (rc) return rc;
    changed();                                         /* (who waits for this side to come) */
    *out = f;
    return 0;
}

int kfifo_met(kfile_t* f) {
    if (f->in && f->out) return 1;
    uintptr_t fl = spin_lock_irq(&f->pair->lock);
    int r = f->fifo->opened[f->in != NULL] != f->seen;
    spin_unlock_irq(&f->pair->lock, fl);
    return r;
}

int kfifo_file(const kfile_t* f) {
    return f->fifo && fs_socket_id(f->fifo->fidx) == f->fifo->id ? f->fifo->fidx : -1;
}

void kfile_put(kfile_t* f) {
    if (!f) return;
    if (__sync_sub_and_fetch(&f->refs, 1) > 0) return;
    if (f->locks) flk_drop(f, FLK_ANY);
    switch (f->type) {
    case KF_FILE:
        if (f->fidx >= 0) fs_closed(f->fidx);
        break;
    case KF_SOCK:
        if (f->sock) usock_close_any(f->sock);      /* (another core: there, or netd) */
        break;
    case KF_PTM:
        if (!pty_master_ref(f->pty, -1) && g_pty_hook) g_pty_hook(f->pty);   /* (the last one: a hangup) */
        break;
    case KF_PTS:
        pty_slave_ref(f->pty, -1);
        break;
    case KF_DIR:
        kfree(f->path);
        kfree(f->mem);
        break;
#ifdef __x86_64__
    case KF_PHONE:
        adbdev_release(f->dev);
        break;
    case KF_DHCP:
        dhcpdev_close();
        break;
    case KF_REPO:
        repodev_close();
        break;
    case KF_FETCH:
        fetchdev_close(f->dev);
        break;
    case KF_SCREEN:
        screendev_close();
        break;
    case KF_WEB:
        webdev_close(f->dev);
        break;
    case KF_MQ:
        kmq_put(f->mq);
        break;
#endif
    case KF_MEM:
        kfree(f->mem);
        kfree(f->path);
        break;
#ifdef __x86_64__
    case KF_SHM:
        kshm_put(f->shm);
        break;
    case KF_UNIX:
        kunix_closed(f->ux);
        break;
#endif
    case KF_PIPE: {
        kpair_t* q = f->pair;
        kfds_t* gone = NULL;
        uintptr_t fl = spin_lock_irq(&q->lock);
        drop_in(f, &gone);
        drop_out(f);
        spin_unlock_irq(&q->lock, fl);
        fds_put(gone);
        changed();
        if (f->fifo) fifo_put(f->fifo);
        else if (__sync_sub_and_fetch(&q->ends, 1) == 0) kfree(q);
#ifdef __x86_64__
        kunix_name_put(f->self_name);
        kunix_name_put(f->peer_name);
#endif
        break;
    }
    }
    __sync_fetch_and_sub(&g_open, 1);
    kfree(f);
}

static int make_pair(kfile_t** a, kfile_t** b, int sock, int flags) {
    int nb = flags & KF_NONBLOCK;
    kfile_t* x = kfile_new(KF_PIPE, (sock ? KF_READ | KF_WRITE : KF_READ) | nb);
    kfile_t* y = kfile_new(KF_PIPE, (sock ? KF_READ | KF_WRITE : KF_WRITE) | nb);
    kpair_t* pr = (kpair_t*)kmalloc(sizeof(kpair_t));
    if (!x || !y || !pr) {
        kfree(x); kfree(y); kfree(pr);
        if (x) __sync_fetch_and_sub(&g_open, 1);
        if (y) __sync_fetch_and_sub(&g_open, 1);
        return -12;                                 /* ENOMEM */
    }
    memset(pr, 0, sizeof(*pr));
    pr->ends = 2;
    kpipe_t* p = &pr->dir[0], * q = sock ? &pr->dir[1] : NULL;
    x->pair = y->pair = pr;
    x->is_sock = y->is_sock = sock;
    x->in = p;  y->out = p;                         /* pipe: y writes, x reads */
    p->readers = p->writers = 1;
    if (sock) { y->in = q; x->out = q; q->readers = q->writers = 1; }
    *a = x;
    *b = y;
    return 0;
}

int kfile_pipe(kfile_t** r, kfile_t** w, int flags) { return make_pair(r, w, 0, flags); }
int kfile_socketpair(kfile_t** a, kfile_t** b, int flags) { return make_pair(a, b, 1, flags); }

void kfile_become(kfile_t* f, kfile_t* a) {
    f->in = a->in;
    f->out = a->out;
    f->pair = a->pair;
    f->is_sock = a->is_sock;
    f->peer = a->peer;
    f->self_name = a->self_name;
    f->peer_name = a->peer_name;
    f->ux = NULL;
    __sync_synchronize();                           /* (another thread may look at f: its type last) */
    f->type = KF_PIPE;
    __sync_fetch_and_sub(&g_open, 1);
    kfree(a);
}

/* (buf a program's: through memory of the kernel's, kernel/ubuf.h) */
static long pipe_read(kfile_t* f, void* buf, unsigned long n, kfile_t** files, int cap, int* nf, int* trunc, int here) {
    if (nf) *nf = 0;
    if (trunc) *trunc = 0;
    if (!f || f->type != KF_PIPE) return -9;           /* EBADF */
    uint8_t *k = NULL, *to = (uint8_t*)buf;
    uint32_t room = 0, take;
    uintptr_t fl;
    kpipe_t* p;
    for (;;) {
        fl = spin_lock_irq(&f->pair->lock);
        p = f->in;
        if (!p) { spin_unlock_irq(&f->pair->lock, fl); kfree(k); return f->is_sock ? 0 : -9; }   /* (shut down: the end) */
        if (!p->len) {
            int writers = p->writers;
            spin_unlock_irq(&f->pair->lock, fl);
            kfree(k);
            return writers ? (n ? -11 : 0) : 0;
        }
        take = p->len < n ? p->len : (uint32_t)n;
        if (!take || k || !ubuf_is(buf)) break;
        spin_unlock_irq(&f->pair->lock, fl);
        room = take;
        if (!(to = k = ubuf_alloc(&room, 1))) return -12;
    }
    if (k && take > room) take = room;
    kfds_t* got = NULL;
    int given = 0;
    if (take && p->fds && p->fds->at == p->rtot) {     /* a batch with this read's first byte */
        if (here) { spin_unlock_irq(&f->pair->lock, fl); kfree(k); return -1000; }
        got = p->fds;
        p->fds = got->next;
        if (!p->fds) p->fds_last = NULL;
        got->next = NULL;
        if (files) {
            given = got->n < cap ? got->n : (cap > 0 ? cap : 0);
            for (int i = 0; i < given; i++) files[i] = got->f[i];
        }
    }
    if (take && p->fds && p->fds->at < p->rtot + take) take = (uint32_t)(p->fds->at - p->rtot);
    p->rtot += take;
    uint32_t first = KPIPE_SIZE - p->head;
    if (first > take) first = take;
    user_copy(to, p->buf + p->head, first);             /* (the kernel's, or a program's that is always there) */
    if (take > first) user_copy(to + first, p->buf, take - first);
    p->head = (p->head + take) % KPIPE_SIZE;
    p->len -= take;
    spin_unlock_irq(&f->pair->lock, fl);
    if (got) {
        if (nf) *nf = given;
        if (trunc && given < got->n) *trunc = 1;
        for (int i = given; i < got->n; i++) kfile_put(got->f[i]);   /* (nobody asked for them: closed) */
        kfree(got);
    }
    changed();
    if (k) { user_copy(buf, k, take); kfree(k); }
    return (long)take;
}

long kpipe_peek(kfile_t* f, void* buf, unsigned long n) {
    if (!f || f->type != KF_PIPE) return -9;
    uint8_t* b = (uint8_t*)kmalloc(n < KPIPE_SIZE ? n + 1 : KPIPE_SIZE);     /* (buf is the program's: not touched under the lock) */
    if (!b) return -12;
    uintptr_t fl = spin_lock_irq(&f->pair->lock);
    kpipe_t* p = f->in;
    long r = !p ? (f->is_sock ? 0 : -9) : p->len ? 0 : p->writers && n ? -11 : 0;
    if (p && p->len) {
        uint32_t take = p->len < n ? p->len : (uint32_t)n, first = KPIPE_SIZE - p->head;
        if (first > take) first = take;
        memcpy(b, p->buf + p->head, first);
        if (take > first) memcpy(b + first, p->buf, take - first);
        r = (long)take;
    }
    spin_unlock_irq(&f->pair->lock, fl);
    if (r > 0) user_copy(buf, b, (size_t)r);
    kfree(b);
    return r;
}

long kpipe_read(kfile_t* f, void* buf, unsigned long n) { return pipe_read(f, buf, n, NULL, 0, NULL, NULL, 0); }
long kpipe_read_now(kfile_t* f, void* buf, unsigned long n) { return pipe_read(f, buf, n, NULL, 0, NULL, NULL, 1); }
long kpipe_read_fds(kfile_t* f, void* buf, unsigned long n, kfile_t** files, int cap, int* nf, int* trunc) {
    return pipe_read(f, buf, n, files, cap, nf, trunc, 0);
}

static long pipe_write(kfile_t* f, const void* buf, unsigned long n, kfds_t* b) {
    if (!f || f->type != KF_PIPE) return -9;
    if (!n) return 0;
    const uint8_t* from = (const uint8_t*)buf;
    uint8_t *k = NULL, *ring = NULL;                   /* (a program's bytes, copied: kernel/ubuf.h; the pipe's memory, made) */
    uint32_t have = 0, put;
    uintptr_t fl;
    kpipe_t* p;
    long rc = 0;
    for (;;) {
        fl = spin_lock_irq(&f->pair->lock);
        p = f->out;
        if (!p) rc = f->is_sock ? -32 : -9;
        else if (p->readers <= 0) rc = -32;                /* EPIPE */
        else if (!p->buf && ring) { p->buf = ring; ring = NULL; }
        if (rc) break;
        if (!p->buf) {
            spin_unlock_irq(&f->pair->lock, fl);
            if (!(ring = (uint8_t*)kmalloc(KPIPE_SIZE))) { kfree(k); return -12; }
            continue;
        }
        uint32_t room = KPIPE_SIZE - p->len;
        if (!room || (n <= KPIPE_ATOMIC && room < n)) { rc = -11; break; }
        put = room < n ? room : (uint32_t)n;
        if (k || !ubuf_is(buf)) break;
        spin_unlock_irq(&f->pair->lock, fl);
        have = put;
        if (!(k = ubuf_alloc(&have, n <= KPIPE_ATOMIC ? (uint32_t)n : 1))) { kfree(ring); return -12; }
        user_copy(k, buf, have);
        from = k;
    }
    if (rc) { spin_unlock_irq(&f->pair->lock, fl); kfree(ring); kfree(k); return rc; }
    if (k && put > have) put = have;
    uint32_t at = (p->head + p->len) % KPIPE_SIZE;
    uint32_t first = KPIPE_SIZE - at;
    if (first > put) first = put;
    user_copy(p->buf + at, from, first);
    if (put > first) user_copy(p->buf, from + first, put - first);
    p->len += put;
    if (b) {
        b->at = p->wtot;
        b->next = NULL;
        if (p->fds_last) p->fds_last->next = b; else p->fds = b;
        p->fds_last = b;
    }
    p->wtot += put;
    spin_unlock_irq(&f->pair->lock, fl);
    kfree(ring);
    kfree(k);
    changed();
    return (long)put;
}

long kpipe_write(kfile_t* f, const void* buf, unsigned long n) { return pipe_write(f, buf, n, NULL); }

long kpipe_write_fds(kfile_t* f, const void* buf, unsigned long n, kfile_t** files, int nf) {
    if (nf <= 0) return kpipe_write(f, buf, n);
    if (nf > KFD_MAX || !n) return -22;                 /* (a batch needs a byte to go with) */
    if (!f || f->type != KF_PIPE || !f->is_sock) return -9;
    kfds_t* b = (kfds_t*)kmalloc(sizeof(kfds_t));
    if (!b) return -12;
    b->n = nf;
    for (int i = 0; i < nf; i++) b->f[i] = files[i];
    long r = pipe_write(f, buf, n, b);
    if (r <= 0) kfree(b);                              /* (not sent: the caller keeps its references) */
    return r;
}

/* all n bytes, or nothing (-11: not that much room now; -32 no reader;
 * -9 not a write end) - for a write on another core, which must either be
 * done or leave everything as it was for the boot core. The ring must be
 * there already (no allocation), and buf the kernel's or always there. */
long kpipe_write_all_now(kfile_t* f, const void* buf, unsigned long n) {
    if (!f || f->type != KF_PIPE) return -9;
    if (!n) return 0;
    uintptr_t fl = spin_lock_irq(&f->pair->lock);
    kpipe_t* p = f->out;
    if (!p) { spin_unlock_irq(&f->pair->lock, fl); return f->is_sock ? -32 : -9; }
    if (p->readers <= 0) { spin_unlock_irq(&f->pair->lock, fl); return -32; }
    /* (no buffer yet: kpipe_write makes it - the caller goes there) */
    if (!p->buf) { spin_unlock_irq(&f->pair->lock, fl); return -12; }
    if (KPIPE_SIZE - p->len < n) { spin_unlock_irq(&f->pair->lock, fl); return -11; }
    uint32_t put = (uint32_t)n;
    uint32_t at = (p->head + p->len) % KPIPE_SIZE;
    uint32_t first = KPIPE_SIZE - at;
    if (first > put) first = put;
    memcpy(p->buf + at, buf, first);
    if (put > first) memcpy(p->buf, (const uint8_t*)buf + first, put - first);
    p->len += put;
    p->wtot += put;
    spin_unlock_irq(&f->pair->lock, fl);
    changed();
    return (long)put;
}

int kpipe_poll(kfile_t* f, int events) {
    if (!f || f->type != KF_PIPE) return KF_POLLNVAL;
    int r = 0;
    uintptr_t fl = spin_lock_irq(&f->pair->lock);
    kpipe_t* in = f->in, * out = f->out;
    if (f->is_sock) {                            /* (as Linux: POLLHUP, that both ways are over) */
        int in_over = !in || !in->writers, out_over = !out || out->readers <= 0;
        if (in_over || in->len) r |= KF_POLLIN;                 /* (a read returns 0: the end) */
        if (in_over) r |= KF_POLLRDHUP;
        if (in_over && out_over) r |= KF_POLLHUP;
        if (out_over || KPIPE_SIZE - out->len >= KPIPE_ATOMIC) r |= KF_POLLOUT;   /* (over: a write fails at once) */
        in = out = NULL;
    }
    if (in) {
        if (in->len) r |= KF_POLLIN;
        else if (!in->writers) {
            if (!f->fifo) r |= KF_POLLIN | KF_POLLHUP;          /* (a read returns 0: the end) */
            else if (f->fifo->opened[1] != f->seen) r |= KF_POLLHUP;   /* (no writer came yet: not its end) */
        }
    }
    if (out) {
        if (out->readers <= 0) r |= KF_POLLERR;
        if (KPIPE_SIZE - out->len >= KPIPE_ATOMIC) r |= KF_POLLOUT;
    }
    spin_unlock_irq(&f->pair->lock, fl);
    return r & (events | KF_POLLERR | KF_POLLHUP | KF_POLLNVAL);
}

int kpipe_nread(kfile_t* f) {
    if (!f || f->type != KF_PIPE) return -9;
    uintptr_t fl = spin_lock_irq(&f->pair->lock);
    int n = f->in ? (int)f->in->len : 0;
    spin_unlock_irq(&f->pair->lock, fl);
    return n;
}

int kpipe_shutdown(kfile_t* f, int how) {
    if (!f || f->type != KF_PIPE) return -9;
    if (!f->is_sock) return -88;                         /* ENOTSOCK */
    if (how < 0 || how > 2) return -22;
    kfds_t* gone = NULL;
    uintptr_t fl = spin_lock_irq(&f->pair->lock);
    if (how != 1) drop_in(f, &gone);
    if (how != 0) drop_out(f);
    spin_unlock_irq(&f->pair->lock, fl);
    fds_put(gone);
    changed();
    return 0;
}

void kpipe_wait(kfile_t* f, int events, uint32_t ms) {
    uint32_t gen = g_gen;
    if (f && kpipe_poll(f, events)) return;
    kpipe_sleep(gen, ms);
}

void kpipe_sleep(uint32_t gen, uint32_t ms) {
    int me = task_current_pid() + 1, slot = -1;
    for (int i = 0; i < WAITERS && slot < 0; i++)
        if (__sync_bool_compare_and_swap(&g_waiter[i], 0, me)) slot = i;
    task_sleep_if((volatile int*)&g_gen, (int)gen, slot >= 0 ? ms : (ms < 5 ? ms : 5));
    if (slot >= 0) g_waiter[slot] = 0;
}

/* ── selftest ──────────────────────────────────────────────────────── */

void kfile_tests(void (*report)(const char*, int, const char*)) {
#define CHECK(c) report("pipes: " #c, (c) != 0, NULL)
    int open0 = kfile_count();
    kfile_t* r, * w;
    CHECK(kfile_pipe(&r, &w, 0) == 0);
    char buf[64];
    CHECK(kpipe_read(r, buf, sizeof(buf)) == -11);          /* empty, a writer: wait */
    CHECK(kpipe_poll(w, KF_POLLOUT) == KF_POLLOUT);
    CHECK(kpipe_write(w, "hello", 5) == 5);
    CHECK(kpipe_poll(r, KF_POLLIN) == KF_POLLIN);
    CHECK(kpipe_nread(r) == 5);
    CHECK(kpipe_read(r, buf, 3) == 3 && !memcmp(buf, "hel", 3));
    CHECK(kpipe_write(r, "x", 1) == -9);                    /* the read end */
    /* fill it: then a small write waits, a big one moves what fits */
    static uint8_t big[KPIPE_SIZE];
    for (int i = 0; i < KPIPE_SIZE; i++) big[i] = (uint8_t)i;
    CHECK(kpipe_write(w, big, KPIPE_SIZE) == KPIPE_SIZE - 2);
    CHECK(kpipe_write(w, "y", 1) == -11);
    CHECK(kpipe_poll(w, KF_POLLOUT) == 0);
    CHECK(kpipe_read(r, buf, 2) == 2 && !memcmp(buf, "lo", 2));
    int ok = 1;
    for (uint32_t got = 0; got < KPIPE_SIZE - 2;) {
        long n = kpipe_read(r, buf, sizeof(buf));
        if (n <= 0) { ok = 0; break; }
        for (long i = 0; i < n; i++) if (buf[i] != (char)(uint8_t)(got + (uint32_t)i)) ok = 0;
        got += (uint32_t)n;
    }
    CHECK(ok);                                              /* across the ring's wrap */
    kfile_t* w2 = kfile_ref(w);                             /* (dup) */
    kfile_put(w);
    CHECK(kpipe_read(r, buf, 1) == -11);                    /* a writer is left */
    kfile_put(w2);
    CHECK(kpipe_read(r, buf, 1) == 0);                      /* none: the end */
    CHECK(kpipe_poll(r, KF_POLLIN) == (KF_POLLIN | KF_POLLHUP));
    kfile_put(r);
    /* no reader: EPIPE */
    CHECK(kfile_pipe(&r, &w, 0) == 0);
    kfile_put(r);
    CHECK(kpipe_write(w, "z", 1) == -32);
    CHECK(kpipe_poll(w, KF_POLLOUT) & KF_POLLERR);
    kfile_put(w);
    /* a socket pair: both ways, shutdown */
    kfile_t* a, * b;
    CHECK(kfile_socketpair(&a, &b, 0) == 0);
    CHECK(kpipe_write(a, "ab", 2) == 2 && kpipe_write(b, "ba", 2) == 2);
    CHECK(kpipe_read(b, buf, 8) == 2 && !memcmp(buf, "ab", 2));
    CHECK(kpipe_read(a, buf, 8) == 2 && !memcmp(buf, "ba", 2));
    CHECK(kpipe_shutdown(a, 1) == 0);
    CHECK(kpipe_read(b, buf, 8) == 0);                      /* a writes no more */
    CHECK(kpipe_write(a, "q", 1) == -32);
    CHECK(kpipe_write(b, "q", 1) == 1);                     /* the other way still works */
    kfile_put(a);
    kfile_put(b);
    /* descriptors along a socket pair (SCM_RIGHTS) */
    CHECK(kfile_socketpair(&a, &b, 0) == 0);
    kfile_t* x, * y;
    CHECK(kfile_pipe(&x, &y, 0) == 0);
    kfile_t* sendv[2] = { kfile_ref(x), kfile_ref(y) }, * gotv[KFD_MAX];
    int nf = -1, tr = -1;
    CHECK(kpipe_write(a, "12", 2) == 2);
    CHECK(kpipe_write_fds(a, "345", 3, sendv, 2) == 3);
    CHECK(kpipe_write(a, "67", 2) == 2);
    CHECK(kpipe_read_fds(b, buf, 64, gotv, KFD_MAX, &nf, &tr) == 2 && nf == 0);    /* stops before the batch */
    CHECK(kpipe_read_fds(b, buf, 64, gotv, KFD_MAX, &nf, &tr) == 5 && nf == 2 && !tr &&
          gotv[0] == x && gotv[1] == y && !memcmp(buf, "34567", 5));
    CHECK(x->refs == 2 && y->refs == 2);
    CHECK(kpipe_write(y, "p", 1) == 1 && kpipe_read(gotv[0], buf, 8) == 1);   /* the same pipe */
    kfile_put(gotv[0]);
    kfile_put(gotv[1]);
    /* a plain read closes them; fewer asked for: the rest closed, truncated */
    sendv[0] = kfile_ref(x);
    CHECK(kpipe_write_fds(a, "a", 1, sendv, 1) == 1 && kpipe_read(b, buf, 8) == 1 && x->refs == 1);
    sendv[0] = kfile_ref(x); sendv[1] = kfile_ref(y);
    CHECK(kpipe_write_fds(a, "b", 1, sendv, 2) == 1);
    CHECK(kpipe_read_fds(b, buf, 8, gotv, 1, &nf, &tr) == 1 && nf == 1 && tr == 1 && gotv[0] == x && y->refs == 1);
    kfile_put(gotv[0]);
    /* the reader gone: what was in flight closed */
    sendv[0] = kfile_ref(x);
    CHECK(kpipe_write_fds(a, "c", 1, sendv, 1) == 1 && x->refs == 2);
    kfile_put(b);
    CHECK(x->refs == 1);
    CHECK(kpipe_write_fds(a, "", 0, sendv, 1) == -22);
    kfile_put(a);
    kfile_put(x);
    kfile_put(y);
    /* a named pipe: its two sides opened apart */
    static const char FIFO[] = "/tmp/.kfifo-test";
    if (fs_find_file(FIFO) >= 0) fs_delete_sys(FIFO);
    CHECK(fs_mkfifo(FIFO, 0600) == 0);
    CHECK(fs_mkfifo(FIFO, 0600) == -17);
    int fi = fs_find_file(FIFO);
    CHECK(fi >= 0 && (fs_file_mode(fi) & FS_S_IFMT) == FS_S_IFIFO);
    if (fi < 0) return;
    CHECK(fs_write(fi, "x", 1) != 0 && fs_file_info(fi)->size == 0);
    CHECK(kfifo_open(fi, KF_WRITE | KF_NONBLOCK, &w) == -6);
    CHECK(kfifo_open(fi, KF_READ, &r) == 0);
    CHECK(!kfifo_met(r));
    CHECK(kpipe_poll(r, KF_POLLIN) == 0 && kpipe_read(r, buf, 1) == 0);      /* (no writer came yet) */
    CHECK(kfifo_open(fi, KF_WRITE | KF_NONBLOCK, &w) == 0);
    CHECK(kfifo_met(r) && kfifo_met(w) && kfifo_file(w) == fi);
    CHECK(kfifo_open(fi, KF_WRITE, &w2) == 0 && kfifo_met(w2));
    CHECK(kpipe_write(w, "one", 3) == 3 && kpipe_write(w2, "two", 3) == 3);
    CHECK(kpipe_read(r, buf, 8) == 6 && !memcmp(buf, "onetwo", 6));
    kfile_put(w);
    CHECK(kpipe_read(r, buf, 1) == -11);
    kfile_put(w2);
    CHECK(kpipe_read(r, buf, 1) == 0 && kpipe_poll(r, KF_POLLIN) == KF_POLLHUP);
    CHECK(kfifo_open(fi, KF_WRITE, &w) == 0);                                /* another one: open again */
    CHECK(kpipe_poll(r, KF_POLLIN) == 0 && kpipe_write(w, "left", 4) == 4);
    kfile_put(r);
    CHECK(kpipe_write(w, "z", 1) == -32 && kpipe_poll(w, KF_POLLOUT) == (KF_POLLOUT | KF_POLLERR));
    fs_delete_sys(FIFO);                                                     /* (its name goes, not the pipe) */
    CHECK(fs_find_file(FIFO) < 0 && kfifo_file(w) == fi);                    /* (a deleted file, in use) */
    kfile_put(w);
    CHECK(fs_socket_id(fi) == 0);
    CHECK(fs_mkfifo(FIFO, 0600) == 0 && (fi = fs_find_file(FIFO)) >= 0);
    CHECK(kfifo_open(fi, KF_READ | KF_WRITE, &w) == 0 && kfifo_met(w));      /* both sides: never waits */
    CHECK(kpipe_read(w, buf, 8) == -11 && kpipe_write(w, "me", 2) == 2 && kpipe_read(w, buf, 8) == 2);
    kfile_put(w);
    CHECK(fs_socket_id(fi) == 0);
    fs_delete_sys(FIFO);
    CHECK(kfile_count() == open0);
#undef CHECK
}

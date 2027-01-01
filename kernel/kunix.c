/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifdef __x86_64__
#include "kunix.h"
#include "uaccess.h"
#include "kheap.h"
#include "kstring.h"
#include "spinlock.h"
#include "fs.h"
#include "app.h"
#include "../sdk/include/banana_api.h"
#include "serial.h"
#include "timer.h"

#define E_PERM         1
#define E_NOENT        2
#define E_AGAIN       11
#define E_NOMEM       12
#define E_ACCES       13
#define E_FAULT       14
#define E_INVAL       22
#define E_NAMETOOLONG 36
#define E_PIPE        32
#define E_DOM         33
#define E_NOTSOCK     88
#define E_MSGSIZE     90
#define E_PROTOTYPE   91
#define E_NOPROTOOPT  92
#define E_OPNOTSUPP   95
#define E_AFNOSUPPORT 97
#define E_ADDRINUSE   98
#define E_ISCONN     106
#define E_NOTCONN    107
#define E_CONNREFUSED 111

#define FAMILY 1                   /* AF_UNIX: struct sockaddr_un is a uint16_t and sun_path */

/* an address as bind was given it, shared by all who say it (the listener,
 * the ends of its connections) */
struct kuname {
    volatile int refs;
    int          len;              /* of path: with its NUL, or an abstract name's bytes */
    char         path[KUNIX_PATH + 1];
};

/* a message sent and not read yet */
typedef struct kumsg {
    struct kumsg*  next;
    volatile int   refs;           /* the queue's, and one of who looks at it (MSG_PEEK) */
    struct kuname* from;           /* NULL: from a socket without a name */
    uint32_t       len;
    int            nfds;
    kfile_t*       fds[KFD_MAX];
    uint8_t        data[];
} kumsg_t;
#define MSG_MOST  212960u          /* the longest one, as on Linux */
#define MSG_HELD  (256u * 1024u)   /* what waits for one socket: bytes (one message always fits), messages */
#define MSG_MANY  64

struct kunix {
    struct kunix*  next;           /* in g_bound */
    int            type;           /* KUNIX_STREAM, KUNIX_DGRAM, KUNIX_SEQ */
    /* messages: */
    struct kunix*  mnext;          /* in g_msgs */
    uint32_t       sn, peer;       /* its number there, and that of who it is connected to (0: nobody; it may be gone) */
    kumsg_t*       qh, * qt;
    uint32_t       qn, qbytes;
    int            shut;           /* shutdown: 1 reads, 2 writes */
    int            tolog;          /* connected to /dev/log: the kernel's log */
    kfile_t*       self;           /* its description */
    struct kuname* name;           /* NULL: not bound */
    uint32_t       id;             /* the socket file's mark (fs_socket_id); 0: an abstract name */
    int            fidx;           /* the file (fs/fs.c's index) */
    int            backlog;        /* how many may wait: listen's number and one more, as on Linux; 0: not listening */
    kucred_t       cred;           /* who listens */
    int            npend;
    kfile_t*       pend[KUNIX_BACKLOG];   /* connected, not accepted yet: the listener's ends */
};

static struct kunix* g_bound;
static struct kunix* g_msgs;       /* the sockets of messages */
static uint32_t      g_id, g_sn;
static spinlock_t    g_lock;       /* g_bound, g_msgs, and every socket's backlog, pend, peer and messages */

void kunix_name_put(struct kuname* n) {
    if (n && __sync_sub_and_fetch(&n->refs, 1) == 0) kfree(n);
}
static struct kuname* name_ref(struct kuname* n) {
    if (n) __sync_fetch_and_add(&n->refs, 1);
    return n;
}

kfile_t* kunix_new(int flags, int type) {
    kfile_t* f = kfile_new(KF_UNIX, KF_READ | KF_WRITE | (flags & KF_NONBLOCK));
    struct kunix* u = (struct kunix*)kmalloc(sizeof(*u));
    if (!f || !u) { kfree(u); kfile_put(f); return NULL; }
    memset(u, 0, sizeof(*u));
    u->fidx = -1;
    u->self = f;
    u->type = type;
    f->ux = u;
    if (type != KUNIX_STREAM) {
        uintptr_t fl = spin_lock_irq(&g_lock);
        if (!++g_sn) g_sn = 1;
        u->sn = g_sn;
        u->mnext = g_msgs;
        g_msgs = u;
        spin_unlock_irq(&g_lock, fl);
    }
    return f;
}

/* /proc/net/unix: the i-th named socket's description, whether it listens,
 * and its address as Linux writes it (an abstract one with an @) */
const void* kunix_named(int i, int* listens, int* type, char path[KUNIX_PATH + 1]) {
    const void* f = NULL;
    uintptr_t fl = spin_lock_irq(&g_lock);
    struct kunix* u = g_bound;
    while (u && i-- > 0) u = u->next;
    if (u) {
        f = u->self;
        *listens = u->backlog != 0;
        *type = u->type;
        memcpy(path, u->name->path, sizeof(u->name->path));
        for (int k = 0; k < u->name->len && !u->name->path[0]; k++) if (!path[k]) path[k] = '@';
    }
    spin_unlock_irq(&g_lock, fl);
    return f;
}

/* the address given: into path (NUL at the end), its length; or -errno */
static int address(const void* sa, int len, char path[KUNIX_PATH + 1]) {
    const uint8_t* a = (const uint8_t*)sa;
    if (!a || len < 2) return -E_INVAL;
    if ((a[0] | a[1] << 8) != FAMILY) return -E_AFNOSUPPORT;
    int n = len - 2;
    if (n <= 0 || n > KUNIX_PATH) return -E_INVAL;
    memcpy(path, a + 2, (size_t)n);
    path[n] = '\0';
    if (!path[0]) return app_keeps(BANANA_KEEP_IPC) ? n : -E_PERM;      /* (abstract: every byte counts) */
    return (int)strlen(path) + 1;
}

static struct kunix* bound_abstract(const char* path, int n) {
    for (struct kunix* u = g_bound; u; u = u->next)
        if (!u->id && u->name->len == n && !memcmp(u->name->path, path, (size_t)n)) return u;
    return NULL;
}

int kunix_bind(kfile_t* f, const void* sa, int len) {
    if (f->type != KF_UNIX) return f->type == KF_PIPE && f->is_sock ? -E_INVAL : -E_NOTSOCK;
    struct kunix* u = f->ux;
    if (u->name) return -E_INVAL;
    char path[KUNIX_PATH + 1];
    const uint8_t* given = (const uint8_t*)sa;
    int n;
    if (given && len == 2 && (given[0] | given[1] << 8) == FAMILY) {     /* (no name: one is made up, as Linux does) */
        path[0] = 0;
        ksnprintf(path + 1, 8, "%05x", (unsigned)(__sync_add_and_fetch(&g_id, 1) & 0xFFFFFu));
        n = 6;
    } else n = address(sa, len, path);
    if (n < 0) return n;
    struct kuname* nm = (struct kuname*)kmalloc(sizeof(*nm));
    if (!nm) return -E_NOMEM;
    nm->refs = 1;
    nm->len = n;
    memcpy(nm->path, path, (size_t)n);
    nm->path[n] = '\0';
    uint32_t id = 0;
    if (path[0]) {
        fs_stat_t st;
        if (fs_stat(path, 0, &st) == 0) { kfree(nm); return -E_ADDRINUSE; }
        id = __sync_add_and_fetch(&g_id, 1);
        int idx = fs_mksocket(path, 0700, id);       /* (its owner's until the program widens it: chmod) */
        if (idx < 0) { kfree(nm); return fs_perm_error() ? (fs_perm_errno() == -30 ? -30 : -E_ACCES) : -E_NOENT; }
        u->fidx = idx;
    }
    uintptr_t fl = spin_lock_irq(&g_lock);
    if (!id && bound_abstract(path, n)) {
        spin_unlock_irq(&g_lock, fl);
        kfree(nm);
        return -E_ADDRINUSE;
    }
    u->id = id;
    u->name = nm;
    u->next = g_bound;
    g_bound = u;
    spin_unlock_irq(&g_lock, fl);
    return 0;
}

int kunix_listen(kfile_t* f, int backlog, const kucred_t* me) {
    if (f->type != KF_UNIX) return f->type == KF_PIPE && f->is_sock ? -E_INVAL : -E_NOTSOCK;
    struct kunix* u = f->ux;
    if (u->type == KUNIX_DGRAM) return -E_OPNOTSUPP;
    if (!u->name || u->peer) return -E_INVAL;
    uintptr_t fl = spin_lock_irq(&g_lock);
    u->backlog = backlog < 0 || backlog >= KUNIX_BACKLOG ? KUNIX_BACKLOG : backlog + 1;
    u->cred = *me;
    spin_unlock_irq(&g_lock, fl);
    return 0;
}

kfile_t* kunix_accept(kfile_t* f, int* err) {
    if (f->type != KF_UNIX) { *err = f->type == KF_PIPE && f->is_sock ? -E_INVAL : -E_NOTSOCK; return NULL; }
    struct kunix* u = f->ux;
    if (u->type == KUNIX_DGRAM) { *err = -E_OPNOTSUPP; return NULL; }
    kfile_t* c = NULL;
    uintptr_t fl = spin_lock_irq(&g_lock);
    int listening = u->backlog > 0;
    if (u->npend) {
        c = u->pend[0];
        u->npend--;
        memmove(u->pend, u->pend + 1, sizeof(u->pend[0]) * (size_t)u->npend);
    }
    spin_unlock_irq(&g_lock, fl);
    if (c) kfile_changed();                          /* (room again: a connect may wait for it) */
    else *err = listening ? -E_AGAIN : -E_INVAL;
    return c;
}

/* the socket file path's mark into *id (0: an abstract name): 0, or -errno */
static int path_id(const char* path, uint32_t* id) {
    *id = 0;
    if (!path[0]) return 0;
    int idx = fs_find_file(path);
    if (idx < 0) { int e = fs_through_file(path); return e ? e : fs_find_dir(path) >= 0 ? -E_CONNREFUSED : -E_NOENT; }
    if (!fs_access_entry(0, idx, 2)) return -E_ACCES;
    *id = fs_socket_id(idx);
    return *id ? 0 : -E_CONNREFUSED;                 /* (not a socket, or one of before the machine started) */
}
/* who has that name (g_lock held); NULL: nobody any more */
static struct kunix* bound_to(uint32_t id, const char* path, int n) {
    if (!id) return bound_abstract(path, n);
    struct kunix* u = g_bound;
    while (u && u->id != id) u = u->next;
    return u;
}
static struct kunix* by_number(uint32_t sn) {
    struct kunix* u = sn ? g_msgs : NULL;
    while (u && u->sn != sn) u = u->mnext;
    return u;
}

/* ── messages ── */

static void msg_put(kumsg_t* m) {
    if (__sync_sub_and_fetch(&m->refs, 1)) return;
    for (int i = 0; i < m->nfds; i++) kfile_put(m->fds[i]);
    kunix_name_put(m->from);
    kfree(m);
}

int kunix_pair(kfile_t** a, kfile_t** b, int type, int flags, const kucred_t* me) {
    kfile_t* x = kunix_new(flags, type), * y = kunix_new(flags, type);
    if (!x || !y) { kfile_put(x); kfile_put(y); return -E_NOMEM; }
    x->ux->peer = y->ux->sn;
    y->ux->peer = x->ux->sn;
    x->peer = y->peer = *me;
    *a = x;
    *b = y;
    return 0;
}

/* /dev/log, where syslog() writes, while no program has that name: the
 * kernel's log takes the message ("<13>Dec 24 12:34:56 name[7]: text"), as
 * "syslog: name[7]: text" - 100 of them in 10 seconds at most, so that no
 * program pushes the kernel's own out. What is only for the administrator
 * (LOG_AUTHPRIV) is left out: everybody reads this log */
static int is_log(const struct kunix* u, const char* path) {
    return u->type == KUNIX_DGRAM && !strcmp(path, "/dev/log") && fs_find_file(path) < 0;
}
static void to_log(const char* b, uint32_t len) {
    static uint32_t since, n, lost;
    if (!n || timer_ms() - since >= 10000u) {
        if (lost) klog("syslog: %u messages more left out\n", lost);
        since = timer_ms();
        n = lost = 0;
    }
    uint32_t i = 0, pri = 0;
    if (len && b[0] == '<') {
        for (i = 1; i < len && i < 6 && b[i] >= '0' && b[i] <= '9'; i++) pri = pri * 10 + (uint32_t)(b[i] - '0');
        i = i < len && b[i] == '>' ? i + 1 : 0;
    }
    if (i && pri >> 3 == 10) return;
    if (len - i > 16 && b[i + 3] == ' ' && b[i + 6] == ' ' && b[i + 9] == ':' && b[i + 12] == ':' && b[i + 15] == ' ') i += 16;
    char line[400];
    uint32_t k = 0;
    while (len > i && (b[len - 1] == '\n' || !b[len - 1])) len--;
    for (; i < len && k < sizeof(line) - 1; i++) {
        uint8_t c = (uint8_t)b[i];
        line[k++] = c < 32 || c == 127 ? ' ' : (char)c;
    }
    line[k] = 0;
    if (k && n >= 100) { lost++; return; }
    n++;
    if (k) klog("syslog: %s\n", line);
}

static int full(const struct kunix* t, unsigned long len) {
    return t->qn >= MSG_MANY || (t->qn && t->qbytes + len > MSG_HELD);
}

/* (a program's text: its beginning, which is all the log shows of one) */
static void log_line(const void* buf, unsigned long len) {
    char k[512];
    uint32_t n = len > sizeof(k) ? (uint32_t)sizeof(k) : (uint32_t)len;
    user_copy(k, buf, n);
    to_log(k, n);
}

long kunix_send(kfile_t* f, const void* buf, unsigned long len, kfile_t** files, int nf, const void* sa, int salen) {
    struct kunix* u = f->ux;
    char path[KUNIX_PATH + 1];
    int n = 0, rc = 0;
    uint32_t id = 0;
    if (nf < 0 || nf > KFD_MAX) return -E_INVAL;
    if (u->type == KUNIX_SEQ || salen <= 0) sa = NULL;           /* (who it is connected to) */
    if (sa) {
        if ((n = address(sa, salen, path)) < 0) return n;
        if (is_log(u, path)) { log_line(buf, len); return (long)len; }
        if ((rc = path_id(path, &id)) != 0) return rc;
    }
    if (len > MSG_MOST) return -E_MSGSIZE;
    if (!sa && u->tolog && !nf) { log_line(buf, len); return (long)len; }
    kumsg_t* m = (kumsg_t*)kmalloc(sizeof(*m) + len);
    if (!m) return -E_NOMEM;
    m->next = NULL;
    m->refs = 1;
    m->from = name_ref(u->name);
    m->len = (uint32_t)len;
    m->nfds = nf;
    for (int i = 0; i < nf; i++) m->fds[i] = files[i];
    if (len) user_copy(m->data, buf, len);
    uintptr_t fl = spin_lock_irq(&g_lock);
    struct kunix* t = sa ? bound_to(id, path, n) : by_number(u->peer);
    if (u->shut & 2) rc = -E_PIPE;
    else if (!sa && !u->peer) rc = -E_NOTCONN;
    else if (!t) {
        rc = u->type == KUNIX_SEQ ? -E_PIPE : -E_CONNREFUSED;
        if (!sa && u->type == KUNIX_DGRAM) u->peer = 0;
    }
    else if (t->type != u->type) rc = -E_PROTOTYPE;
    else if (t->shut & 1) rc = -E_PIPE;
    else if (t->peer && t->peer != u->sn) rc = -E_PERM;          /* (it hears one other only) */
    else if (full(t, len)) rc = -E_AGAIN;
    else {
        if (t->qt) t->qt->next = m; else t->qh = m;
        t->qt = m;
        t->qn++;
        t->qbytes += m->len;
    }
    spin_unlock_irq(&g_lock, fl);
    if (rc) { m->nfds = 0; msg_put(m); return rc; }              /* (its files stay the caller's) */
    kfile_changed();
    return (long)len;
}

static int say(const struct kuname* n, void* sa, int* len);

/* nothing more will come for u (g_lock held) */
static int ended(const struct kunix* u) {
    if (u->shut & 1) return 1;
    if (u->type != KUNIX_SEQ || !u->peer) return 0;
    const struct kunix* t = by_number(u->peer);
    return !t || (t->shut & 2);
}

long kunix_recv(kfile_t* f, void* buf, unsigned long cap, int flags, kfile_t** files, int room, int* nf, int* lost,
                void* sa, int* salen, int* cut) {
    struct kunix* u = f->ux;
    if (nf) *nf = 0;
    if (lost) *lost = 0;
    if (cut) *cut = 0;
    uintptr_t fl = spin_lock_irq(&g_lock);
    kumsg_t* m = u->qh;
    if (!m) {
        int rc = ended(u) ? 0 : u->type == KUNIX_SEQ && !u->peer ? -E_NOTCONN : -E_AGAIN;
        spin_unlock_irq(&g_lock, fl);
        if (!rc && salen) *salen = 0;
        return rc;
    }
    int peek = flags & 2;
    if (peek) __sync_fetch_and_add(&m->refs, 1);
    else {
        if (!(u->qh = m->next)) u->qt = NULL;
        u->qn--;
        u->qbytes -= m->len;
    }
    spin_unlock_irq(&g_lock, fl);
    uint32_t take = m->len < cap ? m->len : (uint32_t)cap;
    if (take) user_copy(buf, m->data, take);
    if (cut) *cut = take < m->len;
    if (salen) { if (m->from) say(m->from, sa, salen); else *salen = 0; }
    long r = flags & 0x20 ? (long)m->len : (long)take;
    if (!peek) {
        int given = files && nf ? (m->nfds < room ? m->nfds : room > 0 ? room : 0) : 0;
        for (int i = 0; i < given; i++) files[i] = m->fds[i];
        if (nf) *nf = given;
        if (lost) *lost = given < m->nfds;
        for (int i = given; i < m->nfds; i++) kfile_put(m->fds[i]);
        m->nfds = 0;
    }
    msg_put(m);
    if (!peek) kfile_changed();                      /* (room again) */
    return r;
}

int kunix_shutdown(kfile_t* f, int how) {
    struct kunix* u = f->ux;
    if (how < 0 || how > 2) return -E_INVAL;
    if (u->type == KUNIX_STREAM || !u->peer) return -E_NOTCONN;
    uintptr_t fl = spin_lock_irq(&g_lock);
    u->shut |= how == 0 ? 1 : how == 1 ? 2 : 3;
    spin_unlock_irq(&g_lock, fl);
    kfile_changed();
    return 0;
}

int kunix_type(const kfile_t* f) { return f->ux ? f->ux->type : KUNIX_STREAM; }

int kunix_nread(kfile_t* f) {
    uintptr_t fl = spin_lock_irq(&g_lock);
    int n = f->ux && f->ux->qh ? (int)f->ux->qh->len : 0;
    spin_unlock_irq(&g_lock, fl);
    return n;
}

static int msg_connect(kfile_t* f, const void* sa, int len, const kucred_t* me) {
    struct kunix* u = f->ux;
    const uint8_t* a = (const uint8_t*)sa;
    if (u->type == KUNIX_DGRAM && a && len >= 2 && !a[0] && !a[1]) { u->peer = 0; u->tolog = 0; return 0; }     /* (AF_UNSPEC: nobody again) */
    if (u->type == KUNIX_SEQ && u->peer) return -E_ISCONN;
    char path[KUNIX_PATH + 1];
    uint32_t id;
    int n = address(sa, len, path);
    if (n > 0 && is_log(u, path)) { u->peer = 0; u->tolog = 1; return 0; }
    u->tolog = 0;
    int rc = n < 0 ? n : path_id(path, &id);
    if (rc) return rc;
    kfile_t* b = u->type == KUNIX_SEQ ? kunix_new(0, KUNIX_SEQ) : NULL;      /* (the listener's end) */
    if (u->type == KUNIX_SEQ && !b) return -E_NOMEM;
    uintptr_t fl = spin_lock_irq(&g_lock);
    struct kunix* l = bound_to(id, path, n);
    if (!l) rc = -E_CONNREFUSED;
    else if (l->type != u->type) rc = -E_PROTOTYPE;
    else if (!b) {
        if (l->peer && l->peer != u->sn) rc = -E_PERM;
        else u->peer = l->sn;
    }
    else if (!l->backlog) rc = -E_CONNREFUSED;
    else if (l->npend >= l->backlog) rc = -E_AGAIN;
    else {
        u->peer = b->ux->sn;
        b->ux->peer = u->sn;
        b->ux->name = name_ref(l->name);
        b->peer = *me;
        f->peer = l->cred;
        l->pend[l->npend++] = b;
        b = NULL;
    }
    spin_unlock_irq(&g_lock, fl);
    kfile_put(b);
    if (!rc) kfile_changed();
    return rc;
}

int kunix_connect(kfile_t* f, const void* sa, int len, const kucred_t* me) {
    if (f->type != KF_UNIX) return f->type == KF_PIPE && f->is_sock ? -E_ISCONN : -E_NOTSOCK;
    struct kunix* u = f->ux;
    if (u->backlog) return -E_INVAL;
    if (u->type != KUNIX_STREAM) return msg_connect(f, sa, len, me);
    char path[KUNIX_PATH + 1];
    int n = address(sa, len, path);
    if (n < 0) return n;
    uint32_t id;
    int pe = path_id(path, &id);
    if (pe) return pe;
    /* the pair: a is this socket's end from now on, b the listener's */
    kfile_t* a, * b;
    if (kfile_socketpair(&a, &b, 0) != 0) return -E_NOMEM;
    int rc = -E_CONNREFUSED;
    uintptr_t fl = spin_lock_irq(&g_lock);
    struct kunix* l = bound_to(id, path, n);
    if (l && l->type != KUNIX_STREAM) rc = -E_PROTOTYPE;
    else if (f->type != KF_UNIX) rc = -E_ISCONN;          /* (another thread was first) */
    else if (l && l->backlog) {
        if (l->npend >= l->backlog) rc = -E_AGAIN;
        else {
            b->peer = *me;
            a->peer = l->cred;
            b->self_name = name_ref(l->name);
            a->peer_name = name_ref(l->name);
            a->self_name = name_ref(u->name);
            b->peer_name = name_ref(u->name);
            l->pend[l->npend++] = b;
            kfile_become(f, a);                      /* f: the pair's end that a was */
            rc = 0;
        }
    }
    spin_unlock_irq(&g_lock, fl);
    if (rc == 0) {
        kunix_closed(u);                             /* (what it was bound to: the name stays its own, not its place) */
        kfile_changed();                             /* the listener: accept, poll */
        return 0;
    }
    kfile_put(a);
    kfile_put(b);
    return rc;
}

void kunix_closed(struct kunix* u) {
    if (!u) return;
    uintptr_t fl = spin_lock_irq(&g_lock);
    for (struct kunix** q = &g_bound; *q; q = &(*q)->next)
        if (*q == u) { *q = u->next; break; }
    for (struct kunix** q = &g_msgs; *q; q = &(*q)->mnext)
        if (*q == u) { *q = u->mnext; break; }
    spin_unlock_irq(&g_lock, fl);
    for (kumsg_t* m = u->qh; m; ) { kumsg_t* nx = m->next; msg_put(m); m = nx; }
    if (u->peer) kfile_changed();                    /* (who it was connected to hears of it) */
    if (u->id) fs_socket_gone(u->fidx, u->id);       /* (the file stays, as on Unix: a connect to it is refused) */
    for (int i = 0; i < u->npend; i++) kfile_put(u->pend[i]);
    kunix_name_put(u->name);
    kfree(u);
}

/* n, or no name, as a struct sockaddr_un; *len: the room there, then the length */
static int say(const struct kuname* n, void* sa, int* len) {
    uint8_t b[2 + KUNIX_PATH + 1];
    int full = 2 + (n ? n->len : 0), cap = *len;
    if (cap < 0) return -E_INVAL;
    b[0] = FAMILY;
    b[1] = 0;
    if (n) memcpy(b + 2, n->path, (size_t)n->len);
    if (sa) memcpy(sa, b, (size_t)(full < cap ? full : cap));
    *len = full;
    return 0;
}

int kunix_name(kfile_t* f, int peer, void* sa, int* len) {
    if (f->type == KF_UNIX) {
        if (!peer) return say(f->ux->name, sa, len);
        uintptr_t fl = spin_lock_irq(&g_lock);
        struct kunix* t = by_number(f->ux->peer);
        struct kuname* n = t ? name_ref(t->name) : NULL;
        spin_unlock_irq(&g_lock, fl);
        int rc = t ? say(n, sa, len) : -E_NOTCONN;
        kunix_name_put(n);
        return rc;
    }
    return say(peer ? f->peer_name : f->self_name, sa, len);
}

int kunix_opt(kfile_t* f, int set, int level, int name, void* val, int* len) {
    enum { REUSEADDR = 2, TYPE = 3, ERROR = 4, SNDBUF = 7, RCVBUF = 8, KEEPALIVE = 9, PEERCRED = 17, RCVTIMEO = 20, SNDTIMEO = 21, ACCEPTCONN = 30, PROTOCOL = 38, DOMAIN = 39 };
    if (level != 1 || !len) return -E_NOPROTOOPT;    /* SOL_SOCKET only */
    int v;
    switch (name) {
    case TYPE:       v = f->type == KF_UNIX ? f->ux->type : KUNIX_STREAM; break;
    case ERROR:      v = 0; break;
    case SNDBUF:
    case RCVBUF:     v = f->type == KF_UNIX && f->ux->type != KUNIX_STREAM ? (int)MSG_HELD : KPIPE_SIZE; break;   /* (what it is: a set changes nothing) */
    case REUSEADDR:
    case KEEPALIVE:  v = 0; break;                   /* (nothing they would do here) */
    case ACCEPTCONN: v = f->type == KF_UNIX && f->ux->backlog > 0; break;
    case PROTOCOL:   v = 0; break;
    case DOMAIN:     v = FAMILY; break;
    case PEERCRED: {
        kucred_t none = { 0, ~0u, ~0u };
        const kucred_t* c = f->type == KF_UNIX && !f->ux->peer ? &none : &f->peer;
        if (set) return -E_NOPROTOOPT;
        if (!val) return -E_FAULT;
        if (*len > (int)sizeof(*c)) *len = sizeof(*c);
        memcpy(val, c, (size_t)*len);
        return 0;
    }
    case RCVTIMEO:
    case SNDTIMEO: {                                 /* a struct timeval; what waits looks at it (kernel/app.c) */
        uint32_t* t = &f->tmo[name == SNDTIMEO];
        int64_t tv[2];
        if (!val) return -E_FAULT;
        if (*len < (int)sizeof(tv)) return -E_INVAL;
        if (set) {
            memcpy(tv, val, sizeof(tv));
            if (tv[1] < 0 || tv[1] >= 1000000) return -E_DOM;
            uint64_t ms = tv[0] < 0 ? 0 : tv[0] > 2000000 ? 2000000000u : (uint64_t)tv[0] * 1000 + (uint64_t)(tv[1] + 999) / 1000;
            *t = tv[0] < 0 ? 1 : (uint32_t)ms;       /* (less than nothing: does not wait, as Linux) */
            return 0;
        }
        tv[0] = *t / 1000;
        tv[1] = (int64_t)(*t % 1000) * 1000;
        memcpy(val, tv, sizeof(tv));
        *len = sizeof(tv);
        return 0;
    }
    default: return -E_NOPROTOOPT;                   /* (SO_PASSCRED...: not said to work when they do not) */
    }
    if (set) return name == SNDBUF || name == RCVBUF || name == REUSEADDR || name == KEEPALIVE ? 0 : -E_NOPROTOOPT;
    if (!val) return -E_FAULT;
    if (*len > (int)sizeof(v)) *len = sizeof(v);
    memcpy(val, &v, (size_t)*len);
    return 0;
}

int kunix_poll(kfile_t* f, int events) {
    uintptr_t fl = spin_lock_irq(&g_lock);
    const struct kunix* u = f->ux;                   /* (NULL: connected, maybe just now by another thread) */
    if (u && u->type != KUNIX_STREAM && !u->backlog) {
        const struct kunix* t = by_number(u->peer);
        int over = ended(u);
        int m = (u->qh || over ? KF_POLLIN : 0) | (t && full(t, 0) ? 0 : KF_POLLOUT);
        if ((over && u->type == KUNIX_SEQ && !t) || (u->type == KUNIX_SEQ && !u->peer) || u->shut == 3) m |= KF_POLLHUP;
        spin_unlock_irq(&g_lock, fl);
        return m & (events | KF_POLLHUP);
    }
    int r = !u ? 0 : u->backlog ? (u->npend ? KF_POLLIN : 0) : KF_POLLOUT | KF_POLLHUP;   /* (not connected: as Linux) */
    spin_unlock_irq(&g_lock, fl);
    return u ? r & (events | KF_POLLHUP) : kpipe_poll(f, events);
}

/* ── selftest ──────────────────────────────────────────────────────── */

void kunix_tests(void (*report)(const char*, int, const char*)) {
#define CHECK(c) report("named sockets: " #c, (c) != 0, NULL)
    static const char NAME[] = "\1\0/tmp/.kunix-test";
    static const char ABS[] = { 1, 0, 0, 'k', 't' };
    const int nl = (int)sizeof(NAME);
    kucred_t srv = { 11, 0, 0 }, cli = { 12, 1000, 1000 };
    int open0 = kfile_count(), err = 0, len;
    char buf[128];
    fs_delete_sys("/tmp/.kunix-test");
    kfile_t* s = kunix_new(0, KUNIX_STREAM), * c = kunix_new(0, KUNIX_STREAM), * a;
    CHECK(s && c);
    if (!s || !c) { kfile_put(s); kfile_put(c); return; }
    CHECK(kunix_connect(c, NAME, nl, &cli) == -E_NOENT);
    CHECK(kunix_listen(s, 1, &srv) == -E_INVAL);                /* (no name yet) */
    CHECK(kunix_bind(s, NAME, nl) == 0);
    CHECK(kunix_bind(s, NAME, nl) == -E_INVAL);
    CHECK(kunix_bind(c, NAME, nl) == -E_ADDRINUSE);
    CHECK(kunix_connect(c, NAME, nl, &cli) == -E_CONNREFUSED);  /* (bound, not listening) */
    CHECK(kunix_accept(s, &err) == NULL && err == -E_INVAL);
    CHECK(kunix_listen(s, 0, &srv) == 0);                       /* (one may wait) */
    CHECK(kunix_accept(s, &err) == NULL && err == -E_AGAIN);
    CHECK(kunix_poll(s, KF_POLLIN) == 0);
    CHECK(kunix_connect(c, NAME, nl, &cli) == 0 && c->type == KF_PIPE && c->is_sock);
    CHECK(kunix_connect(c, NAME, nl, &cli) == -E_ISCONN);
    CHECK(kunix_poll(s, KF_POLLIN) == KF_POLLIN);
    CHECK(kpipe_write(c, "early", 5) == 5);                     /* before accept */
    kfile_t* c2 = kunix_new(0, KUNIX_STREAM);
    CHECK(c2 && kunix_connect(c2, NAME, nl, &cli) == -E_AGAIN);  /* (one waits already) */
    a = kunix_accept(s, &err);
    CHECK(a && kpipe_read(a, buf, sizeof(buf)) == 5 && !memcmp(buf, "early", 5));
    CHECK(a && a->peer.pid == 12 && a->peer.uid == 1000 && c->peer.pid == 11 && c->peer.uid == 0);
    len = sizeof(buf);
    CHECK(kunix_name(c, 1, buf, &len) == 0 && len == nl && !memcmp(buf, NAME, (size_t)nl));
    len = sizeof(buf);
    CHECK(a && kunix_name(a, 1, buf, &len) == 0 && len == 2);    /* (the client has no name) */
    CHECK(a && kpipe_write(a, "yes", 3) == 3 && kpipe_read(c, buf, sizeof(buf)) == 3);
    CHECK(kunix_connect(c2, NAME, nl, &cli) == 0);
    kfile_put(s);                                               /* the listener goes: who waited is let down */
    CHECK(kpipe_read(c2, buf, 1) == 0 && kpipe_write(c2, "x", 1) == -32);
    CHECK(a && kpipe_write(c, "on", 2) == 2 && kpipe_read(a, buf, 8) == 2);   /* the accepted one lives on */
    kfile_put(c2);
    kfile_put(c);
    CHECK(a && kpipe_read(a, buf, 1) == 0);
    kfile_put(a);
    c = kunix_new(0, KUNIX_STREAM);
    CHECK(c && kunix_connect(c, NAME, nl, &cli) == -E_CONNREFUSED);   /* (its file is still there) */
    fs_delete_sys("/tmp/.kunix-test");
    s = kunix_new(0, KUNIX_STREAM);
    CHECK(s && kunix_bind(s, ABS, sizeof(ABS)) == 0 && kunix_listen(s, 5, &srv) == 0);
    CHECK(c && kunix_bind(c, ABS, sizeof(ABS)) == -E_ADDRINUSE);
    CHECK(c && kunix_connect(c, ABS, sizeof(ABS) - 1, &cli) == -E_CONNREFUSED);
    CHECK(c && kunix_connect(c, ABS, sizeof(ABS), &cli) == 0);
    kfile_put(c);
    kfile_put(s);
    /* messages */
    s = kunix_new(0, KUNIX_DGRAM);
    c = kunix_new(0, KUNIX_DGRAM);
    CHECK(s && c);
    if (!s || !c) { kfile_put(s); kfile_put(c); return; }
    CHECK(kunix_send(c, "x", 1, NULL, 0, ABS, sizeof(ABS)) == -E_CONNREFUSED);
    CHECK(kunix_send(c, "x", 1, NULL, 0, NULL, 0) == -E_NOTCONN);
    CHECK(kunix_bind(s, ABS, sizeof(ABS)) == 0 && kunix_listen(s, 1, &srv) == -E_OPNOTSUPP);
    CHECK(kunix_recv(s, buf, sizeof(buf), 0, NULL, 0, NULL, NULL, NULL, NULL, NULL) == -E_AGAIN);
    CHECK(kunix_send(c, "one", 3, NULL, 0, ABS, sizeof(ABS)) == 3 && kunix_send(c, "", 0, NULL, 0, ABS, sizeof(ABS)) == 0);
    CHECK(kunix_connect(c, ABS, sizeof(ABS), &cli) == 0 && kunix_send(c, "three", 5, NULL, 0, NULL, 0) == 5);
    CHECK(kunix_poll(s, KF_POLLIN) == KF_POLLIN && kunix_nread(s) == 3);
    CHECK(kunix_recv(s, buf, sizeof(buf), 2, NULL, 0, NULL, NULL, NULL, NULL, NULL) == 3);     /* (looked at) */
    CHECK(kunix_recv(s, buf, sizeof(buf), 0, NULL, 0, NULL, NULL, NULL, NULL, NULL) == 3 && !memcmp(buf, "one", 3));
    CHECK(kunix_recv(s, buf, sizeof(buf), 0, NULL, 0, NULL, NULL, NULL, NULL, NULL) == 0);
    int cut = 0;
    CHECK(kunix_recv(s, buf, 2, 0x20, NULL, 0, NULL, NULL, NULL, NULL, &cut) == 5 && cut && !memcmp(buf, "th", 2));
    CHECK(kunix_poll(s, KF_POLLIN) == 0);
    int sent = 0;
    while (sent < 1000 && kunix_send(c, "fill", 4, NULL, 0, NULL, 0) == 4) sent++;
    CHECK(sent == MSG_MANY && kunix_poll(c, KF_POLLOUT) == 0);
    kfile_put(s);
    CHECK(kunix_send(c, "x", 1, NULL, 0, NULL, 0) == -E_CONNREFUSED);
    kfile_put(c);
    CHECK(kunix_pair(&s, &c, KUNIX_SEQ, 0, &cli) == 0);
    kfile_t* along = kunix_new(0, KUNIX_STREAM), * came = NULL;
    int nf = 0;
    CHECK(kunix_send(s, "fd", 2, &along, 1, NULL, 0) == 2);
    CHECK(kunix_recv(c, buf, 8, 0, &came, 1, &nf, NULL, NULL, NULL, NULL) == 2 && nf == 1 && came == along);
    kfile_put(came);
    CHECK(kunix_send(s, "last", 4, NULL, 0, NULL, 0) == 4);
    kfile_put(s);
    CHECK(kunix_recv(c, buf, 8, 0, NULL, 0, NULL, NULL, NULL, NULL, NULL) == 4);
    CHECK(kunix_recv(c, buf, 8, 0, NULL, 0, NULL, NULL, NULL, NULL, NULL) == 0);
    CHECK(kunix_send(c, "x", 1, NULL, 0, NULL, 0) == -E_PIPE && (kunix_poll(c, KF_POLLIN) & KF_POLLHUP));
    kfile_put(c);
    CHECK(g_msgs == NULL || kfile_count() == open0);
    CHECK(kfile_count() == open0);
    CHECK(g_bound == NULL || kfile_count() == open0);
#undef CHECK
}
#endif

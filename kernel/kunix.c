/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifdef __x86_64__
#include "kunix.h"
#include "kheap.h"
#include "kstring.h"
#include "spinlock.h"
#include "fs.h"

#define E_PERM         1
#define E_NOENT        2
#define E_AGAIN       11
#define E_NOMEM       12
#define E_ACCES       13
#define E_FAULT       14
#define E_INVAL       22
#define E_NAMETOOLONG 36
#define E_NOTSOCK     88
#define E_NOPROTOOPT  92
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

struct kunix {
    struct kunix*  next;           /* in g_bound */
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
static uint32_t      g_id;
static spinlock_t    g_lock;       /* g_bound, and every socket's backlog and pend */

void kunix_name_put(struct kuname* n) {
    if (n && __sync_sub_and_fetch(&n->refs, 1) == 0) kfree(n);
}
static struct kuname* name_ref(struct kuname* n) {
    if (n) __sync_fetch_and_add(&n->refs, 1);
    return n;
}

kfile_t* kunix_new(int flags) {
    kfile_t* f = kfile_new(KF_UNIX, KF_READ | KF_WRITE | (flags & KF_NONBLOCK));
    struct kunix* u = (struct kunix*)kmalloc(sizeof(*u));
    if (!f || !u) { kfree(u); kfile_put(f); return NULL; }
    memset(u, 0, sizeof(*u));
    u->fidx = -1;
    u->self = f;
    f->ux = u;
    return f;
}

/* /proc/net/unix: the i-th named socket's description, whether it listens,
 * and its address as Linux writes it (an abstract one with an @) */
const void* kunix_named(int i, int* listens, char path[KUNIX_PATH + 1]) {
    const void* f = NULL;
    uintptr_t fl = spin_lock_irq(&g_lock);
    struct kunix* u = g_bound;
    while (u && i-- > 0) u = u->next;
    if (u) {
        f = u->self;
        *listens = u->backlog != 0;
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
    if (!path[0]) return n;                          /* (abstract: every byte counts) */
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
    int n = address(sa, len, path);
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
    if (!u->name) return -E_INVAL;
    uintptr_t fl = spin_lock_irq(&g_lock);
    u->backlog = backlog < 0 || backlog >= KUNIX_BACKLOG ? KUNIX_BACKLOG : backlog + 1;
    u->cred = *me;
    spin_unlock_irq(&g_lock, fl);
    return 0;
}

kfile_t* kunix_accept(kfile_t* f, int* err) {
    if (f->type != KF_UNIX) { *err = f->type == KF_PIPE && f->is_sock ? -E_INVAL : -E_NOTSOCK; return NULL; }
    struct kunix* u = f->ux;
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

int kunix_connect(kfile_t* f, const void* sa, int len, const kucred_t* me) {
    if (f->type != KF_UNIX) return f->type == KF_PIPE && f->is_sock ? -E_ISCONN : -E_NOTSOCK;
    struct kunix* u = f->ux;
    if (u->backlog) return -E_INVAL;
    char path[KUNIX_PATH + 1];
    int n = address(sa, len, path);
    if (n < 0) return n;
    uint32_t id = 0;
    if (path[0]) {
        int idx = fs_find_file(path);
        if (idx < 0) { int e = fs_through_file(path); return e ? e : fs_find_dir(path) >= 0 ? -E_CONNREFUSED : -E_NOENT; }
        if (!fs_access_entry(0, idx, 2)) return -E_ACCES;
        id = fs_socket_id(idx);
        if (!id) return -E_CONNREFUSED;              /* (not a socket, or one of before the machine started) */
    }
    /* the pair: a is this socket's end from now on, b the listener's */
    kfile_t* a, * b;
    if (kfile_socketpair(&a, &b, 0) != 0) return -E_NOMEM;
    int rc = -E_CONNREFUSED;
    uintptr_t fl = spin_lock_irq(&g_lock);
    struct kunix* l = g_bound;
    if (id) while (l && l->id != id) l = l->next;
    else l = bound_abstract(path, n);
    if (f->type != KF_UNIX) rc = -E_ISCONN;          /* (another thread was first) */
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
    spin_unlock_irq(&g_lock, fl);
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
    if (f->type == KF_UNIX) return peer ? -E_NOTCONN : say(f->ux->name, sa, len);
    return say(peer ? f->peer_name : f->self_name, sa, len);
}

int kunix_opt(kfile_t* f, int set, int level, int name, void* val, int* len) {
    enum { REUSEADDR = 2, TYPE = 3, ERROR = 4, SNDBUF = 7, RCVBUF = 8, KEEPALIVE = 9, PEERCRED = 17, ACCEPTCONN = 30, PROTOCOL = 38, DOMAIN = 39 };
    if (level != 1 || !len) return -E_NOPROTOOPT;    /* SOL_SOCKET only */
    int v;
    switch (name) {
    case TYPE:       v = 1; break;                   /* SOCK_STREAM */
    case ERROR:      v = 0; break;
    case SNDBUF:
    case RCVBUF:     v = KPIPE_SIZE; break;          /* (what it is: a set changes nothing) */
    case REUSEADDR:
    case KEEPALIVE:  v = 0; break;                   /* (nothing they would do here) */
    case ACCEPTCONN: v = f->type == KF_UNIX && f->ux->backlog > 0; break;
    case PROTOCOL:   v = 0; break;
    case DOMAIN:     v = FAMILY; break;
    case PEERCRED: {
        kucred_t none = { 0, ~0u, ~0u };
        const kucred_t* c = f->type == KF_UNIX ? &none : &f->peer;
        if (set) return -E_NOPROTOOPT;
        if (!val) return -E_FAULT;
        if (*len > (int)sizeof(*c)) *len = sizeof(*c);
        memcpy(val, c, (size_t)*len);
        return 0;
    }
    default: return -E_NOPROTOOPT;                   /* (SO_RCVTIMEO, SO_PASSCRED...: not said to work when they do not) */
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
    kfile_t* s = kunix_new(0), * c = kunix_new(0), * a;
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
    kfile_t* c2 = kunix_new(0);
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
    c = kunix_new(0);
    CHECK(c && kunix_connect(c, NAME, nl, &cli) == -E_CONNREFUSED);   /* (its file is still there) */
    fs_delete_sys("/tmp/.kunix-test");
    s = kunix_new(0);
    CHECK(s && kunix_bind(s, ABS, sizeof(ABS)) == 0 && kunix_listen(s, 5, &srv) == 0);
    CHECK(c && kunix_bind(c, ABS, sizeof(ABS)) == -E_ADDRINUSE);
    CHECK(c && kunix_connect(c, ABS, sizeof(ABS) - 1, &cli) == -E_CONNREFUSED);
    CHECK(c && kunix_connect(c, ABS, sizeof(ABS), &cli) == 0);
    kfile_put(c);
    kfile_put(s);
    CHECK(kfile_count() == open0);
    CHECK(g_bound == NULL || kfile_count() == open0);
#undef CHECK
}
#endif

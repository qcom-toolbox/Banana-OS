/* SPDX-License-Identifier: GPL-3.0-or-later */
/* message queues, and System V's messages, semaphores and shared memory: ipc.h */
#include "ipc.h"
#include "kheap.h"
#include "kstring.h"
#include "task.h"
#include "meminfo.h"
#include "rtc.h"

#ifdef __x86_64__

#define E_PERM   (-1)
#define E_NOENT  (-2)
#define E_2BIG   (-7)
#define E_AGAIN  (-11)
#define E_NOMEM  (-12)
#define E_ACCES  (-13)
#define E_BUSY   (-16)
#define E_EXIST  (-17)
#define E_INVAL  (-22)
#define E_FBIG   (-27)
#define E_NOSPC  (-28)
#define E_RANGE  (-34)
#define E_NAME   (-36)
#define E_NOMSG  (-42)
#define E_IDRM   (-43)
#define E_MSGSIZE (-90)

#define O_CREAT_ 0100
#define O_EXCL_  0200
#define SV_CREAT 01000
#define SV_EXCL  02000

static int g_changed;
int ipc_changed(void) { int c = g_changed; g_changed = 0; return c; }

/* ── who waits ── */

typedef struct { const void* what; int kind, num; uint32_t place; } waiter_t;
static waiter_t g_wait[TASK_MAX];
static uint32_t g_place;

void ipc_wait_on(int task, const void* what, int kind, int num) {
    if (task < 0 || task >= TASK_MAX) return;
    waiter_t* w = &g_wait[task];
    if (w->what == what && w->kind == kind && w->num == num) return;
    w->what = what;
    w->kind = kind;
    w->num = num;
    w->place = ++g_place;
}

void ipc_wait_over(int task) {
    if (task < 0 || task >= TASK_MAX || !g_wait[task].what) return;
    g_wait[task].what = NULL;
    g_changed = 1;                                  /* (the one behind it moves up) */
}

/* how many wait for what - before task, if it is one of them */
static int ahead(const void* what, int kind, int num, int task) {
    const waiter_t* me = task >= 0 && task < TASK_MAX ? &g_wait[task] : NULL;
    int mine = me && me->what == what && me->kind == kind && me->num == num, n = 0;
    for (int i = 0; i < TASK_MAX; i++) {
        const waiter_t* w = &g_wait[i];
        if (w->what != what || w->kind != kind || w->num != num || w == me) continue;
        if (!mine || (int32_t)(w->place - me->place) < 0) n++;
    }
    return n;
}

/* what is gone: who waited for it asks again, and hears so */
static void all_woken(const void* what) {
    for (int i = 0; i < TASK_MAX; i++) if (g_wait[i].what == what) g_wait[i].what = NULL;
    g_changed = 1;
}

/* ── rights ── */

static int member(const fs_cred_t* c, uint32_t gid) {
    if (c->gid == gid) return 1;
    for (int i = 0; i < c->ngroups && i < FS_CRED_GROUPS; i++) if (c->groups[i] == gid) return 1;
    return 0;
}

/* may who do want (4 read, 2 write) to what uid and gid have (cuid, cgid made it)? */
static int may(const ipc_who_t* who, uint32_t uid, uint32_t gid, uint32_t cuid, uint32_t cgid, uint32_t mode, uint32_t want) {
    const fs_cred_t* c = who->cred;
    if (!c || !c->uid) return 1;
    uint32_t bits = c->uid == uid || c->uid == cuid ? mode >> 6 : member(c, gid) || member(c, cgid) ? mode >> 3 : mode;
    return (bits & want) == want;
}
static uint32_t uid_of(const ipc_who_t* w) { return w->cred ? w->cred->uid : 0; }
static uint32_t gid_of(const ipc_who_t* w) { return w->cred ? w->cred->gid : 0; }

/* ── memory: what one user's queues may hold ── */

#define USER_MOST (8u << 20)
static uint64_t g_held;                             /* by all of them, spoken for */
static uint64_t held_most(void) {
    meminfo_t mi;
    meminfo_get(&mi);
    uint64_t m = (uint64_t)mi.total_kb * 1024 / 8;
    return m > (64ull << 20) ? 64ull << 20 : m;
}

/* ── POSIX message queues ── */

typedef struct msg { struct msg* next; long type; uint32_t len; uint8_t data[]; } msg_t;

struct kmq {
    char     name[256];                             /* "": unlinked */
    int      refs;
    uint32_t uid, gid, mode, made, used;
    uint32_t most, size, count;
    msg_t*   first;                                 /* the highest priority first, then the oldest */
    kmq_note_t note;
    int      note_no;
    int      back[8], back_at;                      /* the last notices taken back */
    struct kmq* next;
};
static kmq_t* g_mqs;
static int g_note_no;

static uint64_t mq_room(uint32_t most, uint32_t size) { return (uint64_t)most * (size + sizeof(msg_t) + 16); }

static kmq_t* mq_named(const char* name) {
    for (kmq_t* q = g_mqs; q; q = q->next) if (q->name[0] && !strcmp(q->name, name)) return q;
    return NULL;
}

int kmq_open(const char* name, int flags, uint32_t mode, long most, long size, const ipc_who_t* who, kmq_t** out) {
    size_t n = strlen(name);
    int how = flags & 3;
    if (how == 3) return E_INVAL;
    if (!n) return E_NOENT;
    if (n >= sizeof(g_mqs->name)) return E_NAME;
    if (strchr(name, '/') || !strcmp(name, ".") || !strcmp(name, "..")) return E_ACCES;
    kmq_t* q = mq_named(name);
    if (q) {
        if ((flags & O_CREAT_) && (flags & O_EXCL_)) return E_EXIST;
        if (!may(who, q->uid, q->gid, q->uid, q->gid, q->mode, how == 0 ? 4 : how == 1 ? 2 : 6)) return E_ACCES;
        kmq_ref(q);
        *out = q;
        return 0;
    }
    if (!(flags & O_CREAT_)) return E_NOENT;
    if (!most && !size) { most = 10; size = 8192; }
    if (most <= 0 || size <= 0 || most > 65536 || size > (16 << 20)) return E_INVAL;
    uint64_t room = mq_room((uint32_t)most, (uint32_t)size), mine = 0;
    for (kmq_t* o = g_mqs; o; o = o->next) if (o->uid == uid_of(who)) mine += mq_room(o->most, o->size);
    if (g_held + room > held_most() || (uid_of(who) && mine + room > USER_MOST)) return E_NOSPC;
    q = (kmq_t*)kzalloc(sizeof(*q));
    if (!q) return E_NOMEM;
    kstrlcpy(q->name, name, sizeof(q->name));
    q->refs = 1;                                    /* (and its name's, below) */
    q->uid = uid_of(who);
    q->gid = gid_of(who);
    q->mode = mode & 0777u;
    q->made = q->used = rtc_now_utc();
    q->most = (uint32_t)most;
    q->size = (uint32_t)size;
    q->next = g_mqs;
    g_mqs = q;
    g_held += room;
    kmq_ref(q);
    *out = q;
    return 0;
}

void kmq_ref(kmq_t* q) { q->refs++; }

void kmq_put(kmq_t* q) {
    if (!q || --q->refs) return;
    for (kmq_t** at = &g_mqs; *at; at = &(*at)->next) if (*at == q) { *at = q->next; break; }
    for (msg_t* m = q->first; m; ) { msg_t* next = m->next; kfree(m); m = next; }
    g_held -= mq_room(q->most, q->size);
    all_woken(q);
    kfree(q);
}

int kmq_unlink(const char* name, const ipc_who_t* who) {
    if (strlen(name) >= sizeof(g_mqs->name)) return E_NAME;
    kmq_t* q = mq_named(name);
    if (!q) return E_NOENT;
    if (uid_of(who) && uid_of(who) != q->uid) return E_ACCES;
    q->name[0] = 0;
    kmq_put(q);
    return 0;
}

static void note_back(kmq_t* q) {
    q->back[q->back_at++ & 7] = q->note_no;
    memset(&q->note, 0, sizeof(q->note));
    q->note_no = 0;
    g_changed = 1;
}

int kmq_send(kmq_t* q, int task, const void* buf, unsigned long n, uint32_t prio, kmq_note_t* note) {
    memset(note, 0, sizeof(*note));
    if (prio >= KMQ_PRIO_MAX) return E_INVAL;
    if (n > q->size) return E_MSGSIZE;
    if (q->most - q->count <= (uint32_t)ahead(q, IPCW_SEND, 0, task)) return E_AGAIN;
    msg_t* m = (msg_t*)kmalloc(sizeof(msg_t) + n);
    if (!m) return E_NOMEM;
    m->type = (long)prio;
    m->len = (uint32_t)n;
    memcpy(m->data, buf, n);
    msg_t** at = &q->first;
    while (*at && (*at)->type >= m->type) at = &(*at)->next;
    m->next = *at;
    *at = m;
    q->used = rtc_now_utc();
    if (!q->count++ && q->note.pid && !ahead(q, IPCW_RECV, 0, -1)) {
        *note = q->note;                            /* (once: it asks again for the next) */
        memset(&q->note, 0, sizeof(q->note));
        q->note_no = 0;
    }
    g_changed = 1;
    return 0;
}

long kmq_recv(kmq_t* q, int task, void* buf, unsigned long cap, uint32_t* prio) {
    if (cap < q->size) return E_MSGSIZE;
    if (q->count <= (uint32_t)ahead(q, IPCW_RECV, 0, task)) return E_AGAIN;
    msg_t* m = q->first;
    q->first = m->next;
    q->count--;
    q->used = rtc_now_utc();
    memcpy(buf, m->data, m->len);
    if (prio) *prio = (uint32_t)m->type;
    long n = (long)m->len;
    kfree(m);
    g_changed = 1;
    return n;
}

void kmq_attr(const kmq_t* q, long long* most, long long* size, long long* now) { *most = q->most; *size = q->size; *now = q->count; }

int kmq_notify(kmq_t* q, int pid, int how, int sig, uint64_t value) {
    if (!how) {
        if (q->note.pid == pid) note_back(q);
        return 0;
    }
    if (how < KMQ_NOTE_SIGNAL || how > KMQ_NOTE_THREAD || (how == KMQ_NOTE_SIGNAL && (sig < 0 || sig > 64))) return E_INVAL;
    if (q->note.pid) return E_BUSY;
    q->note = (kmq_note_t){ pid, how, sig, value };
    if (++g_note_no <= 0) g_note_no = 1;
    return q->note_no = g_note_no;
}

int kmq_note_state(const kmq_t* q, int number) {
    if (q->note_no == number) return E_AGAIN;
    for (int i = 0; i < 8; i++) if (q->back[i] == number) return 0;
    return 1;
}

void kmq_closed(kmq_t* q, int pid) { if (q->note.pid == pid) note_back(q); }

int kmq_ready(const kmq_t* q) { return (q->count ? 1 : 0) | (q->count < q->most ? 2 : 0); }

void kmq_stat(const kmq_t* q, fs_stat_t* st) {
    st->size = 80;                                  /* (what a read of Linux's /dev/mqueue would give) */
    st->uid = q->uid;
    st->gid = q->gid;
    st->mode = q->mode;
    st->mtime = q->used;
}

/* ── System V ── */

typedef struct { int key; uint32_t uid, gid, cuid, cgid, mode, seq; uint8_t used, gone; } sv_perm_t;
typedef struct {
    sv_perm_t p;
    msg_t *first, *last;
    uint32_t sent, received, changed, bytes, count, most;
    int sender, receiver;
} sv_msg_t;
typedef struct { uint16_t val; int pid; } sv_one_t;
typedef struct { sv_perm_t p; sv_one_t* s; uint32_t n, used, changed; } sv_sem_t;
typedef struct { sv_perm_t p; kshm_t* s; uint64_t bytes; uint32_t attached, detached, changed; int maker, last; } sv_shm_t;
typedef struct undo { struct undo* next; int pid, set, num, adj; } undo_t;

#define SV_IDS       128
#define SV_MSG_SIZE  65536                          /* one message, at most */
#define SV_MSG_ROOM  65536                          /* a queue's bytes (root may give it more) */
#define SV_SEMS      1024                           /* one set's */
#define SV_SEM_ALL   32000
#define SV_SEM_VAL   32767
#define SV_OPS       500

static sv_msg_t g_msg[SV_IDS];
static sv_sem_t g_sem[SV_IDS];
static sv_shm_t g_shm[SV_IDS];
static undo_t* g_undo;
static uint32_t g_seq[3];

static sv_perm_t* perm(int kind, int i) { return kind == SV_MSG ? &g_msg[i].p : kind == SV_SEM ? &g_sem[i].p : &g_shm[i].p; }
static int number(int kind, int i) { return (int)(perm(kind, i)->seq * SV_IDS + (uint32_t)i); }

/* the one numbered id: its place, or -EINVAL */
static int sv_find(int kind, int id) {
    if (kind < 0 || kind > 2 || id < 0) return E_INVAL;
    int i = id % SV_IDS;
    return perm(kind, i)->used && number(kind, i) == id ? i : E_INVAL;
}

static int sv_may(const sv_perm_t* p, const ipc_who_t* who, uint32_t want) { return may(who, p->uid, p->gid, p->cuid, p->cgid, p->mode, want); }
static int sv_owns(const sv_perm_t* p, const ipc_who_t* who) { uint32_t u = uid_of(who); return !u || u == p->uid || u == p->cuid; }

/* a shared memory nobody maps any more, removed before: it goes now */
void sv_sweep(void) {
    for (int i = 0; i < SV_IDS; i++) {
        sv_shm_t* h = &g_shm[i];
        if (!h->p.used || !h->p.gone || kshm_maps(h->s)) continue;
        kshm_put(h->s);
        memset(h, 0, sizeof(*h));
    }
}

int sv_get(int kind, int key, uint64_t size, int flags, const ipc_who_t* who) {
    if (kind < 0 || kind > 2) return E_INVAL;
    if (kind == SV_SHM) sv_sweep();
    int at = -1;
    for (int i = 0; i < SV_IDS; i++) {
        sv_perm_t* p = perm(kind, i);
        if (!p->used) { if (at < 0) at = i; continue; }
        if (!key || p->key != key || p->gone) continue;
        if ((flags & SV_CREAT) && (flags & SV_EXCL)) return E_EXIST;
        uint32_t want = ((uint32_t)flags | (uint32_t)flags >> 3 | (uint32_t)flags >> 6) & 7u;
        if (!sv_may(p, who, want)) return E_ACCES;
        if ((kind == SV_SEM && size > g_sem[i].n) || (kind == SV_SHM && size > g_shm[i].bytes)) return E_INVAL;
        return number(kind, i);
    }
    if (key && !(flags & SV_CREAT)) return E_NOENT;
    if (kind == SV_SEM && (!size || size > SV_SEMS)) return E_INVAL;
    if (kind == SV_SHM && (!size || size > KSHM_MAX_BYTES)) return E_INVAL;
    if (at < 0) return E_NOSPC;
    uint32_t now = rtc_now_utc();
    if (kind == SV_MSG) {
        sv_msg_t* q = &g_msg[at];
        memset(q, 0, sizeof(*q));
        q->most = SV_MSG_ROOM;
        q->changed = now;
    } else if (kind == SV_SEM) {
        uint64_t all = size;
        for (int i = 0; i < SV_IDS; i++) if (g_sem[i].p.used) all += g_sem[i].n;
        if (all > SV_SEM_ALL) return E_NOSPC;
        sv_one_t* s = (sv_one_t*)kzalloc((size_t)size * sizeof(*s));
        if (!s) return E_NOMEM;
        memset(&g_sem[at], 0, sizeof(g_sem[at]));
        g_sem[at].s = s;
        g_sem[at].n = (uint32_t)size;
        g_sem[at].changed = now;
    } else {
        kshm_t* s = kshm_new("SYSV");
        if (!s) return E_NOMEM;
        int rc = kshm_resize(s, size);
        if (rc) { kshm_put(s); return rc == E_FBIG ? E_INVAL : E_NOMEM; }
        sv_shm_t* h = &g_shm[at];
        memset(h, 0, sizeof(*h));
        h->s = s;
        h->bytes = size;
        h->changed = now;
        h->maker = who->pid;
    }
    sv_perm_t* p = perm(kind, at);
    p->key = key;
    p->uid = p->cuid = uid_of(who);
    p->gid = p->cgid = gid_of(who);
    p->mode = (uint32_t)flags & 0777u;
    p->seq = g_seq[kind] = (g_seq[kind] + 1) % (0x7FFFFFFFu / SV_IDS);
    p->used = 1;
    return number(kind, at);
}

static void undo_forget(int set, int num) {        /* num -1: of all of them */
    for (undo_t** at = &g_undo; *at; ) {
        undo_t* u = *at;
        if (u->set == set && (num < 0 || u->num == num)) { *at = u->next; kfree(u); } else at = &u->next;
    }
}

int sv_rm(int kind, int id, const ipc_who_t* who) {
    int i = sv_find(kind, id);
    if (i < 0) return i;
    if (!sv_owns(perm(kind, i), who)) return E_PERM;
    if (kind == SV_MSG) {
        sv_msg_t* q = &g_msg[i];
        g_held -= q->bytes;
        for (msg_t* m = q->first; m; ) { msg_t* next = m->next; kfree(m); m = next; }
        all_woken(q);
        memset(q, 0, sizeof(*q));
    } else if (kind == SV_SEM) {
        undo_forget(id, -1);
        kfree(g_sem[i].s);
        all_woken(&g_sem[i]);
        memset(&g_sem[i], 0, sizeof(g_sem[i]));
    } else {
        g_shm[i].p.gone = 1;                        /* (its key is free; the memory stays while it is mapped) */
        g_shm[i].p.key = 0;
        sv_sweep();
    }
    return 0;
}

int sv_stat(int kind, int id, const ipc_who_t* who, long long* st) {
    int i = sv_find(kind, id);
    if (i < 0) return i;
    const sv_perm_t* p = perm(kind, i);
    if (who && !sv_may(p, who, 4)) return E_ACCES;
    memset(st, 0, SV_STAT_N * sizeof(*st));
    st[0] = p->key; st[1] = p->uid; st[2] = p->gid; st[3] = p->cuid; st[4] = p->cgid;
    st[5] = p->mode | (p->gone ? 01000 : 0);        /* (SHM_DEST) */
    st[6] = p->seq;
    if (kind == SV_MSG) {
        const sv_msg_t* q = &g_msg[i];
        st[7] = q->sent; st[8] = q->received; st[9] = q->changed; st[10] = q->bytes;
        st[11] = q->count; st[12] = q->most; st[13] = q->sender; st[14] = q->receiver;
    } else if (kind == SV_SEM) {
        st[7] = g_sem[i].used; st[8] = g_sem[i].changed; st[9] = g_sem[i].n;
    } else {
        const sv_shm_t* h = &g_shm[i];
        st[7] = (long long)h->bytes; st[8] = h->attached; st[9] = h->detached; st[10] = h->changed;
        st[11] = h->maker; st[12] = h->last; st[13] = kshm_maps(h->s);
    }
    return 0;
}

int sv_set(int kind, int id, const ipc_who_t* who, uint32_t uid, uint32_t gid, uint32_t mode, long long most) {
    int i = sv_find(kind, id);
    if (i < 0) return i;
    sv_perm_t* p = perm(kind, i);
    if (!sv_owns(p, who)) return E_PERM;
    if (kind == SV_MSG) {
        if (most < 0 || most > (16 << 20)) return E_INVAL;
        if (most > g_msg[i].most && most > SV_MSG_ROOM && uid_of(who)) return E_PERM;
        g_msg[i].most = (uint32_t)most;
        g_changed = 1;
    }
    p->uid = uid;
    p->gid = gid;
    p->mode = mode & 0777u;
    uint32_t now = rtc_now_utc();
    if (kind == SV_MSG) g_msg[i].changed = now; else if (kind == SV_SEM) g_sem[i].changed = now; else g_shm[i].changed = now;
    return 0;
}

const void* sv_place(int kind, int id) {
    int i = sv_find(kind, id);
    return i < 0 ? NULL : kind == SV_MSG ? (const void*)&g_msg[i] : kind == SV_SEM ? (const void*)&g_sem[i] : &g_shm[i];
}
int sv_msgsnd(int id, int task, const ipc_who_t* who, long type, const void* buf, unsigned long n) {
    int i = sv_find(SV_MSG, id);
    if (i < 0) return i;
    sv_msg_t* q = &g_msg[i];
    if (type < 1 || n > SV_MSG_SIZE) return E_INVAL;
    if (!sv_may(&q->p, who, 2)) return E_ACCES;
    if (n > q->most) return E_INVAL;                /* (it would wait for ever) */
    /* (empty messages count too: one byte each, as many as it has room for) */
    if (q->bytes + n > q->most || q->count >= q->most || ahead(q, IPCW_SEND, 0, task)) return E_AGAIN;
    if (g_held + n > held_most()) return E_AGAIN;
    msg_t* m = (msg_t*)kmalloc(sizeof(msg_t) + n);
    if (!m) return E_NOMEM;
    m->next = NULL;
    m->type = type;
    m->len = (uint32_t)n;
    memcpy(m->data, buf, n);
    if (q->last) q->last->next = m; else q->first = m;
    q->last = m;
    q->bytes += (uint32_t)n;
    g_held += n;
    q->count++;
    q->sent = rtc_now_utc();
    q->sender = who->pid;
    g_changed = 1;
    return 0;
}

#define MSG_NOERROR_ 010000
#define MSG_EXCEPT_  020000

long sv_msgrcv(int id, int task, const ipc_who_t* who, long* type, void* buf, unsigned long cap, int flags) {
    int i = sv_find(SV_MSG, id);
    if (i < 0) return i;
    sv_msg_t* q = &g_msg[i];
    if (!sv_may(&q->p, who, 4)) return E_ACCES;
    (void)task;                                     /* (who gets one depends on the types asked for: no queue of them) */
    msg_t *found = NULL, *prev = NULL, *before = NULL;
    long want = *type, low = want == (long)(1ul << 63) ? 0x7FFFFFFFFFFFFFFFl : -want;
    for (msg_t* m = q->first; m; prev = m, m = m->next) {
        int fits = !want ? 1 : want > 0 ? ((flags & MSG_EXCEPT_) ? m->type != want : m->type == want)
                                        : m->type <= low && (!found || m->type < found->type);
        if (!fits) continue;
        found = m;
        before = prev;
        if (want >= 0) break;
    }
    if (!found) return (flags & SV_NOWAIT) ? E_NOMSG : E_AGAIN;
    if (found->len > cap && !(flags & MSG_NOERROR_)) return E_2BIG;
    if (before) before->next = found->next; else q->first = found->next;
    if (q->last == found) q->last = before;
    q->bytes -= found->len;
    g_held -= found->len;
    q->count--;
    q->received = rtc_now_utc();
    q->receiver = who->pid;
    long n = (long)(found->len < cap ? found->len : cap);
    memcpy(buf, found->data, (size_t)n);
    *type = found->type;
    kfree(found);
    g_changed = 1;
    return n;
}

static undo_t* undo_of(int pid, int set, int num, int make) {
    for (undo_t* u = g_undo; u; u = u->next) if (u->pid == pid && u->set == set && u->num == num) return u;
    undo_t* u = make ? (undo_t*)kzalloc(sizeof(*u)) : NULL;
    if (!u) return NULL;
    u->pid = pid;
    u->set = set;
    u->num = num;
    u->next = g_undo;
    return g_undo = u;
}

int sv_semop(int id, int task, const ipc_who_t* who, const sv_op_t* ops, unsigned n) {
    int i = sv_find(SV_SEM, id);
    if (i < 0) return i;
    sv_sem_t* h = &g_sem[i];
    if (!n) return E_INVAL;
    if (n > SV_OPS) return E_2BIG;
    int alters = 0;
    for (unsigned k = 0; k < n; k++) {
        if (ops[k].num >= h->n) return E_FBIG;
        if (ops[k].op) alters = 1;
    }
    if (!sv_may(&h->p, who, alters ? 2 : 4)) return E_ACCES;
    /* (room to note what is to be undone, before anything is done) */
    for (unsigned k = 0; k < n; k++)
        if ((ops[k].flags & SV_UNDO) && ops[k].op && !undo_of(who->pid, id, ops[k].num, 1)) return E_NOMEM;
    int rc = 0;
    unsigned done = 0;
    for (; done < n; done++) {
        const sv_op_t* o = &ops[done];
        sv_one_t* s = &h->s[o->num];
        int v = (int)s->val + o->op;
        if (!o->op ? s->val != 0 : v < 0) {
            rc = E_AGAIN;
            if (!(o->flags & SV_NOWAIT)) ipc_wait_on(task, h, o->op ? IPCW_MORE : IPCW_ZERO, o->num);
            else rc = -1000;                        /* (does not want to wait) */
            break;
        }
        if (v > SV_SEM_VAL) { rc = E_RANGE; break; }
        s->val = (uint16_t)v;
    }
    if (rc) {
        while (done--) h->s[ops[done].num].val = (uint16_t)((int)h->s[ops[done].num].val - ops[done].op);
        return rc;
    }
    for (unsigned k = 0; k < n; k++) {
        h->s[ops[k].num].pid = who->pid;
        if ((ops[k].flags & SV_UNDO) && ops[k].op) undo_of(who->pid, id, ops[k].num, 0)->adj -= ops[k].op;
    }
    h->used = rtc_now_utc();
    if (alters) g_changed = 1;
    return 0;
}

int sv_sem_count(int id) { int i = sv_find(SV_SEM, id); return i < 0 ? i : (int)g_sem[i].n; }

int sv_semctl(int id, int num, int cmd, const ipc_who_t* who, int val, uint16_t* all, unsigned room) {
    int i = sv_find(SV_SEM, id);
    if (i < 0) return i;
    sv_sem_t* h = &g_sem[i];
    int whole = cmd == SV_GETALL || cmd == SV_SETALL, sets = cmd == SV_SETVAL || cmd == SV_SETALL;
    if (cmd < SV_GETPID || cmd > SV_SETALL) return E_INVAL;
    if (!whole && (num < 0 || (uint32_t)num >= h->n)) return E_INVAL;
    if (whole && (!all || room < h->n)) return E_INVAL;
    if (!sv_may(&h->p, who, sets ? 2 : 4)) return E_ACCES;
    switch (cmd) {
    case SV_GETPID:  return h->s[num].pid;
    case SV_GETVAL:  return h->s[num].val;
    case SV_GETNCNT: return ahead(h, IPCW_MORE, num, -1);
    case SV_GETZCNT: return ahead(h, IPCW_ZERO, num, -1);
    case SV_GETALL:
        for (uint32_t k = 0; k < h->n; k++) all[k] = h->s[k].val;
        return 0;
    case SV_SETVAL:
        if (val < 0 || val > SV_SEM_VAL) return E_RANGE;
        h->s[num].val = (uint16_t)val;
        h->s[num].pid = who->pid;
        undo_forget(id, num);
        break;
    default:
        for (uint32_t k = 0; k < h->n; k++) if (all[k] > SV_SEM_VAL) return E_RANGE;
        for (uint32_t k = 0; k < h->n; k++) { h->s[k].val = all[k]; h->s[k].pid = who->pid; }
        undo_forget(id, -1);
    }
    h->changed = rtc_now_utc();
    g_changed = 1;
    return 0;
}

int sv_shm(int id, const ipc_who_t* who, int write, kshm_t** out) {
    int i = sv_find(SV_SHM, id);
    if (i < 0) return i;
    if (!sv_may(&g_shm[i].p, who, write ? 6 : 4)) return E_ACCES;
    kshm_ref(g_shm[i].s);
    *out = g_shm[i].s;
    return 0;
}

uint64_t sv_shm_bytes(const kshm_t* s) {
    for (int i = 0; i < SV_IDS; i++) if (g_shm[i].p.used && g_shm[i].s == s) return g_shm[i].bytes;
    return 0;
}
void sv_shm_used(const kshm_t* s, int pid, int attached) {
    for (int i = 0; i < SV_IDS; i++) {
        sv_shm_t* h = &g_shm[i];
        if (!h->p.used || h->s != s) continue;
        h->last = pid;
        if (attached) h->attached = rtc_now_utc(); else h->detached = rtc_now_utc();
    }
    if (!attached) sv_sweep();
}

void ipc_proc_gone(int pid) {
    for (kmq_t* q = g_mqs; q; q = q->next) kmq_closed(q, pid);
    for (undo_t** at = &g_undo; *at; ) {
        undo_t* u = *at;
        if (u->pid != pid) { at = &u->next; continue; }
        int i = sv_find(SV_SEM, u->set);
        if (i >= 0 && u->adj) {
            sv_one_t* s = &g_sem[i].s[u->num];
            int v = (int)s->val + u->adj;
            s->val = (uint16_t)(v < 0 ? 0 : v > SV_SEM_VAL ? SV_SEM_VAL : v);
            s->pid = pid;
            g_sem[i].used = rtc_now_utc();
            g_changed = 1;
        }
        *at = u->next;
        kfree(u);
    }
    sv_sweep();
}

int sv_text(int kind, char* out, int cap) {
    static const char* const heads[3] = {
        "       key      msqid perms      cbytes       qnum lspid lrpid   uid   gid  cuid  cgid      stime      rtime      ctime\n",
        "       key      semid perms      nsems   uid   gid  cuid  cgid      otime      ctime\n",
        "       key      shmid perms                  size  cpid  lpid nattch   uid   gid  cuid  cgid      atime      dtime      ctime\n" };
    if (kind < 0 || kind > 2) return 0;
    if (kind == SV_SHM) sv_sweep();
    int n = ksnprintf(out, (size_t)cap, "%s", heads[kind]);
    for (int i = 0; i < SV_IDS && n < cap - 256; i++) {
        long long st[SV_STAT_N];
        if (!perm(kind, i)->used || sv_stat(kind, number(kind, i), NULL, st)) continue;
        n += ksnprintf(out + n, (size_t)(cap - n), "%10d %10d %5o ", (int)st[0], number(kind, i), (uint32_t)st[5]);
        if (kind == SV_MSG)
            n += ksnprintf(out + n, (size_t)(cap - n), "%11u %10u %5u %5u %5u %5u %5u %5u %10u %10u %10u\n", (uint32_t)st[10], (uint32_t)st[11],
                           (uint32_t)st[13], (uint32_t)st[14], (uint32_t)st[1], (uint32_t)st[2], (uint32_t)st[3], (uint32_t)st[4],
                           (uint32_t)st[7], (uint32_t)st[8], (uint32_t)st[9]);
        else if (kind == SV_SEM)
            n += ksnprintf(out + n, (size_t)(cap - n), "%10u %5u %5u %5u %5u %10u %10u\n", (uint32_t)st[9], (uint32_t)st[1], (uint32_t)st[2],
                           (uint32_t)st[3], (uint32_t)st[4], (uint32_t)st[7], (uint32_t)st[8]);
        else
            n += ksnprintf(out + n, (size_t)(cap - n), "%21u %5u %5u %6u %5u %5u %5u %5u %10u %10u %10u\n", (uint32_t)st[7], (uint32_t)st[11],
                           (uint32_t)st[12], (uint32_t)st[13], (uint32_t)st[1], (uint32_t)st[2], (uint32_t)st[3], (uint32_t)st[4],
                           (uint32_t)st[8], (uint32_t)st[9], (uint32_t)st[10]);
    }
    return n;
}

int ipc_objects(void) {
    int n = 0;
    for (kmq_t* q = g_mqs; q; q = q->next) n++;
    for (int k = 0; k < 3; k++) for (int i = 0; i < SV_IDS; i++) n += perm(k, i)->used;
    return n;
}
#endif

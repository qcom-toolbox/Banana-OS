/* SPDX-License-Identifier: GPL-3.0-or-later */
/* kernel/ipc.c on the build computer: what it answers, and the same as this
 * computer's own semop, msgrcv and mq_receive for thousands of random calls. */
#define _GNU_SOURCE
#include <errno.h>
#include <mqueue.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ipc.h>
#include <sys/msg.h>
#include <sys/sem.h>
#include <sys/stat.h>
#include <unistd.h>
#define TYPES_H
#define KHEAP_H
#define KSTRING_H
#define KSHM_H
#define FS_H
#define TASK_H
#define MEMINFO_H
#define RTC_H
static int g_live, g_fail;
static void* kmalloc(size_t n) { if (g_fail) return NULL; g_live++; return malloc(n); }
static void* kzalloc(size_t n) { if (g_fail) return NULL; g_live++; return calloc(1, n); }
static void kfree(void* p) { if (p) g_live--; free(p); }
static void kstrlcpy(char* d, const char* s, size_t n) { snprintf(d, n, "%s", s); }
#define ksnprintf snprintf
#define TASK_MAX 64
#define FS_CRED_GROUPS 16
typedef struct { uint32_t uid, gid; int ngroups; uint32_t groups[FS_CRED_GROUPS]; } fs_cred_t;
typedef struct { uint64_t size; uint32_t uid, gid, mode, mtime; } fs_stat_t;
typedef struct { uint32_t total_kb; } meminfo_t;
static void meminfo_get(meminfo_t* m) { m->total_kb = 1u << 20; }
static uint32_t g_now = 1000;
static uint32_t rtc_now_utc(void) { return g_now; }
#define KSHM_MAX_BYTES (512ull << 20)
typedef struct { int refs, maps; uint64_t size; } kshm_t;
static kshm_t* kshm_new(const char* n) { (void)n; kshm_t* s = kzalloc(sizeof(*s)); if (s) s->refs = 1; return s; }
static void kshm_ref(kshm_t* s) { s->refs++; }
static void kshm_put(kshm_t* s) { if (s && !--s->refs) kfree(s); }
static int kshm_resize(kshm_t* s, uint64_t n) { s->size = n; return 0; }
static int kshm_maps(kshm_t* s) { return s->maps; }
#include "../../kernel/ipc.c"

static int bad, checks;
#define CHECK(c) do { checks++; if (!(c)) { bad++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

static const fs_cred_t root_c = { 0, 0, 0, { 0 } }, ann_c = { 1000, 1000, 1, { 50 } }, bob_c = { 1001, 1001, 1, { 50 } }, cat_c = { 1002, 1002, 0, { 0 } };
static const ipc_who_t root = { 1, &root_c }, ann = { 10, &ann_c }, bob = { 11, &bob_c }, cat = { 12, &cat_c };

static void queues(void) {
    kmq_t *q, *o;
    kmq_note_t note;
    char buf[64];
    uint32_t prio;
    CHECK(kmq_open("a", 2, 0600, 0, 0, &ann, &q) == E_NOENT);
    CHECK(kmq_open("", 0102, 0600, 0, 0, &ann, &q) == E_NOENT);
    CHECK(kmq_open("a/b", 0102, 0600, 0, 0, &ann, &q) == E_ACCES);
    CHECK(kmq_open("a", 0102, 0600, 0, 8, &ann, &q) == E_INVAL && kmq_open("a", 0102, 0600, 3, -1, &ann, &q) == E_INVAL);
    CHECK(kmq_open("a", 0102, 0600, 65536, 16 << 20, &ann, &q) == E_NOSPC);
    char longname[300];
    memset(longname, 'x', sizeof(longname));
    longname[299] = 0;
    CHECK(kmq_open(longname, 0102, 0600, 3, 32, &ann, &q) == E_NAME);
    CHECK(kmq_unlink(longname, &ann) == E_NAME);
    longname[255] = 0;
    CHECK(kmq_open(longname, 0102, 0600, 3, 32, &ann, &q) == 0 && kmq_unlink(longname, &ann) == 0);
    kmq_put(q);
    CHECK(kmq_open("a", 0102, 0640, 3, 32, &ann, &q) == 0);
    CHECK(kmq_open("a", 0302, 0640, 3, 32, &ann, &o) == E_EXIST);
    CHECK(kmq_open("a", 0, 0, 0, 0, &bob, &o) == E_ACCES);       /* (not in ann's group: 50 is one of her others) */
    CHECK(kmq_open("a", 0, 0, 0, 0, &root, &o) == 0 && o == q);
    kmq_put(o);
    CHECK(kmq_unlink("a", &bob) == E_ACCES);
    CHECK(kmq_recv(q, 0, buf, 31, &prio) == E_MSGSIZE && kmq_recv(q, 0, buf, 32, &prio) == E_AGAIN);
    CHECK(kmq_send(q, 0, buf, 33, 1, &note) == E_MSGSIZE && kmq_send(q, 0, buf, 3, 32768, &note) == E_INVAL);
    /* told of the first message in an empty queue, once, and only if nobody waits */
    int no = kmq_notify(q, 10, KMQ_NOTE_SIGNAL, 40, 77);
    CHECK(no > 0 && kmq_notify(q, 11, KMQ_NOTE_NONE, 0, 0) == E_BUSY && kmq_note_state(q, no) == E_AGAIN);
    ipc_wait_on(5, q, IPCW_RECV, 0);
    CHECK(kmq_send(q, 0, "one", 3, 1, &note) == 0 && !note.pid);
    CHECK(kmq_recv(q, 6, buf, 32, &prio) == E_AGAIN);            /* (it is task 5's) */
    CHECK(kmq_recv(q, 5, buf, 32, &prio) == 3 && prio == 1 && !memcmp(buf, "one", 3));
    ipc_wait_over(5);
    CHECK(kmq_send(q, 0, "two", 3, 1, &note) == 0 && note.pid == 10 && note.sig == 40 && note.value == 77 && kmq_note_state(q, no) == 1);
    CHECK(kmq_send(q, 0, "three", 5, 9, &note) == 0 && !note.pid);
    CHECK(kmq_send(q, 0, "four", 4, 9, &note) == 0 && kmq_send(q, 0, "x", 1, 9, &note) == E_AGAIN);
    CHECK(kmq_ready(q) == 1);
    CHECK(kmq_recv(q, 0, buf, 64, &prio) == 5 && prio == 9);
    CHECK(kmq_recv(q, 0, buf, 64, &prio) == 4 && prio == 9);
    CHECK(kmq_recv(q, 0, buf, 64, NULL) == 3 && kmq_ready(q) == 2);
    no = kmq_notify(q, 10, KMQ_NOTE_THREAD, 0, 0);
    CHECK(no > 0 && kmq_notify(q, 11, 0, 0, 0) == 0 && kmq_note_state(q, no) == E_AGAIN);
    CHECK(kmq_notify(q, 10, 0, 0, 0) == 0 && kmq_note_state(q, no) == 0);
    no = kmq_notify(q, 10, KMQ_NOTE_THREAD, 0, 0);
    ipc_proc_gone(10);
    CHECK(kmq_note_state(q, no) == 0);
    /* the first to wait is the first served */
    for (int t = 1; t <= 3; t++) ipc_wait_on(t, q, IPCW_RECV, 0);
    kmq_send(q, 0, "1", 1, 0, &note);
    kmq_send(q, 0, "2", 1, 0, &note);
    CHECK(kmq_recv(q, 3, buf, 32, NULL) == E_AGAIN);
    CHECK(kmq_recv(q, 2, buf, 32, NULL) == 1 && buf[0] == '1');  /* (two there, two may take) */
    ipc_wait_over(2);
    CHECK(kmq_recv(q, 3, buf, 32, NULL) == E_AGAIN && kmq_recv(q, 1, buf, 32, NULL) == 1);
    ipc_wait_over(1);
    ipc_wait_over(3);
    kmq_send(q, 0, "left", 4, 0, &note);
    CHECK(kmq_unlink("a", &ann) == 0 && kmq_unlink("a", &ann) == E_NOENT);
    CHECK(kmq_open("a", 2, 0, 0, 0, &ann, &o) == E_NOENT);
    CHECK(kmq_recv(q, 0, buf, 32, NULL) == 4);                   /* (who has it open keeps it) */
    kmq_send(q, 0, "left", 4, 0, &note);
    kmq_put(q);
    g_fail = 1;
    CHECK(kmq_open("a", 0102, 0600, 3, 32, &ann, &q) == E_NOMEM);
    g_fail = 0;
    CHECK(!g_live && !g_held && !ipc_objects());
}

static void rights(void) {
    long long st[SV_STAT_N];
    int id = sv_get(SV_SEM, 5, 2, 01640, &ann);
    CHECK(id >= 0 && sv_get(SV_SEM, 5, 0, 0, &ann) == id && sv_get(SV_SEM, 5, 2, 01640, &ann) == id);
    CHECK(sv_get(SV_SEM, 5, 2, 03640, &ann) == E_EXIST && sv_get(SV_SEM, 5, 3, 0, &ann) == E_INVAL && sv_get(SV_SEM, 6, 1, 0, &ann) == E_NOENT);
    CHECK(sv_get(SV_SEM, 7, 0, 01600, &ann) == E_INVAL && sv_get(SV_SEM, 7, 1025, 01600, &ann) == E_INVAL);
    CHECK(sv_get(SV_SEM, 5, 0, 0400, &bob) == E_ACCES && sv_get(SV_SEM, 5, 0, 0, &bob) == id);
    CHECK(sv_stat(SV_SEM, id, &bob, st) == E_ACCES && sv_stat(SV_SEM, id, &ann, st) == 0 && st[0] == 5 && st[1] == 1000 && st[5] == 0640 && st[9] == 2);
    CHECK(sv_set(SV_SEM, id, &bob, 0, 0, 0, 0) == E_PERM && sv_set(SV_SEM, id, &ann, 1000, 50, 0640, 0) == 0);
    CHECK(sv_stat(SV_SEM, id, &bob, st) == 0 && st[2] == 50 && st[4] == 1000);
    CHECK(sv_stat(SV_SEM, id, &cat, st) == E_ACCES);
    CHECK(sv_semctl(id, 0, SV_SETVAL, &bob, 3, NULL, 0) == E_ACCES && sv_semctl(id, 0, SV_SETVAL, &ann, 32768, NULL, 0) == E_RANGE);
    CHECK(sv_semctl(id, 2, SV_GETVAL, &ann, 0, NULL, 0) == E_INVAL && sv_semctl(id, 0, SV_GETALL, &ann, 0, NULL, 0) == E_INVAL);
    /* undone at the end of the process that did it */
    sv_op_t up[2] = { { 0, 3, SV_UNDO }, { 1, 1, 0 } }, down = { 0, -1, SV_UNDO };
    CHECK(sv_semop(id, 0, &bob, up, 2) == E_ACCES);
    CHECK(sv_semop(id, 0, &ann, up, 2) == 0 && sv_semop(id, 0, &root, &down, 1) == 0);
    CHECK(sv_semctl(id, 0, SV_GETVAL, &ann, 0, NULL, 0) == 2 && sv_semctl(id, 0, SV_GETPID, &ann, 0, NULL, 0) == 1);
    ipc_proc_gone(1);
    CHECK(sv_semctl(id, 0, SV_GETVAL, &ann, 0, NULL, 0) == 3);
    ipc_proc_gone(10);
    CHECK(sv_semctl(id, 0, SV_GETVAL, &ann, 0, NULL, 0) == 0 && sv_semctl(id, 1, SV_GETVAL, &ann, 0, NULL, 0) == 1);
    CHECK(sv_semop(id, 0, &ann, up, 1) == 0 && sv_semctl(id, 0, SV_SETVAL, &ann, 5, NULL, 0) == 0);
    ipc_proc_gone(10);
    CHECK(sv_semctl(id, 0, SV_GETVAL, &ann, 0, NULL, 0) == 5);   /* (a value set: nothing left to undo) */
    /* who waits for it */
    sv_op_t big = { 1, -9, 0 }, zero = { 0, 0, 0 };
    CHECK(sv_semop(id, 7, &ann, &big, 1) == E_AGAIN && sv_semop(id, 8, &ann, &zero, 1) == E_AGAIN);
    CHECK(sv_semctl(id, 1, SV_GETNCNT, &ann, 0, NULL, 0) == 1 && sv_semctl(id, 0, SV_GETZCNT, &ann, 0, NULL, 0) == 1 && sv_semctl(id, 0, SV_GETNCNT, &ann, 0, NULL, 0) == 0);
    ipc_wait_over(7);
    CHECK(sv_semctl(id, 1, SV_GETNCNT, &ann, 0, NULL, 0) == 0);
    sv_op_t out = { 9, 1, 0 };
    CHECK(sv_semop(id, 0, &ann, &out, 1) == E_FBIG && sv_semop(id, 0, &ann, &out, 501) == E_2BIG && sv_semop(id, 0, &ann, &out, 0) == E_INVAL);
    CHECK(sv_rm(SV_SEM, id, &bob) == E_PERM && sv_rm(SV_SEM, id, &ann) == 0);
    CHECK(!g_wait[8].what && sv_semop(id, 8, &ann, &zero, 1) == E_INVAL);
    /* a number is not given again at once */
    int id2 = sv_get(SV_SEM, 5, 2, 01640, &ann);
    CHECK(id2 >= 0 && id2 != id && sv_rm(SV_SEM, id2, &root) == 0);

    id = sv_get(SV_SHM, 9, 5000, 01600, &ann);
    kshm_t* s;
    CHECK(id >= 0 && sv_shm(id, &bob, 0, &s) == E_ACCES && sv_shm(id, &ann, 1, &s) == 0 && s->size == 5000);
    s->maps = 1;
    kshm_put(s);
    sv_shm_used(s, 10, 1);
    CHECK(sv_stat(SV_SHM, id, &ann, st) == 0 && st[7] == 5000 && st[8] == 1000 && st[11] == 10 && st[12] == 10 && st[13] == 1);
    CHECK(sv_rm(SV_SHM, id, &ann) == 0 && sv_get(SV_SHM, 9, 0, 0, &ann) == E_NOENT);
    CHECK(sv_stat(SV_SHM, id, &ann, st) == 0 && (st[5] & 01000));
    s->maps = 0;
    sv_shm_used(s, 10, 0);
    CHECK(sv_stat(SV_SHM, id, &ann, st) == E_INVAL);

    id = sv_get(SV_MSG, 0, 0, 0600, &ann);
    CHECK(id >= 0 && sv_set(SV_MSG, id, &ann, 1000, 1000, 0600, 1 << 20) == E_PERM && sv_set(SV_MSG, id, &root, 1000, 1000, 0600, 1 << 20) == 0);
    long type = 0;
    char b[8];
    CHECK(sv_msgsnd(id, 0, &ann, 0, "a", 1) == E_INVAL && sv_msgsnd(id, 0, &ann, 1, "abcd", 4) == 0);
    CHECK(sv_msgrcv(id, 0, &ann, &type, b, 2, 0) == E_2BIG && sv_msgrcv(id, 0, &ann, &type, b, 2, MSG_NOERROR_) == 2 && type == 1);
    type = 4;
    CHECK(sv_msgrcv(id, 0, &ann, &type, b, 2, SV_NOWAIT) == E_NOMSG && sv_msgrcv(id, 0, &ann, &type, b, 2, 0) == E_AGAIN);
    sv_msgsnd(id, 0, &ann, 3, "left", 4);
    char text[4096];
    CHECK(sv_text(SV_MSG, text, sizeof(text)) > 100 && strchr(text, '\n')[1]);
    CHECK(sv_rm(SV_MSG, id, &ann) == 0);
    CHECK(!g_live && !g_held && !ipc_objects());
}

/* ── against this computer's own ── */

static int same_sems(unsigned seed, int calls) {
    srand(seed);
    int real = semget(IPC_PRIVATE, 4, 0600), id = sv_get(SV_SEM, 0, 4, 0600, &ann), wrong = 0;
    if (real < 0) return -1;
    for (int c = 0; c < calls && !wrong; c++) {
        struct sembuf a[4];
        sv_op_t b[4];
        int n = 1 + rand() % 4;
        for (int i = 0; i < n; i++) {
            int big = rand() % 40 == 0 ? 30000 : 6;
            a[i].sem_num = b[i].num = (uint16_t)(rand() % (rand() % 50 ? 4 : 5));
            a[i].sem_op = b[i].op = (int16_t)(rand() % 3 ? rand() % (2 * big + 1) - big : 0);
            a[i].sem_flg = IPC_NOWAIT;
            b[i].flags = SV_NOWAIT;
        }
        int r = semop(real, a, (size_t)n) ? -errno : 0, k = sv_semop(id, 0, &ann, b, (unsigned)n);
        if (k == -1000) k = E_AGAIN;
        if (r != k) { printf("semop %d: %d here, %d there\n", c, k, r); wrong = 1; }
        unsigned short va[4], vb[4];
        semctl(real, 0, GETALL, va);
        sv_semctl(id, 0, SV_GETALL, &ann, 0, vb, 4);
        if (memcmp(va, vb, sizeof(va))) { printf("semop %d: other values\n", c); wrong = 1; }
        if (rand() % 100 == 0) {
            int v = rand() % 40000 - 100, w = rand() % 4;
            r = semctl(real, w, SETVAL, v) ? -errno : 0;
            k = sv_semctl(id, w, SV_SETVAL, &ann, v, NULL, 0);
            if (r != k) { printf("SETVAL %d: %d here, %d there\n", v, k, r); wrong = 1; }
        }
    }
    semctl(real, 0, IPC_RMID);
    sv_rm(SV_SEM, id, &ann);
    return wrong;
}

static int same_messages(unsigned seed, int calls) {
    srand(seed);
    int real = msgget(IPC_PRIVATE, 0600), id = sv_get(SV_MSG, 0, 0, 0600, &ann), wrong = 0;
    if (real < 0) return -1;
    struct msqid_ds ds;
    msgctl(real, IPC_STAT, &ds);
    ds.msg_qbytes = 2000;
    msgctl(real, IPC_SET, &ds);
    sv_set(SV_MSG, id, &ann, 1000, 1000, 0600, 2000);
    for (int c = 0; c < calls && !wrong; c++) {
        struct { long type; char t[256]; } a, b;
        memset(&a, 0, sizeof(a));
        memset(&b, 0, sizeof(b));
        if (rand() % 2) {
            a.type = rand() % 30 ? 1 + rand() % 6 : 0;
            unsigned n = (unsigned)rand() % 200;
            for (unsigned i = 0; i < n; i++) a.t[i] = (char)rand();
            int r = msgsnd(real, &a, n, IPC_NOWAIT) ? -errno : 0, k = sv_msgsnd(id, 0, &ann, a.type, a.t, n);
            if (r != k) { printf("msgsnd %d: %d here, %d there\n", c, k, r); wrong = 1; }
        } else {
            long type = rand() % 13 - 6;
            size_t room = rand() % 10 ? 256 : (size_t)(rand() % 100);
            int fl = (rand() % 3 ? 0 : MSG_NOERROR) | (rand() % 5 ? 0 : MSG_EXCEPT);
            long r = msgrcv(real, &a, room, type, IPC_NOWAIT | fl), k;
            if (r < 0) r = -errno;
            b.type = type;
            k = sv_msgrcv(id, 0, &ann, &b.type, b.t, room, SV_NOWAIT | fl);
            if (r != k || (r >= 0 && (a.type != b.type || memcmp(a.t, b.t, (size_t)r)))) { printf("msgrcv %d (type %ld, flags %o): %ld here, %ld there\n", c, type, fl, k, r); wrong = 1; }
        }
    }
    msgctl(real, IPC_RMID, NULL);
    sv_rm(SV_MSG, id, &ann);
    return wrong;
}

static int same_queues(unsigned seed, int calls) {
    srand(seed);
    char name[64];
    snprintf(name, sizeof(name), "/banana-ipc-test-%d", (int)getpid());
    struct mq_attr at = { .mq_maxmsg = 7, .mq_msgsize = 100 };
    mqd_t real = mq_open(name, O_CREAT | O_EXCL | O_RDWR | O_NONBLOCK, 0600, &at);
    if (real == (mqd_t)-1) return -1;
    mq_unlink(name);
    kmq_t* q;
    int wrong = kmq_open("t", 0302, 0600, 7, 100, &ann, &q) != 0;
    kmq_unlink("t", &ann);
    for (int c = 0; c < calls && !wrong; c++) {
        char a[128], b[128];
        kmq_note_t note;
        unsigned pa = 0;
        uint32_t pb = 0;
        if (rand() % 2) {
            unsigned n = (unsigned)rand() % 102, prio = rand() % 50 ? (unsigned)rand() % 5 : 32768;
            for (unsigned i = 0; i < n; i++) a[i] = (char)rand();
            int r = mq_send(real, a, n, prio) ? -errno : 0, k = kmq_send(q, 0, a, n, prio, &note);
            if (r != k) { printf("mq_send %d: %d here, %d there\n", c, k, r); wrong = 1; }
        } else {
            size_t room = rand() % 20 ? 128 : 99;
            long r = mq_receive(real, a, room, &pa), k = kmq_recv(q, 0, b, room, &pb);
            if (r < 0) r = -errno;
            if (r != k || (r >= 0 && (pa != pb || memcmp(a, b, (size_t)r)))) { printf("mq_receive %d: %ld here, %ld there\n", c, k, r); wrong = 1; }
        }
    }
    mq_close(real);
    kmq_put(q);
    return wrong;
}

int main(void) {
    queues();
    rights();
    static const struct { const char* what; int (*fn)(unsigned, int); } both[3] = { { "semaphores", same_sems }, { "messages", same_messages }, { "message queues", same_queues } };
    for (int k = 0; k < 3; k++) {
        int r = 0;
        for (unsigned seed = 1; seed <= 20 && !r; seed++) r = both[k].fn(seed, 3000);
        if (r < 0) printf("this computer has no %s to compare with\n", both[k].what);
        else { checks++; bad += r; if (!r) printf("%s: 60000 random calls, the same answers as this computer's\n", both[k].what); }
    }
    CHECK(!g_live && !g_held && !ipc_objects());
    printf("%d checks, %d failed\n", checks, bad);
    return bad != 0;
}

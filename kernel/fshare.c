/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifdef __x86_64__
#include "fshare.h"
#include "../fs/fs.h"
#include "../drivers/rtc.h"
#include "../drivers/serial.h"
#include "kheap.h"
#include "kstring.h"
#include "task.h"
#include "uvm.h"

#define PG       4096u
#define RUN      64u                       /* pages looked at at a time */

typedef struct {
    int      idx;                          /* the file (kept: fs_opened) */
    kshm_t*  s;                            /* its pages; NULL: a free place */
    uint8_t* have;                         /* ... and which were read in */
    uint32_t pages;
    int      owner;                        /* the task writing it out or reading it in now + 1 */
    uint8_t  failed;                       /* (said once) */
} fshare_t;

#define FILES 1024
static fshare_t g_sh[FILES];
static int g_used;

static void reading(int idx, uint32_t off, uint32_t len);
static int  writing(int idx, int whole);
static void wrote(int idx, uint32_t off, uint32_t len);

static fshare_t* find(int idx) {
    for (int i = 0, seen = 0; i < FILES && seen < g_used; i++) {
        if (!g_sh[i].s) continue;
        seen++;
        if (g_sh[i].idx == idx || fs_same_file(g_sh[i].idx, idx)) return &g_sh[i];
    }
    return NULL;
}

int fshare_has(int idx) { return g_used && find(idx) != NULL; }

/* one at a time: 0 when this task has it already (its own reads and writes of
 * the file, on its behalf), else 1 */
static int enter(fshare_t* h) {
    int me = task_current_pid() + 1;
    if (h->owner == me) return 0;
    kshm_t* s = h->s;
    while (h->owner && h->s == s) task_sleep_ms(1);
    if (h->s != s) return 0;                           /* (gone meanwhile) */
    h->owner = me;
    return 1;
}

/* pages [k, k + n) of the file into its memory */
static int load(fshare_t* h, uint32_t k, uint32_t n) {
    uint32_t size = fs_file_info(h->idx)->size;
    uint8_t* b = NULL;
    int rc = 0;
    for (uint32_t i = 0; i < n && !rc; ) {
        if (h->have[k + i]) { i++; continue; }
        uint64_t at = (uint64_t)(k + i) * PG;
        uint32_t m = 1;
        while (m < RUN && i + m < n && !h->have[k + i + m]) m++;
        if (at < size) {
            uint32_t len = size - at < (uint64_t)m * PG ? (uint32_t)(size - at) : m * PG;
            if (!b && !(b = (uint8_t*)kmalloc((n < RUN ? n : RUN) * PG))) return -12;
            if (fs_read(h->idx, (uint32_t)at, b, len) != (int)len) rc = -5;
            else if (kshm_write(h->s, at, b, len) != (long)len) rc = -12;
        }
        if (!rc) memset(h->have + k + i, 1, m);
        i += m;
    }
    kfree(b);
    return rc;
}

/* what the programs wrote to pages of [off, off + len) into the file: the
 * pages written since they were mapped, where they differ from it */
static int flush(fshare_t* h, uint32_t off, uint32_t len) {
    uint32_t size = fs_file_info(h->idx)->size;
    uint64_t end = (uint64_t)off + len < size ? (uint64_t)off + len : size;
    uint32_t k = off / PG, last = (uint32_t)((end + PG - 1) / PG);
    if (last > h->pages) last = h->pages;
    uint8_t* mem = NULL, * was = NULL;
    int rc = 0;
    while (k < last) {
        uint32_t n = last - k < RUN ? last - k : RUN;
        uint8_t* w = kshm_written(h->s, k, n);
        if (!w) break;
        uint32_t i = 0;
        while (i < n && !w[k + i]) i++;
        if (i == n) { k += n; continue; }
        uint32_t m = 1;
        while (i + m < n && w[k + i + m]) m++;
        if (!mem) {
            uint32_t room = last - k < RUN ? last - k : RUN;      /* (no more than it takes: memory may be in small pieces) */
            mem = (uint8_t*)kmalloc(room * PG);
            was = (uint8_t*)kmalloc(room * PG);
            if (!mem || !was) { rc = -12; break; }
        }
        uint32_t p = k + i, at = p * PG, bytes = size - at < m * PG ? size - at : m * PG;
        memset(w + p, 0, m);                           /* (written again meanwhile: seen the next time) */
        uint32_t a = 0, b = bytes;
        if (kshm_read(h->s, at, mem, bytes) != (long)bytes) b = 0;
        else if (fs_read(h->idx, at, was, bytes) == (int)bytes) {
            while (a < b && mem[a] == was[a]) a++;
            while (b > a && mem[b - 1] == was[b - 1]) b--;
        }
        if (b > a && fs_write_opened(h->idx, at + a, mem + a, b - a) != 0) {
            rc = -5;
            w = kshm_written(h->s, k, 0);
            if (w) memset(w + p, 1, m);
            if (!h->failed) klog("mmap: a file mapped shared could not be written: its volume is full, or gone\n");
            h->failed = 1;
            break;
        }
        k = p + m;
    }
    kfree(mem);
    kfree(was);
    return rc;
}

static void drop(fshare_t* h) {
    kshm_t* s = h->s;
    int idx = h->idx;
    kfree(h->have);
    memset(h, 0, sizeof(*h));
    if (--g_used == 0) { g_fs_share_read = NULL; g_fs_share_write = NULL; g_fs_share_wrote = NULL; }
    kshm_put(s);
    fs_closed(idx);
}

/* room for n pages: 0 or -errno */
static int grow(fshare_t* h, uint32_t n) {
    if (n <= h->pages) return 0;
    uint8_t* have = (uint8_t*)kmalloc(n);
    if (!have) return -12;
    memset(have, 0, n);
    int rc = kshm_resize(h->s, (uint64_t)n * PG);
    if (!rc && kshm_track(h->s)) rc = -12;
    if (rc) { kfree(have); return rc == -27 ? -12 : rc; }
    if (h->have) memcpy(have, h->have, h->pages);
    kfree(h->have);
    h->have = have;
    h->pages = n;
    return 0;
}

long fshare_map(uspace_t* us, int idx, uintptr_t at, uint64_t off, uint64_t len, int prot, int ro) {
    if (!len || (off & (PG - 1))) return -22;
    if (off + len < off || off + len > UVM_SIZE) return -12;
    fs_file_t* f = fs_file_info(idx);
    if (!f || !f->used) return -9;
    uint64_t end = (off + len + PG - 1) & ~(uint64_t)(PG - 1), size = ((uint64_t)f->size + PG - 1) & ~(uint64_t)(PG - 1);
    /* (past the file's end: nothing yet - wrote() when it is longer) */
    uint64_t upto = end < size ? end : size > off ? size : off;
    if (upto > off && upto > KSHM_MAX_BYTES) return -12;
    fshare_t* h = find(idx);
    if (!h) {
        for (int i = 0; i < FILES && !h; i++) if (!g_sh[i].s) h = &g_sh[i];
        if (!h) return -23;
        kshm_t* s = kshm_new("");
        if (!s) return -12;
        if (kshm_track(s)) { kshm_put(s); return -12; }
        memset(h, 0, sizeof(*h));
        h->s = s;
        h->idx = idx;
        fs_opened(idx);
        g_used++;
        g_fs_share_read = reading;
        g_fs_share_write = writing;
        g_fs_share_wrote = wrote;
    }
    int mine = enter(h);
    if (!h->s) return -11;
    int rc = upto > off ? grow(h, (uint32_t)(upto / PG)) : 0;
    uint64_t have = (uint64_t)h->pages * PG < end ? (uint64_t)h->pages * PG : end;       /* (more, if it was longer once) */
    if (!rc && have > off) rc = load(h, (uint32_t)(off / PG), (uint32_t)((have - off) / PG));
    uintptr_t a = rc ? 0 : kshm_map_past(h->s, us, at, off, end - off, prot, ro);
    if (mine) h->owner = 0;
    if (!a && !kshm_maps(h->s)) drop(h);
    return a ? (long)a : rc ? rc : -12;
}

void fshare_idle(void) {
    for (int i = 0; i < FILES && g_used; i++) {
        fshare_t* h = &g_sh[i];
        if (!h->s || h->owner || kshm_maps(h->s) || !enter(h)) continue;
        flush(h, 0, ~0u);
        h->owner = 0;
        if (!kshm_maps(h->s)) drop(h);                 /* (not mapped again while it was written) */
    }
}

int fshare_sync(void) {
    int rc = 0;
    for (int i = 0; i < FILES && g_used; i++) {
        fshare_t* h = &g_sh[i];
        if (!h->s || !enter(h)) continue;
        if (flush(h, 0, ~0u)) rc = -5;
        h->owner = 0;
    }
    return rc;
}

/* fs/fs.c: [off, off + len) of file idx is about to be read */
static void reading(int idx, uint32_t off, uint32_t len) {
    fshare_t* h = find(idx);
    if (!h || !enter(h)) return;
    flush(h, off, len);
    h->owner = 0;
}

/* ... is about to be written (whole: all of it, or its length changes): nobody
 * else reads or writes it until wrote() */
static int writing(int idx, int whole) {
    fshare_t* h = find(idx);
    if (!h || !enter(h)) return 0;
    if (whole) flush(h, 0, ~0u);
    return 1;
}

/* ... was: the mappings show it */
static void wrote(int idx, uint32_t off, uint32_t len) {
    fshare_t* h = find(idx);
    if (!h || h->owner != task_current_pid() + 1) return;
    uint32_t size = fs_file_info(h->idx)->size;
    uint64_t end = (uint64_t)off + len, room = (uint64_t)h->pages * PG;
    if (end > room) end = room;
    uint8_t* b = off < end ? (uint8_t*)kmalloc(PG) : NULL;
    for (uint64_t at = off; b && at < end; ) {
        uint32_t in = (uint32_t)(at & (PG - 1)), n = PG - in;
        if (n > end - at) n = (uint32_t)(end - at);
        if (h->have[at / PG]) {
            uint32_t got = at < size ? (size - at < n ? (uint32_t)(size - at) : n) : 0;
            if (got && fs_read(h->idx, (uint32_t)at, b, got) != (int)got) got = 0;
            memset(b + got, 0, n - got);               /* (past its end: zeros) */
            kshm_write(h->s, at, b, n);
        }
        at += n;
    }
    kfree(b);
    /* longer: the mappings that went past its end show what is there now */
    uint32_t most = kshm_beyond(h->s), now = (uint32_t)(((uint64_t)size + PG - 1) / PG), had = h->pages;
    if (now > most) now = most;
    if (now > had && grow(h, now) == 0 && load(h, had, now - had) == 0) kshm_reach(h->s);
    h->owner = 0;
}

/* ── shared memory by name ─────────────────────────────────────────── */

#define NAMES 4096                      /* at most: the table begins with 64 and doubles */
typedef struct { char name[128]; kshm_t* s; uint32_t uid, gid, mode, made; } shment_t;
static shment_t* g_names;
static int g_nnames;                    /* the places in it */

/* a free place, or NULL */
static shment_t* name_place(void) {
    for (int i = 0; i < g_nnames; i++) if (!g_names[i].s) return &g_names[i];
    int n = g_nnames ? g_nnames * 2 : 64;
    shment_t* t = n <= NAMES ? (shment_t*)kzalloc((size_t)n * sizeof(*t)) : NULL;
    if (!t) return NULL;
    if (g_nnames) memcpy(t, g_names, (size_t)g_nnames * sizeof(*t));
    kfree(g_names);
    g_names = t;
    shment_t* e = &t[g_nnames];
    g_nnames = n;
    return e;
}

static shment_t* named(const char* name) {
    for (int i = 0; i < g_nnames; i++) if (g_names[i].s && !strcmp(g_names[i].name, name)) return &g_names[i];
    return NULL;
}

int shmname_open(const char* name, int flags, uint32_t mode, uint32_t uid, uint32_t gid, int how, kshm_t** out) {
    size_t n = strlen(name);
    if (!n || strchr(name, '/') || !strcmp(name, ".") || !strcmp(name, "..")) return n ? -2 : -21;
    if (n >= sizeof(g_names[0].name)) return -36;                          /* ENAMETOOLONG */
    shment_t* e = named(name);
    if (e && (flags & 0100) && (flags & 0200)) return -17;                 /* O_CREAT | O_EXCL: EEXIST */
    if (!e) {
        if (!(flags & 0100)) return -2;
        e = name_place();
        if (!e) return -28;                                                /* ENOSPC */
        kshm_t* s = kshm_new(name);
        if (!s) return -12;
        kshm_add_seals(s, KSHM_SEAL_SEAL);
        memset(e, 0, sizeof(*e));
        kstrlcpy(e->name, name, sizeof(e->name));
        e->uid = uid;
        e->gid = gid;
        e->mode = mode & 0777u;
        e->made = rtc_now_utc();
        e->s = s;
    } else if (uid) {
        uint32_t can = uid == e->uid ? e->mode >> 6 : gid == e->gid ? e->mode >> 3 : e->mode;
        if (((how & 1) && !(can & 4)) || ((how & 2) && !(can & 2))) return -13;
    }
    if ((flags & 01000) && (how & 2)) {                                    /* O_TRUNC */
        int rc = kshm_resize(e->s, 0);
        if (rc) return rc;
    }
    kshm_ref(e->s);
    *out = e->s;
    return 0;
}

int shmname_unlink(const char* name, uint32_t uid) {
    shment_t* e = named(name);
    if (!e) return -2;
    if (uid && uid != e->uid) return -13;                                  /* EACCES: what shm_unlink and sem_unlink say */
    kshm_t* s = e->s;
    memset(e, 0, sizeof(*e));
    kshm_put(s);                                                           /* (who has it open or mapped keeps it) */
    return 0;
}

static void about(const shment_t* e, shmname_t* st) {
    st->s = e->s;
    st->size = kshm_size(e->s);
    st->uid = e->uid;
    st->gid = e->gid;
    st->mode = e->mode;
    st->mtime = e->made;
}

int shmname_stat(const char* name, shmname_t* st) {
    shment_t* e = named(name);
    if (!e) return -2;
    about(e, st);
    return 0;
}

int shmname_of(const kshm_t* s, shmname_t* st) {
    for (int i = 0; i < g_nnames; i++) if (s && g_names[i].s == s) { about(&g_names[i], st); return 1; }
    return 0;
}

const char* shmname_next(int* at, shmname_t* st) {
    while (*at < g_nnames) {
        shment_t* e = &g_names[(*at)++];
        if (e->s) { about(e, st); return e->name; }
    }
    return NULL;
}

void shmname_chmod(kshm_t* s, uint32_t mode, uint32_t uid) {
    for (int i = 0; i < g_nnames; i++) if (g_names[i].s == s && (!uid || uid == g_names[i].uid)) g_names[i].mode = mode & 0777u;
}
#endif

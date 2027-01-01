/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "smp.h"
#include "hostname.h"
#include "fs.h"
#include "confined.h"
#include "rtc.h"
#include "tz.h"
#include "terminal.h"
#include "types.h"
#include "kheap.h"
#include "kstring.h"
#include "serial.h"
#include "task.h"
#include "timer.h"

#define FS_HOME_PATH "/home/banana"

/* The folder and file tables grow a chunk at a time as they fill; a chunk
 * never moves once made, so an entry's address (fs_get_file) stays valid. */
#define CHUNK 256
static fs_dir_t*  g_dch[FS_MAX_DIRS / CHUNK];
static fs_file_t* g_fch[FS_MAX_FILES / CHUNK];
static int        g_dslots, g_fslots;      /* entries made so far */
static int        g_dfree = 1, g_ffree;    /* no free entry below these */
#define D(i) (g_dch[(i) / CHUNK][(i) % CHUNK])
#define F(i) (g_fch[(i) / CHUNK][(i) % CHUNK])

/* Names are found through hash tables keyed by (folder, name), and every
 * folder keeps lists of its subfolders and files: a lookup or a listing
 * costs the same with 50 files as with 50000. */
#define DHASH 16384
#define FHASH 65536
static int32_t g_dhash[DHASH], g_fhash[FHASH];

/* the current folder: each task's own (kernel/task.c); below 0: it was
 * deleted - a path from there leads nowhere (ENOENT), but ".." does: to the
 * folder it was in, -2 - cwd. One from / does as always */
#define cwd (*task_cwd_slot())
static int       home_dir = 0;   /* dir index of /home/banana */

/* mounted volumes (USB sticks): index = mount id, 0 unused */
typedef struct {
    int                   used;
    int                   root;     /* dir index of the mount point */
    const fs_mount_ops_t* ops;
    void*                 ctx;
    char                  point[FS_PATH_LEN];
} mount_t;
static mount_t mounts[FS_MAX_MOUNTS + 1];
/* the last failure was the disk's / a permission check (EACCES) - one of
 * each per core: lookups run on other cores too (fs_stat_now) */
static int     g_io_err_c[SMP_MAX_CPUS];
static int     g_perm_err_c[SMP_MAX_CPUS];
#define g_io_err   (g_io_err_c[cpu_id()])
#define g_perm_err (g_perm_err_c[cpu_id()])
static int     g_ready;       /* the tree is set up (fs_init / a loaded disk) */

static void dir_abs_path(int idx, char* buf, int buflen);
static void clear_tree(void);

/* ── string helpers ─────────────────────────────────────────────── */
static void k_strcpy(char* dst, const char* src, int max) {
    int i = 0;
    while (i < max - 1 && src[i]) { dst[i] = src[i]; i++; }
    dst[i] = '\0';
}
static int k_strcmp(const char* a, const char* b) {
    while (*a && *a == *b) { a++; b++; }
    return (unsigned char)*a - (unsigned char)*b;
}
static uint32_t k_strlen(const char* s) {
    uint32_t n = 0;
    while (s[n]) n++;
    return n;
}
static int k_strstr(const char* hay, const char* needle) {
    if (!*needle) return 1;
    for (int i = 0; hay[i]; i++) {
        int j = 0;
        while (needle[j] && hay[i + j] == needle[j]) j++;
        if (!needle[j]) return 1;
    }
    return 0;
}

/* ── mounts ─────────────────────────────────────────────────────── */

/* the installed disk: what "no mount" (0) is written through to, if set */
static mount_t g_sys;

static mount_t* mount_of(int m) {
    if (m == 0) return g_sys.used ? &g_sys : NULL;
    return (m > 0 && m <= FS_MAX_MOUNTS && mounts[m].used) ? &mounts[m] : NULL;
}

void fs_set_system_backend(const fs_mount_ops_t* ops, void* ctx, uint32_t root_node) {
    g_sys.used = ops != NULL;
    g_sys.ops = ops;
    g_sys.ctx = ctx;
    g_sys.root = 0;
    if (ops && g_dslots > 0) D(0).node = root_node;
}

int fs_has_system_backend(void) { return g_sys.used; }


/* ── path helpers ───────────────────────────────────────────────── */

/* Splits the next '/'-delimited component off *p into out, skipping any
 * leading/duplicate slashes. Returns 0 once nothing is left. */
static int next_component(const char** p, char* out, int outlen) {
    const char* s = *p;
    while (*s == '/') s++;
    if (!*s) { *p = s; return 0; }
    int i = 0;
    while (s[i] && s[i] != '/') {
        if (i < outlen - 1) out[i] = s[i];
        i++;
    }
    out[(i < outlen - 1) ? i : (outlen - 1)] = '\0';
    *p = s + i;
    return 1;
}

/* Expands a leading "~" (home) into FS_HOME_PATH; otherwise copies as-is. */
/* the logged-in user's home (~ for the kernel's own commands and windows) */
static char g_home_path[64] = FS_HOME_PATH;
void fs_set_home(const char* path) { k_strcpy(g_home_path, path && path[0] ? path : FS_HOME_PATH, sizeof(g_home_path)); }
const char* fs_home_path(void) { return g_home_path; }
const char* fs_home_join(const char* rel) {
    static char buf[32][FS_PATH_LEN];      /* (shared by every task: a caller keeping the pointer across a long job got it overwritten with 8) */
    static unsigned k;
    char* o = buf[k++ & 31];
    k_strcpy(o, g_home_path, FS_PATH_LEN);
    int n = k_strlen(o);
    k_strcpy(o + n, rel ? rel : "", FS_PATH_LEN - n);
    return o;
}

static void expand_tilde(const char* in, char* out, int outlen) {
    if (in && in[0] == '~' && (in[1] == '\0' || in[1] == '/')) {
        int i = 0;
        const char* h = g_home_path;
        while (h[i] && i < outlen - 1) { out[i] = h[i]; i++; }
        const char* rest = in + 1;
        int j = 0;
        while (rest[j] && i < outlen - 1) { out[i++] = rest[j++]; }
        out[i] = '\0';
    } else {
        k_strcpy(out, in ? in : "", outlen);
    }
}

/* ── the tables ─────────────────────────────────────────────────── */

/* makes entries up to (not including) n: 0, or -1 (limit / no memory) */
static int grow_dirs(int n) {
    while (g_dslots < n) {
        if (g_dslots >= FS_MAX_DIRS) return -1;
        fs_dir_t* c = (fs_dir_t*)kzalloc(CHUNK * sizeof(fs_dir_t));
        if (!c) return -1;
        for (int k = 0; k < CHUNK; k++) {
            c[k].hnext = -2;
            c[k].sib = c[k].kid_dir = c[k].last_dir = c[k].kid_file = c[k].last_file = -1;
        }
        g_dch[g_dslots / CHUNK] = c;
        __sync_synchronize();               /* (another core may look: the chunk first) */
        g_dslots += CHUNK;
    }
    return 0;
}

static int grow_files(int n) {
    while (g_fslots < n) {
        if (g_fslots >= FS_MAX_FILES) return -1;
        fs_file_t* c = (fs_file_t*)kzalloc(CHUNK * sizeof(fs_file_t));
        if (!c) return -1;
        for (int k = 0; k < CHUNK; k++) { c[k].hnext = -2; c[k].sib = -1; c[k].lnext = -1; }
        g_fch[g_fslots / CHUNK] = c;
        __sync_synchronize();
        g_fslots += CHUNK;
    }
    return 0;
}

/* a free entry (not marked used yet), or -1 */
static int new_dir_slot(void) {
    for (int i = g_dfree; ; i++) {
        if (i >= g_dslots && grow_dirs(i + 1) != 0) return -1;
        if (!D(i).used) { g_dfree = i; return i; }
    }
}

static int new_file_slot(void) {
    for (int i = g_ffree; ; i++) {
        if (i >= g_fslots && grow_files(i + 1) != 0) return -1;
        if (!F(i).used && !F(i).loading) { g_ffree = i; return i; }
    }
}

static int file_index(const fs_file_t* f) {
    for (int c = 0; c < g_fslots / CHUNK; c++)
        if (f >= g_fch[c] && f < g_fch[c] + CHUNK) return c * CHUNK + (int)(f - g_fch[c]);
    return -1;
}

static uint32_t name_hash(int parent, const char* s) {
    uint32_t h = 2166136261u ^ ((uint32_t)parent * 0x9E3779B1u);
    while (*s) { h ^= (uint8_t)*s++; h *= 16777619u; }
    return h;
}

/* ── lookups on other cores (fs_stat_now, fs_readdir_now) ─────────
 * The tables change only on the boot core. Another core looks things up
 * meanwhile, optimistically: g_tree_seq is odd while an entry is linked
 * into or out of the tree (or many are, a snapshot loaded), and moves on
 * after; such a lookup is good only if the number was even and is the same
 * after it. It loads nothing: a folder not read from the disk yet, or a
 * link's target, sets this core's g_ap_miss - the boot core does those.
 * The tables are chunks that never move or go away, names are inside the
 * entries: a lookup racing a change reads stale entries, never freed memory */
static volatile uint32_t g_tree_seq;
static int g_tree_depth;
static volatile uint8_t g_ap_miss[SMP_MAX_CPUS];
static void tree_begin(void) { if (g_tree_depth++ == 0) { g_tree_seq++; __sync_synchronize(); } }
static void tree_end(void)   { if (--g_tree_depth == 0) { __sync_synchronize(); g_tree_seq++; } }
static inline int on_ap(void) { return cpu_id() != 0; }

/* Adds an entry (used, its name and parent set) to its bucket and to its
 * folder's list (at the end: listings keep the creation order). */
static void link_dir_(int i) {
    fs_dir_t* d = &D(i);
    if (d->hnext != -2 || d->parent_dir < 0) return;
    uint32_t b = name_hash(d->parent_dir, d->name) & (DHASH - 1);
    d->hnext = g_dhash[b];
    g_dhash[b] = i;
    d->sib = -1;
    if (d->parent_dir < g_dslots) {
        fs_dir_t* p = &D(d->parent_dir);
        if (p->last_dir >= 0) D(p->last_dir).sib = i; else p->kid_dir = i;
        p->last_dir = i;
    }
}

static void link_file_(int i) {
    fs_file_t* f = &F(i);
    if (f->hnext != -2 || f->parent_dir < 0) return;
    uint32_t b = name_hash(f->parent_dir, f->name) & (FHASH - 1);
    f->hnext = g_fhash[b];
    g_fhash[b] = i;
    f->sib = -1;
    if (f->parent_dir < g_dslots) {
        fs_dir_t* p = &D(f->parent_dir);
        if (p->last_file >= 0) F(p->last_file).sib = i; else p->kid_file = i;
        p->last_file = i;
    }
}

/* takes an entry out of both again (before its name or parent change) */
static void unlink_dir_(int i) {
    fs_dir_t* d = &D(i);
    if (d->hnext == -2) return;
    int32_t* pp = &g_dhash[name_hash(d->parent_dir, d->name) & (DHASH - 1)];
    while (*pp >= 0 && *pp != i) pp = &D(*pp).hnext;
    if (*pp == i) *pp = d->hnext;
    if (d->parent_dir >= 0 && d->parent_dir < g_dslots) {
        fs_dir_t* p = &D(d->parent_dir);
        for (int c = p->kid_dir, prev = -1; c >= 0; prev = c, c = D(c).sib) {
            if (c != i) continue;
            if (prev >= 0) D(prev).sib = d->sib; else p->kid_dir = d->sib;
            if (p->last_dir == i) p->last_dir = prev;
            break;
        }
    }
    d->hnext = -2;
    d->sib = -1;
}

static void unlink_file_(int i) {
    fs_file_t* f = &F(i);
    if (f->hnext == -2) return;
    int32_t* pp = &g_fhash[name_hash(f->parent_dir, f->name) & (FHASH - 1)];
    while (*pp >= 0 && *pp != i) pp = &F(*pp).hnext;
    if (*pp == i) *pp = f->hnext;
    if (f->parent_dir >= 0 && f->parent_dir < g_dslots) {
        fs_dir_t* p = &D(f->parent_dir);
        for (int c = p->kid_file, prev = -1; c >= 0; prev = c, c = F(c).sib) {
            if (c != i) continue;
            if (prev >= 0) F(prev).sib = f->sib; else p->kid_file = f->sib;
            if (p->last_file == i) p->last_file = prev;
            break;
        }
    }
    f->hnext = -2;
    f->sib = -1;
}

static void link_dir(int i)    { tree_begin(); link_dir_(i); tree_end(); }
static void link_file(int i)   { tree_begin(); link_file_(i); tree_end(); }
static void unlink_dir(int i)  { tree_begin(); unlink_dir_(i); tree_end(); }
static void unlink_file(int i) { tree_begin(); unlink_file_(i); tree_end(); }

/* empty buckets and lists, nothing linked */
static void reset_links(void) {
    memset(g_dhash, 0xFF, sizeof(g_dhash));
    memset(g_fhash, 0xFF, sizeof(g_fhash));
    for (int i = 0; i < g_dslots; i++) {
        fs_dir_t* d = &D(i);
        d->hnext = -2;
        d->sib = d->kid_dir = d->last_dir = d->kid_file = d->last_file = -1;
    }
    for (int i = 0; i < g_fslots; i++) { F(i).hnext = -2; F(i).sib = -1; }
}

/* after a whole tree was put in the tables directly (loading a disk) */
static void relink_all(void) {
    tree_begin();
    reset_links();
    for (int i = 1; i < g_dslots; i++) if (D(i).used) link_dir(i);
    for (int i = 0; i < g_fslots; i++) if (F(i).used) link_file(i);
    tree_end();
}

/* ── folders read when used (the ext4 disk) ─────────────────────── */

static int (*g_dir_loader)(int dir, uint32_t node);

void fs_set_dir_loader(int (*load)(int dir, uint32_t node)) { g_dir_loader = load; }

static int load_dir(int d) {
    int mnt = D(d).mnt;
    if (!mnt) return g_dir_loader ? g_dir_loader(d, D(d).node) : 0;
    return mounts[mnt].used && mounts[mnt].ops->load_dir ? mounts[mnt].ops->load_dir(mounts[mnt].ctx, d, D(d).node) : 0;
}

void fs_set_unread(int dir) {
    if (dir < 0 || dir >= g_dslots || !D(dir).used) return;
    if (D(dir).mnt ? mounts[D(dir).mnt].ops->load_dir != NULL : g_dir_loader != NULL) D(dir).unread = 1;
}

/* folder d's entries in the tables (read from the disk the first time) */
static void populate(int d) {
    if (d < 0 || d >= g_dslots) return;
    D(d).last_use = timer_ms();
    if (on_ap()) { if (D(d).unread || D(d).reader) g_ap_miss[cpu_id()] = 1; return; }
    /* another task is reading it in, and waits for the disk: half of its
     * entries are not there yet (the reader's own lookups go on) */
    int me = task_current_pid() + 1;
    while (D(d).reader && D(d).reader != me) task_sleep_ms(1);
    if (!D(d).unread) return;
    D(d).reader = me;
    D(d).unread = 0;                                 /* (first: the loader's own lookups must not come back here) */
    int r = load_dir(d);
    if (r != 0) g_io_err = 1;
    if (r == -2) D(d).unread = 1;                    /* (no memory for all of it: read again the next time) */
    D(d).reader = 0;
}

void fs_populate(int dir) { populate(dir); }

static int find_dir_in(int parent, const char* name_in) {
    populate(parent);
    char name[FS_NAME_LEN];
    k_strcpy(name, name_in, FS_NAME_LEN);
    int n = 0;
    for (int i = g_dhash[name_hash(parent, name) & (DHASH - 1)]; i >= 0 && n++ <= g_dslots; i = D(i).hnext)
        if (D(i).used && D(i).parent_dir == parent && k_strcmp(D(i).name, name) == 0)
            return i;
    return -1;
}

static int find_file_in(int parent, const char* name_in) {
    populate(parent);
    char name[FS_NAME_LEN];
    k_strcpy(name, name_in, FS_NAME_LEN);
    int n = 0;
    for (int i = g_fhash[name_hash(parent, name) & (FHASH - 1)]; i >= 0 && n++ <= g_fslots; i = F(i).hnext)
        if (F(i).used && F(i).parent_dir == parent && k_strcmp(F(i).name, name) == 0)
            return i;
    return -1;
}

/* a file's data being read in (a stick, the disk) - another task waits for it */
static void settle(fs_file_t* f) {
    while (f->loading) task_sleep_ms(1);
}

/* files kept on the installed disk (fs/fsdisk.c) */
static int (*g_disk_read)(int idx, uint8_t* buf, uint32_t size);
static int (*g_disk_read_range)(int idx, uint32_t off, uint8_t* buf, uint32_t len);
static int (*g_disk_clean)(int idx, uint32_t data_gen);
void fs_set_disk_ops(int (*read)(int idx, uint8_t* buf, uint32_t size),
                     int (*read_range)(int idx, uint32_t off, uint8_t* buf, uint32_t len),
                     int (*clean)(int idx, uint32_t data_gen)) {
    g_disk_read = read;
    g_disk_read_range = read_range;
    g_disk_clean = clean;
}

/* ── hard links ──
 * The names of one file are entries in a ring (lnext), each with its own
 * name and folder, sharing what an inode holds: the data (the same content
 * buffer), its size, the disk's node, the mode, owner and dates. A change
 * made through one name is copied to the others (links_sync); the data is
 * freed with the last name. */
static int in_ring(int i) { return F(i).lnext >= 0 && F(i).lnext != i; }

/* The time of an operation: one for all it changes, and the same on the disk
 * (fs/ext4.c asks task_op_time too): a file's date does not move at a restart */
typedef struct { uint64_t* at; uint64_t was; } op_t;
static op_t op_begin(void) {
    op_t o = { task_op_time(), 0 };
    o.was = *o.at;
    if (!o.was) *o.at = rtc_now_utc_ns_near();
    return o;
}
static void op_end(op_t* o) { *o->at = o->was; }
#define OPERATION() __attribute__((cleanup(op_end), unused)) op_t operation = op_begin()

/* ── names being made ──
 * An entry is in the tables only once the disk has it, and the disk is waited
 * for: another task that asks for the same name meanwhile would find nothing
 * there and make it too (two programs taking one lock file, two `mkdir -p`).
 * It waits here instead, then finds what the first one made. A task's own
 * calls inside each other go on. */
#define MAKING 16
static struct { int task, dir, depth; char name[FS_NAME_LEN]; } g_making[MAKING];
static int making_begin(int dir, const char* name_in) {
    int me = task_current_pid() + 1;
    char name[FS_NAME_LEN];
    k_strcpy(name, name_in, FS_NAME_LEN);
    for (;;) {
        int at = -1, busy = 0;
        for (int i = 0; i < MAKING && !busy; i++) {
            if (!g_making[i].task) { if (at < 0) at = i; continue; }
            if (g_making[i].dir != dir || k_strcmp(g_making[i].name, name) != 0) continue;
            if (g_making[i].task == me) { g_making[i].depth++; return i; }
            busy = 1;
        }
        if (!busy && at >= 0) {
            g_making[at].task = me;
            g_making[at].dir = dir;
            g_making[at].depth = 1;
            k_strcpy(g_making[at].name, name, FS_NAME_LEN);
            return at;
        }
        task_sleep_ms(1);
    }
}
static void making_end(int* at) { if (--g_making[*at].depth == 0) g_making[*at].task = 0; }
#define MAKE_NAME(dir, name) __attribute__((cleanup(making_end), unused)) int making = making_begin(dir, name)

uint64_t fs_time_now(void) {
    uint64_t t = *task_op_time();
    if (!t) t = rtc_now_utc_ns_near();
    return FS_TIME(t / 1000000000u, t % 1000000000u);
}
/* (e's data changed: so did e) */
#define CHANGED(e) do { uint64_t now_ = fs_time_now(); PUT((e).mtime, (e).mns, now_); PUT((e).ctime, (e).cns, now_); } while (0)
#define PUT(s, ns, when) do { uint64_t when_ = (when); (s) = FS_TIME_S(when_); (ns) = FS_TIME_NS(when_); } while (0)

static void links_sync(int i) {
    if (i < 0 || !in_ring(i)) return;
    const fs_file_t* s = &F(i);
    for (int j = s->lnext, n = 0; j != i && j >= 0 && n < FS_MAX_FILES; j = F(j).lnext, n++) {
        fs_file_t* d = &F(j);
        d->content = s->content;
        d->size = s->size;
        d->cap = s->cap;
        d->loaded = s->loaded;
        d->loading = s->loading;
        d->node = s->node;
        d->data_gen = s->data_gen;
        d->last_use = s->last_use;
        d->mtime = s->mtime;
        d->mns = s->mns;
        d->ans = s->ans;
        d->ctime = s->ctime;
        d->cns = s->cns;
        d->btime = s->btime;
        d->atime = s->atime;
        d->mode = s->mode;
        d->uid = s->uid;
        d->gid = s->gid;
        d->sock = s->sock;
    }
}

/* takes name i out of its ring (the others keep the data) */
static void ring_leave(int i) {
    if (!in_ring(i)) { F(i).lnext = -1; return; }
    tree_begin();
    int p = F(i).lnext;
    while (F(p).lnext != i) p = F(p).lnext;
    F(p).lnext = F(i).lnext;
    if (F(p).lnext == p) F(p).lnext = -1;
    F(i).lnext = -1;
    tree_end();
}

/* ── files deleted while they are in use ──
 * A file's entry stays while a program has it open (opens) or something works
 * on its data (pins), as an inode does on Unix: without a name, in no folder
 * (gone), read and written by its index as before. The last of them lets it
 * go (done_with). Its number would be another file's otherwise, and what is
 * written to the deleted file would go there.
 * The ext4 disk keeps the data meanwhile; a volume that cannot (FAT): RAM. */
#define NOWHERE 0xFFFFu                      /* F().mnt: on no volume, the data is in RAM only */
static volatile int g_let_later;             /* one was closed on another core: fs_trim lets it go */

/* ── one writer at a time ──
 * A change to a file's data waits for the disk, and the other tasks run: one
 * that changed the same file meanwhile - a log that several programs write,
 * `make -j4 > log` - found its end where it had been. It put its text over the
 * first one's or, in the copy in RAM, past the room made for that, into
 * whatever the kernel's heap had there. Every name of a file is the file; a
 * task's own calls inside each other go on. (A program's memory is not touched
 * meanwhile - kernel/app.c copies it first: a program stopped there, for want
 * of a page, would never let go.) What maps a file shared comes first
 * (share_write), then this. */
#define WRITING 32
static struct { int task, idx, depth; } g_writing[WRITING];
static int g_nwriting;

static int written_now(int i) {
    for (int k = 0; g_nwriting && k < WRITING; k++) if (g_writing[k].task && g_writing[k].idx == i) return 1;
    return 0;
}
/* another task writes to file i, by this name or another */
static int other_writes(int i) {
    int me = task_current_pid() + 1;
    for (int k = 0; g_nwriting && k < WRITING; k++)
        if (g_writing[k].task && g_writing[k].task != me && fs_same_file(g_writing[k].idx, i)) return 1;
    return 0;
}
/* its copy in RAM is being used as it is (fs_hold), by a name of it */
static int held_now(int i) {
    int j = i;
    do {
        if (F(j).held) return 1;
        j = F(j).lnext;
    } while (j >= 0 && j != i);
    return 0;
}
static int write_begin(int i, int moves) {           /* moves: 0 - its copy in RAM is only read in, or looked at */
    int me = task_current_pid() + 1;
    if (i < 0 || me <= 0) return -1;                 /* (the start, before there are tasks) */
    for (;;) {
        int at = -1, busy = moves && held_now(i);
        for (int k = 0; k < WRITING && !busy; k++) {
            if (!g_writing[k].task) { if (at < 0) at = k; continue; }
            if (!fs_same_file(g_writing[k].idx, i)) continue;
            if (g_writing[k].task == me) { g_writing[k].depth++; return k; }
            busy = 1;
        }
        if (!busy && at >= 0) {
            g_writing[at].task = me;
            g_writing[at].idx = i;
            g_writing[at].depth = 1;
            g_nwriting++;
            return at;
        }
        F(i).pins++;                                 /* (its number stays its own meanwhile) */
        task_sleep_ms(1);
        F(i).pins--;
    }
}
static void done_with(int i);
static void write_end(int* at) {
    if (*at < 0 || --g_writing[*at].depth) return;
    g_writing[*at].task = 0;
    g_nwriting--;
    done_with(g_writing[*at].idx);                   /* (deleted meanwhile) */
}
#define WRITES(i) __attribute__((cleanup(write_end), unused)) int writes = write_begin(i, 1)
#define LOADS(i)  __attribute__((cleanup(write_end), unused)) int loads = write_begin(i, 0)

static int in_use(int i)  { return F(i).opens || F(i).pins || written_now(i); }
static int in_tree(int i) { return F(i).used && !F(i).gone; }

/* names the file has (0: gone) */
static uint32_t names(int i) {
    uint32_t n = !F(i).gone;
    int steps = 0;
    for (int j = F(i).lnext; j >= 0 && j != i && steps++ < FS_MAX_FILES; j = F(j).lnext) n += !F(j).gone;
    return n;
}

static int same_file(int a, int b) {
    if (a == b) return 1;
    if (!in_ring(a)) return 0;
    for (int j = F(a).lnext; j != a; j = F(j).lnext) if (j == b) return 1;
    return 0;
}

int fs_same_file(int a, int b) {
    return a == b || (a >= 0 && b >= 0 && a < g_fslots && b < g_fslots && F(a).used && F(b).used && same_file(a, b));
}

static int file_index(const fs_file_t* f);

/* the file is in use: the last to be dropped from RAM */
static void used_now(fs_file_t* f) {
    f->last_use = timer_ms();
    if (f->lnext >= 0) links_sync(file_index(f));
}

/* bumped by every change to the tree or a file (the disk autosave watches it) */
static uint32_t g_fs_gen = 1;
static void touched(void) { g_fs_gen++; }
static void dir_changed(int d);
uint32_t fs_generation(void) { return g_fs_gen; }

/* ── modes and permissions ──────────────────────────────────────── */

static uint32_t dmode(int d) { return D(d).mode ? D(d).mode : FS_MODE_DIR; }
static uint32_t fmode(int i) { return F(i).mode ? F(i).mode : FS_MODE_FILE; }
static int      is_link(int i) { return (F(i).mode & FS_S_IFMT) == FS_S_IFLNK; }

/* Whose rights a file operation has: the calling task's credential
 * (an app's file system call, a user's command: fs_cred_swap) - or none,
 * the kernel's own work, which keeps the rules from before users: only
 * the owner's w bit decides. A credential gets Unix's: root may do
 * anything (but run a file nobody may run); others the owner's, the
 * group's or the others' bits; every folder on the way must be
 * searchable (x); in a sticky folder (/tmp) only an entry's owner - or
 * the folder's - removes or renames it. */
static const fs_cred_t* cred(void) { return (const fs_cred_t*)*task_cred_slot(); }

const fs_cred_t* fs_cred_swap(const fs_cred_t* c) {
    const void** slot = task_cred_slot();
    const fs_cred_t* old = (const fs_cred_t*)*slot;
    *slot = c;
    return old;
}

const fs_cred_t* fs_cred_current(void) { return cred(); }

static int in_groups(const fs_cred_t* c, uint32_t gid) {
    if (c->gid == gid) return 1;
    for (int k = 0; k < c->ngroups && k < FS_CRED_GROUPS; k++) if (c->groups[k] == gid) return 1;
    return 0;
}

/* want: 4 read, 2 write, 1 search / run - of an entry of mode, uid, gid */
static int allowed(const fs_cred_t* c, uint32_t mode, uint32_t uid, uint32_t gid, uint32_t want) {
    if (c->uid == 0) return !(want & 1) || (mode & 0111u) || (mode & FS_S_IFMT) == FS_S_IFDIR;
    uint32_t bits = c->uid == uid ? (mode >> 6) : in_groups(c, gid) ? (mode >> 3) : mode;
    return (bits & want & 7u) == (want & 7u);
}

int fs_cred_may(const fs_cred_t* c, uint32_t mode, uint32_t uid, uint32_t gid, uint32_t want) { return allowed(c, mode, uid, gid, want); }

/* does entry idx lie where the caller may still go (kernel/confined.h)? A folder
 * is searched by who may read it. want as fs_access_entry's */
static int within(const fs_cred_t* c, int is_dir, int idx, uint32_t want) {
    if (!c || !c->only) return 1;
    char at[FS_PATH_LEN];
    if (is_dir) {
        dir_abs_path(idx, at, sizeof(at));
        if (want & 1u) want = (want & ~1u) | 4u;
    } else fs_file_path(idx, at, sizeof(at));
    if (at[0] && confine_path(c->only, at, want)) return 1;
    g_perm_err = 1;
    return 0;
}

/* every folder from d up to / searchable */
static int searchable(const fs_cred_t* c, int d) {
    for (int n = 0; d >= 0 && n < FS_MAX_DIRS; n++) {
        if (!allowed(c, dmode(d), D(d).uid, D(d).gid, 1)) return 0;
        if (d == 0) break;
        d = D(d).parent_dir;
    }
    return 1;
}

/* on a volume where nothing can change */
static int read_only(int mnt) {
    mount_t* m = mnt ? mount_of(mnt) : NULL;
    if (!m || !m->ops->read_only) return 0;
    g_perm_err = 2;
    return 1;
}

static int dir_writable(int d) {
    const fs_cred_t* c = cred();
    if (!within(c, 1, d, 2) || read_only(D(d).mnt)) return 0;
    if (c && D(d).mnt && searchable(c, d)) return 1;        /* (a FAT / exFAT stick: no owners - the user's) */
    if (!c ? (dmode(d) & 0200u) != 0 : (searchable(c, d) && allowed(c, dmode(d), D(d).uid, D(d).gid, 3))) return 1;
    g_perm_err = 1;
    return 0;
}

static int file_writable(int i) {
    if ((F(i).mode & FS_S_IFMT) == FS_S_IFIFO) return 0;    /* (nothing is ever in a named pipe's file) */
    const fs_cred_t* c = cred();
    if (!within(c, 0, i, 2) || read_only(F(i).mnt)) return 0;
    if (c && F(i).mnt && searchable(c, F(i).parent_dir)) return 1;
    if (!c ? (fmode(i) & 0200u) != 0 : (searchable(c, F(i).parent_dir) && allowed(c, fmode(i), F(i).uid, F(i).gid, 2))) return 1;
    g_perm_err = 1;
    return 0;
}

/* an entry (owned by uid) of folder d may go or be renamed: the folder
 * writable, and if it is sticky the caller owns the entry or the folder */
static int may_unlink(int d, uint32_t uid) {
    if (!dir_writable(d)) return 0;
    const fs_cred_t* c = cred();
    if (c && c->uid != 0 && (dmode(d) & 01000u) && c->uid != uid && c->uid != D(d).uid) { g_perm_err = 1; return 0; }
    return 1;
}

/* may the caller follow link i? Not one that somebody else left in a sticky
 * folder everybody writes to (/tmp), root neither: a name there that root's
 * command writes to must not lead it to /etc. The folder's owner's are
 * followed. (Linux: fs.protected_symlinks) */
static int may_follow(int i) {
    const fs_cred_t* c = cred();
    int d = F(i).parent_dir;
    if (!c || d < 0 || (dmode(d) & 01002u) != 01002u || F(i).uid == c->uid || F(i).uid == D(d).uid) return 1;
    g_perm_err = 1;
    return 0;
}

/* may the caller give file i another name? Its owner and root; others a plain
 * file they may read and write, that does not run as its owner: a name of
 * their own keeps a file when the owner deletes or replaces it.
 * (Linux: fs.protected_hardlinks) */
static int may_link(int i) {
    const fs_cred_t* c = cred();
    uint32_t m = fmode(i);
    if (!within(c, 0, i, 6)) return 0;                   /* (a second name in a folder it may write would give it more) */
    if (!c || c->uid == 0 || c->uid == F(i).uid) return 1;
    return ((m & FS_S_IFMT) == FS_S_IFREG || !(m & FS_S_IFMT)) && !(m & 04000u) && (m & 02010u) != 02010u && allowed(c, m, F(i).uid, F(i).gid, 6);
}

int fs_access_entry(int is_dir, int idx, uint32_t want) {
    const fs_cred_t* c = cred();
    if (!c) return 1;
    if (is_dir) {
        if (idx < 0 || idx >= g_dslots || !D(idx).used || !within(c, 1, idx, want)) return 0;
        int parent = idx ? D(idx).parent_dir : -1;
        if ((parent >= 0 && !searchable(c, parent)) || (!D(idx).mnt && !allowed(c, dmode(idx), D(idx).uid, D(idx).gid, want))) { g_perm_err = 1; return 0; }
        return !(want & 2u) || !read_only(D(idx).mnt);
    }
    if (idx < 0 || idx >= g_fslots || !F(idx).used || !within(c, 0, idx, want)) return 0;
    if (!searchable(c, F(idx).parent_dir) || (!F(idx).mnt && !allowed(c, fmode(idx), F(idx).uid, F(idx).gid, want))) { g_perm_err = 1; return 0; }
    return !(want & 2u) || !read_only(F(idx).mnt);
}

/* a new entry: the default mode; the creator's (a credential's uid and
 * group - the folder's group if it is set-group-id), else owned like the
 * folder it is made in (the kernel's own: as before users) */
static void init_dir_meta(int i, int parent) {
    const fs_cred_t* c = cred();
    D(i).mode = FS_MODE_DIR;
    D(i).uid = c ? c->uid : parent >= 0 ? D(parent).uid : FS_UID_ROOT;
    D(i).gid = c ? ((parent >= 0 && (dmode(parent) & 02000u)) ? D(parent).gid : c->gid) : parent >= 0 ? D(parent).gid : FS_UID_ROOT;
    if (c && parent >= 0 && (dmode(parent) & 02000u)) D(i).mode |= 02000u;
    PUT(D(i).mtime, D(i).mns, fs_time_now());
    D(i).ctime = D(i).atime = D(i).btime = D(i).mtime;
    D(i).ans = D(i).cns = D(i).mns;
}

static void made_now(fs_file_t* f) {
    PUT(f->mtime, f->mns, fs_time_now());
    f->ctime = f->atime = f->btime = f->mtime;
    f->ans = f->cns = f->mns;
}

static void init_file_meta(int i, int parent) {
    const fs_cred_t* c = cred();
    F(i).mode = FS_MODE_FILE;
    F(i).uid = c ? c->uid : D(parent).uid;
    F(i).gid = c ? ((dmode(parent) & 02000u) ? D(parent).gid : c->gid) : D(parent).gid;
    made_now(&F(i));
}

/* relatime, ext4's default: a read updates atime only when it is older
 * than the last change, or a day old - not a metadata write per read */
static void read_now(fs_file_t* f) {
    if (f->mnt || g_sys.used) return;          /* (sticks and the ext4 disk: not kept) */
    uint64_t t = fs_time_now();
    if (!t) return;
    if (f->atime < f->mtime || (f->atime == f->mtime && f->ans <= f->mns) || FS_TIME_S(t) - f->atime > 86400u) {
        PUT(f->atime, f->ans, t);
        if (f->lnext >= 0) links_sync(file_index(f));
        touched();
    }
}

static void sys_setattr(int is_dir, int idx, uint32_t perms, uint32_t uid, uint32_t gid, uint64_t atime, uint64_t mtime);

/* The ext4 disk creates an entry owned like its folder; its owner is whoever
 * made it (init_*_meta). On an installed system that owner was only in memory:
 * after a reboot, what a user had made in a folder of root's - /tmp - was
 * root's, and a folder of theirs (0700: Ladybird's /tmp/ladybird-<uid>) one
 * that they could not open any more. */
static void new_owner_on_disk(int is_dir, int i, int parent) {
    uint32_t uid = is_dir ? D(i).uid : F(i).uid, gid = is_dir ? D(i).gid : F(i).gid;
    uint32_t setgid = is_dir && (D(i).mode & 02000u);
    if (uid == D(parent).uid && gid == D(parent).gid && !setgid) return;
    sys_setattr(is_dir, i, setgid ? (fs_dir_mode(i) & 07777u) : ~0u, uid, gid, ~0u, ~0u);
}

/* "." and "..": in every folder already, whatever its entries say */
static int is_dots(const char* s) { return s[0] == '.' && (!s[1] || (s[1] == '.' && !s[2])); }

static int mkdir_in(int parent, const char* name_in) {
    OPERATION();
    touched();
    char name[FS_NAME_LEN];
    k_strcpy(name, name_in, FS_NAME_LEN);
    if (is_dots(name)) return -1;
    MAKE_NAME(parent, name);
    if (!D(parent).used) return -1;
    if (find_dir_in(parent, name) >= 0)  return -1; /* already exists */
    if (find_file_in(parent, name) >= 0) return -1; /* name clash */
    if (!dir_writable(parent)) return -1;
    uint32_t node = 0;
    mount_t* m = mount_of(D(parent).mnt);
    if (m && m->ops->create(m->ctx, D(parent).node, name, 1, &node) != 0) {
        g_io_err = 1;
        return -1;
    }
    /* the slot only now: making it on the disk may wait, and another task
     * (a folder read in, the log saved) took the same free one meanwhile */
    int i = new_dir_slot();
    if (i < 0) {                                    /* FS_MAX_DIRS folders */
        if (m) m->ops->remove(m->ctx, node, 1);
        return -1;
    }
    D(i).unread = 0;
    D(i).reader = 0;
    D(i).last_use = timer_ms();
    D(i).used       = 1;
    D(i).parent_dir = parent;
    D(i).mnt        = m ? D(parent).mnt : 0;
    D(i).node       = node;
    D(i).kid_dir = D(i).last_dir = D(i).kid_file = D(i).last_file = -1;
    k_strcpy(D(i).name, name, FS_NAME_LEN);
    init_dir_meta(i, parent);
    link_dir(i);
    dir_changed(parent);
    new_owner_on_disk(1, i, parent);
    return i;
}

/* the folder's contents changed: its modification date is now */
static void dir_changed(int d) {
    if (d >= 0 && d < g_dslots && D(d).used) CHANGED(D(d));
}

/* a folder is no more (its contents already gone) */
static void free_dir(int i) {
    int up = D(i).parent_dir;
    dir_changed(up);
    unlink_dir(i);
    task_folder_gone(i, up >= 0 && D(up).used ? up : -1);   /* (its entry becomes another folder's) */
    D(i).used = 0;
    D(i).mnt = 0;
    D(i).node = 0;
    D(i).unread = 0;
    D(i).mode = D(i).uid = D(i).gid = D(i).atime = 0;
    if (i < g_dfree) g_dfree = i;
}

/* ── file data (heap-backed) ────────────────────────────────────── */

/* forgets a file (memory only - see remove_file) */
static void free_file(int i) {
    settle(&F(i));
    unlink_file(i);
    if (i < g_ffree) g_ffree = i;
    if (in_ring(i)) F(i).content = NULL;            /* (the file's other names keep its data) */
    ring_leave(i);
    kfree(F(i).content);
    F(i).content = NULL;
    F(i).size = F(i).cap = 0;
    F(i).used = 0;
    F(i).mnt = 0;
    F(i).loaded = 0;
    F(i).node = 0;
    F(i).pins = F(i).opens = 0;
    F(i).sock = 0;
    F(i).gone = 0;
    F(i).mode = F(i).uid = F(i).gid = F(i).atime = 0;
}

/* Entry i's name is no more (its volume knows; last: that was the last one,
 * and the volume keeps the data until forget). done_with(i) comes next. */
static void name_gone(int i, int last) {
    mount_t* m = mount_of(F(i).mnt);
    dir_changed(F(i).parent_dir);
    unlink_file(i);
    F(i).was_in = F(i).parent_dir;
    F(i).parent_dir = -1;
    F(i).gone = 1;
    PUT(F(i).ctime, F(i).cns, fs_time_now());
    links_sync(i);
    if (names(i)) return;
    int ram = m ? !m->ops->forget : g_disk_clean != NULL;     /* (no copy of it anywhere else) */
    for (int j = i, n = 0; j >= 0 && n < FS_MAX_FILES; n++) {
        if (last) F(j).gone = 2;
        if (ram) {
            F(j).mnt = NOWHERE;
            F(j).node = 0;
            if (!F(j).loaded) { F(j).size = 0; F(j).loaded = 1; }
        }
        j = F(j).lnext;
        if (j == i) break;
    }
}

/* a deleted file that nobody uses any more: its entry, and its data, go */
static void done_with(int i) {
    if (!F(i).gone || F(i).gone == 3 || in_use(i)) return;
    if (on_ap()) { g_let_later = 1; return; }                 /* (the tables are the boot core's) */
    mount_t* m = mount_of(F(i).mnt);
    uint32_t node = F(i).gone == 2 && !in_ring(i) ? F(i).node : 0;
    F(i).gone = 3;
    free_file(i);
    if (node && m && m->ops->forget) m->ops->forget(m->ctx, node);
}

static int ensure_loaded(fs_file_t* f);

/* deletes a file, on its volume too */
static int remove_file(int i) {
    OPERATION();
    touched();
    if (!may_unlink(F(i).parent_dir, F(i).uid)) return -1;
    mount_t* m = mount_of(F(i).mnt);
    int rc = 0, keeps = m && m->ops->forget;
    F(i).pins++;                                              /* (its data stays in RAM until the name is gone) */
    if (!keeps && (F(i).opens || F(i).pins > 1) && names(i) == 1) rc = ensure_loaded(&F(i));
    if (rc == 0 && m) rc = m->ops->remove_at ? m->ops->remove_at(m->ctx, D(F(i).parent_dir).node, F(i).name, F(i).node, 0)
                                             : m->ops->remove(m->ctx, F(i).node, 0);
    F(i).pins--;
    int bad = rc < 0 || (rc && !keeps);
    if (!bad && !F(i).gone) name_gone(i, rc == 1);            /* (gone: another task was faster) */
    done_with(i);
    if (bad) g_io_err = 1;
    return bad ? -1 : 0;
}

/* makes room for `size` bytes + the NUL terminator */
static int reserve(fs_file_t* f, uint32_t size) {
    if (size > FS_MAX_FILE_SIZE) return -1;
    if (size + 1 <= f->cap) return 0;
    /* grow geometrically so appends (downloads) stay linear overall: past
     * 1 MiB by a quarter (it was 1 MiB at a time - a 200 MB download into
     * /tmp copied the whole file ~200 times, each a stall of the system) */
    uint32_t cap = f->cap ? f->cap : 16;
    while (cap < size + 1) cap = (cap < (1u << 20)) ? cap * 2 : cap + (cap >> 2);
    if (cap > FS_MAX_FILE_SIZE + 1u) cap = FS_MAX_FILE_SIZE + 1u;   /* (size <= FS_MAX_FILE_SIZE: still room) */
    char* p = (char*)krealloc(f->content, cap);
    if (!p) return -1;
    f->content = p;
    f->cap = cap;
    return 0;
}

/* A file on a USB stick or on the installed disk is read in the first time
 * it is used: what is kept is not bounded by the RAM, only what is in use. */
static int load_data(fs_file_t* f);
static int ensure_loaded(fs_file_t* f) {
    int rc = load_data(f);
    if (f->lnext >= 0) links_sync(file_index(f));
    return rc;
}

static int load_data(fs_file_t* f) {
    if (!f->used) return 0;
    settle(f);
    if (f->loaded) return 0;
    LOADS(file_index(f));                 /* (its length stays what it is until it is in) */
    settle(f);
    if (!f->used || f->loaded) return 0;
    mount_t* m = mount_of(f->mnt);
    if (!m && (f->mnt || !g_disk_read)) return -1;
    used_now(f);
    if (!f->cap && f->size >= (1u << 20) && f->size <= FS_MAX_FILE_SIZE) {   /* (just its size: what is only read never grows) */
        if (!(f->content = (char*)kmalloc((size_t)f->size + 1))) return -12;
        f->cap = f->size + 1;
    } else if (reserve(f, f->size) != 0) return -12;
    f->loading = 1;                       /* (the read lets the other tasks run) */
    if (f->lnext >= 0) links_sync(file_index(f));
    int rc = m ? m->ops->read(m->ctx, f->node, (uint8_t*)f->content, f->size)
               : g_disk_read(file_index(f), (uint8_t*)f->content, f->size);
    f->loading = 0;
    if (rc != 0) {
        g_io_err = 1;
        klog("fs: cannot read %s from %s\n", f->name, m ? "its volume" : "the disk");
        return -1;
    }
    f->content[f->size] = '\0';
    f->loaded = 1;
    return 0;
}

/* (*there: another task made it a moment ago, and that one is the answer) */
static int create_new_in(int parent, const char* name_in, int* there) {
    OPERATION();
    touched();
    char name[FS_NAME_LEN];
    k_strcpy(name, name_in, FS_NAME_LEN);
    if (is_dots(name)) return -1;
    MAKE_NAME(parent, name);
    if (!D(parent).used || find_dir_in(parent, name) >= 0) return -1; /* name clash */
    int other = find_file_in(parent, name);
    if (other >= 0) { *there = 1; return other; }
    if (!dir_writable(parent)) return -1;
    uint32_t node = 0;
    mount_t* m = mount_of(D(parent).mnt);
    if (m && m->ops->create(m->ctx, D(parent).node, name, 0, &node) != 0) {
        g_io_err = 1;
        return -1;
    }
    int i = new_file_slot();                       /* (only now, as in mkdir_in: the disk may have waited) */
    if (i < 0) {                                   /* FS_MAX_FILES files */
        if (m) m->ops->remove(m->ctx, node, 0);
        return -1;
    }
    F(i).content = NULL;
    F(i).size = F(i).cap = 0;
    if (reserve(&F(i), 0) != 0) {
        if (m) m->ops->remove(m->ctx, node, 0);
        return -1;
    }
    F(i).content[0] = '\0';
    F(i).used       = 1;
    F(i).parent_dir = parent;
    F(i).mnt        = m ? D(parent).mnt : 0;
    F(i).loaded     = 1;
    F(i).node       = node;
    F(i).data_gen   = g_fs_gen;
    F(i).pins       = 1;
    F(i).opens      = 0;
    used_now(&F(i));
    k_strcpy(F(i).name, name, FS_NAME_LEN);
    init_file_meta(i, parent);
    link_file(i);
    dir_changed(parent);
    new_owner_on_disk(0, i, parent);
    F(i).pins--;
    if (F(i).gone) { done_with(i); return -1; }    /* (deleted by another task while the disk was waited for) */
    return i;
}
static int create_file_in(int parent, const char* name) {
    int there = 0;
    return create_new_in(parent, name, &there);
}

/* A caller may pass bytes from this file's own cache. Remember the offset
 * before reserve can move that cache, and reject ranges outside its contents. */
static int cached_input(fs_file_t* f, const void* data, uint32_t len, uint32_t* off) {
    uintptr_t base = (uintptr_t)f->content, ptr = (uintptr_t)data;
    if (!base || ptr < base || ptr - base >= f->cap) return 0;
    uintptr_t delta = ptr - base;
    if (delta > f->size || len > f->size - delta) return -1;
    *off = (uint32_t)delta;
    return 1;
}

void (*g_fs_share_read)(int idx, uint32_t off, uint32_t len);
int  (*g_fs_share_write)(int idx, int whole);
void (*g_fs_share_wrote)(int idx, uint32_t off, uint32_t len);
static int share_write(int idx, int whole) { return g_fs_share_write ? g_fs_share_write(idx, whole) : 0; }

static int data_write(int idx, const void* data, uint32_t len);
/* (every name of the file sees the change) */
int fs_write(int idx, const void* data, uint32_t len) {
    fs_file_t* f = fs_file_info(idx);
    if (!f || !f->used) return -1;
    fs_pin(idx);
    int shared = share_write(idx, 1), rc;
    {
        WRITES(idx);
        rc = data_write(idx, data, len);
        links_sync(idx);
    }
    if (shared) g_fs_share_wrote(idx, 0, ~0u);
    fs_unpin(idx);
    return rc;
}

static int data_write(int idx, const void* data, uint32_t len) {
    OPERATION();
    touched();
    fs_file_t* f = fs_file_info(idx);
    if (!f || !f->used) return -1;
    g_perm_err = 0;
    if (!file_writable(idx)) return -1;
    settle(f);
    used_now(f);
    uint32_t input_off = 0;
    int alias = cached_input(f, data, len, &input_off);
    if (alias < 0 || reserve(f, len) != 0) return -1;
    if (alias) data = f->content + input_off;
    links_sync(idx);                    /* (the buffer may have moved: the other names too, before the disk lets others run) */
    f->data_gen = g_fs_gen;
    CHANGED(*f);
    mount_t* m = mount_of(f->mnt);
    if (m && m->ops->write(m->ctx, f->node, data, len) != 0) {
        g_io_err = 1;
        f->loaded = 0;                  /* whatever is on the volume now: read it again */
        return -1;
    }
    if (len) memmove(f->content, data, len);
    f->size = len;
    f->content[len] = '\0';
    f->loaded = 1;
    /* give back a large buffer when the file shrank a lot */
    if (f->cap > 4096 && f->cap > 4 * (len + 1)) {
        char* p = (char*)kmalloc(len + 1);
        if (p) {
            memcpy(p, f->content, len + 1);
            kfree(f->content);
            f->content = p;
            f->cap = len + 1;
        }
    }
    return 0;
}

static int  droppable(int i);
static void drop(int i);

/* a file growing past this by appends (a download) on a volume that writes
 * at an offset (the ext4 disk) leaves RAM: the rest goes to the disk only,
 * where its whole copy in RAM - grown again and again - capped the size of
 * what could be downloaded by the free memory */
#define APPEND_STREAM_MIN (1u << 20)

/* opened: through a descriptor - who may write was asked when it was opened
 * (a file made read-only: its maker still writes it, as cp and git do) */
static int data_append(int idx, const void* data, uint32_t len, int opened);
static int buffered_append(int idx, const void* data, uint32_t len);
/* (every name of the file sees the change) */
static int append_to(int idx, const void* data, uint32_t len, int opened, uint32_t* end) {
    fs_file_t* f = fs_file_info(idx);
    if (!f || !f->used) return -1;
    int shared = share_write(idx, 0), rc;
    uint32_t at;
    {
        WRITES(idx);
        at = f->size;                                /* (where it ends now, whoever wrote to it meanwhile) */
        rc = data_append(idx, data, len, opened);
        links_sync(idx);
    }
    if (end && rc == 0) *end = at + len;
    if (shared) g_fs_share_wrote(idx, at, len);
    return rc;
}
int fs_append(int idx, const void* data, uint32_t len) { return append_to(idx, data, len, 0, NULL); }
int fs_append_opened(int idx, const void* data, uint32_t len, uint32_t* end) { return append_to(idx, data, len, 1, end); }

static int data_append(int idx, const void* data, uint32_t len, int opened) {
    OPERATION();
    touched();
    fs_file_t* f = fs_file_info(idx);
    if (!f || !f->used) return -1;
    g_perm_err = 0;
    if (!opened && !file_writable(idx)) return -1;
    /* The buffered path must reject the same oversized requests as the
     * streaming path, before a 32-bit addition can wrap. */
    if (f->size > FS_MAX_FILE_SIZE || len > FS_MAX_FILE_SIZE - f->size) return -1;
    used_now(f);
    f->data_gen = g_fs_gen;
    CHANGED(*f);
    mount_t* m = mount_of(f->mnt);
    if (m && m->ops->write_at && f->loaded && f->size + (uint64_t)len > APPEND_STREAM_MIN) {
        settle(f);
        /* Keep an aliased input alive; ordinary downloads still discard the
         * cached copy and append directly to the disk. */
        if (droppable(idx) && !((uintptr_t)data >= (uintptr_t)f->content &&
            (uintptr_t)data - (uintptr_t)f->content < f->cap)) drop(idx);
    }
    if (m && m->ops->write_at && !f->loaded) {
        /* written at the end on the disk: nothing of the file read in */
        settle(f);
        if (f->size + (uint64_t)len > FS_MAX_FILE_SIZE) return -1;
        if (m->ops->write_at(m->ctx, f->node, f->size, data, len) != 0) { g_io_err = 1; return -1; }
        f->size += len;
        return 0;
    }
    fs_pin(idx);
    int rc = buffered_append(idx, data, len);
    fs_unpin(idx);
    return rc;
}

static int buffered_append(int idx, const void* data, uint32_t len) {
    fs_file_t* f = fs_file_info(idx);
    mount_t* m = mount_of(f->mnt);
    if (ensure_loaded(f) != 0) return -1;
    uint32_t input_off = 0;
    int alias = cached_input(f, data, len, &input_off);
    if (alias < 0 || reserve(f, f->size + len) != 0) return -1;
    if (alias) data = f->content + input_off;
    links_sync(idx);
    if (m && m->ops->append(m->ctx, f->node, f->size, data, len) != 0) {
        g_io_err = 1;
        f->loaded = 0;
        return -1;
    }
    memmove(f->content + f->size, data, len);
    f->size += len;
    f->content[f->size] = '\0';
    return 0;
}

static int data_write_at(int idx, uint32_t off, const void* data, uint32_t len, int opened);
/* (every name of the file sees the change) */
static int write_at_to(int idx, uint32_t off, const void* data, uint32_t len, int opened) {
    fs_file_t* f = fs_file_info(idx);
    if (!f || !f->used) return -1;
    int shared = share_write(idx, 0), rc;
    uint32_t from;
    {
        WRITES(idx);
        from = f->size < off ? f->size : off;
        /* (not kept in RAM for an append: that may leave RAM on purpose) */
        if (off == f->size) rc = data_append(idx, data, len, opened);
        else {
            fs_pin(idx);
            rc = data_write_at(idx, off, data, len, opened);
            f->pins--;
        }
        links_sync(idx);
    }
    if (shared) g_fs_share_wrote(idx, from, off - from + len);
    return rc;
}
int fs_write_at(int idx, uint32_t off, const void* data, uint32_t len) { return write_at_to(idx, off, data, len, 0); }
int fs_write_opened(int idx, uint32_t off, const void* data, uint32_t len) { return write_at_to(idx, off, data, len, 1); }

static int data_write_at(int idx, uint32_t off, const void* data, uint32_t len, int opened) {
    OPERATION();
    fs_file_t* f = fs_file_info(idx);
    if (!f || !f->used) return -1;
    touched();
    g_perm_err = 0;
    if (!opened && !file_writable(idx)) return -1;
    if ((uint64_t)off + len > FS_MAX_FILE_SIZE) return -1;
    settle(f);
    used_now(f);
    f->data_gen = g_fs_gen;
    CHANGED(*f);
    uint32_t input_off = 0;
    int alias = cached_input(f, data, len, &input_off);
    if (alias < 0) return -1;
    uint32_t end = off + len > f->size ? off + len : f->size;
    mount_t* m = mount_of(f->mnt);
    if (m && m->ops->write_at) {
        if (m->ops->write_at(m->ctx, f->node, off, data, len) != 0) { g_io_err = 1; f->loaded = 0; return -1; }
        if (f->loaded) {                               /* the copy in RAM follows */
            if (reserve(f, end) != 0) { kfree(f->content); f->content = NULL; f->cap = 0; f->loaded = 0; }
            else {
                if (alias) data = f->content + input_off;
                f->pins++;
                if (off > f->size) memset(f->content + f->size, 0, off - f->size);
                memmove(f->content + off, data, len);
                f->content[end] = '\0';
                f->pins--;
            }
        }
        f->size = end;
        return 0;
    }
    /* in RAM (the live CD), or a volume without it (FAT): the whole file */
    if (ensure_loaded(f) != 0 || reserve(f, end) != 0) return -1;
    if (alias) data = f->content + input_off;
    uint32_t old = f->size;
    f->pins++;
    if (off > old) memset(f->content + old, 0, off - old);
    memmove(f->content + off, data, len);
    f->content[end] = '\0';
    f->pins--;
    f->size = end;
    if (m && m->ops->write(m->ctx, f->node, f->content, end) != 0) { g_io_err = 1; f->loaded = 0; return -1; }
    return 0;
}

static int data_truncate(int idx, uint32_t size, int opened);
/* (every name of the file sees the change) */
static int truncate_to(int idx, uint32_t size, int opened) {
    fs_file_t* f = fs_file_info(idx);
    if (!f || !f->used) return -1;
    fs_pin(idx);
    int shared = share_write(idx, 1), rc;
    uint32_t was;
    {
        WRITES(idx);
        was = f->size;
        rc = data_truncate(idx, size, opened);
        links_sync(idx);
    }
    if (shared) g_fs_share_wrote(idx, was < size ? was : size, ~0u);
    fs_unpin(idx);
    return rc;
}
int fs_truncate(int idx, uint32_t size) { return truncate_to(idx, size, 0); }
int fs_truncate_opened(int idx, uint32_t size) { return truncate_to(idx, size, 1); }

static int data_truncate(int idx, uint32_t size, int opened) {
    OPERATION();
    fs_file_t* f = fs_file_info(idx);
    if (!f || !f->used) return -1;
    if (size == f->size) return 0;
    touched();
    g_perm_err = 0;
    if (!opened && !file_writable(idx)) return -1;
    if (size > FS_MAX_FILE_SIZE) return -1;
    settle(f);
    used_now(f);
    f->data_gen = g_fs_gen;
    CHANGED(*f);
    mount_t* m = mount_of(f->mnt);
    if (m && m->ops->truncate) {
        if (m->ops->truncate(m->ctx, f->node, size) != 0) { g_io_err = 1; return -1; }
        if (f->loaded) {
            if (reserve(f, size) != 0) { kfree(f->content); f->content = NULL; f->cap = 0; f->loaded = 0; }
            else {
                if (size > f->size) memset(f->content + f->size, 0, size - f->size);
                f->content[size] = '\0';
            }
        }
        f->size = size;
        return 0;
    }
    if (ensure_loaded(f) != 0 || reserve(f, size) != 0) return -1;
    if (size > f->size) memset(f->content + f->size, 0, size - f->size);
    f->content[size] = '\0';
    f->size = size;
    if (m && m->ops->write(m->ctx, f->node, f->content, size) != 0) { g_io_err = 1; f->loaded = 0; return -1; }
    return 0;
}

int fs_set_text(int idx, const char* text) {
    return fs_write(idx, text, (uint32_t)strlen(text));
}

int fs_is_binary(int idx) {
    fs_file_t* f = fs_get_file(idx);
    if (!f || !f->used) return 0;
    for (uint32_t i = 0; i < f->size; i++)
        if (f->content[i] == '\0') return 1;
    return 0;
}

/* a symbolic link's target, in a fresh buffer (kfree it), or NULL */
static char* link_target(int i) {
    if (on_ap()) { g_ap_miss[cpu_id()] = 1; return NULL; }
    fs_file_t* f = &F(i);
    if (ensure_loaded(f) != 0) return NULL;
    uint32_t n = f->size < FS_PATH_LEN - 1 ? f->size : FS_PATH_LEN - 1;
    char* t = (char*)kmalloc(n + 1);
    if (!t) return NULL;
    memcpy(t, f->content, n);
    t[n] = '\0';
    return t;
}

static int resolve_dir_at(int start, const char* path, int depth);

/* consumes "." / ".." or looks up a real child dir - or a link to one
 * (its target relative to the folder the link is in) */
static int apply_component(int* cur, const char* name, int depth) {
    if (k_strcmp(name, ".") == 0) return 1;
    if (k_strcmp(name, "..") == 0) {
        if (D(*cur).parent_dir >= 0) *cur = D(*cur).parent_dir;
        return 1;
    }
    int nxt = find_dir_in(*cur, name);
    if (nxt < 0) {
        int l = find_file_in(*cur, name);
        if (l < 0 || !is_link(l) || depth >= FS_MAX_LINKS) return 0;
        char* t = link_target(l);
        if (!t) return 0;
        if (!may_follow(l)) { kfree(t); return 0; }
        nxt = resolve_dir_at(t[0] == '/' ? 0 : *cur, t, depth + 1);
        kfree(t);
        if (nxt < 0) return 0;
    }
    *cur = nxt;
    return 1;
}

/* where a path from the current folder, deleted, begins: past its "..", or -1 */
static int from_gone(int start, const char** p) {
    if (start > -2 || (*p)[0] != '.' || (*p)[1] != '.' || ((*p)[2] && (*p)[2] != '/')) return -1;
    *p += 2;
    return D(-2 - start).used ? -2 - start : -1;
}

/* Resolves a whole path (every component) from folder start to a
 * directory index. Returns -1 if any component doesn't exist. */
static int resolve_dir_at(int start, const char* path, int depth) {
    int cur = (path && path[0] == '/') ? 0 : start;
    const char* p = path ? path : "";
    char comp[FS_NAME_LEN];
    if (cur < 0 && (cur = from_gone(cur, &p)) < 0) return -1;   /* (the current folder, deleted) */
    while (next_component(&p, comp, sizeof(comp))) {
        if (!apply_component(&cur, comp, depth)) return -1;
    }
    return cur;
}

/* "" -> cwd, "/" -> root */
static int resolve_dir(const char* path) {
    return resolve_dir_at(cwd, path, 0);
}

/* Resolves every component except the last, which is copied verbatim into
 * leaf (it need not exist yet - used for create/find/delete targets). */
static int resolve_parent_leaf_at(int start, const char* path, char* leaf, int leaf_len, int depth) {
    int cur = (path && path[0] == '/') ? 0 : start;
    const char* p = path ? path : "";
    char comp[FS_NAME_LEN];
    char pending[FS_NAME_LEN];
    int have = 0;
    if (cur < 0 && (cur = from_gone(cur, &p)) < 0) return -1;

    while (next_component(&p, comp, sizeof(comp))) {
        if (have) {
            if (!apply_component(&cur, pending, depth)) return -1;
        }
        k_strcpy(pending, comp, FS_NAME_LEN);
        have = 1;
    }

    if (!have) { leaf[0] = '\0'; return cur; }
    k_strcpy(leaf, pending, leaf_len);
    return cur;
}

static int resolve_parent_leaf(const char* path, char* leaf, int leaf_len) {
    return resolve_parent_leaf_at(cwd, path, leaf, leaf_len, 0);
}

/* the file *leaf (FS_NAME_LEN bytes) in folder *parent names, its links
 * followed: the file's index, -1 if nothing is there - *parent and leaf then
 * say where it would be (open() makes a dangling link's target) -, -2 if that
 * is nowhere, -3 for links that go round in circles, -4 for one the caller
 * may not follow */
static int follow_to(int* parent, char* leaf) {
    int i = find_file_in(*parent, leaf);
    for (int depth = 0; i >= 0 && is_link(i); depth++) {
        if (depth >= FS_MAX_LINKS) return -3;
        char* t = link_target(i);
        if (!t) return -2;
        if (!may_follow(i)) { kfree(t); return -4; }
        int p = resolve_parent_leaf_at(t[0] == '/' ? 0 : *parent, t, leaf, FS_NAME_LEN, depth + 1);
        kfree(t);
        if (p < 0 || !leaf[0]) return -2;
        i = find_file_in(p, leaf);
        *parent = p;
    }
    return i;
}

/* the same (open(), not lstat()): the file's index, or -1 */
static int follow_file(int parent, const char* leaf) {
    char lf[FS_NAME_LEN];
    k_strcpy(lf, leaf, sizeof(lf));
    int i = follow_to(&parent, lf);
    return i < 0 ? -1 : i;
}

/* does the path end with a slash: it is a folder that is meant? */
static int wants_dir(const char* p) {
    int n = (int)k_strlen(p);
    return n > 1 && p[n - 1] == '/';
}

/* 1 if a mount point lies at or below directory idx */
static int has_mount_inside(int idx) {
    for (int m = 1; m <= FS_MAX_MOUNTS; m++) {
        if (!mounts[m].used) continue;
        for (int a = mounts[m].root; a >= 0; a = D(a).parent_dir)
            if (a == idx) return 1;
    }
    return 0;
}

/* deletes a folder and everything in it (on its volume too); 0 = ok */
static int delete_dir_recursive(int idx) {
    OPERATION();
    touched();
    populate(idx);                                   /* (all of it, from the disk too) */
    int rc = 0;
    for (int i = D(idx).kid_file, nx; i >= 0; i = nx) {
        nx = F(i).sib;
        if (remove_file(i) != 0) rc = -1;
    }
    for (int i = D(idx).kid_dir, nx; i >= 0; i = nx) {
        nx = D(i).sib;
        if (delete_dir_recursive(i) != 0) rc = -1;
    }
    if (rc) return rc;
    if (!may_unlink(D(idx).parent_dir, D(idx).uid)) return -1;
    mount_t* m = mount_of(D(idx).mnt);
    if (m && (m->ops->remove_at ? m->ops->remove_at(m->ctx, D(D(idx).parent_dir).node, D(idx).name, D(idx).node, 1)
                                : m->ops->remove(m->ctx, D(idx).node, 1)) != 0) { g_io_err = 1; return -1; }
    free_dir(idx);
    return 0;
}

/* ── init ────────────────────────────────────────────────────────── */
void fs_init(void) {
    clear_tree();
    if (grow_dirs(1) != 0) return;

    /* create root dir */
    D(0).used       = 1;
    D(0).parent_dir = -1;
    k_strcpy(D(0).name, "/", FS_NAME_LEN);
    init_dir_meta(0, -1);
    cwd = 0;

    /* seed a standard-ish Unix directory hierarchy (owned by root) */
    int bin  = mkdir_in(0, "bin");
    int etc  = mkdir_in(0, "etc");
    int home = mkdir_in(0, "home");
    mkdir_in(0, "usr");
    mkdir_in(0, "var");
    int tmp = mkdir_in(0, "tmp");
    if (tmp > 0) D(tmp).mode = FS_S_IFDIR | 01777u;       /* everyone's, sticky */
    mkdir_in(0, "dev");
    int root = mkdir_in(0, "root");
    if (root > 0) D(root).mode = FS_S_IFDIR | 0700u;
    mkdir_in(0, "mnt");                /* USB sticks are mounted here */
    mkdir_in(0, "apps");               /* installed apps (pkg) */
    (void)bin;

    home_dir = mkdir_in(home, "banana");
    if (home_dir > 0) D(home_dir).uid = D(home_dir).gid = FS_UID_BANANA;   /* (what is made in it: banana's) */
    mkdir_in(home_dir, "Pictures");    /* user wallpapers go here */
    mkdir_in(home_dir, "Downloads");   /* the browser saves files here */

    int f;
    f = create_file_in(etc, "motd");
    if (f >= 0) fs_set_text(f,
        "Welcome to Banana OS 0.6 - a from-scratch, Unix-like x86 OS.\n");

    f = create_file_in(etc, "hostname");
    if (f >= 0) fs_set_text(f, HOSTNAME_DEFAULT "\n");

    f = create_file_in(etc, "passwd");
    if (f >= 0) fs_set_text(f,
        "root:x:0:0:root:/root:/bin/sh\n"
        "banana:x:1000:1000:banana:/home/banana:/bin/sh\n");

    /* (no readme.txt any more: a new home starts empty but for its
     * folders; an installed system's own one, from before, is its files
     * and stays as it is) */

    /* real shells start in $HOME, not / */
    cwd = home_dir;
    g_ready = 1;
}

/* ── directory ops ──────────────────────────────────────────────── */
int fs_mkdir(const char* path) {
    char p[FS_PATH_LEN];
    expand_tilde(path, p, sizeof(p));
    char leaf[FS_NAME_LEN];
    g_io_err = 0;
    g_perm_err = 0;
    int parent = resolve_parent_leaf(p, leaf, sizeof(leaf));
    if (parent < 0 || !leaf[0]) return -1;
    return mkdir_in(parent, leaf);
}

int fs_mkdir_p(const char* path) {
    char p[FS_PATH_LEN];
    expand_tilde(path, p, sizeof(p));
    if (!p[0]) return -1;
    g_io_err = 0;
    g_perm_err = 0;

    int cur = (p[0] == '/') ? 0 : cwd;
    const char* q = p;
    if (cur < 0 && (cur = from_gone(cur, &q)) < 0) return -1;
    char comp[FS_NAME_LEN];

    while (next_component(&q, comp, sizeof(comp))) {
        if (k_strcmp(comp, ".") == 0) continue;
        if (k_strcmp(comp, "..") == 0) {
            if (D(cur).parent_dir >= 0) cur = D(cur).parent_dir;
            continue;
        }
        int nxt = find_dir_in(cur, comp), via = cur;
        if (nxt < 0 && apply_component(&via, comp, 0)) nxt = via;   /* a link to a folder */
        if (nxt < 0) {
            if (find_file_in(cur, comp) >= 0) return -1; /* name clash */
            nxt = mkdir_in(cur, comp);
            if (nxt < 0 && (nxt = find_dir_in(cur, comp)) < 0) return -1;   /* (made by another task meanwhile) */
        }
        cur = nxt;
    }
    return cur;
}

int fs_find_dir(const char* path) {
    char p[FS_PATH_LEN];
    expand_tilde(path, p, sizeof(p));
    return resolve_dir(p);
}

/* "drwxr-xr-x" */
static void mode_string(uint32_t mode, char out[11]) {
    uint32_t t = mode & FS_S_IFMT;
    out[0] = t == FS_S_IFDIR ? 'd' : t == FS_S_IFLNK ? 'l' : t == FS_S_IFSOCK ? 's' : t == FS_S_IFIFO ? 'p' : '-';
    static const char RWX[] = "rwxrwxrwx";
    for (int k = 0; k < 9; k++) out[1 + k] = (mode & (0400u >> k)) ? RWX[k] : '-';
    if (mode & 04000u) out[3] = (mode & 0100u) ? 's' : 'S';
    if (mode & 02000u) out[6] = (mode & 0010u) ? 's' : 'S';
    if (mode & 01000u) out[9] = (mode & 0001u) ? 't' : 'T';
    out[10] = '\0';
}

/* "root", "banana", or the number */
static void owner_name(uint32_t uid, char* out, int cap) {
    if (uid == FS_UID_ROOT) k_strcpy(out, "root", cap);
    else if (uid == FS_UID_BANANA) k_strcpy(out, "banana", cap);
    else ksnprintf(out, (size_t)cap, "%u", uid);
}

static void print_perm_size(uint32_t mode, uint32_t uid, uint32_t gid, uint32_t size, uint32_t mtime) {
    if (mtime) mtime = tz_to_local(mtime);
    char ms[11], on[12], gn[12], col[40];
    mode_string(mode, ms);
    owner_name(uid, on, sizeof(on));
    owner_name(gid, gn, sizeof(gn));
    ksnprintf(col, sizeof(col), "%s  %-6s %-6s ", ms, on, gn);
    terminal_write(col);
    char b[16];
    char* s = u32_to_str(size, b, sizeof(b));
    int l = k_strlen(s);
    for (int i = l; i < 8; i++) terminal_putchar(' ');
    terminal_write(s);
    terminal_write("  ");
    /* "Oct 10 16:45", like ls -l */
    static const char* const MON[12] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
    char d[24];
    if (mtime) {
        rtc_datetime_t dt;
        rtc_split_time(mtime, &dt);
        uint32_t now = rtc_now();
        if (now && (mtime > now + 3600u || now - mtime > 183u * 86400u))     /* old (or future): the year */
            ksnprintf(d, sizeof(d), "%s %2u  %4u  ", MON[(dt.month + 11) % 12], dt.day, dt.year);
        else
            ksnprintf(d, sizeof(d), "%s %2u %02u:%02u  ", MON[(dt.month + 11) % 12], dt.day, dt.hour, dt.minute);
    } else {
        k_strcpy(d, "              ", sizeof(d));   /* (no date known) */
    }
    terminal_write(d);
}

void fs_ls(const char* path) {
    char p[FS_PATH_LEN];
    expand_tilde(path, p, sizeof(p));
    int target = (p[0]) ? resolve_dir(p) : cwd;
    if (target < 0) {
        terminal_write_color("ls: no such directory: ", VGA_COLOR_LIGHT_RED, VGA_COLOR_BLACK);
        terminal_writeln(path);
        return;
    }
    int found = 0;
    populate(target);
    for (int i = D(target).kid_dir; i >= 0; i = D(i).sib) {
        terminal_write_color(D(i).name, VGA_COLOR_LIGHT_BLUE, VGA_COLOR_BLACK);
        terminal_write("/  ");
        found = 1;
    }
    for (int i = D(target).kid_file; i >= 0; i = F(i).sib) {
        terminal_write(F(i).name);
        terminal_write("  ");
        found = 1;
    }
    if (found) terminal_putchar('\n');
    else terminal_writeln("(empty)");
}

void fs_ls_long(const char* path) {
    char p[FS_PATH_LEN];
    expand_tilde(path, p, sizeof(p));
    int target = (p[0]) ? resolve_dir(p) : cwd;
    if (target < 0) {
        terminal_write_color("ls: no such directory: ", VGA_COLOR_LIGHT_RED, VGA_COLOR_BLACK);
        terminal_writeln(path);
        return;
    }
    int any = 0;
    populate(target);
    for (int i = D(target).kid_dir; i >= 0; i = D(i).sib) {
        print_perm_size(dmode(i), D(i).uid, D(i).gid, 4096, D(i).mtime);
        terminal_write_color(D(i).name, VGA_COLOR_LIGHT_BLUE, VGA_COLOR_BLACK);
        terminal_writeln("/");
        any = 1;
    }
    for (int i = D(target).kid_file; i >= 0; i = F(i).sib) {
        print_perm_size(fmode(i), F(i).uid, F(i).gid, F(i).size, F(i).mtime);
        if (is_link(i)) {
            terminal_write_color(F(i).name, VGA_COLOR_LIGHT_CYAN, VGA_COLOR_BLACK);
            char* t = link_target(i);
            terminal_write(" -> ");
            terminal_writeln(t ? t : "?");
            kfree(t);
        } else {
            terminal_writeln(F(i).name);
        }
        any = 1;
    }
    if (!any) terminal_writeln("(empty)");
}

/* ── file ops ───────────────────────────────────────────────────── */
int fs_create(const char* path) {
    int there;
    return fs_create_new(path, &there);
}
int fs_create_new(const char* path, int* there) {
    *there = 0;
    char p[FS_PATH_LEN];
    expand_tilde(path, p, sizeof(p));
    char leaf[FS_NAME_LEN];
    g_io_err = 0;
    g_perm_err = 0;
    int parent = resolve_parent_leaf(p, leaf, sizeof(leaf));
    if (parent < 0 || !leaf[0] || wants_dir(p)) return -1;
    int existing = follow_to(&parent, leaf);            /* (a dangling link: what it points at is made) */
    if (existing != -1) { *there = 1; return existing < 0 ? -1 : existing; }
    if (is_dots(leaf) || find_dir_in(parent, leaf) >= 0) return -1;
    return create_new_in(parent, leaf, there);
}

/* a mode, owner or date change on the ext4 disk too (entries on no mount) */
static void sys_setattr(int is_dir, int idx, uint32_t perms, uint32_t uid, uint32_t gid, uint64_t atime, uint64_t mtime) {
    if (is_dir) PUT(D(idx).ctime, D(idx).cns, fs_time_now());
    else PUT(F(idx).ctime, F(idx).cns, fs_time_now());
    if (!is_dir) links_sync(idx);                       /* (a file's other names: the same inode) */
    if (!g_sys.used || !g_sys.ops->setattr) return;
    if (is_dir ? D(idx).mnt : F(idx).mnt) return;
    uint32_t node = is_dir ? D(idx).node : F(idx).node;
    if (node && g_sys.ops->setattr(g_sys.ctx, node, is_dir, perms, uid, gid, atime, mtime) != 0) g_io_err = 1;
}

int fs_touch(const char* path) {
    int i = fs_create(path);
    if (i >= 0) { touched(); CHANGED(F(i)); sys_setattr(0, i, ~0u, ~0u, ~0u, ~0u, FS_TIME(F(i).mtime, F(i).mns)); }
    return i;
}

void fs_set_times(int is_dir, int idx, uint64_t mtime, uint64_t ctime, uint32_t made) {
    if (is_dir) {
        if (idx < 0 || idx >= g_dslots) return;
        PUT(D(idx).mtime, D(idx).mns, mtime);
        PUT(D(idx).ctime, D(idx).cns, ctime);
        D(idx).btime = made;
    } else {
        if (idx < 0 || idx >= g_fslots) return;
        PUT(F(idx).mtime, F(idx).mns, mtime);
        PUT(F(idx).ctime, F(idx).cns, ctime);
        F(idx).btime = made;
        links_sync(idx);
    }
}

int fs_find_file(const char* path) {
    char p[FS_PATH_LEN];
    expand_tilde(path, p, sizeof(p));
    char leaf[FS_NAME_LEN];
    int parent = resolve_parent_leaf(p, leaf, sizeof(leaf));
    if (parent < 0 || !leaf[0] || wants_dir(p)) return -1;
    return follow_file(parent, leaf);
}

fs_file_t* fs_file_info(int idx) {
    if (idx < 0 || idx >= g_fslots) return (void*)0;
    return &F(idx);
}

fs_file_t* fs_get_file(int idx) {
    if (idx < 0 || idx >= g_fslots) return (void*)0;
    if (g_fs_share_read) g_fs_share_read(idx, 0, ~0u);
    fs_file_t* f = &F(idx);
    if (f->used) { used_now(f); read_now(f); }
    if (f->used && !f->loaded && ensure_loaded(f) != 0) {
        /* unreadable (stick pulled out...): callers get zeros, not garbage */
        if (reserve(f, f->size) != 0) return (void*)0;
        memset(f->content, 0, f->size + 1);
        links_sync(idx);
    }
    return f;
}

void fs_delete(const char* path, int recursive) {
    touched();
    char p[FS_PATH_LEN];
    expand_tilde(path, p, sizeof(p));
    char leaf[FS_NAME_LEN];
    g_io_err = 0;
    g_perm_err = 0;
    int parent = resolve_parent_leaf(p, leaf, sizeof(leaf));
    if (parent < 0 || !leaf[0]) {
        terminal_write_color("rm: no such file or directory: ", VGA_COLOR_LIGHT_RED, VGA_COLOR_BLACK);
        terminal_writeln(path);
        return;
    }

    int fidx = find_file_in(parent, leaf);
    if (fidx >= 0) {
        if (remove_file(fidx) != 0) {
            terminal_write_color(g_perm_err ? "rm: permission denied: " : "rm: cannot delete it on its volume: ",
                                 VGA_COLOR_LIGHT_RED, VGA_COLOR_BLACK);
            terminal_writeln(path);
        }
        return;
    }

    int didx = find_dir_in(parent, leaf);
    if (didx >= 0) {
        if (didx == 0) {
            terminal_write_color("rm: refusing to remove /\n", VGA_COLOR_LIGHT_RED, VGA_COLOR_BLACK);
            return;
        }
        int a = cwd;
        while (a >= 0) {
            if (a == didx) {
                terminal_write_color(
                    "rm: cannot remove current working directory (or an ancestor of it)\n",
                    VGA_COLOR_LIGHT_RED, VGA_COLOR_BLACK);
                return;
            }
            a = D(a).parent_dir;
        }
        if (has_mount_inside(didx)) {
            terminal_write_color("rm: a USB stick is mounted there - `umount` it first: ", VGA_COLOR_LIGHT_RED, VGA_COLOR_BLACK);
            terminal_writeln(path);
            return;
        }
        if (!recursive) {
            terminal_write_color("rm: is a directory (use -r): ", VGA_COLOR_LIGHT_RED, VGA_COLOR_BLACK);
            terminal_writeln(path);
            return;
        }
        if (delete_dir_recursive(didx) != 0) {
            terminal_write_color(g_perm_err ? "rm: permission denied (some of it is left): "
                                            : "rm: some of it could not be deleted on its volume: ",
                                 VGA_COLOR_LIGHT_RED, VGA_COLOR_BLACK);
            terminal_writeln(path);
        }
        return;
    }

    terminal_write_color("rm: not found: ", VGA_COLOR_LIGHT_RED, VGA_COLOR_BLACK);
    terminal_writeln(path);
}

/* rmdir(): an empty folder deleted, also one that tasks are in (they are in
 * none then: see cwd). 0 or -errno */
int fs_rmdir(const char* path) {
    touched();
    char p[FS_PATH_LEN];
    expand_tilde(path, p, sizeof(p));
    g_io_err = g_perm_err = 0;
    int d = resolve_dir(p);
    if (d < 0) return -2;
    if (d == 0 || d == home_dir || has_mount_inside(d)) return -16;   /* EBUSY */
    populate(d);
    if (D(d).kid_file >= 0 || D(d).kid_dir >= 0) return -39;          /* ENOTEMPTY */
    return delete_dir_recursive(d) == 0 ? 0 : g_perm_err ? fs_perm_errno() : -5;
}

/* Resolves a cp/mv destination: if it names an existing directory, the
 * target is <that dir>/<basename>; otherwise it's used as a literal path. */
static int resolve_target(const char* dst, const char* basename,
                           int* out_dir, char* out_name, int out_name_len) {
    int ddir = resolve_dir(dst);
    if (ddir >= 0) {
        *out_dir = ddir;
        k_strcpy(out_name, basename, out_name_len);
        return 1;
    }
    char dleaf[FS_NAME_LEN];
    int dparent = resolve_parent_leaf(dst, dleaf, sizeof(dleaf));
    if (dparent < 0 || !dleaf[0]) return 0;
    *out_dir = dparent;
    k_strcpy(out_name, dleaf, out_name_len);
    return 1;
}

int fs_copy(const char* src, const char* dst) {
    char sp[FS_PATH_LEN], dp[FS_PATH_LEN];
    expand_tilde(src, sp, sizeof(sp));
    expand_tilde(dst, dp, sizeof(dp));
    g_io_err = 0;
    g_perm_err = 0;

    char sleaf[FS_NAME_LEN];
    int sparent = resolve_parent_leaf(sp, sleaf, sizeof(sleaf));
    if (sparent < 0 || !sleaf[0]) return -1;
    int sidx = follow_file(sparent, sleaf);             /* cp copies what a link points at */
    if (sidx < 0) return -1;

    int target_dir; char target_name[FS_NAME_LEN];
    if (!resolve_target(dp, sleaf, &target_dir, target_name, sizeof(target_name)))
        return -1;

    int existing = find_file_in(target_dir, target_name);
    if (existing == sidx) return sidx;   /* cp a a */
    /* Destination creation/growth can reclaim cached file data. Hold the
     * source until every read of its buffer and metadata is finished. */
    fs_pin(sidx);
    if (ensure_loaded(&F(sidx)) != 0) { fs_unpin(sidx); return -1; }
    int tidx = (existing >= 0) ? existing : create_file_in(target_dir, target_name);
    if (tidx < 0) { fs_unpin(sidx); return -1; }

    if (fs_write(tidx, F(sidx).content, F(sidx).size) != 0) { fs_unpin(sidx); return -1; }
    if (F(sidx).mtime) { F(tidx).mtime = F(sidx).mtime; F(tidx).mns = F(sidx).mns; links_sync(tidx); }   /* a copy keeps the original's date */
    fs_unpin(sidx);
    return tidx;
}

static int move_to(int sparent, int sfile, int sdir, int target_dir, const char* target_name);
int fs_move(const char* src, const char* dst) {
    touched();
    char sp[FS_PATH_LEN], dp[FS_PATH_LEN];
    expand_tilde(src, sp, sizeof(sp));
    expand_tilde(dst, dp, sizeof(dp));
    g_io_err = 0;
    g_perm_err = 0;

    char sleaf[FS_NAME_LEN];
    int sparent = resolve_parent_leaf(sp, sleaf, sizeof(sleaf));
    if (sparent < 0 || !sleaf[0]) return -1;

    int sfile = find_file_in(sparent, sleaf);
    int sdir  = (sfile < 0) ? find_dir_in(sparent, sleaf) : -1;
    if (sfile < 0 && sdir < 0) return -1;

    int target_dir; char target_name[FS_NAME_LEN];
    if (!resolve_target(dp, sleaf, &target_dir, target_name, sizeof(target_name)))
        return -1;
    return move_to(sparent, sfile, sdir, target_dir, target_name);
}

/* the file f, or the folder d, is name in folder to from now on (in the tables) */
static void place(int f, int d, int to, const char* name) {
    int from = f >= 0 ? F(f).parent_dir : D(d).parent_dir;
    if (f >= 0) {
        unlink_file(f);
        F(f).parent_dir = to;
        k_strcpy(F(f).name, name, FS_NAME_LEN);
        link_file(f);
    } else {
        unlink_dir(d);
        D(d).parent_dir = to;
        k_strcpy(D(d).name, name, FS_NAME_LEN);
        link_dir(d);
    }
    dir_changed(from);
    dir_changed(to);
}

/* the file sfile, or the folder sdir, of sparent goes to target_dir as target_name */
static int move_to(int sparent, int sfile, int sdir, int target_dir, const char* target_name) {
    OPERATION();
    MAKE_NAME(target_dir, target_name);
    if (sfile >= 0 ? !F(sfile).used : !D(sdir).used) return -1;      /* (gone meanwhile) */
    if (!may_unlink(sparent, sfile >= 0 ? F(sfile).uid : D(sdir).uid) || !dir_writable(target_dir) || is_dots(target_name)) return -1;

    if (sfile >= 0) {
        int existing = find_file_in(target_dir, target_name);
        if (existing >= 0 && same_file(existing, sfile)) return sfile;   /* (two names of one file: nothing to do) */
        if (find_dir_in(target_dir, target_name) >= 0) return -1;
        if (F(sfile).mnt != D(target_dir).mnt) {
            /* onto / off a USB stick: copy, then delete the original */
            fs_pin(sfile);
            if (ensure_loaded(&F(sfile)) != 0) { fs_unpin(sfile); return -1; }
            int tidx = existing >= 0 ? existing : create_file_in(target_dir, target_name);
            if (tidx < 0) { fs_unpin(sfile); return -1; }
            if (fs_write(tidx, F(sfile).content, F(sfile).size) != 0) { fs_unpin(sfile); return -1; }
            fs_unpin(sfile);
            if (remove_file(sfile) != 0) return -1;
            return tidx;
        }
        mount_t* m = mount_of(F(sfile).mnt);
        if (m && m->ops->forget) {
            /* the disk puts it in the other one's place in one step, and so do
             * the tables: whoever looks finds the old file or the new one */
            if (existing >= 0 && !may_unlink(target_dir, F(existing).uid)) return -1;
            F(sfile).pins++;
            int last = m->ops->rename_at(m->ctx, D(sparent).node, F(sfile).name, F(sfile).node, 0, D(target_dir).node, target_name);
            F(sfile).pins--;
            if (last < 0 || F(sfile).gone) { done_with(sfile); g_io_err = 1; return -1; }
            tree_begin();
            existing = find_file_in(target_dir, target_name);  /* (again: the disk was waited for) */
            if (existing == sfile) existing = -1;
            if (existing >= 0) name_gone(existing, last);
            place(sfile, -1, target_dir, target_name);
            tree_end();
            if (existing >= 0) done_with(existing);
            return sfile;
        }
        if (existing >= 0 && remove_file(existing) != 0) return -1;
        if (m && (m->ops->rename_at ? m->ops->rename_at(m->ctx, D(sparent).node, F(sfile).name, F(sfile).node, 0, D(target_dir).node, target_name)
                                    : m->ops->rename(m->ctx, F(sfile).node, 0, D(target_dir).node, target_name)) != 0) {
            g_io_err = 1;
            return -1;
        }
        place(sfile, -1, target_dir, target_name);
        return sfile;
    }

    /* moving a directory: refuse creating a cycle (into itself/descendant) */
    int a = target_dir;
    while (a >= 0) {
        if (a == sdir) return -1;
        a = D(a).parent_dir;
    }
    /* folders stay on their volume, and mount points stay put */
    if (D(sdir).mnt != D(target_dir).mnt || has_mount_inside(sdir)) return -1;
    int existing = find_dir_in(target_dir, target_name);
    if (existing >= 0 && existing != sdir) return -1; /* don't clobber a dir */
    if (find_file_in(target_dir, target_name) >= 0) return -1;
    mount_t* m = mount_of(D(sdir).mnt);
    if (m && (m->ops->rename_at ? m->ops->rename_at(m->ctx, D(sparent).node, D(sdir).name, D(sdir).node, 1, D(target_dir).node, target_name)
                                : m->ops->rename(m->ctx, D(sdir).node, 1, D(target_dir).node, target_name)) != 0) {
        g_io_err = 1;
        return -1;
    }
    place(-1, sdir, target_dir, target_name);
    return sdir;
}

/* rename(): src becomes dst, and takes its place - a file a file's, a folder
 * an empty folder's (fs_move puts it *into* a folder that is there, as mv
 * does). 0 or -errno */
int fs_rename(const char* src, const char* dst) {
    touched();
    char s[FS_PATH_LEN], d[FS_PATH_LEN], sl[FS_NAME_LEN], dl[FS_NAME_LEN];
    expand_tilde(src, s, sizeof(s));
    expand_tilde(dst, d, sizeof(d));
    g_io_err = g_perm_err = 0;
    int sp = resolve_parent_leaf(s, sl, sizeof(sl)), dp = resolve_parent_leaf(d, dl, sizeof(dl)), why;
    if (sp < 0) return (why = fs_through_file(src)) ? why : -2;
    if (dp < 0) return (why = fs_through_file(dst)) ? why : -2;
    if (!sl[0] || !dl[0] || is_dots(sl) || is_dots(dl)) return -16;   /* EBUSY */
    int sf = find_file_in(sp, sl), sd = sf < 0 ? find_dir_in(sp, sl) : -1;
    int df = find_file_in(dp, dl), dd = df < 0 ? find_dir_in(dp, dl) : -1;
    if (sf < 0 && sd < 0) return -2;
    if (sf >= 0) {
        if (wants_dir(s) || wants_dir(d)) return -20;                  /* ENOTDIR */
        if (dd >= 0) return -21;                                       /* EISDIR */
    } else {
        if (sd == dd) return 0;
        for (int a = dp; a >= 0; a = D(a).parent_dir) if (a == sd) return -22;   /* EINVAL: into itself */
        if (df >= 0) return -20;
        if (D(sd).mnt != D(dp).mnt) return -18;                        /* EXDEV */
        if (has_mount_inside(sd)) return -16;
        if (dd >= 0) {
            populate(dd);
            if (D(dd).kid_file >= 0 || D(dd).kid_dir >= 0) return -39;  /* ENOTEMPTY */
            if (has_mount_inside(dd)) return -16;
            if (!may_unlink(sp, D(sd).uid)) return -13;
            if (delete_dir_recursive(dd) != 0) return g_perm_err ? fs_perm_errno() : -5;
        }
    }
    return move_to(sp, sf, sd, dp, dl) >= 0 ? 0 : g_perm_err ? fs_perm_errno() : -5;
}

/* what goes by name in folder dir: a file (or a link) *f, or a folder *d */
static int entry_in(int dir, const char* name, int* f, int* d) {
    *f = find_file_in(dir, name);
    *d = *f < 0 ? find_dir_in(dir, name) : -1;
    return *f >= 0 || *d >= 0;
}
static uint32_t node_of(int f, int d) { return f >= 0 ? F(f).node : D(d).node; }

int fs_replace(const char* neu, const char* at, const char* old) {
    OPERATION();
    touched();
    const char* path[3] = { neu, at, old };
    char p[FS_PATH_LEN], name[3][FS_NAME_LEN];
    int dir[3], f[3], d[3];
    uint32_t node[2];
    g_io_err = g_perm_err = 0;
    for (int i = 0; i < 3; i++) {
        expand_tilde(path[i], p, sizeof(p));
        dir[i] = resolve_parent_leaf(p, name[i], FS_NAME_LEN);
        if (dir[i] < 0) return -2;
        if (!name[i][0] || is_dots(name[i])) return -16;
        if (!dir_writable(dir[i])) return fs_perm_errno() ? fs_perm_errno() : -13;
        if (D(dir[i]).mnt != D(dir[0]).mnt) return -18;                /* EXDEV */
        if (entry_in(dir[i], name[i], &f[i], &d[i]) != (i < 2)) return i < 2 ? -2 : -17;
        if (d[i] >= 0 && (D(d[i]).mnt != D(dir[0]).mnt || has_mount_inside(d[i]))) return -16;
        if (i < 2) node[i] = node_of(f[i], d[i]);
    }
    for (int i = 0; i < 2; i++)                                        /* (none inside another) */
        for (int k = 0; k < 3 && d[i] >= 0; k++)
            for (int a = dir[k]; a >= 0; a = D(a).parent_dir) if (a == d[i]) return -22;
    mount_t* m = mount_of(D(dir[0]).mnt);
    if (m) {
        if (!m->ops->rename_at) return -38;
        if (m->ops->rename_at(m->ctx, D(dir[1]).node, name[1], node[1], d[1] >= 0, D(dir[2]).node, name[2]) != 0) return -5;
        if (m->ops->rename_at(m->ctx, D(dir[0]).node, name[0], node[0], d[0] >= 0, D(dir[1]).node, name[1]) != 0) {
            m->ops->rename_at(m->ctx, D(dir[2]).node, name[2], node[1], d[1] >= 0, D(dir[1]).node, name[1]);
            return -5;
        }
    }
    /* here in one step (looked up again: the disk was waited for) */
    tree_begin();
    if (entry_in(dir[1], name[1], &f[1], &d[1]) && node_of(f[1], d[1]) == node[1]) place(f[1], d[1], dir[2], name[2]);
    if (entry_in(dir[0], name[0], &f[0], &d[0]) && node_of(f[0], d[0]) == node[0]) place(f[0], d[0], dir[1], name[1]);
    tree_end();
    return 0;
}

/* is there an entry of that name - a link itself, a slash at the end aside
 * (EEXIST)? */
int fs_name_used(const char* path) {
    char p[FS_PATH_LEN], leaf[FS_NAME_LEN];
    expand_tilde(path, p, sizeof(p));
    int parent = resolve_parent_leaf(p, leaf, sizeof(leaf));
    if (parent < 0) return 0;
    return !leaf[0] || is_dots(leaf) || find_file_in(parent, leaf) >= 0 || find_dir_in(parent, leaf) >= 0;
}

/* ── navigation ─────────────────────────────────────────────────── */
void fs_cd(const char* path) {
    if (!path || !*path || k_strcmp(path, "~") == 0) {
        cwd = home_dir;
        return;
    }
    char p[FS_PATH_LEN];
    expand_tilde(path, p, sizeof(p));
    int idx = resolve_dir(p);
    if (idx < 0) {
        terminal_write_color("cd: no such directory: ", VGA_COLOR_LIGHT_RED, VGA_COLOR_BLACK);
        terminal_writeln(path);
        return;
    }
    cwd = idx;
}

/* Written from the leaf back to the root, each name at its final place
 * (a path longer than buf is cut at the end, as before) - no copy of the
 * names on the stack, however deep the folder. */
static void dir_abs_path(int idx, char* buf, int buflen) {
    if (buflen <= 0) return;
    int total = 0, depth = 0;
    for (int c = idx; c > 0 && depth < FS_MAX_DIRS; c = D(c).parent_dir, depth++)
        total += 1 + (int)k_strlen(D(c).name);
    if (!total) { k_strcpy(buf, "/", buflen); return; }
    int end = total, d = 0;
    for (int c = idx; c > 0 && d < depth; c = D(c).parent_dir, d++) {
        int l = (int)k_strlen(D(c).name), start = end - l;
        for (int k = 0; k < l; k++) if (start + k < buflen - 1) buf[start + k] = D(c).name[k];
        if (start - 1 < buflen - 1) buf[start - 1] = '/';
        end = start - 1;
    }
    buf[total < buflen - 1 ? total : buflen - 1] = '\0';
}

void fs_cwd_path(char* buf, int buflen) {
    if (cwd < 0) { k_strcpy(buf, "", buflen); return; }
    dir_abs_path(cwd, buf, buflen);
}

void fs_dir_path(int idx, char* buf, int buflen) {
    if (idx < 0 || idx >= g_dslots || !D(idx).used) { k_strcpy(buf, "", buflen); return; }
    dir_abs_path(idx, buf, buflen);
}

/* ── find ───────────────────────────────────────────────────────── */
static void join_path(const char* prefix, const char* name, char* out, int outlen) {
    int pos = 0;
    for (int c = 0; prefix[c] && pos < outlen - 1; c++) out[pos++] = prefix[c];
    if (pos < outlen - 1 && (pos == 0 || out[pos - 1] != '/')) out[pos++] = '/';
    for (int c = 0; name[c] && pos < outlen - 1; c++) out[pos++] = name[c];
    out[pos] = '\0';
}

/* path holds the folder's own path (len bytes); each level adds its name
 * and takes it off again - one buffer for the whole walk, not one a level */
static void find_recursive(int dir_idx, char* path, int len, const char* filter) {
    populate(dir_idx);
    for (int i = D(dir_idx).kid_dir; i >= 0; i = D(i).sib) {
        join_path(path, D(i).name, path, FS_PATH_LEN);
        int l2 = (int)k_strlen(path);
        if (!filter[0] || k_strstr(D(i).name, filter)) {
            terminal_write_color(path, VGA_COLOR_LIGHT_BLUE, VGA_COLOR_BLACK);
            terminal_writeln("/");
        }
        find_recursive(i, path, l2, filter);
        path[len] = '\0';
    }
    for (int i = D(dir_idx).kid_file; i >= 0; i = F(i).sib) {
        if (!filter[0] || k_strstr(F(i).name, filter)) {
            join_path(path, F(i).name, path, FS_PATH_LEN);
            terminal_writeln(path);
            path[len] = '\0';
        }
    }
}

void fs_find(const char* path, const char* name_filter) {
    char p[FS_PATH_LEN];
    expand_tilde(path, p, sizeof(p));
    int target = p[0] ? resolve_dir(p) : cwd;
    if (target < 0) {
        terminal_write_color("find: no such directory: ", VGA_COLOR_LIGHT_RED, VGA_COLOR_BLACK);
        terminal_writeln(path);
        return;
    }
    const char* filt = name_filter ? name_filter : "";
    char base[FS_PATH_LEN];
    dir_abs_path(target, base, sizeof(base));
    if (!filt[0]) {
        terminal_write_color(base, VGA_COLOR_LIGHT_BLUE, VGA_COLOR_BLACK);
        terminal_writeln("/");
    }
    find_recursive(target, base, (int)k_strlen(base), filt);
}

void fs_pwd(void) {
    char buf[FS_PATH_LEN];
    fs_cwd_path(buf, sizeof(buf));
    terminal_writeln(buf);
}

const char* fs_cwd_name(void) {
    return cwd < 0 ? "" : D(cwd).name;
}

uint32_t fs_used_files(void) {
    uint32_t n = 0;
    for (int i = 0; i < g_fslots; i++) if (in_tree(i)) n++;
    return n;
}

uint32_t fs_used_dirs(void) {
    uint32_t n = 0;
    for (int i = 0; i < g_dslots; i++) if (D(i).used) n++;
    return n;
}

uint32_t fs_max_files(void) { return FS_MAX_FILES; }
uint32_t fs_max_dirs(void)  { return FS_MAX_DIRS; }


int fs_file_slots(void) { return g_fslots; }
int fs_dir_slots(void)  { return g_dslots; }

uint32_t fs_ram_used_bytes(void) {
    /* the tables, and the data of the files read in (on the heap) */
    uint32_t used = (uint32_t)g_dslots * (uint32_t)sizeof(fs_dir_t) + (uint32_t)g_fslots * (uint32_t)sizeof(fs_file_t) +
                    (uint32_t)sizeof(g_dhash) + (uint32_t)sizeof(g_fhash);
    for (int i = 0; i < g_fslots; i++)
        if (F(i).used && F(i).loaded) used += F(i).cap;
    return used;
}

int fs_write_path(const char* path, const void* data, uint32_t len) {
    int idx = fs_create(path);
    if (idx < 0) return -1;
    if (fs_write(idx, data, len) != 0) return -1;
    return idx;
}

void fs_file_path(int idx, char* buf, int buflen) {
    fs_file_t* f = fs_file_info(idx);
    if (!f || !f->used) { k_strcpy(buf, "", buflen); return; }
    char dir[FS_PATH_LEN];
    int d = f->gone ? f->was_in : f->parent_dir;
    dir_abs_path(d >= 0 && D(d).used ? d : 0, dir, sizeof(dir));
    join_path(dir, f->name, buf, buflen);
    if (!f->gone) return;
    int n = 0;                                     /* (as Linux says it) */
    while (buf[n]) n++;
    k_strcpy(buf + n, " (deleted)", buflen - n);
}

int fs_io_error(void) {
    return g_io_err;
}

/* ── mount API ──────────────────────────────────────────────────── */

int fs_mount(const char* path, const fs_mount_ops_t* ops, void* ctx, uint32_t root_node) {
    int id = 0;
    for (int m = 1; m <= FS_MAX_MOUNTS; m++) if (!mounts[m].used) { id = m; break; }
    if (!id) return -1;
    /* A drive's own folder right in /mnt (/mnt/usb, /mnt/nvme...) is the
     * kernel's to make, whoever asks for the mount: /mnt is root's, so a
     * user's `mount usb0` or a remount from their shell could not make it
     * again once an unmount had taken it away. Anywhere else the caller's
     * own rights apply. */
    int in_mnt = !strncmp(path, "/mnt/", 5) && path[5] && !strchr(path + 5, '/');
    const fs_cred_t* was = in_mnt ? fs_cred_swap(NULL) : NULL;
    int dir = fs_mkdir_p(path);
    if (in_mnt) fs_cred_swap(was);
    if (dir <= 0 || D(dir).mnt) return -1;
    populate(dir);
    if (D(dir).kid_dir >= 0 || D(dir).kid_file >= 0) return -1;     /* not empty */
    mounts[id].used = 1;
    mounts[id].root = dir;
    mounts[id].ops = ops;
    mounts[id].ctx = ctx;
    dir_abs_path(dir, mounts[id].point, FS_PATH_LEN);
    D(dir).mnt = (uint16_t)id;
    D(dir).node = root_node;
    D(dir).uid = D(dir).gid = FS_UID_BANANA;
    return id;
}

int fs_mount_root(int mnt) {
    mount_t* m = mount_of(mnt);
    return m ? m->root : -1;
}

int fs_mount_add_dir(int mnt, int parent, const char* name, uint32_t node) {
    if (!mount_of(mnt) || parent < 0 || parent >= g_dslots || D(parent).mnt != mnt) return -1;
    if (find_dir_in(parent, name) >= 0 || find_file_in(parent, name) >= 0) return -1;
    int i = new_dir_slot();
    if (i < 0) return -1;
    D(i).used = 1;
    D(i).parent_dir = parent;
    D(i).mnt = (uint16_t)mnt;
    D(i).node = node;
    D(i).kid_dir = D(i).last_dir = D(i).kid_file = D(i).last_file = -1;
    k_strcpy(D(i).name, name, FS_NAME_LEN);
    D(i).mode = FS_MODE_DIR;
    D(i).uid = D(i).gid = FS_UID_BANANA;      /* (a FAT or exFAT volume has no owners: the user's) */
    link_dir(i);
    return i;
}

int fs_mount_add_file(int mnt, int parent, const char* name, uint32_t node, uint32_t size) {
    if (!mount_of(mnt) || parent < 0 || parent >= g_dslots || D(parent).mnt != mnt) return -1;
    if (size > FS_MAX_FILE_SIZE) return -1;
    if (find_dir_in(parent, name) >= 0 || find_file_in(parent, name) >= 0) return -1;
    int i = new_file_slot();
    if (i < 0) return -1;
    F(i).used = 1;
    F(i).parent_dir = parent;
    F(i).mnt = (uint16_t)mnt;
    F(i).node = node;
    F(i).loaded = 0;
    F(i).content = NULL;
    F(i).size = size;
    F(i).cap = 0;
    k_strcpy(F(i).name, name, FS_NAME_LEN);
    F(i).mode = FS_MODE_FILE;
    F(i).uid = F(i).gid = FS_UID_BANANA;
    link_file(i);
    return i;
}

int fs_unmount(int mnt) {
    mount_t* m = mount_of(mnt);
    if (!m) return 0;
    for (int a = cwd; a >= 0; a = D(a).parent_dir)
        if (D(a).mnt == mnt) { cwd = home_dir; break; }
    for (int i = 0; i < g_fslots; i++) {
        if (!F(i).used || F(i).mnt != mnt) continue;
        name_gone(i, 0);                           /* (open: what of it was read in stays) */
        done_with(i);
    }
    int root = m->root;
    for (int i = 0; i < g_dslots; i++)
        if (D(i).used && D(i).mnt == mnt && i != root) free_dir(i);
    /* the mount point itself goes too (mount created it) */
    free_dir(root);
    if (m->ops->unmount) m->ops->unmount(m->ctx);
    m->used = 0;
    return 1;
}

int fs_path_mount(const char* path) {
    char p[FS_PATH_LEN];
    expand_tilde(path, p, sizeof(p));
    int d = resolve_dir(p);
    if (d < 0) {
        char leaf[FS_NAME_LEN];
        d = resolve_parent_leaf(p, leaf, sizeof(leaf));
        if (d < 0) return 0;
    }
    return D(d).mnt;
}

const char* fs_mount_point(int mnt) {
    mount_t* m = mount_of(mnt);
    return m ? m->point : "";
}

/* ── on-disk persistence ────────────────────────────────────────── */

/* names in the whole-tree snapshots of layouts 1-4 (and of version-5/6 metadata) are 32 bytes */
#define LEGACY_NAME 32u
/* a dirs record on disk (v2, v3): name[LEGACY_NAME], int32 used, int32 parent */
#define DIR_REC (LEGACY_NAME + 8u)
/* per used file: name[LEGACY_NAME], int32 parent, uint32 size, data */
#define FILE_REC_HDR (LEGACY_NAME + 8u)
#define V2_DIRS 64u

static int file_saved(int i) {
    return in_tree(i) && !F(i).mnt;
}

uint32_t fs_snapshot_size(void) {
    uint32_t n = 4u /* dir count */ + (uint32_t)g_dslots * DIR_REC + 4u /* home_dir */ + 4u /* file count */;
    for (int i = 0; i < g_fslots; i++)
        if (file_saved(i)) n += FILE_REC_HDR + F(i).size;
    return n;
}

void fs_snapshot_save(uint8_t* buf) {
    uint32_t off = 0;
    uint32_t nd = (uint32_t)g_dslots;
    memcpy(buf + off, &nd, 4);
    off += 4;
    for (int i = 0; i < g_dslots; i++) {
        int32_t used = D(i).used && !D(i).mnt;
        int32_t parent = D(i).parent_dir;
        memset(buf + off, 0, LEGACY_NAME);
        if (used) memcpy(buf + off, D(i).name, LEGACY_NAME);
        memcpy(buf + off + LEGACY_NAME, &used, 4);
        memcpy(buf + off + LEGACY_NAME + 4, &parent, 4);
        off += DIR_REC;
    }
    int32_t hd = (int32_t)home_dir;
    memcpy(buf + off, &hd, 4);
    off += 4;
    uint32_t count = 0;
    for (int i = 0; i < g_fslots; i++) if (file_saved(i)) count++;
    memcpy(buf + off, &count, 4);
    off += 4;
    for (int i = 0; i < g_fslots; i++) {
        if (!file_saved(i)) continue;
        memcpy(buf + off, F(i).name, LEGACY_NAME);
        int32_t parent = F(i).parent_dir;
        memcpy(buf + off + LEGACY_NAME, &parent, 4);
        memcpy(buf + off + LEGACY_NAME + 4, &F(i).size, 4);
        off += FILE_REC_HDR;
        if (ensure_loaded(&F(i)) == 0) memcpy(buf + off, F(i).content, F(i).size);
        else memset(buf + off, 0, F(i).size);
        off += F(i).size;
    }
}

/* drops every mount and file, and marks every dir unused */
static void clear_tree(void) {
    tree_begin();
    for (int m = 1; m <= FS_MAX_MOUNTS; m++) if (mounts[m].used) fs_unmount(m);
    reset_links();
    for (int i = 0; i < g_fslots; i++) free_file(i);
    for (int i = 0; i < g_dslots; i++) { D(i).used = 0; D(i).mnt = 0; D(i).node = 0; D(i).mode = D(i).uid = D(i).gid = D(i).atime = 0; }
    g_dfree = 1;
    g_ffree = 0;
    tree_end();
}

/* nd dir records from p */
static void load_dirs(const uint8_t* p, uint32_t nd) {
    grow_dirs((int)nd);
    for (uint32_t i = 0; i < nd && (int)i < g_dslots; i++) {
        int32_t used, parent;
        memcpy(D(i).name, p + i * DIR_REC, LEGACY_NAME);
        D(i).name[LEGACY_NAME - 1] = '\0';
        memcpy(&used, p + i * DIR_REC + LEGACY_NAME, 4);
        memcpy(&parent, p + i * DIR_REC + LEGACY_NAME + 4, 4);
        D(i).used = used ? 1 : 0;
        D(i).parent_dir = parent;
        if (D(i).used && (parent < -1 || parent >= (int32_t)nd)) D(i).used = 0;
    }
    D(0).used = 1;
    D(0).parent_dir = -1;
}

/* Banana OS 0.4's fixed layout: 32 dirs, 64 files of 2 KiB text each */
#define V1_DIRS     32
#define V1_FILES    64
#define V1_CONTENT  2048
typedef struct {
    char    name[LEGACY_NAME];
    char    content[V1_CONTENT];
    int32_t used;
    int32_t parent_dir;
} v1_file_t;

static int load_v1(const uint8_t* buf, uint32_t len) {
    uint32_t need = V1_DIRS * DIR_REC + V1_FILES * (uint32_t)sizeof(v1_file_t) + 4u;
    if (len < need) return -1;
    clear_tree();
    load_dirs(buf, V1_DIRS);
    const uint8_t* p = buf + V1_DIRS * DIR_REC;
    for (int i = 0; i < V1_FILES; i++) {
        v1_file_t vf;
        memcpy(&vf, p + (uint32_t)i * sizeof(v1_file_t), sizeof(vf));
        if (!vf.used) continue;
        vf.name[LEGACY_NAME - 1] = '\0';
        vf.content[V1_CONTENT - 1] = '\0';
        int idx = new_file_slot();
        if (idx < 0) break;
        k_strcpy(F(idx).name, vf.name, LEGACY_NAME);
        F(idx).parent_dir = vf.parent_dir;
        F(idx).used = 1;
        F(idx).content = NULL;
        F(idx).size = F(idx).cap = 0;
        if (fs_set_text(idx, vf.content) != 0) { F(idx).used = 0; break; }
    }
    int32_t hd;
    memcpy(&hd, p + V1_FILES * sizeof(v1_file_t), 4);
    home_dir = (hd > 0 && hd < g_dslots) ? (int)hd : 0;
    return 0;
}

/* v2 and v3: nd dir records at buf+dir_off, then home_dir, count, files */
static int load_tree(const uint8_t* buf, uint32_t len, uint32_t dir_off, uint32_t nd) {
    if (nd > FS_MAX_DIRS) return -1;
    uint32_t hdr = dir_off + nd * DIR_REC;
    if (len < hdr + 8u) return -1;
    /* validate the whole blob before touching the live tree */
    uint32_t count;
    memcpy(&count, buf + hdr + 4, 4);
    if (count > FS_MAX_FILES) return -1;
    uint32_t off = hdr + 8u;
    for (uint32_t i = 0; i < count; i++) {
        if (off + FILE_REC_HDR > len) return -1;
        uint32_t size;
        memcpy(&size, buf + off + LEGACY_NAME + 4, 4);
        if (size > FS_MAX_FILE_SIZE || off + FILE_REC_HDR + size > len) return -1;
        off += FILE_REC_HDR + size;
    }

    clear_tree();
    if (grow_files((int)count) != 0) return -1;
    load_dirs(buf + dir_off, nd);
    int32_t hd;
    memcpy(&hd, buf + hdr, 4);
    home_dir = (hd > 0 && hd < g_dslots) ? (int)hd : 0;

    off = hdr + 8u;
    for (uint32_t i = 0; i < count; i++) {
        fs_file_t* f = &F(i);
        memcpy(f->name, buf + off, LEGACY_NAME);
        f->name[LEGACY_NAME - 1] = '\0';
        int32_t parent;
        uint32_t size;
        memcpy(&parent, buf + off + LEGACY_NAME, 4);
        memcpy(&size, buf + off + LEGACY_NAME + 4, 4);
        off += FILE_REC_HDR;
        f->parent_dir = parent;
        f->used = 1;
        f->content = NULL;
        f->size = f->cap = 0;
        if (fs_write((int)i, buf + off, size) != 0) { f->used = 0; return -1; }
        off += size;
    }
    return 0;
}

static void finish_load(void);

int fs_snapshot_load(const uint8_t* buf, uint32_t len, uint32_t version) {
    int rc = -1;
    tree_begin();
    if (version == FS_SNAPSHOT_V1) rc = load_v1(buf, len);
    else if (version == FS_SNAPSHOT_V2) rc = load_tree(buf, len, 0, V2_DIRS);
    else if (version == FS_SNAPSHOT_V3 && len >= 4) {
        uint32_t nd;
        memcpy(&nd, buf, 4);
        rc = load_tree(buf, len, 4, nd);
    }
    if (rc == 0) finish_load();
    tree_end();
    return rc;
}

/* ── layout-5 restore (fs/fsdisk.c) ─────────────────────────── */

int fs_home_dir(void) { return home_dir; }

void fs_restore_begin(void) {
    tree_begin();                       /* (until fs_restore_end) */
    clear_tree();
    grow_dirs(1);
    D(0).used = 1;
    D(0).parent_dir = -1;
    home_dir = 0;
}

void fs_restore_dir(int idx, const char* name, int parent) {
    if (idx <= 0 || idx >= FS_MAX_DIRS || parent < 0 || parent >= FS_MAX_DIRS) return;
    if (grow_dirs((idx > parent ? idx : parent) + 1) != 0) return;
    k_strcpy(D(idx).name, name, FS_NAME_LEN);
    D(idx).used = 1;
    D(idx).parent_dir = parent;
}

int fs_restore_file(int idx, const char* name, int parent, const void* data, uint32_t size) {
    if (idx < 0 || idx >= FS_MAX_FILES || size > FS_MAX_FILE_SIZE || grow_files(idx + 1) != 0 || F(idx).used) return -1;
    fs_file_t* f = &F(idx);
    k_strcpy(f->name, name, FS_NAME_LEN);
    f->parent_dir = parent;
    f->used = 1;
    f->content = NULL;
    f->size = f->cap = 0;
    f->loaded = 1;
    if (fs_write(idx, data, size) != 0) { f->used = 0; return -1; }
    return 0;
}

int fs_restore_file_lazy(int idx, const char* name, int parent, uint32_t size) {
    if (idx < 0 || idx >= FS_MAX_FILES || size > FS_MAX_FILE_SIZE || grow_files(idx + 1) != 0 || F(idx).used) return -1;
    fs_file_t* f = &F(idx);
    k_strcpy(f->name, name, FS_NAME_LEN);
    f->parent_dir = parent;
    f->used = 1;
    f->content = NULL;
    f->size = size;
    f->cap = 0;
    f->mnt = 0;
    f->node = 0;
    f->loaded = 0;
    f->data_gen = g_fs_gen;
    f->mtime = f->ctime = f->btime = 0;
    return 0;
}

void fs_restore_end(int home) {
    home_dir = (home > 0 && home < g_dslots && D(home).used) ? home : 0;
    finish_load();
    tree_end();
}

/* 1 if folder d is the home folder or inside it */
static int in_home(int d) {
    for (int n = 0; d > 0 && n < FS_MAX_DIRS; d = D(d).parent_dir, n++)
        if (d == home_dir) return 1;
    return 0;
}

/* after a whole tree was loaded */
static void finish_load(void) {
    /* anything not reachable from / (corrupt parent links) is dropped */
    for (int i = 0; i < g_fslots; i++)
        if (in_tree(i) && (F(i).parent_dir < 0 || F(i).parent_dir >= g_dslots ||
                              !D(F(i).parent_dir).used))
            free_file(i);
    /* saved before modes and owners (layouts 1-4, metadata 5/6): the
     * defaults - the home folder's things banana's, the rest root's */
    for (int i = 0; i < g_dslots; i++) {
        if (!D(i).used || D(i).mode) continue;
        D(i).mode = FS_MODE_DIR;
        D(i).uid = D(i).gid = (home_dir > 0 && in_home(i)) ? FS_UID_BANANA : FS_UID_ROOT;
        if (!D(i).atime) D(i).atime = D(i).mtime;
    }
    for (int i = 0; i < g_fslots; i++) {
        if (!F(i).used || F(i).mode) continue;
        F(i).mode = FS_MODE_FILE;
        F(i).uid = F(i).gid = (home_dir > 0 && in_home(F(i).parent_dir)) ? FS_UID_BANANA : FS_UID_ROOT;
        if (!F(i).atime) F(i).atime = F(i).mtime;
    }
    if (D(0).mode == FS_MODE_DIR) { D(0).uid = D(0).gid = FS_UID_ROOT; }
    relink_all();
    cwd = home_dir; /* real shells start in $HOME, same as fs_init() */
    g_ready = 1;
    /* folders newer releases expect (0.4 disks predate ~/Pictures, 0.5 ~/Downloads) */
    if (home_dir > 0 && find_dir_in(home_dir, "Pictures") < 0) mkdir_in(home_dir, "Pictures");
    if (home_dir > 0 && find_dir_in(home_dir, "Downloads") < 0) mkdir_in(home_dir, "Downloads");
    if (find_dir_in(0, "mnt") < 0) mkdir_in(0, "mnt");
    if (find_dir_in(0, "apps") < 0) mkdir_in(0, "apps");
}

int fs_list_files(const char* path, int* out_idx, int max) {
    char p[FS_PATH_LEN];
    expand_tilde(path, p, sizeof(p));
    int dir = resolve_dir(p);
    if (dir < 0) return -1;
    int n = 0;
    populate(dir);
    for (int i = D(dir).kid_file; i >= 0; i = F(i).sib) {
        if (n < max) out_idx[n] = i;
        n++;
    }
    return n;
}

int fs_list_dirs(const char* path, int* out_idx, int max) {
    char p[FS_PATH_LEN];
    expand_tilde(path, p, sizeof(p));
    int dir = resolve_dir(p);
    if (dir < 0) return -1;
    int n = 0;
    populate(dir);
    for (int i = D(dir).kid_dir; i >= 0; i = D(i).sib) {
        if (n < max) out_idx[n] = i;
        n++;
    }
    return n;
}

const fs_dir_t* fs_get_dir(int idx) {
    return (idx >= 0 && idx < g_dslots && D(idx).used) ? &D(idx) : NULL;
}

int fs_is_ready(void) {
    return g_ready;
}

/* ── file data as a cache (see fs.h) ────────────────────────────────── */

/* bigger than this, a file on the disk is read in pieces rather than whole */
#define STREAM_MIN (256u * 1024u)

int fs_read(int idx, uint32_t off, void* buf, uint32_t len) {
    if (g_fs_share_read) g_fs_share_read(idx, off, len);
    fs_file_t* f = fs_file_info(idx);
    if (!f || !f->used) return -1;
    if (!f->loaded) settle(f);          /* (in RAM: readable even while being saved) */
    if (off >= f->size) return 0;
    if (len > f->size - off) len = f->size - off;
    used_now(f);
    read_now(f);
    mount_t* m = f->loaded ? NULL : mount_of(f->mnt);
    /* (a stick's FAT - no write_at: only big files; small ones are read in whole and kept) */
    if (m && m->ops->read_at && (m->ops->write_at || f->size > STREAM_MIN)) {
        /* straight from the disk, through its cache: nothing else of it read in */
        f->loading = 1;
        links_sync(idx);
        int rc = m->ops->read_at(m->ctx, f->node, off, buf, len);
        f->loading = 0;
        links_sync(idx);
        return rc == (int)len ? (int)len : -1;
    }
    if (!f->loaded && !f->mnt && g_disk_read_range && f->size > STREAM_MIN) {
        f->loading = 1;                     /* (a write or a delete waits for it) */
        links_sync(idx);
        int rc = g_disk_read_range(idx, off, (uint8_t*)buf, len);
        f->loading = 0;
        links_sync(idx);
        return rc == 0 ? (int)len : -1;
    }
    if (!f->loaded && ensure_loaded(f) != 0) return -1;
    f->pins++;                              /* (a program's buffer may have to come back from the swap area first) */
    memcpy(buf, f->content + off, len);
    f->pins--;
    return (int)len;
}

void fs_pin(int idx) {
    fs_file_t* f = fs_file_info(idx);
    if (f && f->used) f->pins++;
}

void fs_unpin(int idx) {
    fs_file_t* f = fs_file_info(idx);
    if (!f || !f->pins) return;
    f->pins--;
    done_with(idx);
}
int fs_hold(int idx) {
    fs_file_t* f = fs_file_info(idx);
    if (!f || !f->used) return -1;
    LOADS(idx);                              /* (who writes to it now is done first) */
    int rc = ensure_loaded(f);
    if (rc != 0 || !f->loaded || !f->content) return rc == -12 ? rc : -1;
    f->pins++;
    f->held++;
    return 0;
}
int fs_hold_on_disk(int idx, uint32_t from) {
    fs_file_t* f = fs_file_info(idx);
    if (!f || !f->used) return -1;
    LOADS(idx);
    settle(f);
    if (!f->used || f->loaded || f->size < from || f->size <= STREAM_MIN) return -1;
    mount_t* m = mount_of(f->mnt);
    if (m ? !m->ops->read_at : (f->mnt || !g_disk_read_range)) return -1;
    f->pins++;
    f->held++;
    return 0;
}
void fs_unhold(int idx) {
    fs_file_t* f = fs_file_info(idx);
    if (!f || !f->held) return;
    f->held--;
    fs_unpin(idx);
}

void fs_opened(int idx) {
    fs_file_t* f = fs_file_info(idx);
    if (f && f->used) f->opens++;
}

void fs_closed(int idx) {
    fs_file_t* f = fs_file_info(idx);
    if (!f || !f->opens) return;
    f->opens--;
    done_with(idx);
}

/* in RAM, and its copy elsewhere is the same: it can be read in again */
static int droppable(int i) {
    fs_file_t* f = &F(i);
    if (!f->used || !f->loaded || f->loading || f->pins || !f->content || f->cap < 4096 || other_writes(i)) return 0;
    for (int j = f->lnext; j >= 0 && j != i; j = F(j).lnext) if (F(j).pins || (F(j).gone && !g_sys.used)) return 0;
    if (f->mnt || g_sys.used) return mount_of(f->mnt) != NULL;   /* written through: sticks, the ext4 disk */
    if (f->gone) return 0;                                       /* (not saved any more) */
    return g_disk_clean && g_disk_clean(i, f->data_gen);  /* the installed disk: once saved */
}

#define CACHE_IDLE_MS 60000u                 /* saved file data unused this long leaves RAM */

static void drop(int i) {
    fs_file_t* f = &F(i);
    kfree(f->content);
    f->content = NULL;
    f->cap = 0;
    f->loaded = 0;
    links_sync(i);
}

static uint32_t idle_for(int i, uint32_t now) {
    uint32_t ms = now - F(i).last_use;
    return (int32_t)ms < 0 ? 0 : ms;                       /* (another processor used it after now) */
}

/* The data not used for longest goes first, until there is a free block of
 * block bytes (0: whatever there is) or want bytes were let go. Each pass over
 * the files takes those idle for more than half as long as the idlest one:
 * a few passes, however many files there are. */
static uint32_t let_go(uint32_t block, uint32_t want, uint32_t min_idle_ms) {
    uint32_t now = timer_ms(), dropped = 0, look = 0;      /* (look: when to see again whether there is one) */
    for (;;) {
        int64_t oldest = -1;
        for (int i = 0; i < g_fslots; i++) {
            if (!F(i).used || !F(i).loaded) continue;
            uint32_t age = idle_for(i, now);
            if (age >= min_idle_ms && (int64_t)age > oldest && droppable(i)) oldest = age;
        }
        if (oldest < 0) return dropped;                    /* nothing more to give */
        uint32_t from = (uint32_t)(oldest / 2) > min_idle_ms ? (uint32_t)(oldest / 2) : min_idle_ms;
        for (int i = 0; i < g_fslots; i++) {
            if (!F(i).used || !F(i).loaded || idle_for(i, now) < from || !droppable(i)) continue;
            if (dropped >= want) return dropped;
            if (block && dropped >= look) {
                if (kheap_largest_free() >= block) return dropped;
                look = dropped + dropped / 4 + 65536;
            }
            dropped += F(i).cap;
            drop(i);
        }
    }
}

uint32_t fs_evict(uint32_t want, uint32_t min_idle_ms) {
    return let_go(want == 0xFFFFFFFFu ? 0 : want, 0xFFFFFFFFu, min_idle_ms);
}

uint32_t fs_evictable_bytes(void) {
    uint32_t n = 0;
    for (int i = 0; i < g_fslots; i++) if (F(i).used && F(i).loaded && droppable(i)) n += F(i).cap;
    return n;
}

/* Out of memory (kheap.c, nothing found for an allocation): files not used
 * for a few seconds make room. Not the ones just used: their data may be
 * what the caller is working with right now. */
static uint32_t (*g_block_trim)(uint32_t need);
void fs_set_block_trim(uint32_t (*fn)(uint32_t need)) { g_block_trim = fn; }
static uint32_t reclaim(uint32_t need) {
    uint32_t got = fs_evict(need, 3000);
    if (g_block_trim) got += g_block_trim(need);
    return got;
}

/* what else gives memory back with the cached files (kernel/app.c: programs'
 * shared code): fn(idle_ms) frees what was not used for that long */
static uint32_t (*g_code_trim)(uint32_t idle_ms);
void fs_set_code_trim(uint32_t (*fn)(uint32_t idle_ms)) { g_code_trim = fn; }

void fs_trim(void) {
    static int hooked;
    if (!hooked) { kheap_set_reclaim(reclaim); hooked = 1; }
    if (g_let_later) {
        g_let_later = 0;
        for (int i = 0; i < g_fslots; i++) if (F(i).used) done_with(i);
    }
    /* saved file data nobody used for a minute goes back to the heap, however
     * much is free: RAM holds what is in use, the disk the rest (it is read
     * in again when wanted). Checked every 5 s. */
    static uint32_t last_scan;
    uint32_t t = timer_ms();
    if (t - last_scan >= 5000u) {
        last_scan = t;
        for (int i = 0; i < g_fslots; i++)
            if (F(i).used && F(i).loaded && (int32_t)(t - F(i).last_use) >= (int32_t)CACHE_IDLE_MS && droppable(i)) drop(i);
        if (g_code_trim) g_code_trim(CACHE_IDLE_MS);
    }
    /* below 1/8 of the RAM free: files idle for 10 s go until 1/5 is free */
    uint32_t total = kheap_total_bytes(), free = total - kheap_used_bytes();
    if (free >= total / 8) return;
    if (g_code_trim) g_code_trim(10000);
    free = total - kheap_used_bytes();
    if (free >= total / 8) return;
    uint32_t got = let_go(0, total / 5 - free, 10000);
    if (got) klog("fs: memory low - %u KiB of file data dropped from RAM (still on the disk)\n", got / 1024u);
}

/* ── Unix metadata, symbolic links, checking (see fs.h) ─────────────── */

int fs_perm_error(void) { return g_perm_err; }
int fs_perm_errno(void) { return g_perm_err == 2 ? -30 : g_perm_err ? -13 : 0; }

int fs_is_symlink(int idx) {
    return idx >= 0 && idx < g_fslots && F(idx).used && is_link(idx);
}

uint32_t fs_file_mode(int idx) { return (idx >= 0 && idx < g_fslots && F(idx).used) ? fmode(idx) : 0; }
uint32_t fs_dir_mode(int idx)  { return (idx >= 0 && idx < g_dslots && D(idx).used) ? dmode(idx) : 0; }

void fs_set_meta(int is_dir, int idx, uint32_t mode, uint32_t uid, uint32_t gid, uint64_t atime) {
    if (is_dir) {
        if (idx < 0 || idx >= g_dslots) return;
        D(idx).mode = FS_S_IFDIR | (mode & 07777u);
        D(idx).uid = uid;
        D(idx).gid = gid;
        PUT(D(idx).atime, D(idx).ans, atime);
    } else {
        if (idx < 0 || idx >= g_fslots) return;
        uint32_t t = mode & FS_S_IFMT;
        F(idx).mode = (t == FS_S_IFLNK || t == FS_S_IFIFO ? t : FS_S_IFREG) | (mode & 07777u);
        F(idx).uid = uid;
        F(idx).gid = gid;
        PUT(F(idx).atime, F(idx).ans, atime);
        links_sync(idx);
    }
}

int fs_mksocket(const char* path, uint32_t perms, uint32_t id) {
    if (fs_find_file(path) >= 0 || fs_find_dir(path) >= 0) return -1;
    int i = fs_create(path);
    if (i < 0) return -1;
    F(i).mode = FS_S_IFSOCK | (perms & 07777u);
    F(i).sock = id;
    fs_pin(i);
    if (!F(i).mnt) sys_setattr(0, i, perms & 07777u, ~0u, ~0u, ~0u, ~0u);
    return i;
}

/* the name leaf in parent, just made on the system's disk, in the tables:
 * its entry, or -1. No room for it there now: the folder is read again. */
static int made_on_disk(int parent, const char* leaf, uint32_t node, uint32_t size) {
    int i = fs_mount_add_file(0, parent, leaf, node, size);
    if (i >= 0) return i;
    if (find_file_in(parent, leaf) < 0 && g_dir_loader) D(parent).unread = 1;
    i = find_file_in(parent, leaf);
    return i >= 0 && F(i).node == node ? i : -1;
}

int fs_mkfifo(const char* path, uint32_t perms) {
    OPERATION();
    char p[FS_PATH_LEN], leaf[FS_NAME_LEN];
    expand_tilde(path, p, sizeof(p));
    g_io_err = g_perm_err = 0;
    int parent = resolve_parent_leaf(p, leaf, sizeof(leaf));
    if (parent < 0 || !leaf[0]) return -2;
    if (is_dots(leaf)) return -17;
    MAKE_NAME(parent, leaf);
    if (find_file_in(parent, leaf) >= 0 || find_dir_in(parent, leaf) >= 0) return -17;
    if (wants_dir(p)) return -2;
    if (D(parent).mnt || (g_sys.used && !g_sys.ops->mkfifo)) return -1;
    if (!dir_writable(parent)) return -13;
    const fs_cred_t* c = cred();
    uint32_t node = 0, uid = c ? c->uid : D(parent).uid;
    uint32_t gid = c && !(dmode(parent) & 02000u) ? c->gid : D(parent).gid;
    if (g_sys.used && g_sys.ops->mkfifo(g_sys.ctx, D(parent).node, leaf, perms, uid, gid, &node) != 0) { g_io_err = 1; return -5; }
    touched();
    int i = g_sys.used ? made_on_disk(parent, leaf, node, 0) : create_file_in(parent, leaf);
    if (i < 0) return -12;
    F(i).mode = FS_S_IFIFO | (perms & 07777u);
    F(i).uid = uid;
    F(i).gid = gid;
    made_now(&F(i));
    F(i).data_gen = g_fs_gen;
    dir_changed(parent);
    return 0;
}

void fs_socket_mark(int idx, uint32_t id) {
    F(idx).sock = id;
    links_sync(idx);
    fs_pin(idx);
}

uint32_t fs_socket_id(int idx) {
    return idx >= 0 && idx < g_fslots && F(idx).used ? F(idx).sock : 0;
}

void fs_socket_gone(int idx, uint32_t id) {
    if (!id || fs_socket_id(idx) != id) return;      /* (deleted: the entry may be another file's by now) */
    F(idx).sock = 0;
    links_sync(idx);
    fs_unpin(idx);
}

/* what a path names: 1 a folder (*idx), 0 a file, -1 nothing. follow:
 * a link as the last part is followed (stat), else it is the answer (lstat).
 * With a slash at the end only a folder is what it names, and a link is
 * followed to it. */
static int lookup(const char* path, int follow, int* idx) {
    char p[FS_PATH_LEN];
    expand_tilde(path, p, sizeof(p));
    char leaf[FS_NAME_LEN];
    int parent = resolve_parent_leaf(p, leaf, sizeof(leaf)), dir = wants_dir(p);
    if (parent < 0) return -1;
    if (dir) follow = 1;
    if (!leaf[0] || is_dots(leaf)) {
        int d = resolve_dir(p);
        if (d < 0) return -1;
        *idx = d;
        return 1;
    }
    int f = find_file_in(parent, leaf);
    if (f >= 0) {
        if (!follow || !is_link(f)) { *idx = f; return dir ? -1 : 0; }
        int d = resolve_dir(p);                       /* a link to a folder */
        if (d >= 0) { *idx = d; return 1; }
        if (dir) return -1;
        f = follow_file(parent, leaf);
        if (f < 0) return -1;
        *idx = f;
        return 0;
    }
    int d = find_dir_in(parent, leaf);
    if (d < 0) return -1;
    *idx = d;
    return 1;
}

int fs_stat(const char* path, int follow, fs_stat_t* st) {
    int idx, k = lookup(path, follow, &idx);
    if (k < 0) return -1;
    memset(st, 0, sizeof(*st));
    st->index = idx;
    st->is_dir = k;
    if (k) {
        st->mode = dmode(idx);
        st->uid = D(idx).uid; st->gid = D(idx).gid;
        st->size = 4096;
        st->atime = D(idx).atime; st->mtime = D(idx).mtime; st->ctime = D(idx).ctime; st->ans = D(idx).ans; st->mns = D(idx).mns;
        st->cns = D(idx).cns; st->btime = D(idx).btime;
        st->mnt = D(idx).mnt;
    } else {
        st->mode = fmode(idx);
        st->is_link = is_link(idx);
        st->uid = F(idx).uid; st->gid = F(idx).gid;
        st->size = F(idx).size;
        st->atime = F(idx).atime; st->mtime = F(idx).mtime; st->ctime = F(idx).ctime; st->ans = F(idx).ans; st->mns = F(idx).mns;
        st->cns = F(idx).cns; st->btime = F(idx).btime;
        st->mnt = F(idx).mnt;
        st->nlink = fs_nlink(idx);
        st->ino = idx;
        int n = 0;
        for (int j = F(idx).lnext; j >= 0 && j != idx && n++ < g_fslots; j = F(j).lnext) if (j < st->ino) st->ino = j;
    }
    return 0;
}

/* may the caller change the mode (*perms, ~0u: kept), owner and group (~0u:
 * kept) of entry idx, by a path or a file it opened - to read is enough to
 * have it open, so the opening gives no right to this. Its owner may, root
 * any; but not give it away, nor to a group it is not in */
static int may_setattr(int is_dir, int idx, uint32_t* perms, uint32_t uid, uint32_t gid) {
    const fs_cred_t* c = cred();
    if (!within(c, is_dir, idx, 2)) return 0;
    if (!c || c->uid == 0) return 1;
    uint32_t owner = is_dir ? D(idx).uid : F(idx).uid, group = is_dir ? D(idx).gid : F(idx).gid;
    if (owner != c->uid || (uid != ~0u && uid != owner) || (gid != ~0u && gid != group && !in_groups(c, gid))) { g_perm_err = 1; return 0; }
    if (*perms != ~0u && !in_groups(c, group)) *perms &= ~02000u;              /* (set-group-id: only for one's groups) */
    return 1;
}

/* and its dates: its owner; to the time it is now also who may write it. A
 * link's own: its owner (everybody may "write" a link: lrwxrwxrwx) */
static int may_settime(int is_dir, int idx, int to_now) {
    const fs_cred_t* c = cred();
    if (!within(c, is_dir, idx, 2)) return 0;
    uint32_t uid = is_dir ? D(idx).uid : F(idx).uid, mnt = is_dir ? D(idx).mnt : F(idx).mnt;
    if (!c || c->uid == 0 || uid == c->uid || (mnt && mnt != NOWHERE)) return 1;      /* (a FAT / exFAT stick: no owners - the user's) */
    if ((is_dir || !is_link(idx)) && to_now && allowed(c, is_dir ? dmode(idx) : fmode(idx), uid, is_dir ? D(idx).gid : F(idx).gid, 2)) return 1;
    g_perm_err = 1;
    return 0;
}

int fs_chmod(const char* path, uint32_t perms) {
    g_io_err = g_perm_err = 0;
    int idx, k = lookup(path, 1, &idx);
    if (k < 0) return -1;
    if (!fs_access_entry(k, idx, 0)) return -1;          /* (in a folder the caller may not look into) */
    if (read_only(k ? D(idx).mnt : F(idx).mnt)) return -1;
    if (k ? D(idx).mnt : F(idx).mnt) { g_io_err = 1; return -1; }   /* FAT / exFAT keep no modes */
    if (!may_setattr(k, idx, &perms, ~0u, ~0u)) return -1;
    touched();
    if (k) D(idx).mode = FS_S_IFDIR | (perms & 07777u);
    else F(idx).mode = (fmode(idx) & FS_S_IFMT) | (perms & 07777u);
    sys_setattr(k, idx, perms & 07777u, ~0u, ~0u, ~0u, ~0u);
    return 0;
}

int fs_chown(const char* path, int uid, int gid) {
    g_io_err = g_perm_err = 0;
    int idx, k = lookup(path, 1, &idx);
    if (k < 0) return -1;
    if (!fs_access_entry(k, idx, 0)) return -1;          /* (in a folder the caller may not look into) */
    if (read_only(k ? D(idx).mnt : F(idx).mnt)) return -1;
    if (k ? D(idx).mnt : F(idx).mnt) { g_io_err = 1; return -1; }
    uint32_t keep = ~0u;
    if (!may_setattr(k, idx, &keep, uid >= 0 ? (uint32_t)uid : ~0u, gid >= 0 ? (uint32_t)gid : ~0u)) return -1;
    touched();
    if (k) {
        if (uid >= 0) D(idx).uid = (uint32_t)uid;
        if (gid >= 0) D(idx).gid = (uint32_t)gid;
    } else {
        if (uid >= 0) F(idx).uid = (uint32_t)uid;
        if (gid >= 0) F(idx).gid = (uint32_t)gid;
    }
    sys_setattr(k, idx, ~0u, uid >= 0 ? (uint32_t)uid : ~0u, gid >= 0 ? (uint32_t)gid : ~0u, ~0u, ~0u);
    return 0;
}

int fs_symlink(const char* target, const char* linkpath) {
    OPERATION();
    if (!target || !target[0] || k_strlen(target) >= FS_PATH_LEN) return -1;
    char p[FS_PATH_LEN];
    expand_tilde(linkpath, p, sizeof(p));
    char leaf[FS_NAME_LEN];
    g_io_err = g_perm_err = 0;
    int parent = resolve_parent_leaf(p, leaf, sizeof(leaf));
    if (parent < 0 || !leaf[0] || wants_dir(p)) return -1;
    if (is_dots(leaf)) return -1;
    MAKE_NAME(parent, leaf);
    if (find_file_in(parent, leaf) >= 0 || find_dir_in(parent, leaf) >= 0) return -1;
    if (D(parent).mnt) { g_io_err = 2; return -1; }    /* FAT / exFAT have no links: EPERM */
    if (!dir_writable(parent)) return -1;
    if (g_sys.used && g_sys.ops->symlink) {
        /* the ext4 disk: a link of its own there (a fast link in the inode) */
        uint32_t node = 0;
        if (g_sys.ops->symlink(g_sys.ctx, D(parent).node, leaf, target, &node) != 0) { g_io_err = 1; return -1; }
        touched();
        int i = made_on_disk(parent, leaf, node, k_strlen(target));
        if (i < 0) return -1;
        F(i).mode = FS_MODE_LINK;
        F(i).uid = D(parent).uid;
        F(i).gid = D(parent).gid;
        made_now(&F(i));
        F(i).data_gen = g_fs_gen;
        dir_changed(parent);
        return i;
    }
    int i = create_file_in(parent, leaf);
    if (i < 0) return -1;
    if (fs_write(i, target, k_strlen(target)) != 0) { remove_file(i); return -1; }
    F(i).mode = FS_MODE_LINK;
    return i;
}

/* the times of its last access and change (touch; ~0u: kept); follow:
 * through a link; to_now: they are the time it is; 0, -1, or -2: not the
 * caller's to set (EPERM) */
int fs_utime(const char* path, int follow, uint64_t atime, uint64_t mtime, int to_now) {
    g_io_err = g_perm_err = 0;
    int idx, k = lookup(path, follow, &idx);
    if (k < 0) return -1;
    if (!fs_access_entry(k, idx, 0)) return -1;          /* (in a folder the caller may not look into) */
    if (read_only(k ? D(idx).mnt : F(idx).mnt)) return -1;
    if (!may_settime(k, idx, to_now)) return to_now && (k || !is_link(idx)) ? -1 : -2;
    touched();
    if (k) {
        if (FS_TIME_S(atime) != ~0u) PUT(D(idx).atime, D(idx).ans, atime);
        if (FS_TIME_S(mtime) != ~0u) PUT(D(idx).mtime, D(idx).mns, mtime);
    } else {
        if (FS_TIME_S(atime) != ~0u) PUT(F(idx).atime, F(idx).ans, atime);
        if (FS_TIME_S(mtime) != ~0u) PUT(F(idx).mtime, F(idx).mns, mtime);
    }
    sys_setattr(k, idx, ~0u, ~0u, ~0u, atime, mtime);
    return 0;
}

/* the same, for an open file (by its index): 0, -1 or -2 */
int fs_file_utime(int idx, uint64_t atime, uint64_t mtime, int to_now) {
    if (idx < 0 || idx >= g_fslots || !F(idx).used) return -1;
    if (!may_settime(0, idx, to_now)) return to_now ? -1 : -2;
    touched();
    if (FS_TIME_S(atime) != ~0u) PUT(F(idx).atime, F(idx).ans, atime);
    if (FS_TIME_S(mtime) != ~0u) PUT(F(idx).mtime, F(idx).mns, mtime);
    sys_setattr(0, idx, ~0u, ~0u, ~0u, atime, mtime);
    return 0;
}

/* chmod / chown of an open file (by its index): 0 or -1 */
int fs_file_setattr(int idx, uint32_t perms, uint32_t uid, uint32_t gid) {
    if (idx < 0 || idx >= g_fslots || !F(idx).used) return -1;
    if (F(idx).mnt && F(idx).mnt != NOWHERE) { g_io_err = 1; return -1; }
    if (!may_setattr(0, idx, &perms, uid, gid)) return -1;
    touched();
    if (perms != ~0u) F(idx).mode = (fmode(idx) & FS_S_IFMT) | (perms & 07777u);
    if (uid != ~0u) F(idx).uid = uid;
    if (gid != ~0u) F(idx).gid = gid;
    sys_setattr(0, idx, perms == ~0u ? ~0u : perms & 07777u, uid, gid, ~0u, ~0u);
    return 0;
}

uint32_t fs_nlink(int idx) {
    return idx < 0 || idx >= g_fslots || !F(idx).used ? 0 : names(idx);
}

int fs_link(const char* oldpath, const char* newpath) {
    OPERATION();
    g_io_err = g_perm_err = 0;
    int src, k = lookup(oldpath, 0, &src);
    if (k < 0) return -2;
    if (!fs_access_entry(k, src, 0)) return -13;         /* (no way out of a closed folder) */
    char p[FS_PATH_LEN];
    expand_tilde(newpath, p, sizeof(p));
    char leaf[FS_NAME_LEN];
    int parent = resolve_parent_leaf(p, leaf, sizeof(leaf));
    if (parent < 0 || !leaf[0]) return -2;
    if (is_dots(leaf)) return -17;
    MAKE_NAME(parent, leaf);
    if (find_file_in(parent, leaf) >= 0 || find_dir_in(parent, leaf) >= 0) return -17;
    if (wants_dir(p)) return -2;
    /* (what is wrong with the new name comes before what is with the file, as on Linux) */
    if (!k && (F(src).mnt || D(parent).mnt)) return F(src).mnt == D(parent).mnt ? -1 : -18;   /* FAT / exFAT: no links */
    if (!k && !may_link(src)) return -1;
    if (!dir_writable(parent)) return -13;
    if (k) return -1;                                    /* (no links to folders) */
    if (fs_nlink(src) >= 65000) return -31;              /* (EMLINK) */
    settle(&F(src));
    if (g_sys.used) {
        /* the ext4 disk: another directory entry for the inode */
        if (!g_sys.ops->link || !F(src).node) return -1;
        fs_pin(src);                                     /* (the disk is waited for: still this file after) */
        if (g_sys.ops->link(g_sys.ctx, D(parent).node, leaf, F(src).node) != 0) { fs_unpin(src); g_io_err = 1; return -5; }
    } else fs_pin(src);
    int i = new_file_slot();
    if (i < 0) {                                         /* (no memory for one: not half made) */
        if (g_sys.used && g_sys.ops->remove_at) g_sys.ops->remove_at(g_sys.ctx, D(parent).node, leaf, F(src).node, 0);
        fs_unpin(src);
        return -12;
    }
    touched();
    fs_file_t* f = &F(i);
    k_strcpy(f->name, leaf, FS_NAME_LEN);
    f->used = 1;
    f->parent_dir = parent;
    f->mnt = 0;
    f->pins = f->opens = 0;
    tree_begin();
    f->lnext = in_ring(src) ? F(src).lnext : src;
    F(src).lnext = i;
    tree_end();
    PUT(F(src).ctime, F(src).cns, fs_time_now());
    links_sync(src);                                     /* (the data and the rest: the file's) */
    link_file(i);
    dir_changed(parent);
    fs_unpin(src);
    return i;
}

void fs_join_links(int idx) {
    if (idx < 0 || idx >= g_fslots || !F(idx).used || F(idx).mnt || !F(idx).node || in_ring(idx)) return;
    for (int j = 0; j < g_fslots; j++) {
        if (j == idx || !F(j).used || F(j).mnt || F(j).node != F(idx).node) continue;
        tree_begin();
        F(idx).lnext = in_ring(j) ? F(j).lnext : j;
        F(j).lnext = idx;
        tree_end();
        links_sync(j);                                   /* (its data may be read in already) */
        return;
    }
}

int fs_readlink(const char* path, char* out, int cap) {
    int idx;
    if (lookup(path, 0, &idx) != 0 || !is_link(idx)) return -1;
    char* t = link_target(idx);
    if (!t) return -1;
    k_strcpy(out, t, cap);
    int n = (int)k_strlen(out);
    kfree(t);
    return n;
}

/* ── fsck for the tree in RAM ───────────────────────────────────────── */

static void check_say(void (*out)(const char*), int* n, const char* fmt, const char* a, int b) {
    (*n)++;
    if (!out) return;
    char line[FS_NAME_LEN + 96];
    ksnprintf(line, sizeof(line), fmt, a, b);
    out(line);
}

/* the folder lost things go to (fsck -y), made when first needed */
static int lost_found(void) {
    int lf = find_dir_in(0, "lost+found");
    if (lf < 0) lf = mkdir_in(0, "lost+found");
    return lf;
}

int fs_check(int fix, void (*out)(const char* line)) {
    int problems = 0;
    /* 1. every folder hangs from / (a used parent, no loop) */
    for (int i = 1; i < g_dslots; i++) {
        if (!D(i).used) continue;
        int p = D(i).parent_dir, steps = 0, a = i;
        int bad = p < 0 || p >= g_dslots || !D(p).used;
        while (!bad && a > 0) {
            a = D(a).parent_dir;
            if (a < 0 || a >= g_dslots || !D(a).used || ++steps > g_dslots) bad = 1;
        }
        if (!bad) continue;
        check_say(out, &problems, "folder '%s' (#%d) is not reachable from /", D(i).name, i);
        if (fix && !D(i).mnt) {
            int lf = lost_found();
            if (lf > 0 && lf != i) { unlink_dir(i); D(i).parent_dir = lf; link_dir(i); }
        }
    }
    /* 2. every file in a used folder, with a sane size */
    for (int i = 0; i < g_fslots; i++) {
        if (!in_tree(i)) continue;
        int p = F(i).parent_dir;
        if (p < 0 || p >= g_dslots || !D(p).used) {
            check_say(out, &problems, "file '%s' (#%d) is in no folder", F(i).name, i);
            if (fix && !F(i).mnt) {
                int lf = lost_found();
                if (lf > 0) { unlink_file(i); F(i).parent_dir = lf; link_file(i); }
            }
        }
        if (F(i).size > FS_MAX_FILE_SIZE || (F(i).loaded && F(i).content && F(i).size >= F(i).cap))
            check_say(out, &problems, "file '%s' (#%d) has a size past its data", F(i).name, i);
        if (!F(i).name[0])
            check_say(out, &problems, "file%s #%d has no name", "", i);
        if (is_link(i) && F(i).size == 0)
            check_say(out, &problems, "symbolic link '%s' (#%d) is empty", F(i).name, i);
    }
    /* 3. names are found again, and the folder lists hold every entry once */
    for (int i = 1; i < g_dslots; i++) {
        if (!D(i).used || D(i).parent_dir < 0) continue;
        if (find_dir_in(D(i).parent_dir, D(i).name) != i)
            check_say(out, &problems, "folder '%s' (#%d): its name leads elsewhere (duplicate, or a broken hash chain)", D(i).name, i);
    }
    for (int i = 0; i < g_fslots; i++) {
        if (!F(i).used || F(i).parent_dir < 0) continue;
        if (find_file_in(F(i).parent_dir, F(i).name) != i)
            check_say(out, &problems, "file '%s' (#%d): its name leads elsewhere (duplicate, or a broken hash chain)", F(i).name, i);
    }
    int listed_f = 0, listed_d = 0, used_f = 0, used_d = 0;
    for (int i = 0; i < g_dslots; i++) {
        if (!D(i).used) continue;
        if (i) used_d++;
        int n = 0;
        for (int c = D(i).kid_dir; c >= 0 && n <= g_dslots; c = D(c).sib, n++)
            if (!D(c).used || D(c).parent_dir != i) {
                check_say(out, &problems, "folder '%s' (#%d) lists a folder that is not in it", D(i).name, i);
                break;
            }
        listed_d += n;
        n = 0;
        for (int c = D(i).kid_file; c >= 0 && n <= g_fslots; c = F(c).sib, n++)
            if (!F(c).used || F(c).parent_dir != i) {
                check_say(out, &problems, "folder '%s' (#%d) lists a file that is not in it", D(i).name, i);
                break;
            }
        listed_f += n;
    }
    for (int i = 0; i < g_fslots; i++) if (in_tree(i)) used_f++;
    if (listed_d != used_d) check_say(out, &problems, "the folder lists are off by %s%d folders", "", used_d - listed_d);
    if (listed_f != used_f) check_say(out, &problems, "the folder lists are off by %s%d files", "", used_f - listed_f);
    if (home_dir < 0 || home_dir >= g_dslots || !D(home_dir).used)
        check_say(out, &problems, "the home folder %s(#%d) is gone", "", home_dir);
    if (fix && problems) {
        relink_all();
        touched();
    }
    return problems;
}

void fs_set_node(int is_dir, int idx, uint32_t node) {
    if (is_dir) { if (idx >= 0 && idx < g_dslots) D(idx).node = node; }
    else if (idx >= 0 && idx < g_fslots) F(idx).node = node;
}

/* ── giving back what nobody looks at (folders read when used) ───── */

uint32_t fs_entries(void) { return fs_used_files() + fs_used_dirs(); }

static int is_mount_point(int d) {
    for (int m = 1; m <= FS_MAX_MOUNTS; m++) if (mounts[m].used && mounts[m].root == d) return 1;
    return 0;
}

#define HOLD_MS 10000u
/* (another processor may have used it after now) */
static int used_within(uint32_t at, uint32_t now, uint32_t ms) { return (int32_t)(now - at) < 0 || now - at < ms; }

/* nothing under folder d in use: no file open, pinned or being read, the
 * home folder or a task's current one not in it, no mount, all of it idle */
static int cold(int d, uint32_t now, uint32_t idle, int depth) {
    if (depth > 64 || d == home_dir || D(d).mnt || D(d).reader || is_mount_point(d)) return 0;
    if (used_within(D(d).last_use, now, idle) || task_in_folder(d)) return 0;
    for (int i = 0; i < MAKING; i++) if (g_making[i].task && g_making[i].dir == d) return 0;   /* (a name being made in it) */
    for (int i = D(d).kid_file; i >= 0; i = F(i).sib) {
        fs_file_t* f = &F(i);
        if (in_use(i) || f->loading || used_within(f->last_use, now, idle)) return 0;
    }
    for (int i = D(d).kid_dir; i >= 0; i = D(i).sib) if (!cold(i, now, idle, depth + 1)) return 0;
    return 1;
}

/* folder d's entries out of the tables (memory only: they stay on the disk) */
static uint32_t forget_children(int d) {
    uint32_t n = 0;
    for (int i = D(d).kid_file, nx; i >= 0; i = nx) { nx = F(i).sib; free_file(i); n++; }
    for (int i = D(d).kid_dir, nx; i >= 0; i = nx) {
        nx = D(i).sib;
        n += forget_children(i);
        unlink_dir(i);
        D(i).used = 0;
        D(i).mnt = 0;
        D(i).node = 0;
        D(i).unread = 0;
        if (i < g_dfree) g_dfree = i;
        n++;
    }
    return n;
}

uint32_t fs_unload_idle(uint32_t idle_ms) {
    if (!g_dir_loader || !g_sys.used) return 0;
    /* A call that waits for the disk has folders and files of its path in
     * hand, by their number: what was used a moment ago stays, whatever is
     * asked. (All of it went at the first start of an installed system, once
     * its programs were copied: a link just being made was then read in from
     * the disk again before it had its entry, and `ln` said it was there
     * already - which stopped a build.) */
    if (idle_ms < HOLD_MS) idle_ms = HOLD_MS;
    uint32_t now = timer_ms(), n = 0;
    for (int d = 1; d < g_dslots; d++) {
        if (!D(d).used || D(d).unread || D(d).mnt) continue;
        if (D(d).kid_dir < 0 && D(d).kid_file < 0) continue;
        if (!cold(d, now, idle_ms, 0)) continue;
        n += forget_children(d);
        D(d).unread = 1;                            /* read again when used */
    }
    if (n) touched();                               /* (views of the tree list again) */
    return n;
}

int fs_write_path_sys(const char* path, const void* data, uint32_t size) {
    const fs_cred_t* o = fs_cred_swap(NULL);
    int r = fs_write_path(path, data, size);
    fs_cred_swap(o);
    return r;
}
void fs_mkdir_p_sys(const char* path) {
    const fs_cred_t* o = fs_cred_swap(NULL);
    fs_mkdir_p(path);
    fs_cred_swap(o);
}
void fs_delete_sys(const char* path) {
    const fs_cred_t* o = fs_cred_swap(NULL);
    fs_delete(path, 0);
    fs_cred_swap(o);
}

/* why nothing can be at path: -20 (ENOTDIR), a part of it before a slash is a
 * file; -40 (ELOOP), links on the way go round in circles; -13 (EACCES), the
 * caller may not look into a folder on the way, or follow a link; 0, none of these */
int fs_known(const char* path) {
    const fs_cred_t* c = cred();
    if (!c || !c->only) return 1;
    char p[FS_PATH_LEN], leaf[FS_NAME_LEN], at[FS_PATH_LEN];
    expand_tilde(path, p, sizeof(p));
    int idx, k = lookup(p, 0, &idx);
    if (k >= 0) return within(c, k, idx, 0);
    for (;;) {                                          /* (not there: would it lie where it may go? The first part that is missing) */
        int parent = resolve_parent_leaf(p, leaf, sizeof(leaf));
        if (parent >= 0) {
            dir_abs_path(parent, at, sizeof(at));
            if (leaf[0]) join_path(at, leaf, at, sizeof(at));
            return confine_path(c->only, at, 0);
        }
        int n = (int)k_strlen(p);
        while (n && p[n - 1] == '/') n--;
        while (n && p[n - 1] != '/') n--;
        while (n && p[n - 1] == '/') n--;
        if (!n) return 0;
        p[n] = 0;
    }
}

int fs_through_file(const char* path) {
    char t[FS_PATH_LEN], p[FS_PATH_LEN], leaf[FS_NAME_LEN];
    k_strcpy(t, path, (int)sizeof(t));
    for (int i = 1; t[0]; i++) {
        int end = !t[i];
        if (!end && (t[i] != '/' || t[i - 1] == '/')) continue;
        t[i] = 0;
        expand_tilde(t, p, sizeof(p));
        int parent = resolve_parent_leaf(p, leaf, sizeof(leaf));
        if (parent < 0) return 0;                       /* (nothing at that part) */
        const fs_cred_t* c = cred();
        if (c && !D(parent).mnt && !allowed(c, dmode(parent), D(parent).uid, D(parent).gid, 1)) return -13;
        int f = leaf[0] ? follow_to(&parent, leaf) : -1;
        if (f == -3) return -40;
        if (f == -4) return -13;
        if (end) return 0;
        if (f >= 0) return -20;
        t[i] = '/';
    }
    return 0;
}

/* fs_stat (and the caller's right to see it) on another core: 1 done, 2
 * not there (every folder on the way read in, the name in none of them:
 * ENOENT, as the boot core would say; 3: ENOTDIR; 4: ELOOP), 0 not here - no right, a folder or
 * link not read yet, or the tree changed meanwhile: the boot core does it
 * (and gives the error) */
int fs_stat_now(const char* path, int follow, fs_stat_t* st) {
    int c = cpu_id();
    for (int tries = 0; tries < 3; tries++) {
        uint32_t s0 = g_tree_seq;
        if (s0 & 1) return 0;
        __sync_synchronize();
        g_ap_miss[c] = 0;
        int found = fs_stat(path, follow, st) == 0;
        int ok = found && fs_access_entry(st->is_dir, st->index, 0);
        int why = found ? 0 : fs_through_file(path), none = found ? 0 : why == -20 ? 3 : why == -40 ? 4 : why ? 0 : 2;
        __sync_synchronize();
        if (g_ap_miss[c]) return 0;
        if (g_tree_seq == s0) return ok ? 1 : none;
    }
    return 0;
}

/* entry `index` of folder path (its folders, then its files) on another
 * core: 1 found (name, is_dir, size), 2 past the last, 0 not here (as
 * fs_stat_now: the boot core) */
int fs_readdir_now(const char* path, int index, char* name, int cap, int* is_dir, uint64_t* size) {
    int c = cpu_id();
    if (index < 0) return 0;
    int* idx = (int*)kmalloc(FS_LIST_MAX * sizeof(int));
    if (!idx) return 0;
    int rc = 0;
    for (int tries = 0; tries < 3 && !rc; tries++) {
        uint32_t s0 = g_tree_seq;
        if (s0 & 1) break;
        __sync_synchronize();
        g_ap_miss[c] = 0;
        int r = 0, at = index;
        int d = fs_find_dir(path);
        if (d >= 0 && fs_access_entry(1, d, 5)) {
            int nd = fs_list_dirs(path, idx, FS_LIST_MAX);
            if (nd >= 0 && at < nd && at < FS_LIST_MAX) {
                k_strcpy(name, D(idx[at]).name, cap);
                *is_dir = 1; *size = 0; r = 1;
            } else if (nd >= 0) {
                at -= nd;
                int nf = fs_list_files(path, idx, FS_LIST_MAX);
                if (nf >= 0 && at < nf && at < FS_LIST_MAX) {
                    k_strcpy(name, F(idx[at]).name, cap);
                    *is_dir = 0; *size = F(idx[at]).size; r = 1;
                } else if (nf >= 0) r = 2;
            }
        }
        __sync_synchronize();
        if (g_ap_miss[c]) break;
        if (g_tree_seq == s0) rc = r;
        if (!r) break;
    }
    kfree(idx);
    return rc;
}

/* an open file's stat (its descriptor's: kernel/app.c, under the
 * descriptor table's lock - the file stays) on another core: 1 done, 0 the
 * tree changed meanwhile - the boot core does it */
int fs_fdstat_now(int idx, fs_stat_t* st) {
    for (int tries = 0; tries < 3; tries++) {
        uint32_t s0 = g_tree_seq;
        if (s0 & 1) return 0;
        __sync_synchronize();
        if (idx < 0 || idx >= g_fslots || !F(idx).used) return 0;
        memset(st, 0, sizeof(*st));
        st->index = idx;
        st->nlink = fs_nlink(idx);
        st->ino = idx;
        int n = 0;
        for (int j = F(idx).lnext; j >= 0 && j != idx && n++ < g_fslots; j = F(j).lnext) if (j < st->ino) st->ino = j;
        st->mode = fmode(idx);
        st->uid = F(idx).uid; st->gid = F(idx).gid;
        st->size = F(idx).size;
        st->atime = F(idx).atime; st->mtime = F(idx).mtime; st->ctime = F(idx).ctime; st->ans = F(idx).ans; st->mns = F(idx).mns;
        st->cns = F(idx).cns; st->btime = F(idx).btime;
        st->mnt = F(idx).mnt;
        __sync_synchronize();
        if (g_tree_seq == s0) return 1;
    }
    return 0;
}

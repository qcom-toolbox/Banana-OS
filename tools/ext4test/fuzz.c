/* SPDX-License-Identifier: GPL-3.0-or-later */
/* A damaged disk, on Linux without Banana OS: fs/ext4.c with the sanitizers
 * on a good filesystem with some of its bytes changed - the superblock, the
 * groups' descriptors, bitmaps, inodes, extent trees, folders, the journal.
 * It is mounted, checked, walked, read, written and unmounted as the system
 * does. Nothing outside the filesystem or outside what was allocated is
 * touched, nothing hangs, all memory comes back.
 * (tools/test_ext4_fuzz.py)
 * usage: fuzz SEED ROUNDS [IMAGE made by mke2fs]   (round N is SEED + N) */
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>
#include "types.h"
#include "kheap.h"
#include "serial.h"
#undef kmalloc
#undef kzalloc
#undef krealloc
#undef kfree
#undef klog
#define klog(...) do { } while (0)
#define kmalloc(n) k_alloc(n, 0)
#define kzalloc(n) k_alloc(n, 1)
#define krealloc(p, n) k_realloc(p, n)
#define kfree(p) k_free(p)

static long live, fail_alloc = -1;
static size_t in_use;
typedef struct { size_t n, pad; } hdr_t;
static void* k_alloc(size_t n, int zero) {
    if (fail_alloc >= 0 && fail_alloc-- == 0) return 0;
    if (n > 64u << 20 || in_use + n > 256u << 20) return 0;             /* (a small machine's) */
    hdr_t* h = malloc(sizeof(hdr_t) + n);
    h->n = n;
    in_use += n;
    live++;
    memset(h + 1, zero ? 0 : 0xA5, n);
    return h + 1;
}
static void k_free(void* p) {
    if (!p) return;
    hdr_t* h = (hdr_t*)p - 1;
    in_use -= h->n;
    live--;
    free(h);
}
static void* k_realloc(void* p, size_t n) {
    void* q = k_alloc(n, 0);
    if (!q || !p) return q;
    size_t o = ((hdr_t*)p - 1)->n;
    memcpy(q, p, o < n ? o : n);
    k_free(p);
    return q;
}
#include "../../fs/ext4.c"

/* ── the disk: in memory, put back as it was after each round ── */
static uint8_t* img, *good, *touched;
static uint32_t sectors;
static long io, fail_io = -1;
static int cut_after_commit, is_cut;
static uint32_t round_seed;

static void bad(const char* what) {
    fflush(stdout);
    fprintf(stderr, "round %u: %s\n", round_seed, what);
    abort();
}
static int range(uint32_t s, uint32_t n) { if (s > sectors || n > sectors - s) bad("a sector outside the filesystem"); return 0; }
static int rd(void* c, uint32_t s, uint32_t n, void* b) {
    (void)c;
    range(s, n);
    if (fail_io >= 0 && fail_io-- == 0) return -1;
    io += n;
    memcpy(b, img + (size_t)s * 512, (size_t)n * 512);
    return 0;
}
static int wr(void* c, uint32_t s, uint32_t n, const void* b) {
    (void)c;
    range(s, n);
    if (is_cut) return 0;
    if (fail_io >= 0 && fail_io-- == 0) return -1;
    io += n;
    memcpy(img + (size_t)s * 512, b, (size_t)n * 512);
    if (touched) for (uint32_t k = s / SPB; k <= (s + n - 1) / SPB; k++) touched[k] = 1;
    if (cut_after_commit && gb32(b) == JBD2_MAGIC && gb32((const uint8_t*)b + 4) == JBD2_COMMIT) is_cut = 1;
    return 0;
}
static int fl(void* c) { (void)c; return 0; }
static ext4_dev_t dev = { rd, wr, fl, 0, 0 };

static void put_back(void) {
    for (uint32_t b = 0; b < sectors / SPB; b++)
        if (touched[b]) { memcpy(img + (size_t)b * BS, good + (size_t)b * BS, BS); touched[b] = 0; }
}

static uint32_t rs;
static uint32_t rnd(uint32_t n) { rs = rs * 1664525u + 1013904223u; return n ? (uint32_t)(((uint64_t)rs * n) >> 32) : 0; }

/* ── a filesystem with one of everything ── */
#define MUST(x) do { if (!(x)) { fprintf(stderr, "making the image: line %d: %s\n", __LINE__, #x); exit(1); } } while (0)
static void fill(int ours) {
    static uint8_t buf[70000];
    for (size_t i = 0; i < sizeof(buf); i++) buf[i] = (uint8_t)(i * 7);
    uint32_t etc = ext4_mkdir(2, "etc", 0755, 0, 0), home = ext4_mkdir(2, "home", 0755, 0, 0);
    uint32_t sub = ext4_mkdir(home, "banana", 0700, 1000, 1000), deep = ext4_mkdir(sub, "deeper", 0755, 1000, 1000);
    MUST(etc && home && sub && deep);
    char nm[300];
    for (int i = 0; i < 150; i++) {                             /* (two blocks of entries) */
        sprintf(nm, "a file with a rather long name, number %d.txt", i);
        uint32_t f = ext4_create(deep, nm, 0644, 1000, 1000);
        MUST(f && ext4_write(f, 0, buf, (uint32_t)i * 37) == 0);
    }
    uint32_t big = ext4_create(sub, "big", 0644, 1000, 1000);
    MUST(big && ext4_write(big, 0, buf, sizeof(buf)) == 0);
    uint32_t hole = ext4_create(sub, "holes", 0644, 1000, 1000);
    for (int i = 0; i < 400; i++) MUST(ext4_write(hole, (uint64_t)i * 3 * BS, buf, 10) == 0);      /* (400 extents: two leaves) */
    if (ours) {
        uint32_t many = ext4_create(sub, "many", 0644, 1000, 1000);
        for (int i = 0; i < 1500; i++) MUST(ext4_write(many, (uint64_t)i * 2 * BS, buf, 10) == 0);  /* (a tree of depth 2) */
    }
    uint32_t ahead = ext4_create(sub, "unwritten", 0600, 1000, 1000);
    MUST(ahead && ext4_fallocate(ahead, 40 * BS) == 0);
    MUST(ext4_symlink(sub, "short", "/home/banana/big", 1000, 1000));
    memset(nm, 'x', 200); nm[200] = 0;
    MUST(ext4_symlink(sub, "long", nm, 1000, 1000));
    MUST(ext4_create(sub, "pipe", EXT4_S_IFIFO | 0600, 1000, 1000));
    MUST(ext4_link(etc, "other-name", big) == 0);
    for (int i = 0; i < 3; i++) {
        sprintf(nm, "open%d", i);
        uint32_t f = ext4_create(etc, nm, 0644, 0, 0);
        MUST(f && ext4_write(f, 0, buf, 9000) == 0 && ext4_unlink_keep(etc, nm) == 1);
    }
    MUST(ext4_flush() == 0);
    /* and a transaction in the journal that did not get to its place */
    MUST(ext4_create(etc, "late", 0644, 0, 0) && ext4_mkdir(etc, "late-folder", 0755, 0, 0) && ext4_unlink(deep, "a file with a rather long name, number 7.txt") == 0);
    cut_after_commit = 1;
    ext4_flush();
    MUST(!g_journal || is_cut);
    cut_after_commit = is_cut = 0;
}

/* ── where its own structures are ── */
enum { K_SB, K_GDT, K_BITMAP, K_INODE, K_TREE, K_DIR, K_JSB, K_JLOG, K_N };
typedef struct { uint32_t blk, off, len; } place_t;
static place_t* places[K_N];
static uint32_t nplaces[K_N];
static void place(int k, uint32_t blk, uint32_t off, uint32_t len) {
    places[k] = realloc(places[k], (nplaces[k] + 1) * sizeof(place_t));
    places[k][nplaces[k]++] = (place_t){ blk, off, len };
}
static void survey(void) {
    place(K_SB, 0, 1024, 1024);
    for (uint32_t i = 0; i < g_gdt_blocks; i++) place(K_GDT, 1 + i, 0, g_groups * DESC < BS ? g_groups * DESC : BS);
    for (uint32_t g = 0; g < g_groups; g++) {
        place(K_BITMAP, bb_of(g), 0, BS);
        place(K_BITMAP, ib_of(g), 0, g_ipg / 8);
        if (g16(desc(g) + 0x12) & BG_INODE_UNINIT) continue;
        cblk_t* c = cmeta(ib_of(g), 0);
        static uint8_t bits[BS];
        memcpy(bits, c->data, BS);
        cput(c);
        for (uint32_t j = 0; j < g_ipg; j++) {
            if (!(bits[j >> 3] & (1u << (j & 7)))) continue;
            uint32_t ino = g * g_ipg + j + 1;
            raw_inode_t in;
            if (iread(ino, &in) != 0 || !i_mode(&in)) continue;
            /* (the many small files alike: a few of them) */
            if (ino > 40 && (ino & 15) && !is_dir_i(&in) && g16(in.r + 0x2A) < 2) continue;
            place(K_INODE, it_of(g) + j * ISZ / BS, j * ISZ % BS, ISZ);
            emap_t m;
            if (emap_load(&in, &m) != 0) continue;
            for (uint32_t t = 0; t < m.ntree; t++) place(K_TREE, m.tree[t], 0, BS);
            if (is_dir_i(&in)) for (uint32_t t = 0; t < m.n; t++) for (uint32_t b = 0; b < m.e[t].len; b++) place(K_DIR, m.e[t].pblk + b, 0, BS);
            emap_free(&m);
        }
    }
    if (g_jmap.n) {
        place(K_JSB, jblk(0), 0, 256);
        for (uint32_t i = 1; i < 20; i++) place(K_JLOG, jblk(i), 0, i == 1 ? 200 : 64);
    }
}

static uint32_t any_block(void) {                               /* (a block of the filesystem's own, or any) */
    int k = (int)rnd(K_N + 1);
    if (k < K_N && nplaces[k]) return places[k][rnd(nplaces[k])].blk;
    return rnd(g_nblocks);
}

static void damage(uint32_t nblocks) {
    static const uint32_t odd[] = { 0, 1, 2, 3, 4, 5, 7, 8, 11, 12, 15, 16, 255, 256, 340, 341, 4095, 4096, 4097, 32767, 32768, 32769, 65535, 65536,
                                    0x7FFFFFFF, 0x80000000, 0xFFFFFFF0, 0xFFFFFFFE, 0xFFFFFFFF };
    int k = (int)rnd(K_N);
    if (!nplaces[k]) k = K_INODE;
    place_t* p = &places[k][rnd(nplaces[k])];
    uint32_t len = p->len;
    if (k == K_INODE && rnd(4)) len = 0x80;
    if ((k == K_TREE || k == K_DIR) && rnd(3)) len = 64;
    uint8_t* b = img + (size_t)p->blk * BS + p->off;
    touched[p->blk] = 1;
    int be = k == K_JSB || k == K_JLOG;
    uint32_t at = rnd(len), v;
    switch (rnd(7)) {
    case 0: b[at] = (uint8_t)rnd(256); return;
    case 1: b[at] ^= (uint8_t)(1u << rnd(8)); return;
    case 2: at &= ~1u; v = rnd(2) ? odd[rnd(sizeof(odd) / 4)] : rnd(65536); if (be) pb16(b + at, v); else p16(b + at, v); return;
    case 3: at &= ~3u; v = odd[rnd(sizeof(odd) / 4)]; break;
    case 4: at &= ~3u; v = rnd(3) ? any_block() : nblocks - rnd(3); break;
    case 5: at &= ~3u; v = (be ? gb32(b + at) : g32(b + at)) + rnd(5) - 2u; break;
    default: {                                                  /* (a piece of another one) */
        place_t* q = &places[k][rnd(nplaces[k])];
        uint32_t n = 12, from = rnd(q->len) & ~3u;
        at &= ~3u;
        if (from + n > q->len || at + n > p->len) return;
        memmove(b + at, img + (size_t)q->blk * BS + q->off + from, n);
        return; }
    }
    if (be) pb32(b + at, v); else p32(b + at, v);
}

/* ── a day's work on it ── */
static uint32_t dirs[64], files[256], found[4096], ndirs, nfiles, nfound, seen;
static int entry(void* arg, const char* name, uint32_t ino, uint32_t type) {        /* (called with the driver's lock held) */
    (void)arg;
    (void)type;
    if (!*name || strlen(name) > 255 || strchr(name, '/')) bad("a name that cannot be one");
    if (++seen > 400000) bad("a folder without an end");
    if (nfound < 4096) found[nfound++] = ino;
    return 0;
}
static void look(uint32_t dir) {
    nfound = 0;
    ext4_readdir(dir, entry, 0);
    for (uint32_t i = 0; i < nfound; i++) {
        ext4_stat_t st;
        if (ext4_stat(found[i], &st) != 0) continue;
        if ((st.mode & EXT4_S_IFMT) == EXT4_S_IFDIR) { if (ndirs < 64) dirs[ndirs++] = found[i]; }
        else if (nfiles < 256) files[nfiles++] = found[i];
    }
}
static int count_run(void* arg, uint32_t b, uint32_t n) { (void)arg; if (b >= g_nblocks || n > g_nblocks - b) bad("a used run outside"); return 0; }
static void quiet(const char* line) { (void)line; }

static void work(void) {
    static uint8_t buf[80000];
    uint64_t tb, fb; uint32_t ti, fi, x, f;
    if (rnd(4)) ext4_scrub((int)rnd(2), quiet, &x, &f);
    if (!rnd(3)) ext4_check(quiet);
    ext4_statfs(&tb, &fb, &ti, &fi);
    ndirs = nfiles = seen = 0;
    dirs[ndirs++] = EXT4_ROOT_INO;
    for (uint32_t i = 0; i < ndirs; i++) look(dirs[i]);
    for (uint32_t i = 0; i < nfiles; i++) {
        ext4_stat_t st;
        if (i > 30 && rnd(8)) continue;
        if (ext4_stat(files[i], &st) != 0) continue;
        ext4_read(files[i], 0, buf, 1 + rnd(sizeof(buf)));
        ext4_read(files[i], st.size - (st.size < 5000 ? st.size : 5000), buf, sizeof(buf));
        ext4_read(files[i], ((uint64_t)rnd(~0u) << 20) % (st.size + 1), buf, 9000);
    }
    char a[32], b[32];
    for (int i = 0; i < 25; i++) {
        uint32_t d = dirs[rnd(ndirs)], d2 = dirs[rnd(ndirs)], g = nfiles ? files[rnd(nfiles)] : 12;
        sprintf(a, "n%u", rnd(12));
        sprintf(b, "n%u", rnd(12));
        switch (rnd(16)) {
        case 0: case 1: case 2: f = ext4_create(d, a, 0644, 1, 1); if (f) ext4_write(f, rnd(3) * 5000u, buf, rnd(40000)); break;
        case 3: ext4_mkdir(d, a, 0755, 1, 1); break;
        case 4: ext4_symlink(d, a, rnd(2) ? "there" : "a target of more than sixty letters, which takes a block of its own, as it does", 1, 1); break;
        case 5: ext4_link(d, a, g); break;
        case 6: ext4_rename(d, a, d2, b); break;
        case 7: ext4_unlink(d, a); break;
        case 8: ext4_rmdir(d, a); break;
        case 9: f = ext4_lookup(d, a, 0); if (f && ext4_unlink_keep(d, a) == 1) { ext4_write(f, 0, buf, 5000); if (rnd(2)) ext4_forget(f); } break;
        case 10: ext4_write(g, rnd(3) ? rnd(100000) : (uint64_t)rnd(~0u) * 64u, buf, rnd(70000)); break;
        case 11: ext4_truncate(g, rnd(3) ? rnd(100000) : (uint64_t)rnd(~0u) * 64u); break;
        case 12: ext4_setattr(g, rnd(01000), rnd(3), rnd(3), ~0u, 1700000000u, ~0u); break;
        case 13: ext4_fallocate(g, rnd(300000)); ext4_first_run(g, &x, &f); break;
        case 14: { ext4_run_t* r; uint32_t n; if (ext4_runs(g, &r, &n) == 0) kfree(r); break; }
        case 15: if (!rnd(3)) ext4_used_runs(count_run, 0); else if (!rnd(6)) ext4_move_into(g_nblocks / 2, g_nblocks, &x); else ext4_flush(); break;
        }
    }
    if (rnd(3)) ext4_unlink(EXT4_ROOT_INO, "n1");
}

static void on_alarm(int s) { (void)s; bad("it hangs"); }

static void let_go(void) {
    ext4_unmount();
    if (g_mounted) unmount_state();
    emap_free(&g_jmap);
    if (g_hash != g_hash0) { kfree(g_hash); g_hash = g_hash0; g_hbits = HBITS0; }
    if (live) { char m[80]; sprintf(m, "%ld pieces of memory not given back", live); bad(m); }
}

/* ── trees no random change makes ── */
static void crafted(void) {
    ext4_mount(&dev);
    if (!g_mounted) bad("the good image does not mount");
    raw_inode_t in;
    emap_t m;
    uint32_t base = g_nblocks - 1200;
    for (int what = 0; what < 2; what++) {
        init_inode(&in, EXT4_S_IFREG | 0644, 0, 0, 1);
        uint32_t depth = what ? 5 : 1000;                       /* a chain of a thousand nodes; each node 340 times its child */
        put_hdr(in.r + 0x28, 1, 4, depth);
        put_idx(in.r + 0x28 + 12, 0, base);
        for (uint32_t k = 0; k < depth; k++) {
            cblk_t* c = cmeta(base + k, 1);
            uint32_t d = depth - 1 - k, n = what ? LEAF_MAX : 1;
            put_hdr(c->data, what && !d ? 0 : n, LEAF_MAX, d);
            for (uint32_t i = 0; i < n; i++) put_idx(c->data + 12 + i * 12, i, base + k + 1);
            cput(c);
        }
        alarm(5);
        if (emap_load(&in, &m) == 0) bad(what ? "a tree of copies of one node taken" : "a tree of a thousand levels taken");
        alarm(0);
    }
    while (g_head) cdrop(g_head);
    let_go();
}

static void one_round(uint32_t nblocks, uint32_t* count) {
    rs = round_seed * 2654435761u;
    rnd(1); rnd(1);
    for (uint32_t k = 1 + rnd(5); k; k--) damage(nblocks);
    fail_alloc = rnd(12) ? -1 : (long)rnd(3000);
    fail_io = rnd(12) ? -1 : (long)rnd(2000);
    alarm(20);
    if (ext4_mount(&dev) == 0) { count[0]++; work(); }
    fail_alloc = fail_io = -1;
    let_go();
    if (ext4_mount(&dev) == 0) { count[1]++; if (!rnd(4)) work(); }
    let_go();
    alarm(0);
    put_back();
}

int main(int argc, char** argv) {
    if (argc < 3) { fprintf(stderr, "usage: fuzz SEED ROUNDS [IMAGE]\n"); return 2; }
    uint32_t seed = (uint32_t)strtoul(argv[1], 0, 10), rounds = (uint32_t)strtoul(argv[2], 0, 10), mb = 40;
    signal(SIGALRM, on_alarm);
    sectors = mb << 11;
    FILE* fp = argc > 3 ? fopen(argv[3], "rb") : 0;
    if (argc > 3 && !fp) { perror(argv[3]); return 2; }
    if (fp) { fseek(fp, 0, SEEK_END); sectors = (uint32_t)(ftell(fp) / 512) & ~7u; rewind(fp); }
    img = calloc(sectors, 512);
    good = malloc((size_t)sectors * 512);
    dev.sectors = sectors;
    if (fp) {
        MUST(fread(img, 512, sectors, fp) == sectors);
        fclose(fp);
        MUST(ext4_mount(&dev) == 0);
    } else MUST(ext4_mkfs(&dev, "FUZZ", 0, 0) == 0);
    fill(!fp);
    /* the image as the cut left it is the good one: its structures, from a mount that changes nothing on it */
    unmount_state();
    memcpy(good, img, (size_t)sectors * 512);
    touched = calloc(sectors / SPB, 1);
    is_cut = 1;
    MUST(ext4_mount(&dev) == 0);
    survey();
    uint32_t nblocks = g_nblocks;
    unmount_state();
    is_cut = 0;
    emap_free(&g_jmap);
    if (live) bad("memory not given back before the first round");
    printf("places:");
    for (int k = 0; k < K_N; k++) printf(" %u", nplaces[k]);
    printf("\n");
    /* the rounds in a process of their own: one that fails is noted, the next one goes on */
    uint32_t* at = mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0), *count = at + 1, failed = 0;
    while (*at <= rounds && failed < 20) {
        fflush(stdout);
        pid_t pid = fork();
        if (!pid) {
            for (; *at <= rounds; ++*at) {
                if (!*at) { crafted(); continue; }
                round_seed = seed + *at - 1;
                one_round(nblocks, count);
            }
            _exit(0);
        }
        int st = 0;
        waitpid(pid, &st, 0);
        if (!st) break;
        failed++;
        fprintf(stderr, "^^^ %s %u\n\n", *at ? "seed" : "the crafted trees, before seed", seed + (*at ? *at - 1 : 0));
        ++*at;
    }
    printf("ext4 fuzz%s: %u rounds from seed %u, %u mounted, %u again after it, %u failed\n", fp ? " (mke2fs)" : "", rounds, seed, count[0], count[1], failed);
    return failed ? 1 : 0;
}

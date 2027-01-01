/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "espfat.h"
#include "disk.h"
#include "fs.h"
#include "fat32.h"
#include "diskpart.h"
#include "kheap.h"
#include "kstring.h"
#include "serial.h"
#include "task.h"

/*
 * The installed disk's EFI system partition in FAT32.
 *
 * The boot image's own ESP (efi.img inside the ISO) is FAT16: at ~117 MB it
 * is below FAT32's minimum cluster count. On a disk it is a partition like
 * any other, and Windows, the firmware setup screens and most installers
 * expect FAT32 there - so install and update make one at the end of the boot
 * area and copy every file of the image's ESP into it.
 *
 * The copy does not go through the file system's write path: that keeps a
 * file being written in RAM (91 MB for kernel64.bin). The new volume is
 * fresh, so everything is laid out here in one go - folders first, then
 * the small files, then the big ones, each in one run of clusters - and
 * written straight to the disk. The source is read through the FAT driver,
 * mounted read-only for the copy (a big file comes in pieces).
 */

#define ESP_POINT  "/mnt/.banana-esp"
#define MAX_NODES  512
#define CHUNK      (64u * 1024u)
#define FAT_DATE   ((uint16_t)(((2026 - 1980) << 9) | (1 << 5) | 1))

typedef struct {
    char     name[FS_NAME_LEN];
    int      parent;               /* node index, -1: the root */
    int      is_dir;
    int      src;                  /* files: the source's file index */
    uint32_t size;                 /* files: bytes; folders: bytes of entries */
    uint32_t first, nclus;
    uint8_t  sname[11];
    uint8_t  nt;                   /* lower-case bits of the short name (Windows NT's byte 12) */
    int      nlfn;                 /* long-name entries before the short one */
} enode_t;

static const ata_disk_t* g_d;
static int               g_ro;
static blockdev_t        g_bd;

static int bd_read(blockdev_t* bd, lba_t lba, uint32_t n, void* buf) { (void)bd; return disk_read(g_d, lba, n, buf); }
static int bd_write(blockdev_t* bd, lba_t lba, uint32_t n, const void* buf) {
    (void)bd;
    return g_ro ? -1 : disk_write(g_d, lba, n, buf);   /* (the image's ESP is never written) */
}

static uint16_t rd16(const uint8_t* p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t rd32(const uint8_t* p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }
static void wr16(uint8_t* p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void wr32(uint8_t* p, uint32_t v) { wr16(p, (uint16_t)v); wr16(p + 2, (uint16_t)(v >> 16)); }

static char upper(char c) { return (c >= 'a' && c <= 'z') ? (char)(c - 32) : c; }
static int sfn_char(char c) {
    if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) return 1;
    for (const char* s = "!#$%&'()-@^_`{}~"; *s; s++) if (*s == c) return 1;
    return 0;
}

/* 1: the name is an 8.3 name as it is (each part all upper or all lower case) */
static int short_fits(const char* n, uint8_t* sn, uint8_t* nt) {
    int len = (int)strlen(n), dot = -1;
    for (int i = 0; i < len; i++) if (n[i] == '.') dot = i;
    int bl = dot < 0 ? len : dot, el = dot < 0 ? 0 : len - dot - 1;
    if (bl < 1 || bl > 8 || el > 3 || (dot >= 0 && !el)) return 0;
    memset(sn, ' ', 11);
    int lo[2] = { 0, 0 }, up[2] = { 0, 0 };
    for (int i = 0; i < len; i++) {
        if (i == dot) continue;
        int part = dot >= 0 && i > dot;
        char c = n[i];
        if (c >= 'a' && c <= 'z') lo[part] = 1;
        if (c >= 'A' && c <= 'Z') up[part] = 1;
        c = upper(c);
        if (!sfn_char(c)) return 0;
        sn[part ? 8 + (i - dot - 1) : i] = (uint8_t)c;
    }
    if ((lo[0] && up[0]) || (lo[1] && up[1])) return 0;
    *nt = (uint8_t)((lo[0] ? 0x08 : 0) | (lo[1] ? 0x10 : 0));
    return 1;
}

/* the short alias of a long name: NAME~k.EXT */
static void alias(const char* n, int k, uint8_t* sn) {
    int len = (int)strlen(n), dot = -1, j = 0;
    for (int i = 1; i < len; i++) if (n[i] == '.') dot = i;
    memset(sn, ' ', 11);
    for (int i = 0; i < len && (dot < 0 || i < dot) && j < 6; i++) {
        char c = upper(n[i]);
        if (c == ' ' || c == '.') continue;
        sn[j++] = (uint8_t)(sfn_char(c) ? c : '_');
    }
    char t[8];
    ksnprintf(t, sizeof(t), "~%d", k);
    int tl = (int)strlen(t);
    if (j + tl > 8) j = 8 - tl;
    memcpy(sn + j, t, (size_t)tl);
    j = 8;
    for (int i = dot + 1; dot >= 0 && i < len && j < 11; i++) {
        char c = upper(n[i]);
        if (c == ' ') continue;
        sn[j++] = (uint8_t)(sfn_char(c) ? c : '_');
    }
}

static uint8_t sfn_sum(const uint8_t* s) {
    uint8_t c = 0;
    for (int i = 0; i < 11; i++) c = (uint8_t)(((c & 1) << 7) + (c >> 1) + s[i]);
    return c;
}

static void put_short(uint8_t* e, const uint8_t* sn, uint8_t attr, uint8_t nt, uint32_t clus, uint32_t size) {
    memset(e, 0, 32);
    memcpy(e, sn, 11);
    e[11] = attr;
    e[12] = nt;
    wr16(e + 16, FAT_DATE);
    wr16(e + 18, FAT_DATE);
    wr16(e + 20, (uint16_t)(clus >> 16));
    wr16(e + 24, FAT_DATE);
    wr16(e + 26, (uint16_t)clus);
    wr32(e + 28, size);
}

static void put_lfn(uint8_t* e, const char* n, int len, int ord, int last, uint8_t sum) {
    static const uint8_t off[13] = { 1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30 };
    memset(e, 0, 32);
    e[0] = (uint8_t)(ord | (last ? 0x40 : 0));
    e[11] = 0x0F;
    e[13] = sum;
    for (int k = 0; k < 13; k++) {
        int i = (ord - 1) * 13 + k;
        uint16_t ch = i < len ? (uint8_t)n[i] : i == len ? 0 : 0xFFFF;
        wr16(e + off[k], ch);
    }
}

static void node_path(const enode_t* nd, int i, char* out, int cap) {
    if (i <= 0) { kstrlcpy(out, ESP_POINT, (size_t)cap); return; }
    node_path(nd, nd[i].parent, out, cap);
    size_t l = strlen(out);
    if ((int)l + 1 < cap) { out[l] = '/'; out[l + 1] = 0; }
    kstrlcpy(out + l + 1, nd[i].name, (size_t)(cap - (int)l - 1));
}

typedef struct {
    uint32_t lba, spc, data_lba, nclusters, fat_lba, fatsz, nfats;
} geo_t;

static uint32_t clus_lba(const geo_t* g, uint32_t c) { return g->data_lba + (c - 2u) * g->spc; }

/* the source tree (mounted at ESP_POINT) into nd; how many nodes, -1 */
static int walk(enode_t* nd, int* list, char* path, char* err, int ecap) {
    int n = 1;
    memset(&nd[0], 0, sizeof(nd[0]));
    nd[0].parent = -1;
    nd[0].is_dir = 1;
    for (int i = 0; i < n; i++) {
        if (!nd[i].is_dir) continue;
        node_path(nd, i, path, FS_PATH_LEN);
        for (int pass = 0; pass < 2; pass++) {
            int k = pass ? fs_list_files(path, list, MAX_NODES) : fs_list_dirs(path, list, MAX_NODES);
            for (int j = 0; j < k; j++) {
                if (n >= MAX_NODES) { kstrlcpy(err, "too many files in the EFI partition", (size_t)ecap); return -1; }
                enode_t* c = &nd[n];
                memset(c, 0, sizeof(*c));
                c->parent = i;
                c->is_dir = !pass;
                if (pass) {
                    fs_file_t* f = fs_get_file(list[j]);
                    if (!f) continue;
                    kstrlcpy(c->name, f->name, sizeof(c->name));
                    c->size = f->size;
                    c->src = list[j];
                } else {
                    const fs_dir_t* d = fs_get_dir(list[j]);
                    if (!d) continue;
                    kstrlcpy(c->name, d->name, sizeof(c->name));
                }
                n++;
            }
        }
    }
    return n;
}

static int dir_write(const geo_t* g, enode_t* nd, int n, int i, const char* label, uint8_t* buf) {
    uint32_t cb = g->spc * 512u, bytes = nd[i].nclus * cb;
    memset(buf, 0, bytes);
    uint8_t* e = buf;
    if (i == 0) {
        uint8_t vl[11];
        memset(vl, ' ', 11);
        for (int k = 0; k < 11 && label[k]; k++) vl[k] = (uint8_t)upper(label[k]);
        put_short(e, vl, 0x08, 0, 0, 0);
        e += 32;
    } else {
        uint8_t dot[11];
        memset(dot, ' ', 11);
        dot[0] = '.';
        put_short(e, dot, 0x10, 0, nd[i].first, 0);
        dot[1] = '.';
        put_short(e + 32, dot, 0x10, 0, nd[i].parent > 0 ? nd[nd[i].parent].first : 0, 0);
        e += 64;
    }
    for (int c = 1; c < n; c++) {
        if (nd[c].parent != i) continue;
        int len = (int)strlen(nd[c].name);
        uint8_t sum = sfn_sum(nd[c].sname);
        for (int o = nd[c].nlfn; o >= 1; o--) { put_lfn(e, nd[c].name, len, o, o == nd[c].nlfn, sum); e += 32; }
        put_short(e, nd[c].sname, nd[c].is_dir ? 0x10 : 0x20, nd[c].nt, nd[c].first, nd[c].is_dir ? 0 : nd[c].size);
        e += 32;
    }
    return disk_write(g_d, clus_lba(g, nd[i].first), nd[i].nclus * g->spc, buf);
}

int esp_build(const ata_disk_t* d, uint32_t src_lba, uint32_t dst_lba, uint32_t dst_secs, char* err, int ecap) {
    g_d = d;
    memset(&g_bd, 0, sizeof(g_bd));
    g_bd.used = g_bd.present = 1;
    kstrlcpy(g_bd.name, "esp", sizeof(g_bd.name));
    kstrlcpy(g_bd.kind, "esp", sizeof(g_bd.kind));
    g_bd.sectors = d->sectors;
    g_bd.sector_size = g_bd.native = 512;
    g_bd.read = bd_read;
    g_bd.write = bd_write;
    err[0] = 0;

    enode_t* nd = (enode_t*)kmalloc(sizeof(enode_t) * MAX_NODES);
    int* list = (int*)kmalloc(sizeof(int) * MAX_NODES);
    char* path = (char*)kmalloc(FS_PATH_LEN);
    uint8_t* buf = (uint8_t*)kmalloc(CHUNK);
    uint32_t* fat = NULL;
    int rc = -1, mnt = 0, n = 0, swapped = 0;
    const fs_cred_t* oc = NULL;
    if (!nd || !list || !path || !buf) { kstrlcpy(err, "out of memory", (size_t)ecap); goto out; }

    /* the image's ESP, read-only - mounted as the kernel (install runs as
     * the user, who may not make folders in /mnt) */
    oc = fs_cred_swap(NULL);
    swapped = 1;
    g_ro = 1;
    char e[96] = "";
    mnt = fat32_volfs.mount(&g_bd, src_lba, ESP_POINT, e, sizeof(e));
    if (mnt <= 0) { ksnprintf(err, (size_t)ecap, "the image's EFI partition does not mount (%s)", e[0] ? e : "not FAT"); mnt = 0; goto out; }
    n = walk(nd, list, path, err, ecap);
    if (n < 0) goto out;

    /* the new volume */
    g_ro = 0;
    if (dp_mkfs_fat32(&g_bd, dst_lba, dst_secs, "BANANA_EFI", err, ecap) != 0) goto out;
    if (disk_read(d, dst_lba, 1, buf) != 0) { kstrlcpy(err, "the new EFI partition does not read back", (size_t)ecap); goto out; }
    geo_t g;
    g.lba = dst_lba;
    g.spc = buf[13];
    g.nfats = buf[16];
    g.fatsz = rd32(buf + 36);
    g.fat_lba = dst_lba + rd16(buf + 14);
    g.data_lba = g.fat_lba + g.nfats * g.fatsz;
    g.nclusters = (rd32(buf + 32) - (g.data_lba - dst_lba)) / g.spc;
    uint32_t cb = g.spc * 512u;
    if (!g.spc || CHUNK % cb) { kstrlcpy(err, "unexpected FAT32 geometry", (size_t)ecap); goto out; }

    /* names (8.3 ones first: an alias must not take one), and each folder's size */
    for (int i = 1; i < n; i++)
        if (short_fits(nd[i].name, nd[i].sname, &nd[i].nt)) nd[i].nlfn = -1;
    for (int i = 1; i < n; i++) {
        if (nd[i].nlfn < 0) continue;
        for (int k = 1, clash = 1; clash && k < 1000000; k++) {
            alias(nd[i].name, k, nd[i].sname);
            clash = 0;
            for (int j = 1; j < n && !clash; j++)
                clash = j != i && nd[j].parent == nd[i].parent && (nd[j].nlfn < 0 || j < i) &&
                        !memcmp(nd[j].sname, nd[i].sname, 11);
        }
        nd[i].nt = 0;
        nd[i].nlfn = ((int)strlen(nd[i].name) + 12) / 13;
    }
    for (int i = 1; i < n; i++) if (nd[i].nlfn < 0) nd[i].nlfn = 0;
    for (int i = 0; i < n; i++) {
        if (!nd[i].is_dir) continue;
        uint32_t ents = (i ? 2u : 1u) + 1u;                    /* (., .. / the label; an end marker) */
        for (int c = 1; c < n; c++) if (nd[c].parent == i) ents += 1u + (uint32_t)nd[c].nlfn;
        nd[i].size = ents * 32u;
    }
    /* clusters: the root (cluster 2, as mkfs set it), the folders, small files, big ones */
    uint32_t next = 2;
    for (int pass = 0; pass < 3; pass++)
        for (int i = 0; i < n; i++) {
            int want = nd[i].is_dir ? 0 : nd[i].size < (1u << 20) ? 1 : 2;
            if (want != pass || (!nd[i].is_dir && !nd[i].size)) continue;
            nd[i].first = next;
            nd[i].nclus = (nd[i].size + cb - 1u) / cb;
            if (!nd[i].nclus) nd[i].nclus = 1;
            next += nd[i].nclus;
        }
    if (next - 2u > g.nclusters) { kstrlcpy(err, "the files do not fit in the EFI partition", (size_t)ecap); goto out; }

    /* the FAT */
    uint32_t fat_bytes = (next * 4u + 511u) & ~511u;
    fat = (uint32_t*)kmalloc(fat_bytes);
    if (!fat) { kstrlcpy(err, "out of memory", (size_t)ecap); goto out; }
    memset(fat, 0, fat_bytes);
    fat[0] = 0x0FFFFFF8u;
    fat[1] = 0x0FFFFFFFu;
    for (int i = 0; i < n; i++)
        for (uint32_t k = 0; k < nd[i].nclus; k++)
            fat[nd[i].first + k] = k + 1u < nd[i].nclus ? nd[i].first + k + 1u : 0x0FFFFFFFu;
    for (uint32_t f = 0; f < g.nfats; f++)
        if (disk_write(d, g.fat_lba + f * g.fatsz, fat_bytes / 512u, fat) != 0) { kstrlcpy(err, "writing the FAT failed", (size_t)ecap); goto out; }

    /* the folders */
    for (int i = 0; i < n; i++) {
        if (!nd[i].is_dir) continue;
        uint8_t* db = nd[i].nclus * cb <= CHUNK ? buf : (uint8_t*)kmalloc(nd[i].nclus * cb);
        if (!db) { kstrlcpy(err, "out of memory", (size_t)ecap); goto out; }
        int w = dir_write(&g, nd, n, i, "BANANA_EFI", db);
        if (db != buf) kfree(db);
        if (w != 0) { kstrlcpy(err, "writing a folder failed", (size_t)ecap); goto out; }
    }
    /* the files' data */
    for (int i = 0; i < n; i++) {
        if (nd[i].is_dir || !nd[i].size) continue;
        uint32_t lba = clus_lba(&g, nd[i].first);
        for (uint32_t off = 0; off < nd[i].size; off += CHUNK) {
            uint32_t len = nd[i].size - off < CHUNK ? nd[i].size - off : CHUNK;
            if (fs_read(nd[i].src, off, buf, len) != (int)len) {
                ksnprintf(err, (size_t)ecap, "reading %s from the image's EFI partition failed", nd[i].name);
                goto out;
            }
            uint32_t secs = (len + 511u) / 512u;
            memset(buf + len, 0, secs * 512u - len);
            if (disk_write(d, lba + off / 512u, secs, buf) != 0) { kstrlcpy(err, "writing a file failed", (size_t)ecap); goto out; }
            task_yield();
        }
    }
    /* FSInfo: what is free now */
    if (disk_read(d, dst_lba + 1, 1, buf) == 0 && rd32(buf) == 0x41615252u) {
        wr32(buf + 488, g.nclusters - (next - 2u));
        wr32(buf + 492, next);
        if (disk_write(d, dst_lba + 1, 1, buf) != 0 || disk_write(d, dst_lba + 7, 1, buf) != 0) {
            kstrlcpy(err, "writing FSInfo failed", (size_t)ecap); goto out;
        }
    }
    if (disk_flush(d) != 0) { kstrlcpy(err, "the disk did not flush", (size_t)ecap); goto out; }
    klog("esp: FAT32, %u files and folders, %u MB used of %u MB\n", n - 1, (next - 2u) / (2048u / g.spc),
         dst_secs / 2048u);
    rc = 0;
out:
    g_ro = 1;
    if (mnt) fs_unmount(mnt);
    if (swapped) fs_cred_swap(oc);
    kfree(fat);
    kfree(buf);
    kfree(path);
    kfree(list);
    kfree(nd);
    return rc;
}

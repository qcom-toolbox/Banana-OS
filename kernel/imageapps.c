/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ── apps the image carries as folders ─────────────────────────────────
 * Most built-in apps are packages (/system/packages, kernel/builtin_apps.c).
 * An app too big to be one - a package is unpacked in memory - comes as its
 * installed folder instead: /system/apps/<name> of the image, with its
 * manifest, .files (what `pkg verify` checks) and .builtin ("tree <id>":
 * which build of it), listed in /system/trees ("<name> <id>" a line) by
 * tools/mk_treeapp.py. Ladybird is one (ports/ladybird); the kernel knows
 * nothing of what they are.
 *
 * The live system mounts each one read-only where it is installed
 * (/apps/<name>, kernel/pkg.c pkg_attach_image), as its other apps: a file
 * is read from the CD when used. An installed system has them as ordinary
 * files of its disk. When it starts from an image whose copy it does not have
 * yet (just installed, updated), the image's folder is mounted beside it
 * (/apps/.<name>-image) - with /apps/<name> a link to it if there was none,
 * so the app runs from there at once - and a task copies it into /apps in
 * the background once the system is up, a piece at a time with little
 * memory, at the lowest priority. The copy is made beside the app
 * (/apps/.<name>-new) and takes its place when it is whole. An app the user
 * removed (pkg remove) is not put back from the same image (DONE). */
#include "imageapps.h"
#include "fs.h"
#include "fsdisk.h"
#include "kheap.h"
#include "kstring.h"
#include "pkg.h"
#include "serial.h"
#include "sysinfo.h"
#include "task.h"
#include "timer.h"

#ifdef __x86_64__              /* (the 32-bit system's image has no /system) */

#define TREES "/system/trees"
#define DONE  "/etc/image-apps"               /* "name=id" of each copied (a removed one stays removed) */
#define CHUNK (1u << 20)
#define START_AFTER_MS 45000u                 /* (after the boot and the login's first things) */
#define MAXT  8
/* room the copy leaves the disk: at least this, or an eighth of it */
#define KEEP_FREE_MIN (256ull << 20)

static struct { char name[PKG_NAME_MAX]; char id[24]; } g_todo[MAXT];
static int g_ntodo;

/* 1 if file path holds the line "<line>" */
static int file_has_line(const char* path, const char* line) {
    int fi = fs_find_file(path);
    if (fi < 0) return 0;
    char want[96];
    ksnprintf(want, sizeof(want), "%s\n", line);
    fs_pin(fi);
    fs_file_t* f = fs_get_file(fi);
    int yes = 0;
    if (f && f->content)
        for (const char* p = f->content; !yes && (p = strstr(p, want)); p++) yes = p == f->content || p[-1] == '\n';
    fs_unpin(fi);
    return yes;
}

/* the tree at from into to: 0, or -1 (to is then left as it is) */
static int copy_tree(const char* from, const char* to, uint8_t* buf, uint32_t* files, uint64_t* bytes) {
    if (fs_mkdir_p(to) != 0 && fs_find_dir(to) < 0) return -1;
    int* idx = (int*)kmalloc(256 * sizeof(int));
    char* src = (char*)kmalloc(FS_PATH_LEN), * dst = (char*)kmalloc(FS_PATH_LEN);
    int rc = idx && src && dst ? 0 : -1;
    int n = rc ? 0 : fs_list_files(from, idx, 256);
    if (n > 256) rc = -1;
    for (int i = 0; i < n && !rc; i++) {
        fs_file_t* info = fs_file_info(idx[i]);
        if (!info || !info->used || (info->mode & FS_S_IFMT) == FS_S_IFLNK) continue;
        ksnprintf(src, FS_PATH_LEN, "%s/%s", from, info->name);
        ksnprintf(dst, FS_PATH_LEN, "%s/%s", to, info->name);
        uint32_t size = info->size, mode = info->mode & 0777u;
        int si = fs_find_file(src), di = fs_create(dst);
        if (si < 0 || di < 0 || fs_truncate(di, 0) != 0) { rc = -1; break; }
        for (uint32_t off = 0; off < size && !rc; ) {
            uint32_t len = size - off < CHUNK ? size - off : CHUNK;
            if (fs_read(si, off, buf, len) != (int)len || fs_append(di, buf, len) != 0) { rc = -1; break; }
            off += len;
            task_sleep_ms(2);                         /* (the disk and the cores for the others) */
        }
        if (rc) break;
        fs_chmod(dst, mode ? mode : 0644u);
        fs_evict(0xFFFFFFFFu, 0);                     /* (what was just read and written: not kept in RAM) */
        (*files)++;
        *bytes += size;
    }
    if (!rc) {
        n = fs_list_dirs(from, idx, 256);
        if (n > 256) rc = -1;
        for (int i = 0; i < n && !rc; i++) {
            const fs_dir_t* d = fs_get_dir(idx[i]);
            if (!d) continue;
            char* a = (char*)kmalloc(FS_PATH_LEN), * b = (char*)kmalloc(FS_PATH_LEN);
            if (!a || !b) { kfree(a); kfree(b); rc = -1; break; }
            ksnprintf(a, FS_PATH_LEN, "%s/%s", from, d->name);
            ksnprintf(b, FS_PATH_LEN, "%s/%s", to, d->name);
            rc = copy_tree(a, b, buf, files, bytes);
            kfree(a);
            kfree(b);
        }
    }
    kfree(idx);
    kfree(src);
    kfree(dst);
    return rc;
}

/* the bytes of the files of the tree at path (-1: too many to list) */
static int64_t tree_bytes(const char* path) {
    int* idx = (int*)kmalloc(256 * sizeof(int));
    char* sub = (char*)kmalloc(FS_PATH_LEN);
    int64_t total = idx && sub ? 0 : -1;
    int n = total ? 0 : fs_list_files(path, idx, 256);
    if (n > 256) total = -1;
    for (int i = 0; i < n && total >= 0; i++) {
        fs_file_t* info = fs_file_info(idx[i]);
        if (info && info->used && (info->mode & FS_S_IFMT) != FS_S_IFLNK) total += info->size;
    }
    n = total < 0 ? 0 : fs_list_dirs(path, idx, 256);
    if (n > 256) total = -1;
    for (int i = 0; i < n && total >= 0; i++) {
        const fs_dir_t* d = fs_get_dir(idx[i]);
        if (!d) continue;
        ksnprintf(sub, FS_PATH_LEN, "%s/%s", path, d->name);
        int64_t s = tree_bytes(sub);
        total = s < 0 ? -1 : total + s;
    }
    kfree(idx);
    kfree(sub);
    return total;
}

/* 1 if path is a link (not the folder it may point to) */
static int is_link(const char* path) {
    char t[8];
    return fs_readlink(path, t, sizeof(t)) >= 0;
}

/* a folder of an earlier try, if one is there (fs_delete says so when not) */
static void drop(const char* path) { if (fs_find_dir(path) >= 0) fs_delete(path, 1); }

static void copy_one(const char* name, const char* id, uint8_t* buf) {
    char dir[FS_PATH_LEN], img[FS_PATH_LEN], tmp[FS_PATH_LEN], old[FS_PATH_LEN];
    ksnprintf(dir, sizeof(dir), PKG_DIR "/%s", name);
    ksnprintf(img, sizeof(img), PKG_DIR "/.%s-image", name);
    ksnprintf(tmp, sizeof(tmp), PKG_DIR "/.%s-new", name);
    ksnprintf(old, sizeof(old), PKG_DIR "/.%s-old", name);
    uint32_t t0 = timer_ms(), files = 0;
    uint64_t bytes = 0;
    drop(tmp);
    /* not if it would fill the disk: the app keeps running from the image,
     * and the copy is tried again at the next start (the system's own
     * files, the user's, need the room more) */
    int64_t need = tree_bytes(img);
    uint64_t used = 0, cap = 0;
    fsdisk_space(&used, &cap);
    uint64_t room = cap > used ? cap - used : 0, keep = cap / 8 > KEEP_FREE_MIN ? cap / 8 : KEEP_FREE_MIN;
    if (need < 0 || (uint64_t)need + keep > room) {
        klog("apps: %s: not copied from the image (it runs from it): it needs %u MB, the disk has %u MB free"
             " and keeps %u MB\n", name, need < 0 ? 0u : (uint32_t)((uint64_t)need >> 20),
             (uint32_t)(room >> 20), (uint32_t)(keep >> 20));
        return;
    }
    char check[FS_PATH_LEN];
    ksnprintf(check, sizeof(check), "%s/.builtin", tmp);
    int rc = copy_tree(img, tmp, buf, &files, &bytes);
    if (rc == 0 && fs_find_file(check) < 0) rc = -1;
    if (rc == 0) {
        /* the new one in the old one's place (what runs now keeps what it has loaded) */
        drop(old);
        if (is_link(dir)) fs_delete(dir, 0);
        else if (fs_find_dir(dir) >= 0 && fs_move(dir, old) < 0) rc = -1;
        if (rc == 0 && fs_move(tmp, dir) < 0) { fs_move(old, dir); rc = -1; }
        if (rc == 0) {
            drop(old);
            char line[96];
            ksnprintf(line, sizeof(line), "%s=%s\n", name, id);
            int fi = fs_find_file(DONE);
            if (fi < 0) { fs_mkdir_p("/etc"); fi = fs_create(DONE); }
            if (fi >= 0) fs_append(fi, line, (uint32_t)strlen(line));
        }
    }
    if (rc != 0) drop(tmp);
    klog("apps: %s: %s - %u files, %u MB (%u s)\n", name,
         rc == 0 ? "installed from the image's folder" : "could not be copied from the image (it runs from it)",
         files, (uint32_t)(bytes >> 20), (timer_ms() - t0) / 1000u);
}

static void copy_task(void) {
    task_set_nice(task_current_pid(), 19);
    task_sleep_ms(START_AFTER_MS);
    const fs_cred_t* oc = fs_cred_swap(NULL);         /* (the system's: /apps) */
    uint8_t* buf = (uint8_t*)kmalloc(CHUNK);
    for (int i = 0; buf && i < g_ntodo; i++) copy_one(g_todo[i].name, g_todo[i].id, buf);
    kfree(buf);
    fs_cred_swap(oc);
}

/* the installed system: name (build id) from the image, unless it has it */
static void installed_one(const char* name, const char* id) {
    char dir[FS_PATH_LEN], img[FS_PATH_LEN], src[FS_PATH_LEN], have[FS_PATH_LEN], line[96];
    ksnprintf(dir, sizeof(dir), PKG_DIR "/%s", name);
    ksnprintf(img, sizeof(img), PKG_DIR "/.%s-image", name);
    ksnprintf(have, sizeof(have), "%s/.builtin", dir);
    ksnprintf(line, sizeof(line), "tree %s", id);
    if (file_has_line(have, line)) {                  /* (this very one: nothing to do) */
        if (fs_find_dir(img) >= 0) fs_delete(img, 1);    /* (an earlier copy's mount point, empty) */
        return;
    }
    ksnprintf(line, sizeof(line), "%s=%s", name, id);
    if (fs_find_dir(dir) < 0 && !is_link(dir) && file_has_line(DONE, line)) return;   /* (removed by the user) */
    ksnprintf(src, sizeof(src), "system/apps/%s", name);
    if (fs_find_dir(img) >= 0) fs_delete(img, 1);
    if (fsdisk_mount_image_dir(src, img, 1) < 0) { klog("apps: %s: the image's folder could not be mounted\n", name); return; }
    if (is_link(dir) && fs_find_dir(dir) < 0) fs_delete(dir, 0);     /* (a link left by a copy cut short) */
    if (fs_find_dir(dir) < 0 && fs_symlink(img, dir) < 0) klog("apps: %s: no link to the image's folder\n", name);
    if (g_ntodo < MAXT) {
        kstrlcpy(g_todo[g_ntodo].name, name, sizeof(g_todo[0].name));
        kstrlcpy(g_todo[g_ntodo].id, id, sizeof(g_todo[0].id));
        g_ntodo++;
    }
}

void image_apps_boot(void) {
    int live = sysinfo_live_boot();
    if (!live && !fsdisk_is_installed()) return;
    uint32_t n = 0;
    char* list = (char*)fsdisk_own_image_read(TREES, &n, 4096);
    if (!list) return;                                  /* (an image without such apps) */
    const fs_cred_t* oc = fs_cred_swap(NULL);
    for (uint32_t i = 0; i < n; ) {
        char name[PKG_NAME_MAX], id[24];
        uint32_t a = i, k = 0, m = 0;
        while (i < n && list[i] != ' ' && list[i] != '\n') { if (k + 1 < sizeof(name)) name[k++] = list[i]; i++; }
        name[k] = 0;
        if (i < n && list[i] == ' ') i++;
        while (i < n && list[i] != '\n') { if (m + 1 < sizeof(id)) id[m++] = list[i]; i++; }
        id[m] = 0;
        if (i < n) i++;
        if (!k || !m || i == a) continue;
        if (live) {
            char dir[FS_PATH_LEN], msg[160];
            uint32_t crc = 0, zcrc = 0;
            ksnprintf(dir, sizeof(dir), PKG_DIR "/%s", name);
            if (fs_find_dir(dir) >= 0) continue;
            if (pkg_attach_image(name, &crc, &zcrc, msg, sizeof(msg)) == 0) klog("apps: %s\n", msg);
            else klog("apps: %s: the image's folder could not be mounted\n", name);
        } else installed_one(name, id);
    }
    kfree(list);
    fs_cred_swap(oc);
    if (g_ntodo && task_create("image-apps", copy_task) < 0) klog("apps: the copy of the image's apps could not start\n");
}
#else
void image_apps_boot(void) {}
#endif

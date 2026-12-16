/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ── Ladybird, an app of the installed system ─────────────────────────
 * The image carries Ladybird (ports/ladybird, ~650 MB of programs) as its
 * folder /ladybird. The live system runs it from there, mounted read-only at
 * /opt/ladybird (fs/fsdisk.c): copying it into RAM would take that much
 * memory. An installed system has it as an app of its own, in /apps/ladybird,
 * ordinary files on its disk. When it starts from an image whose Ladybird it
 * does not have yet (just installed, updated, or installed before this), the
 * image's folder is mounted for that while - Ladybird runs from there - and
 * a task copies it into /apps in the background once the system is up, a
 * piece at a time with little memory, at the lowest priority: nothing of it
 * happens at boot. The copy is made beside the app (/apps/.ladybird-new) and
 * takes its place when it is whole; its manifest's image= says which build
 * it came from, so the next start needs no mount at all. Its programs start
 * as fast as from the image: their code is shared by every process that
 * runs them, as any program's (kernel/app.c, xt_get).
 * An app the user removed (pkg remove ladybird) is not copied again from the
 * same image; Ladybird then runs from the image's folder. */
#include "ladybird_app.h"
#include "fs.h"
#include "fsdisk.h"
#include "kheap.h"
#include "kstring.h"
#include "pkg.h"
#include "serial.h"
#include "sysinfo.h"
#include "task.h"
#include "timer.h"
#include "crc32c.h"
#include "buildinfo.h"




#define IMAGE_DIR PKG_DIR "/ladybird"         /* (pkg.c's app folder of "ladybird") */
#define NEW_DIR   PKG_DIR "/.ladybird-new"
#define OLD_DIR   PKG_DIR "/.ladybird-old"
#define MOUNTED   "/opt/ladybird"
#define DONE      "/etc/ladybird-app"         /* the image id last copied (a removed app stays removed) */
#define CHUNK     (1u << 20)
#define START_AFTER_MS 45000u                 /* (after the boot and the login's first things) */

static char g_id[64];

static const char* image_id(void) {
    if (!g_id[0]) ksnprintf(g_id, sizeof(g_id), "%s-%s", banana_build(), banana_commit());
    return g_id;
}

/* 1 if file path holds the line "<key>=<value>" */
static int file_has(const char* path, const char* key, const char* value) {
    int fi = fs_find_file(path);
    if (fi < 0) return 0;
    char want[96];
    ksnprintf(want, sizeof(want), "%s=%s\n", key, value);
    fs_pin(fi);
    fs_file_t* f = fs_get_file(fi);
    int yes = 0;
    if (f && f->content)
        for (const char* p = f->content; !yes && (p = strstr(p, want)); p++) yes = p == f->content || p[-1] == '\n';
    fs_unpin(fi);
    return yes;
}

int ladybird_app_current(void) {
    return fs_find_file(IMAGE_DIR "/bin/ladybird") >= 0 && file_has(IMAGE_DIR "/manifest", "image", image_id());
}

/* the image's tree at from into to: 0, or -1 (to is then left as it is) */
static int copy_tree(const char* from, const char* to, uint8_t* buf, char* list, uint32_t lcap, uint32_t* lused,
                     uint32_t* files, uint64_t* bytes) {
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
        uint32_t crc = 0;
        for (uint32_t off = 0; off < size && !rc; ) {
            uint32_t len = size - off < CHUNK ? size - off : CHUNK;
            if (fs_read(si, off, buf, len) != (int)len || fs_append(di, buf, len) != 0) { rc = -1; break; }
            crc = crc32c(crc, buf, len);
            off += len;
            task_sleep_ms(2);                         /* (the disk and the cores for the others) */
        }
        if (rc) break;
        fs_chmod(dst, mode ? mode : 0644u);
        fs_evict(0xFFFFFFFFu, 0);                     /* (what was just read and written: not kept in RAM) */
        const char* rel = dst + strlen(NEW_DIR) + 1;
        if (*lused + strlen(rel) + 24 < lcap) *lused += (uint32_t)ksnprintf(list + *lused, lcap - *lused, "%08x %u %s\n", crc, size, rel);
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
            rc = copy_tree(a, b, buf, list, lcap, lused, files, bytes);
            kfree(a);
            kfree(b);
        }
    }
    kfree(idx);
    kfree(src);
    kfree(dst);
    return rc;
}

static void write_text(const char* path, const char* text, uint32_t len) {
    int fi = fs_create(path);
    if (fi >= 0) fs_write(fi, text, len);
}

static void copy_task(void) {
    task_set_nice(task_current_pid(), 19);
    task_sleep_ms(START_AFTER_MS);
    const fs_cred_t* oc = fs_cred_swap(NULL);         /* (the system's: /apps) */
    uint32_t t0 = timer_ms(), files = 0, lused = 0;
    uint64_t bytes = 0;
    uint8_t* buf = (uint8_t*)kmalloc(CHUNK);
    char* list = (char*)kmalloc(64u << 10);
    fs_delete(NEW_DIR, 1);
    int rc = buf && list ? copy_tree(MOUNTED, NEW_DIR, buf, list, 64u << 10, &lused, &files, &bytes) : -1;
    if (rc == 0 && fs_find_file(NEW_DIR "/bin/ladybird") < 0) rc = -1;
    if (rc == 0) {
        char mf[512];
        int n = ksnprintf(mf, sizeof(mf),
                          "name=ladybird\ntitle=Ladybird\nversion=%s\ntype=console\ncategory=Internet\n"
                          "description=The Ladybird web browser (the browser command and the desktop's Browser open it)\n"
                          "author=The Ladybird project\nimage=%s\n", banana_build(), image_id());
        write_text(NEW_DIR "/manifest", mf, (uint32_t)n);
        write_text(NEW_DIR "/.files", list, lused);
        /* the new one in the old one's place (a Ladybird open now keeps what it has loaded) */
        fs_delete(OLD_DIR, 1);
        if (fs_find_dir(IMAGE_DIR) >= 0 && fs_move(IMAGE_DIR, OLD_DIR) < 0) rc = -1;
        if (rc == 0 && fs_move(NEW_DIR, IMAGE_DIR) < 0) { fs_move(OLD_DIR, IMAGE_DIR); rc = -1; }
        if (rc == 0) {
            fs_delete(OLD_DIR, 1);
            char done[96];
            write_text(DONE, done, (uint32_t)ksnprintf(done, sizeof(done), "image=%s\n", image_id()));
        }
    }
    if (rc != 0) fs_delete(NEW_DIR, 1);
    klog("ladybird: %s - %u files, %u MB, into " IMAGE_DIR " (%u s)\n",
         rc == 0 ? "the app is installed from the image" : "the app could not be copied from the image (it runs from it)",
         files, (uint32_t)(bytes >> 20), (timer_ms() - t0) / 1000u);
    kfree(buf);
    kfree(list);
    fs_cred_swap(oc);
}

void ladybird_app_boot(void) {
    if (!sysinfo_live_boot() && fsdisk_is_installed() && ladybird_app_current()) return;   /* (no mount: the app) */
    if (fsdisk_mount_image_dir("ladybird", MOUNTED) < 0) return;                          /* (an image without it) */
    if (sysinfo_live_boot() || !fsdisk_is_installed()) return;
    if (file_has(DONE, "image", image_id())) return;                                        /* (removed by the user) */
    if (task_create("ladybird-app", copy_task) < 0) klog("ladybird: the copy of the app could not be started\n");
}

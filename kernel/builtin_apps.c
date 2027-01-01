/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "builtin_apps.h"
#include "fs.h"
#include "kheap.h"
#include "kstring.h"
#include "pkg.h"
#include "serial.h"
#include "examples.h"
#include "repo.h"
#include "crc32c.h"
#include "../crypto/sha256.h"
#include "timer.h"
#include "fsdisk.h"
#include "sysinfo.h"
#include "ext4.h"
#include "notification.h"
#include "task.h"
#include "buildinfo.h"


extern const uint8_t app_mediaplayer[], app_mediaplayer_end[], app_music[], app_music_end[], app_amethyst[], app_amethyst_end[], app_photos[], app_photos_end[], app_camera[], app_camera_end[], app_code[], app_code_end[], app_store[], app_store_end[], app_taskmgr[], app_taskmgr_end[], app_notepad[], app_notepad_end[], app_devmgr[], app_devmgr_end[], app_diskmgr[], app_diskmgr_end[], app_files[], app_files_end[], app_settings[], app_settings_end[], app_browser[], app_browser_end[], app_launcher[], app_launcher_end[], app_installer[], app_installer_end[], app_startmenu[], app_startmenu_end[], app_nettray[], app_nettray_end[], app_calpanel[], app_calpanel_end[], app_emojipick[], app_emojipick_end[], app_sheets[], app_sheets_end[], app_writer[], app_writer_end[], app_terminal[], app_terminal_end[];
#define BLOB(s) s, s##_end

/* (stb_image's zlib inflater, third_party/stb) */
char* stbi_zlib_decode_malloc(const char* buffer, int len, int* outlen);

/* optional: in the App Store (builtin:), installed only when asked for -
 * then kept up to date as the others */
static const struct { const char* name; const uint8_t* start; const uint8_t* end; int optional; } APPS[] = {
    { "mediaplayer", BLOB(app_mediaplayer), 0 },
    { "music", BLOB(app_music), 0 },
    { "amethyst", BLOB(app_amethyst), 0 },
    { "photos", BLOB(app_photos), 0 },
    { "camera", BLOB(app_camera), 0 },
    { "code", BLOB(app_code), 0 },
    { "store", BLOB(app_store), 0 },
    { "taskmgr", BLOB(app_taskmgr), 0 },   /* (the Task Manager, in ring 3) */
    { "notepad", BLOB(app_notepad), 0 },   /* (Notepad, in ring 3) */
    { "devmgr", BLOB(app_devmgr), 0 },     /* (Device Manager, in ring 3) */
    { "diskmgr", BLOB(app_diskmgr), 0 },   /* (Disk Management, in ring 3) */
    { "files", BLOB(app_files), 0 },   /* (Files, in ring 3) */
    { "settings", BLOB(app_settings), 0 },   /* (Settings, in ring 3) */
    { "browser", BLOB(app_browser), 0 },     /* (the Browser's window, in ring 3) */
    { "launcher", BLOB(app_launcher), 0 },   /* (the Apps window, in ring 3) */
    { "installer", BLOB(app_installer), 0 }, /* (the live CD's installer window, in ring 3) */
    { "startmenu", BLOB(app_startmenu), 0 }, /* (the Start menu, in ring 3) */
    { "nettray", BLOB(app_nettray), 0 },       /* (the taskbar's network panel, in ring 3) */
    { "calpanel", BLOB(app_calpanel), 0 },    /* (the clock's calendar, in ring 3) */
    { "emojipick", BLOB(app_emojipick), 0 }, /* (the emoji panel, Win+., in ring 3) */
    { "sheets", BLOB(app_sheets), 0 },       /* (Sheets, the spreadsheet) */
    { "writer", BLOB(app_writer), 0 },       /* (Writer: letters and documents) */
};

#define NAPPS ((int)(sizeof(APPS) / sizeof(APPS[0])))

/* package i: the length of its compressed copy, and that copy's CRC-32C */
static uint32_t app_zlen(int i) {
    return (uint32_t)(APPS[i].end - APPS[i].start);
}
static uint32_t app_zcrc(int i) {
    return crc32c(0, APPS[i].start, app_zlen(i));
}


/* /etc/builtin-apps: "name=version#crc" of each one installed from here - the
 * CRC-32C of the package, as an app can change without a new version number
 * (systems from before build 161 have "name=version" lines) */
#define MARKS "/etc/builtin-apps"

static int g_released;                 /* the kernel's copies of the packages are given back (below):
                                          1 kept on the installed disk, 2 read from the live CD */
static char* blob_copy(int k, uint32_t* n);

/* 1 if a line of MARKS starts with "name=version" followed by one of ends */
static int marked_as(const char* name, const char* version, const char* key_end, const char* ends) {
    int fi = fs_find_file(MARKS);
    if (fi < 0) return 0;
    fs_file_t* f = fs_get_file(fi);
    if (!f || !f->content) return 0;
    char want[72];
    ksnprintf(want, sizeof(want), "%s=%s%s", name, version, key_end);
    int n = (int)strlen(want);
    for (const char* p = f->content; (p = strstr(p, want)); p++)
        if ((p == f->content || p[-1] == '\n') && p[n] && strchr(ends, p[n])) return 1;
    return 0;
}

/* this very package was installed from here (and may have been removed since) */
static int marked(const char* name, const char* version, uint32_t crc) {
    char k[16];
    ksnprintf(k, sizeof(k), "#%08x", crc);
    return marked_as(name, version, k, "\n~");
}

/* the same, known from the compressed package's CRC ("name=version#crc~zcrc"
 * lines, build 177): nothing needs unpacking to know it is the one installed */
static int marked_z(const char* name, uint32_t zcrc) {
    int fi = fs_find_file(MARKS);
    fs_file_t* f = fi >= 0 ? fs_get_file(fi) : NULL;
    if (!f || !f->content) return 0;
    char k[16];
    ksnprintf(k, sizeof(k), "~%08x\n", zcrc);
    int n = (int)strlen(name);
    for (const char* p = f->content; (p = strstr(p, k)); p++) {
        const char* line = p;
        while (line > f->content && line[-1] != '\n') line--;
        if (!strncmp(line, name, (size_t)n) && line[n] == '=') return 1;
    }
    return 0;
}

/* some package of this version was (a removed app stays removed) */
static int marked_version(const char* name, const char* version) { return marked_as(name, version, "", "\n#"); }

static void mark(const char* name, const char* version, uint32_t crc, uint32_t zcrc) {
    char line[96];
    ksnprintf(line, sizeof(line), "%s=%s#%08x~%08x\n", name, version, crc, zcrc);
    int fi = fs_find_file(MARKS);
    if (fi < 0) { fs_mkdir_p("/etc"); fi = fs_create(MARKS); }
    if (fi >= 0) fs_append(fi, line, (uint32_t)strlen(line));
}

/* /etc/builtin-apps-repair: "name\n" of each app `pkg verify` found damaged
 * after the kernel's copies were given back: installed again at the next boot */
#define REPAIRS "/etc/builtin-apps-repair"

static int repair_requested(const char* name) {
    int fi = fs_find_file(REPAIRS);
    fs_file_t* f = fi >= 0 ? fs_get_file(fi) : NULL;
    if (!f || !f->content) return 0;
    /* "*": every one (the live system's repair) */
    if (f->size >= 2 && f->content[0] == '*' && f->content[1] == '\n') return 1;
    char want[40];
    ksnprintf(want, sizeof(want), "%s\n", name);
    for (const char* p = f->content; (p = strstr(p, want)); p++)
        if (p == f->content || p[-1] == '\n') return 1;
    return 0;
}

/* /etc/builtin-apps-skip: "name\n" of each app an install profile left out */
#define SKIPS "/etc/builtin-apps-skip"

static int skipped(const char* name) {
    int fi = fs_find_file(SKIPS);
    fs_file_t* f = fi >= 0 ? fs_get_file(fi) : NULL;
    if (!f || !f->content) return 0;
    char want[40];
    ksnprintf(want, sizeof(want), "%s\n", name);
    for (const char* p = f->content; (p = strstr(p, want)); p++)
        if (p == f->content || p[-1] == '\n') return 1;
    return 0;
}

/* ── what was just installed, read back from the disk itself ─────────
 * After an update or a repair the built-in packages are unpacked onto the
 * installed disk at this start. Then everything is written out, the RAM
 * copies of the files and the disk cache are let go, and every program and
 * library of those packages is read back from the disk and compared with
 * the package (pkg verify's CRCs): a file the disk did not keep is
 * installed again once, and if it is still wrong it is said - in dmesg and
 * as a notification - instead of being found as "not an ELF program". */
static char g_fresh[64][32];
static int  g_nfresh;
static int  g_nfailed;                  /* apps that could not be installed: tried again at the next start */

static void verify_fresh_on_disk(void) {
    if (!g_nfresh || !fsdisk_is_installed()) return;
    uint32_t t0 = timer_ms();
    for (int pass = 0; pass < 2 && g_nfresh; pass++) {
        if (fsdisk_sync_durable() != 0) { klog("apps: the disk could not be written out to check the apps\n"); return; }
        fs_evict(0xFFFFFFFFu, 0);                     /* (the files' RAM copies: read from the disk again) */
        ext4_cache_trim(0xFFFFFFFFu);                 /* (and the disk's block cache) */
        int left = 0;
        for (int i = 0; i < g_nfresh; i++) {
            char first[64], msg[160];
            int bad = pkg_verify(g_fresh[i], 1, first, sizeof(first));
            if (bad <= 0) continue;
            if (pass == 0) {
                klog("apps: %s: %s (and %d more) did not read back from the disk as written - installing again\n",
                     g_fresh[i], first, bad - 1);
                if (builtin_app_reinstall(g_fresh[i], msg, sizeof(msg)) == 0) kstrlcpy(g_fresh[left++], g_fresh[i], sizeof(g_fresh[0]));
                else { klog("apps: %s: %s\n", g_fresh[i], msg); g_nfailed++; }
            } else {
                char body[256];
                ksnprintf(body, sizeof(body), "%s of %s still does not read back from the disk as it was written, after "
                          "installing it twice: the disk or its controller is not keeping what is written. dmesg has more.",
                          first, g_fresh[i]);
                klog("apps: %s: %s STILL reads back wrong from the disk after a second install\n", g_fresh[i], first);
                notify_post("system", "Disk check", body, 0);
            }
        }
        g_nfresh = pass == 0 ? left : 0;
    }
    klog("apps: the apps just installed were read back from the disk and checked (%u ms)\n", timer_ms() - t0);
}

/* ── a start with nothing new: no look at the apps ─────────────────────
 * Every start checked each built-in app (the CRC of its package, and its
 * programs and libraries read back from the disk) and the saved copies of
 * the packages (their CRCs again): 3.4 s of a 4.8 s start in QEMU, the same
 * every time. Once this kernel has installed and checked them (the id of its
 * packages in KNOWN), a start with no repair asked and a sound free-space map
 * does none of it: the programs are read back and checked in the background
 * instead, after the start, and one found damaged is put back at the next
 * start (REPAIRS). A new kernel (an update) does the whole work once. */
#define KNOWN "/etc/builtin-apps-kernel"

static int g_fast;                     /* this start took the fast way */
static int g_checked;                  /* (the full way's work is done and right: KNOWN can be written) */

/* this kernel's packages: its build, and their sizes and ends (no CRC of 96 MB) */
static const char* payload_id(void) {
    static char id[96];
    if (id[0]) return id;
    uint32_t c = 0, total = 0;
    for (int k = 0; k < NAPPS + examples_count(); k++) {
        uint32_t n = 0;
        const uint8_t* d = k < NAPPS ? APPS[k].start : examples_data(k - NAPPS, &n);
        if (k < NAPPS) n = app_zlen(k);
        total += n;
        c = crc32c(c, &n, sizeof(n));
        uint32_t h = n < 4096u ? n : 4096u;
        if (n && d) { c = crc32c(c, d, h); c = crc32c(c, d + n - h, h); }
    }
    ksnprintf(id, sizeof(id), "%s-%s-%u-%08x\n", banana_build(), banana_commit(), total, c);
    return id;
}

static int apps_known(void) {
    int fi = fs_find_file(KNOWN);
    if (fi < 0) return 0;
    fs_pin(fi);
    fs_file_t* f = fs_get_file(fi);
    int yes = f && f->content && f->size == strlen(payload_id()) && !memcmp(f->content, payload_id(), f->size);
    fs_unpin(fi);
    return yes;
}

static void apps_check_task(void) {
    task_set_nice(task_current_pid(), 19);
    task_sleep_ms(60000);                              /* (after the start and the login's first things) */
    uint32_t t0 = timer_ms();
    int bad_apps = 0;
    for (unsigned i = 0; i < sizeof(APPS) / sizeof(APPS[0]); i++) {
        char first[64], msg[160];
        pkg_info_t have;
        if (pkg_get(APPS[i].name, &have) != 0) continue;
        int bad = pkg_verify(APPS[i].name, 3, first, sizeof(first));   /* (a piece at a time: the apps keep going) */
        task_sleep_ms(20);
        if (bad <= 0) continue;
        bad_apps++;
        klog("apps: %s: %s (and %d more) is damaged or missing - put back at the next start\n", APPS[i].name, first, bad - 1);
        builtin_app_reinstall(APPS[i].name, msg, sizeof(msg));   /* (the copy was given back: REPAIRS, for the next start) */
    }
    if (bad_apps) {
        fs_delete(KNOWN, 0);
        notify_post("system", "Apps", "An app's files are damaged on the disk: they are put back at the next start.", 0);
    }
    klog("apps: background check of the apps - %d damaged (%u ms)\n", bad_apps, timer_ms() - t0);
}

void builtin_apps_install(void) {
    if (g_released) return;
    (void)payload_id();                 /* (now: the packages' RAM is given back after the start - builtin_release) */
    {
        /* the start's check of the disk's free-space map (fs/fsdisk.c) */
        uint32_t fr = 0, xl = 0;
        if (fsdisk_is_installed()) fsdisk_scrub_result(&fr, &xl);
        /* this kernel's apps were installed and checked at an earlier start, and
         * nothing asks for a repair: nothing of them is looked at now */
        if (!xl && !sysinfo_live_boot() && fsdisk_is_installed() && fs_find_file(REPAIRS) < 0 && apps_known()) {
            g_fast = 1;
            if (fr) notify_post("system", "Disk check", "The disk's free-space map had blocks of files marked free "
                                "(the next files written would have gone over them) - fixed. dmesg | grep fsdisk has the details.", 0);
            klog("apps: installed and checked at an earlier start by this kernel - checked again in the background\n");
            if (task_create("apps-check", apps_check_task) < 0) klog("apps: the background check could not start\n");
            repo_builtin_refresh();
            return;
        }
        if (fr || xl) {
            char body[256];
            ksnprintf(body, sizeof(body), "The disk's free-space map had %u blocks of files marked free (the next files "
                      "written would have gone over them) - fixed. %u blocks were in two files at once: those files "
                      "are damaged; the built-in apps among them are put back now. dmesg | grep fsdisk has the details.",
                      fr, xl);
            notify_post("system", "Disk check", body, 0);
        }
    }
    g_nfresh = g_nfailed = 0;           /* (the kernel's copies are gone: checked at boot) */
    uint32_t t0 = timer_ms();
    int unpacked = 0;
    for (unsigned i = 0; i < sizeof(APPS) / sizeof(APPS[0]); i++) {
        int zlen = (int)app_zlen((int)i), len = 0;
        if (zlen <= 0) continue;
        /* the package this system already has (or left out on purpose): not unpacked again */
        uint32_t zcrc = app_zcrc((int)i);
        /* an installed copy whose files went missing or changed size (a
         * damaged disk, an update cut short): put back from this copy */
        char first[64];
        pkg_info_t present;
        int damaged = 0;
        if (pkg_get(APPS[i].name, &present) == 0) {
            /* (the programs' and libraries' contents: a program that is the
             *  right size but not right any more - "not an ELF program",
             *  bash among them - is put back too, and the system starts) */
            int v = pkg_verify(APPS[i].name, 2, first, sizeof(first));
            if (v > 0) damaged = 1;
            else if (repair_requested(APPS[i].name)) { damaged = 1; kstrlcpy(first, "a file (pkg verify)", sizeof(first)); }
            /* installed from a built-in copy before there were file lists: once
             * more, so it has one (and whatever an update broke is put back) */
            else if (v == -1 && marked_version(APPS[i].name, present.version)) { damaged = 2; }
        }
        if (damaged == 1) klog("apps: %s: %s is damaged or missing - installed again\n", APPS[i].name, first);
        if (damaged == 2) klog("apps: %s: installed again to record its files (pkg verify)\n", APPS[i].name);
        if (!damaged && marked_z(APPS[i].name, zcrc)) {
            if (!banana_system_component(APPS[i].name) || pkg_get(APPS[i].name, &present) == 0) continue;
        }
        pkg_info_t have;
        if (APPS[i].optional && pkg_get(APPS[i].name, &have) != 0) continue;   /* (not asked for) */
        unpacked++;
        uint8_t* bpk = (uint8_t*)stbi_zlib_decode_malloc((const char*)APPS[i].start, zlen, &len);
        if (!bpk || len <= 0) { klog("apps: %s: the built-in package is damaged\n", APPS[i].name); kfree(bpk); continue; }
        pkg_info_t mine;
        char err[96];
        if (pkg_inspect_mem(bpk, (uint32_t)len, &mine, err, sizeof(err)) == 0) {
            int installed = pkg_get(mine.name, &have) == 0;
            uint32_t crc = crc32c(0, bpk, (uint32_t)len);
            int want;
            if (installed && damaged == 1)
                want = 1;            /* (damaged: this copy, also over a newer one from a repository - a broken
                                      *  bash must never stay broken; the App Store can update it again) */
            else if (installed && damaged)
                want = repo_vercmp(have.version, mine.version) <= 0;   /* (not one from a repository that is newer) */
            else if (installed)
                /* left as it is when a newer version came from a repository, or it
                 * is this very package; else upgraded - also when the app changed
                 * under the same version number (an `update`d system gets it) */
                want = repo_vercmp(have.version, mine.version) <= 0 && !marked(mine.name, mine.version, crc);
            else
                /* removed by the user, or left out by the install profile (and not
                 * installed again since): stays out */
                want = banana_system_component(mine.name) || (!skipped(mine.name) && !marked_version(mine.name, mine.version));
            if (want) {
                char msg[160];
                if (pkg_install_mem(bpk, (uint32_t)len, msg, sizeof(msg)) == 0) {
                    mark(mine.name, mine.version, crc, zcrc);
                    klog("apps: %s\n", msg);
                    if (g_nfresh < 64) kstrlcpy(g_fresh[g_nfresh++], mine.name, sizeof(g_fresh[0]));
                } else { klog("apps: %s: %s\n", mine.name, msg); g_nfailed++; }
            } else if (installed && !marked_z(mine.name, zcrc)) {
                mark(mine.name, mine.version, crc, zcrc);        /* (known now: not unpacked at the next boots) */
            }
        }
        kfree(bpk);
    }
    if (fs_find_file(REPAIRS) >= 0) fs_delete(REPAIRS, 0);     /* (done) */
    if (unpacked) klog("apps: built-in apps checked in %u ms (%d unpacked)\n", timer_ms() - t0, unpacked);
    verify_fresh_on_disk();
    g_checked = g_nfresh == 0 && !g_nfailed;
    repo_builtin_refresh();          /* the App Store can install them again (builtin: source) */
}

/* name installed again from the kernel's own copy (pkg verify): 0; 1 at
 * the next start (the copy was given back); -1 no built-in copy; -2 failed */
int builtin_app_reinstall(const char* name, char* msg, int mcap) {
    for (unsigned i = 0; i < sizeof(APPS) / sizeof(APPS[0]); i++) {
        if (strcmp(APPS[i].name, name)) continue;
        if (g_released) {
            /* (the kernel's copy was given back after boot: at the next one) */
            char line[40];
            ksnprintf(line, sizeof(line), "%s\n", name);
            int fi = fs_find_file(REPAIRS);
            if (fi < 0) { fs_mkdir_p("/etc"); fi = fs_create(REPAIRS); }
            if (fi < 0 || fs_append(fi, line, (uint32_t)strlen(line)) != 0) {
                kstrlcpy(msg, "cannot write " REPAIRS, (size_t)mcap);
                return -2;
            }
            ksnprintf(msg, (size_t)mcap, "%s will be installed again at the next start", name);
            return 1;
        }
        int zlen = (int)(APPS[i].end - APPS[i].start), len = 0;
        uint8_t* bpk = zlen > 0 ? (uint8_t*)stbi_zlib_decode_malloc((const char*)APPS[i].start, zlen, &len) : NULL;
        if (!bpk || len <= 0) { kstrlcpy(msg, "the built-in package is damaged", (size_t)mcap); kfree(bpk); return -2; }
        int rc = pkg_install_mem(bpk, (uint32_t)len, msg, mcap);
        if (rc == 0) {
            pkg_info_t mine;
            char err[8];
            if (pkg_inspect_mem(bpk, (uint32_t)len, &mine, err, sizeof(err)) == 0)
                mark(mine.name, mine.version, crc32c(0, bpk, (uint32_t)len), app_zcrc((int)i));
        }
        kfree(bpk);
        return rc == 0 ? 0 : -2;
    }
    return -1;
}

/* ── the App Store's builtin: source ─────────────────────────────────── */

int builtin_package_count(void) { return NAPPS + examples_count(); }

const char* builtin_package_file(int i) {
    static char name[40];
    if (i < 0) return "";
    if (i < NAPPS) { ksnprintf(name, sizeof(name), "%s.bpk", APPS[i].name); return name; }
    return examples_file(i - NAPPS);
}

/* ── the packages out of RAM ─────────────────────────────────────────
 * On an installed system the built-in packages are kept as files on the
 * disk (STORE, read when the App Store or selftest wants one) and the
 * kernel's copy of them - its .payload pages, 12 MB - goes to the heap
 * after the boot's check. The live CD keeps them in RAM (no disk). */
#define STORE "/usr/share/builtin"

extern char __payload_start[], __payload_end[];
static uint32_t g_released_bytes;

uint32_t builtin_released_bytes(void) { return g_released_bytes; }

/* package k (the apps, then the examples - every one a compressed .bpk.z):
 * its name in STORE, and where the kernel has it */
static void blob_of(int k, char* name, int cap, const uint8_t** p, uint32_t* n) {
    if (k < NAPPS) {
        ksnprintf(name, (size_t)cap, "%s.bpk.z", APPS[k].name);
        *p = APPS[k].start;                          /* (NULL: the image has it, not the kernel) */
        *n = app_zlen(k);
    } else {
        ksnprintf(name, (size_t)cap, "%s.z", examples_file(k - NAPPS));
        *p = examples_data(k - NAPPS, n);
    }
}

/* package k's bytes: a kmalloc'd copy (from the kernel, the CD, or the file once released) */
static char* blob_copy(int k, uint32_t* n) {
    char name[48];
    const uint8_t* p;
    blob_of(k, name, sizeof(name), &p, n);
    if (!g_released) {
        char* d = (char*)kmalloc(*n ? *n : 1);
        if (d) memcpy(d, p, *n);
        return d;
    }
    char path[FS_PATH_LEN];
    ksnprintf(path, sizeof(path), STORE "/%s", name);
    int fi = fs_find_file(path);
    fs_file_t* f = fi >= 0 ? fs_get_file(fi) : NULL;
    if (!f || !f->content) return NULL;
    char* d = (char*)kmalloc(f->size ? f->size : 1);
    if (d) memcpy(d, f->content, f->size);
    *n = f->size;
    return d;
}

void builtin_release(void) {
    if (g_released) return;
    /* Only the live system reads its apps from the stick / CD it started
     * from. A system started from the disk never does - even when its files
     * could not be loaded (then the packages simply stay in RAM): pulling a
     * stick out must never break a program of the installed system. */
    if (!fsdisk_is_installed()) return;
    uint32_t t0 = timer_ms();
    if (g_fast && fs_find_file(STORE "/.index") >= 0) {     /* (saved, and the same, at the start that wrote KNOWN) */
        kheap_add_region((uintptr_t)__payload_start, (uintptr_t)__payload_end);
        g_released = 1;
        g_released_bytes = (uint32_t)((uintptr_t)__payload_end - (uintptr_t)__payload_start);
        klog("builtin: %u KB of built-in packages given back (kept on the disk at an earlier start)\n", g_released_bytes >> 10);
        return;
    }
    fs_mkdir_p(STORE);
    /* STORE/.index: "name crc" of each package saved there */
#define INDEX_CAP 4096
    char* index = (char*)kzalloc(INDEX_CAP);
    if (!index) return;
    int ifi = fs_find_file(STORE "/.index");
    fs_file_t* ix = ifi >= 0 ? fs_get_file(ifi) : NULL;
    const char* old = ix && ix->content ? ix->content : NULL;
    for (int k = 0; k < builtin_package_count(); k++) {
        char name[48], path[FS_PATH_LEN];
        const uint8_t* p;
        uint32_t n;
        blob_of(k, name, sizeof(name), &p, &n);
        if (k >= NAPPS) {                                    /* (kernels before build 203 kept the examples unpacked) */
            ksnprintf(path, sizeof(path), STORE "/%s", examples_file(k - NAPPS));
            if (fs_find_file(path) >= 0) fs_delete(path, 0);
        }
        ksnprintf(path, sizeof(path), STORE "/%s", name);
        if (!p) {                                            /* (the image has it: the copy an older kernel saved goes) */
            if (fs_find_file(path) >= 0) fs_delete(path, 0);
            continue;
        }
        /* (there already from an earlier boot: the same bytes - the index has
         * their CRC, and the file its size; it is not read) */
        char line[80];
        ksnprintf(line, sizeof(line), "%s %08x\n", name, crc32c(0, p, n));
        kstrlcat(index, line, INDEX_CAP);
        int fi = fs_find_file(path);
        fs_file_t* f = fi >= 0 ? fs_file_info(fi) : NULL;
        if (f && f->size == n && old && strstr(old, line)) continue;
        if (fs_write_path(path, p, n) < 0) {
            klog("builtin: %s could not be saved - the packages stay in RAM\n", path);
            kfree(index);
            return;
        }
        ifi = fs_find_file(STORE "/.index");                /* (the file table may have moved) */
        ix = ifi >= 0 ? fs_get_file(ifi) : NULL;
        old = ix && ix->content ? ix->content : NULL;
    }
    if (!old || strcmp(old, index)) fs_write_path(STORE "/.index", index, (uint32_t)strlen(index));
    kfree(index);
    uintptr_t lo = (uintptr_t)__payload_start, hi = (uintptr_t)__payload_end;
    kheap_add_region(lo, hi);
    g_released = 1;
    g_released_bytes = (uint32_t)(hi - lo);
    klog("builtin: %u KB of built-in packages kept on the disk, their RAM given back (%u ms)\n",
         g_released_bytes >> 10, timer_ms() - t0);
    if (g_checked) {                                           /* (the next starts: nothing to look at) */
        int synced = fsdisk_sync_durable();
        int w = fs_write_path(KNOWN, payload_id(), (uint32_t)strlen(payload_id()));
        klog("apps: this kernel's apps are installed and checked - the next starts skip them (%s%s)\n",
             w < 0 ? "not recorded" : "recorded", synced == 0 ? "" : ", the disk not written out first");
    } else klog("apps: not recorded as checked (an app was put back at this start)\n");
}

int builtin_package(const char* file_in, char** data, uint32_t* len) {
    char file[40];                                           /* (file_in may be builtin_package_file's buffer, reused below) */
    kstrlcpy(file, file_in, sizeof(file));
    for (int k = 0; k < builtin_package_count(); k++) {
        if (strcmp(builtin_package_file(k), file)) continue;
        uint32_t n = 0;
        char* b = blob_copy(k, &n);
        if (!b) return -1;
        int out = 0;                                         /* (compressed, every one: unpacked) */
        char* d = n ? stbi_zlib_decode_malloc(b, (int)n, &out) : NULL;
        kfree(b);
        if (!d || out <= 0) { if (d) kfree(d); return -1; }
        *data = d;
        *len = (uint32_t)out;
        return 0;
    }
    return -1;
}

/* changes when this kernel's packages do (the App Store's list is made again) */
extern const uint8_t builtin_meta[], builtin_meta_end[];

int builtin_package_meta(const char* name_in, uint32_t* size, uint8_t sha256[32], const uint8_t** skel, uint32_t* skel_len) {
    /* (a copy: builtin_package_file's buffer, which name_in may well be, is
     * written again by the loop below) */
    char file[40];
    kstrlcpy(file, name_in, sizeof(file));
    const uint8_t* p = builtin_meta;
    const uint8_t* end = builtin_meta_end;
    if (end - p < 8 || memcmp(p, "BMT1", 4) != 0) return -1;
    uint32_t count;
    memcpy(&count, p + 4, 4);
    p += 8;
    for (uint32_t i = 0; i < count; i++) {
        if (end - p < 40 + 4 + 4 + 32 + 4) return -1;
        const char* name = (const char*)p;
        uint32_t blob_len, sz, sl;
        memcpy(&blob_len, p + 40, 4);
        memcpy(&sz, p + 44, 4);
        memcpy(&sl, p + 80, 4);
        const uint8_t* s = p + 84;
        if (sl > (uint32_t)(end - s)) return -1;
        p = s + ((sl + 3u) & ~3u);
        if (strncmp(name, file, 40) != 0) continue;
        /* (it must be about the very copy this kernel has) */
        for (int k = 0; k < builtin_package_count(); k++) {
            if (strcmp(builtin_package_file(k), file)) continue;
            char bn[48];
            const uint8_t* bp;
            uint32_t n;
            blob_of(k, bn, sizeof(bn), &bp, &n);
            if (n != blob_len) return -1;
            *size = sz;
            memcpy(sha256, name + 48, 32);
            *skel = s;
            *skel_len = sl;
            return 0;
        }
        return -1;
    }
    return -1;
}

int builtin_meta_check(char* msg, int cap) {
    int checked = 0;
    msg[0] = 0;
    for (int k = 0; k < builtin_package_count(); k++) {
        char file[40];                              /* (builtin_package_file's buffer is reused by the calls below) */
        kstrlcpy(file, builtin_package_file(k), sizeof(file));
        const uint8_t* skel;
        uint32_t skl, size;
        uint8_t h[32], real[32];
        if (builtin_package_meta(file, &size, h, &skel, &skl) != 0) {
            ksnprintf(msg, (size_t)cap, "%s: no build-time facts", file);
            return -1;
        }
        char* d;
        uint32_t dl;
        if (builtin_package(file, &d, &dl) != 0) { ksnprintf(msg, (size_t)cap, "%s: cannot unpack it", file); return -1; }
        sha256(d, dl, real);
        pkg_info_t a, b;
        char err[96];
        int ia = pkg_inspect_mem((const uint8_t*)d, dl, &a, err, sizeof(err));
        int ib = pkg_inspect_mem(skel, skl, &b, err, sizeof(err));
        kfree(d);
        a.files = b.files = 0;                      /* (the skeleton's own size, of course, differs) */
        a.bytes = b.bytes = 0;
        if (dl != size || memcmp(h, real, 32) != 0) { ksnprintf(msg, (size_t)cap, "%s: size or SHA-256 differ", file); return -1; }
        if (ia != 0 || ib != 0 || memcmp(&a, &b, sizeof(a)) != 0) { ksnprintf(msg, (size_t)cap, "%s: its manifest reads differently", file); return -1; }
        checked++;
    }
    return checked;
}

uint32_t builtin_packages_stamp(void) {
    uint32_t s = 2166136261u;
    for (int i = 0; i < NAPPS; i++) s = (s ^ app_zlen(i) ^ app_zcrc(i)) * 16777619u;
    for (int i = 0; i < examples_count(); i++) { uint32_t n = 0; examples_data(i, &n); s = (s ^ n) * 16777619u; }
    return s;
}

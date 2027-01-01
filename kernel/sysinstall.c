/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * The live CD's installer without its window (that is apps/installer, in
 * ring 3): the disks it may go on and what it is doing, as text in
 * /proc/sysinstall, and the work, with one command -
 *
 *   sysinstall scan                      look for the disks again
 *   sysinstall install DISK LAYOUT DESKTOP LOGIN HTTPD SSHD PROFILE [FILE]
 *                                        erase disk DISK (its number in the
 *                                        list) and install: the keyboard
 *                                        layout, what starts at boot (0/1
 *                                        each), the apps (PROFILE_*), the
 *                                        password in FILE (read, wiped,
 *                                        deleted: on no command line)
 *   sysinstall update DISK               the system on it replaced, its
 *                                        files kept
 *   sysinstall restart                   the disk synced, the PC restarted
 *
 * Only on the live system (sysinfo_live_boot), where anyone may install,
 * as the `install` command. The copying runs in a kernel task: it is the
 * disk drivers' and the file system's work (fsdisk.c).
 */
#include "sysinstall.h"
#include "fsdisk.h"
#include "disk.h"
#include "blockdev.h"
#include "volume.h"
#include "profiles.h"
#include "kstring.h"
#include "keyboard.h"
#include "settings.h"
#include "passwd.h"
#include "login.h"
#include "config.h"
#include "task.h"
#include "sysinfo.h"
#include "sysconf.h"
#include "setupctl.h"
#include "terminal.h"

#define MAX_LIST 6

static int        g_nlist, g_pick = -1;
static ata_disk_t g_list[MAX_LIST];
static int        g_list_banana[MAX_LIST];
static char       g_list_desc[MAX_LIST][96];
static char       g_list_note[MAX_LIST][80];
static int        g_list_warn[MAX_LIST];
static uint32_t   g_gen;

/* the work (one at a time) */
static volatile int  g_running, g_result, g_ran, g_update;
static volatile const char* g_phase = "";
static ata_disk_t    g_disk;
static char          g_layout[24];
static char          g_pw[72];
static int           g_desktop, g_login, g_httpd, g_sshd, g_profile;

static uint32_t g_need_mb = 160;                    /* the smallest disk for this image (scan) */
static int big_enough(const ata_disk_t* d) { return d->sectors / 2048u >= g_need_mb && d->native <= 512; }

/* what is on a disk now, for its note: "2 partitions: FAT32 (LBA), Linux" */
static void disk_note(int i) {
    const ata_disk_t* d = &g_list[i];
    g_list_warn[i] = 0;
    if (g_list_banana[i]) { kstrlcpy(g_list_note[i], "Banana OS is installed on it", sizeof(g_list_note[i])); return; }
    if (fsdisk_banana_unreadable(d)) {
        /* (installing would erase files the person probably wants kept) */
        kstrlcpy(g_list_note[i], "Banana OS, but its files could not be read", sizeof(g_list_note[i]));
        g_list_warn[i] = 1;
        return;
    }
    if (d->native > 512) { ksnprintf(g_list_note[i], sizeof(g_list_note[i]), "its sectors are %u bytes: only for files, not for Banana OS", d->native); return; }
    if (!big_enough(d)) { ksnprintf(g_list_note[i], sizeof(g_list_note[i]), "too small (Banana OS needs %u MB)", g_need_mb); return; }
    blockdev_t* bd = disk_blockdev(d);
    vol_part_t parts[8];
    int np = bd ? volume_partitions(bd, parts, 8, NULL) : 0;
    if (!np) { kstrlcpy(g_list_note[i], "empty, or no partitions Banana OS knows", sizeof(g_list_note[i])); return; }
    int n = ksnprintf(g_list_note[i], sizeof(g_list_note[i]), "%d partition%s: ", np, np == 1 ? "" : "s");
    for (int k = 0; k < np && n < (int)sizeof(g_list_note[i]) - 4; k++)
        n += ksnprintf(g_list_note[i] + n, sizeof(g_list_note[i]) - (size_t)n, "%s%s", k ? ", " : "", parts[k].type);
    g_list_warn[i] = 1;
}

static void scan(void) {
    if (g_running) return;                     /* (the list the work uses stays) */
    ata_disk_t all[DISK_MAX];
    int n = fsdisk_targets(all, DISK_MAX);
    g_nlist = n < MAX_LIST ? n : MAX_LIST;
    uint32_t need = fsdisk_min_disk_mb();
    g_need_mb = need ? need : 160;
    int pick = -1, empty = -1, big = -1;
    for (int i = 0; i < g_nlist; i++) {
        const ata_disk_t* d = &all[i];
        g_list[i] = *d;
        char where[48];
        disk_describe(d, where, sizeof(where));
        ksnprintf(g_list_desc[i], sizeof(g_list_desc[i]), "%s - %s (%u MB)", where,
                  d->model[0] ? d->model : "hard disk", (uint32_t)(d->size / 2048u));
        g_list_banana[i] = fsdisk_holds_banana(d);
        disk_note(i);
        /* the default: an install to update, else an empty disk, else any big enough */
        if (g_list_banana[i] && pick < 0) pick = i;
        if (big_enough(d) && !g_list_warn[i] && empty < 0) empty = i;
        if (big_enough(d) && big < 0) big = i;
    }
    g_pick = pick >= 0 ? pick : empty >= 0 ? empty : big;
    g_gen++;
}

static void work_task(void) {
    int rc;
    if (g_update) {
        g_phase = "Updating the system on the disk...";
        rc = fsdisk_update_on(&g_disk);
    } else {
        /* the choices go into this (live) system first: install writes it to the disk */
        g_phase = "Saving your settings...";
        settings_set("keyboard", g_layout);
        keyboard_set_layout(g_layout);
        if (g_pw[0]) passwd_set(PASSWD_USER, g_pw);
        cfg_set(CFG_SERVICES, "desktop", g_desktop ? "yes" : 0, RC_CONF_HEADER);
        login_set_enabled(g_login);
        cfg_set(CFG_SERVICES, "httpd", g_httpd ? "yes" : 0, RC_CONF_HEADER);
        cfg_set(CFG_SERVICES, "httpd_port", g_httpd ? "80" : 0, RC_CONF_HEADER);
        cfg_set(CFG_SERVICES, "sshd", g_sshd ? "yes" : 0, RC_CONF_HEADER);
        cfg_set(CFG_SERVICES, "sshd_port", g_sshd ? "22" : 0, RC_CONF_HEADER);
        volatile char* p = g_pw;
        for (unsigned i = 0; i < sizeof(g_pw); i++) p[i] = 0;
        g_phase = "Choosing the apps...";
        builtin_profile_apply(g_profile);     /* (what it leaves out: in the App Store) */
        g_phase = "Copying Banana OS onto the disk...";
        rc = fsdisk_install_to(&g_disk);
    }
    g_result = rc;
    g_ran = 1;
    g_running = 0;
    g_gen++;
}

int installer_available(void) { return sysinfo_live_boot(); }
int sysinstall_running(void) { return g_running; }
static int busy(void) {                       /* (or install, update, checkmedium: setupctl.c) */
#ifdef __x86_64__
    return g_running || setupctl_running();
#else
    return g_running;
#endif
}

/* the result, for the window ("" when it worked) */
static const char* result_text(int rc) {
    switch (rc) {
    case FSDISK_OK:              return "";
    case FSDISK_ERR_NO_TARGET:   return "No hard disk was found.";
    case FSDISK_ERR_AMBIGUOUS:   return "Choose the disk to install on first.";
    case FSDISK_ERR_NO_SOURCE:   return "No Banana OS CD or USB stick found to copy the system from.";
    case FSDISK_ERR_TOO_SMALL:   return "The disk is too small for the boot image and files.";
    case FSDISK_ERR_ISO_TOO_BIG: return "This CD's system does not fit the disk's boot area.";
    case FSDISK_ERR_FULL:        return "The files are too big for this disk.";
    case FSDISK_ERR_NO_INSTALL:  return "There is no Banana OS on the disk to update.";
    case FSDISK_ERR_SOURCE_READ: return "The USB stick / CD stopped reading (unplugged?) before anything was written - the disk is as it was. Plug it in again and retry.";
    case FSDISK_ERR_BAD_SOURCE:  return "The USB stick / CD does not read back as it was built (damaged) - nothing was written. Write the ISO to the stick again.";
    default:                     return "A disk read or write failed.";
    }
}

void sysinstall_print(char* out, uint32_t cap) {
    uint32_t n = 0;
#define P(...) do { if (n < cap) n += (uint32_t)ksnprintf(out + n, cap - n, __VA_ARGS__); } while (0)
    static int scanned;
    if (!scanned && installer_available()) { scanned = 1; scan(); }
    const char* kb = keyboard_layout_name();
    P("live %d %u\n", installer_available(), g_gen);
    P("layout\t%s\n", kb ? kb : "");
    P("pick %d\n", g_pick);
    for (int i = 0; i < g_nlist; i++)
        P("disk %d %d %d %d\t%s\t%s\n", i, g_list_banana[i], big_enough(&g_list[i]), g_list_warn[i], g_list_desc[i], g_list_note[i]);
    uint32_t done = 0, total = 0;
    if (g_running) fsdisk_progress(&done, &total);
    const char* phase = g_running && fsdisk_copies_apps() ? "Copying the apps to the disk..." : (const char*)g_phase;
    P("state %d %d %d %u %u\t%s\n", g_running, g_ran, g_result, done, total, phase ? phase : "");
    P("result\t%s\n", g_ran ? result_text(g_result) : "");
#undef P
    if (n >= cap && cap) out[cap - 1] = 0;
}

static int num(const char* s, int* v) {
    uint32_t u;
    if (!s || !k_parse_u32(s, &u)) return 0;
    *v = (int)u;
    return 1;
}

static void say(const char* s) { terminal_writeln(s); }

void shell_power(int restart);

int sysinstall_command(int argc, char** argv) {
    if (strcmp(argv[0], "sysinstall")) return 0;
    if (!installer_available()) { say("sysinstall: only on the live CD (this system is already installed - see 'update')"); return 1; }
    const char* w = argc > 1 ? argv[1] : "";
    int disk;
    if (!strcmp(w, "scan")) { scan(); say(g_running ? "sysinstall: busy" : "ok"); return 1; }
    if (!strcmp(w, "restart")) { fsdisk_sync(); shell_power(1); return 1; }
    int install = !strcmp(w, "install"), update = !strcmp(w, "update");
    if (!install && !update) { say("usage: sysinstall scan|install|update|restart ..."); return 1; }
    if (busy()) { say("sysinstall: it is already running"); return 1; }
    if (argc < 3 || !num(argv[2], &disk) || disk >= g_nlist) { say("sysinstall: no such disk (sysinstall scan, /proc/sysinstall)"); return 1; }
    if (!big_enough(&g_list[disk])) {
        char m[80];
        ksnprintf(m, sizeof(m), "sysinstall: that disk is too small (Banana OS needs %u MB)", g_need_mb);
        say(m);
        return 1;
    }
    if (update && !g_list_banana[disk]) { say("sysinstall: there is no Banana OS on that disk to update"); return 1; }
    int v[5];
    if (install) {
        if (argc < 9 || !num(argv[4], &v[0]) || !num(argv[5], &v[1]) || !num(argv[6], &v[2]) || !num(argv[7], &v[3]) ||
            !num(argv[8], &v[4]) || v[4] >= PROFILE_COUNT) {
            say("usage: sysinstall install DISK LAYOUT DESKTOP LOGIN HTTPD SSHD PROFILE [PASSWORD-FILE]");
            return 1;
        }
        g_pw[0] = 0;
        if (argc > 9) {
            char pw[2][72];
            if (sysconf_read_secret(argv[9], pw, 1) < 0) { say("sysinstall: cannot read the password"); return 1; }
            kstrlcpy(g_pw, pw[0], sizeof(g_pw));
            volatile char* p = &pw[0][0];
            for (unsigned i = 0; i < sizeof(pw); i++) p[i] = 0;
            if (g_pw[0] && (int)strlen(g_pw) < PASSWD_MIN) { say("sysinstall: the password is too short"); g_pw[0] = 0; return 1; }
        }
        if (v[3] && !g_pw[0]) { say("sysinstall: the SSH server needs a password"); return 1; }
        static const char* const LAYOUTS[] = { "EN (Default)", "fr_CH", "FR", "DE", "de_CH", "BEPO", "IT" };
        int known = 0;
        for (unsigned i = 0; i < sizeof(LAYOUTS) / sizeof(LAYOUTS[0]); i++) if (!strcmp(argv[3], LAYOUTS[i])) known = 1;
        if (!known) { say("sysinstall: unknown keyboard layout"); return 1; }
        kstrlcpy(g_layout, argv[3], sizeof(g_layout));
        g_desktop = v[0] != 0;
        g_login = v[1] && g_pw[0];
        g_httpd = v[2] != 0;
        g_sshd = v[3] != 0;
        g_profile = v[4];
    }
    g_update = update;
    g_disk = g_list[disk];
    g_result = 0;
    g_ran = 0;
    g_phase = "";
    g_running = 1;
    g_gen++;
    if (task_create("installer", work_task) < 0) {
        g_running = 0;
        g_ran = 1;
        g_result = FSDISK_ERR_IO;
        say("sysinstall: could not start");
        return 1;
    }
    say("ok");
    return 1;
}

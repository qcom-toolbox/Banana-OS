/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "syscmds.h"
#include "fstest.h"
#include "selftest.h"
#include "crashtest.h"
#include "netcmds.h"
#include "../gui/terminal.h"
#include "../kernel/kstring.h"
#include "../fs/fs.h"
#include "../fs/fat32.h"
#include "../fs/blockdev.h"
#include "../fs/volume.h"
#include "../drivers/disk.h"
#include "../fs/fsdisk.h"
#include "../kernel/kheap.h"
#include "../usb/usbcore.h"
#include "../kernel/pkg.h"
#ifndef __x86_64__
#include "../kernel/builtin_apps.h"
#endif
#include "../kernel/repo.h"
#include "../kernel/app.h"
#include "../gui/gui.h"
#include "../kernel/users.h"
#include "../drivers/keyboard.h"
#include "../drivers/audio.h"
#include "../drivers/audioin.h"
#include "../usb/uvc.h"
#include "../kernel/timer.h"
#include "../kernel/task.h"
#include "../gui/settings.h"
#include "aptcmd.h"
#include "adbcmd.h"
#include "datecmd.h"
#ifndef __x86_64__
#include "themecmd.h"
#endif
#include "devcmd.h"
#include "diskcmd.h"
#include "diskbench.h"
#include "../fs/ext4.h"
#include "../gui/notification.h"
#include "../kernel/sysconf.h"
#include "../kernel/sysinstall.h"
#include "../fs/fileops.h"
#include "../gui/shortcut.h"

static void say(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
static void say(const char* fmt, ...) {
    char buf[256];
    __builtin_va_list ap;
    __builtin_va_start(ap, fmt);
    kvsnprintf(buf, sizeof(buf), fmt, ap);
    __builtin_va_end(ap);
    terminal_write(buf);
}

static void fail(const char* cmd, const char* msg) {
    terminal_write_color(cmd, VGA_COLOR_LIGHT_RED, VGA_COLOR_BLACK);
    terminal_write_color(": ", VGA_COLOR_LIGHT_RED, VGA_COLOR_BLACK);
    terminal_write_color(msg, VGA_COLOR_LIGHT_RED, VGA_COLOR_BLACK);
    terminal_putchar('\n');
}

#ifndef __x86_64__                                  /* (64-bit: apps/disktools) */
/* ── mount / umount ───────────────────────────────────────────────── */

/* "sata1" -> the drive, number 0; "sata1p2" -> the drive, partition 2 */
static blockdev_t* parse_dev(const char* s, int* part) {
    char name[16];
    int n = 0;
    while (s[n] && n < (int)sizeof(name) - 1) { name[n] = s[n]; n++; }
    name[n] = 0;
    *part = 0;
    blockdev_t* bd = blockdev_find(name);
    if (bd) return bd;
    /* a trailing p<N> */
    for (int i = n - 1; i > 0; i--) {
        if (name[i] >= '0' && name[i] <= '9') continue;
        if (name[i] != 'p' || i == n - 1) break;
        uint32_t v;
        if (!k_parse_u32(name + i + 1, &v)) break;
        name[i] = 0;
        *part = (int)v;
        return blockdev_find(name);
    }
    return NULL;
}

/* the mount point of bd's volume at base ("" if not mounted) */
static const char* point_of(blockdev_t* bd, uint32_t base) {
    for (int v = 0; v < bd->nvol; v++) if (bd->vol_base[v] == base) return fs_mount_point(bd->vol_mnt[v]);
    return "";
}

static void size_str(uint64_t bytes, char* out, int cap) {
    static const char U[] = "BKMGTP";
    int u = 0;
    uint64_t whole = bytes, frac = 0;
    while (whole >= 1024 && u < 5) { frac = (whole % 1024) * 10 / 1024; whole /= 1024; u++; }
    if (u && whole < 10) ksnprintf(out, (size_t)cap, "%u.%u%c", (uint32_t)whole, (uint32_t)frac, U[u]);
    else ksnprintf(out, (size_t)cap, "%u%c", (uint32_t)whole, U[u]);
}


static void lsblk_dev(blockdev_t* bd) {
    char sz[16], b[200];
    size_str((uint64_t)bd->sectors * bd->sector_size, sz, sizeof(sz));
    const char* whole = point_of(bd, 0);
    ksnprintf(b, sizeof(b), "%-10s %7s  disk  %-6s %-16s %s", bd->name, sz,
              whole[0] ? volume_fs_name(bd->vol_mnt[0]) : "", bd->system ? "(Banana OS)" : whole, bd->model);
    terminal_write_color(b, VGA_COLOR_WHITE, VGA_COLOR_BLACK);
    terminal_putchar('\n');
    vol_part_t* parts = (vol_part_t*)kmalloc(sizeof(vol_part_t) * VOL_MAX_PARTS);
    if (!parts) return;
    int gpt = 0, np = volume_partitions(bd, parts, VOL_MAX_PARTS, &gpt);
    for (int i = 0; i < np; i++) {
        const char* pt = point_of(bd, parts[i].base);
        const char* fst = "";
        for (int v = 0; v < bd->nvol; v++) if (bd->vol_base[v] == parts[i].base) fst = volume_fs_name(bd->vol_mnt[v]);
        char nm[24];
        ksnprintf(nm, sizeof(nm), "%s%sp%d", i + 1 < np ? "|-" : "`-", bd->name, parts[i].number);
        size_str((uint64_t)parts[i].sectors * bd->sector_size, sz, sizeof(sz));
        ksnprintf(b, sizeof(b), "%-10s %7s  part  %-6s %-16s %s%s%s", nm, sz, fst, pt, parts[i].type,
                  parts[i].label[0] ? " - " : "", parts[i].label);
        terminal_writeln(b);
    }
    kfree(parts);
}

static void cmd_lsblk(void) {
    terminal_write_color("NAME          SIZE  TYPE  FSTYPE MOUNTPOINT       MODEL / PARTITION TYPE\n",
                         VGA_COLOR_YELLOW, VGA_COLOR_BLACK);
    /* the disks that are no block device: the installed one (IDE / SATA) and CD drives */
    ata_disk_t all[DISK_MAX];
    int n = disk_probe(all, DISK_MAX);
    ata_disk_t inst;
    int have_inst = fsdisk_is_installed() && fsdisk_find_installed(&inst);
    for (int i = 0; i < n; i++) {
        const ata_disk_t* d = &all[i];
        if (disk_blockdev(d) && !d->is_atapi) continue;
        char where[32], sz[16], b[200];
        disk_describe(d, where, sizeof(where));
        if (d->is_atapi) {
            ksnprintf(b, sizeof(b), "%-10s %7s  rom   %-6s %-16s %s", "cd", "-", "iso9660", "", d->model);
        } else {
            size_str((uint64_t)d->sectors * 512u, sz, sizeof(sz));
            int sys = have_inst && disk_same(d, &inst);
            ksnprintf(b, sizeof(b), "%-10s %7s  disk  %-6s %-16s %s (%s)", sys ? "system" : "disk", sz,
                      sys ? "banana" : "", sys ? "/" : "", d->model, where);
        }
        terminal_writeln(b);
    }
    for (int i = 0; i < BLOCKDEV_MAX; i++) {
        blockdev_t* bd = blockdev_get(i);
        if (bd && bd->present) lsblk_dev(bd);
    }
}

static void cmd_mount(int argc, char** argv) {
    if (argc >= 2 && strcmp(argv[1], "-a") == 0) {
        blockdev_retry_all();
        say("looking for drives to mount again...\n");
        return;
    }
    if (argc >= 2) {
        /* mount <drive>[p<N>] [folder] */
        int part = 0;
        blockdev_t* bd = parse_dev(argv[1], &part);
        if (!bd) { fail(argv[0], "no such drive (lsblk lists them: sata1, usb0, nvme0p2...)"); return; }
        if (bd->system) { fail(argv[0], "that is Banana OS's own disk"); return; }
        char err[96];
        if (!part) {
            if (bd->nvol) { say("%s: already mounted at %s\n", bd->name, fs_mount_point(bd->mnt)); return; }
            int k = volume_mount_all(bd, err, sizeof(err));
            if (k <= 0) { fail(argv[0], err); bd->mount_state = -1; return; }
            for (int v = 0; v < bd->nvol; v++) say("%s: mounted at %s\n", bd->name, fs_mount_point(bd->vol_mnt[v]));
            return;
        }
        vol_part_t* parts = (vol_part_t*)kmalloc(sizeof(vol_part_t) * VOL_MAX_PARTS);
        if (!parts) return;
        int np = volume_partitions(bd, parts, VOL_MAX_PARTS, NULL), found = -1;
        for (int i = 0; i < np; i++) if (parts[i].number == part) found = i;
        if (found < 0) { kfree(parts); fail(argv[0], "no such partition"); return; }
        uint32_t base = parts[found].base;
        kfree(parts);
        if (point_of(bd, base)[0]) { say("%sp%d: already mounted at %s\n", bd->name, part, point_of(bd, base)); return; }
        int m = volume_mount_at(bd, base, argc >= 3 ? argv[2] : NULL, err, sizeof(err));
        if (m <= 0) { fail(argv[0], err); return; }
        say("%sp%d: mounted at %s\n", bd->name, part, fs_mount_point(m));
        return;
    }
    int any = 0;
    char line[160];
    for (int m = 1; m <= FS_MAX_MOUNTS; m++) {
        if (!volume_describe(m, line, sizeof(line))) continue;
        terminal_writeln(line);
        any = 1;
    }
    /* drives that are there but not mounted */
    for (int i = 0; i < BLOCKDEV_MAX; i++) {
        blockdev_t* bd = blockdev_get(i);
        if (!bd || !bd->present || bd->mount_state == 1 || bd->system) continue;
        uint32_t mib = (uint32_t)(((uint64_t)bd->sectors * bd->sector_size) >> 20);
        say("%s: %s, %u MiB - %s\n", bd->name, bd->model, mib,
            bd->mount_state == 0 ? "mounting..." : bd->mount_state == 2 ? "unmounted (`mount -a` or `mount <drive>` mounts it again)"
                                                                     : "no FAT32 or exFAT volume (see the boot log)");
        any = 1;
    }
    if (!any) terminal_writeln("no drive mounted - plug one in (FAT32 or exFAT), or `usb rescan`");
}

static void cmd_umount(int argc, char** argv) {
    int mnt = 0;
    if (argc >= 2) {
        int part = 0;
        blockdev_t* bd = argv[1][0] != '/' && argv[1][0] != '~' ? parse_dev(argv[1], &part) : NULL;
        if (bd && !part) {                           /* a whole drive: every volume */
            if (!bd->nvol) { fail(argv[0], "nothing of it is mounted"); return; }
            blockdev_eject_all(bd);
            say("%s unmounted - the drive can be removed\n", bd->name);
            return;
        }
        mnt = fs_path_mount(argv[1]);
        if (!mnt) { fail(argv[0], "not a mounted drive"); return; }
    } else {
        for (int m = 1; m <= FS_MAX_MOUNTS && !mnt; m++) if (fs_mount_point(m)[0]) mnt = m;
        if (!mnt) { fail(argv[0], "nothing is mounted"); return; }
    }
    char point[FS_PATH_LEN];
    kstrlcpy(point, fs_mount_point(mnt), sizeof(point));
    if (!blockdev_eject(mnt)) fs_unmount(mnt);
    say("%s unmounted - the drive can be removed\n", point);
}

#endif

/* ── pkg ──────────────────────────────────────────────────────────── */

static void print_info(const pkg_info_t* p) {
    say("  %-14s %-8s %-7s %s\n", p->name, p->version[0] ? p->version : "-", p->type, p->title);
    if (p->description[0]) say("                 %s\n", p->description);
}

static void abs_path(const char* in, char* out, int cap) {
    if (in[0] == '/' || in[0] == '~') { kstrlcpy(out, in, (size_t)cap); return; }
    char cwd[FS_PATH_LEN];
    fs_cwd_path(cwd, sizeof(cwd));
    ksnprintf(out, (size_t)cap, "%s%s%s", cwd, strcmp(cwd, "/") ? "/" : "", in);
}

/* a damaged app that comes with the system, its own again: 0; 1 at the next
 * start; -1 it is none; -2 it failed (msg) */
static int put_back(const char* name, char* msg, int cap) {
#ifdef __x86_64__
    return repo_install(name, 1, NULL, NULL, msg, cap) == 0 ? 0 : -2;
#else
    return builtin_app_reinstall(name, msg, cap);
#endif
}

static void cmd_pkg(int argc, char** argv) {
    const char* sub = argc >= 2 ? argv[1] : "help";
    char msg[160];
    if (strcmp(sub, "install") == 0 && argc >= 3) {
        for (int i = 2; i < argc; i++) {
            char path[FS_PATH_LEN];
            abs_path(argv[i], path, sizeof(path));
            if (pkg_install(path, msg, sizeof(msg)) == 0) say("pkg: %s\n", msg);
            else fail("pkg install", msg);
        }
    } else if ((strcmp(sub, "remove") == 0 || strcmp(sub, "uninstall") == 0) && argc >= 3) {
        for (int i = 2; i < argc; i++) {
            if (pkg_remove(argv[i], msg, sizeof(msg)) == 0) say("pkg: %s\n", msg);
            else fail("pkg remove", msg);
        }
    } else if (strcmp(sub, "list") == 0 || strcmp(sub, "ls") == 0) {
        static pkg_info_t list[64];
        int n = pkg_list(list, 64);
        if (!n) { terminal_writeln("no apps installed - `pkg install <file.bpk>` (try /usr/share/extras, or the App Store)"); return; }
        say("  %-14s %-8s %-7s %s\n", "NAME", "VERSION", "TYPE", "TITLE");
        for (int i = 0; i < n && i < 64; i++) print_info(&list[i]);
    } else if (strcmp(sub, "info") == 0 && argc >= 3) {
        pkg_info_t p;
        char path[FS_PATH_LEN];
        abs_path(argv[2], path, sizeof(path));
        if (pkg_get(argv[2], &p) == 0) say("installed in %s/%s:\n", PKG_DIR, p.name);
        else if (pkg_inspect(path, &p, msg, sizeof(msg)) == 0) say("package %s (%u files, %u bytes):\n", argv[2], p.files, p.bytes);
        else { fail("pkg info", msg); return; }
        print_info(&p);
        if (p.author[0]) say("  author: %s\n", p.author);
        say("  programs: %s%s%s\n", p.has_i686 ? "i686 " : "", p.has_x86_64 ? "x86_64" : "",
            (!p.has_i686 && !p.has_x86_64) ? "none" : "");
    } else if (strcmp(sub, "verify") == 0 || strcmp(sub, "check") == 0) {
        /* every file of each package against the list made when it was installed */
        static pkg_info_t list[256];
        int n = 0;
        if (argc >= 3) {
            for (int i = 2; i < argc && n < 256; i++) kstrlcpy(list[n++].name, argv[i], sizeof(list[0].name));
        } else n = pkg_list(list, 256);
        int damaged = 0, unknown = 0;
        for (int i = 0; i < n; i++) {
            char first[64];
            int bad = pkg_verify(list[i].name, 1, first, sizeof(first));
            if (bad == -2) { say("  %-14s not installed\n", list[i].name); continue; }
            if (bad == -1) { unknown++; say("  %-14s no file list (installed by an older Banana OS)\n", list[i].name); continue; }
            if (bad == 0) { say("  %-14s ok\n", list[i].name); continue; }
            damaged++;
            say("  %-14s %d file%s damaged or missing (%s)\n", list[i].name, bad, bad == 1 ? "" : "s", first);
            int rc = put_back(list[i].name, msg, sizeof(msg));
            if (rc == 0) say("  %-14s repaired: %s\n", "", msg);
            else if (rc == 1) say("  %-14s %s\n", "", msg);
            else if (rc == -1) say("  %-14s install it again: apt install %s (or pkg install its .bpk)\n", "", list[i].name);
            else fail("pkg verify", msg);
        }
        say("pkg verify: %d checked, %d damaged%s\n", n, damaged,
            unknown ? " (some without a file list: reinstall them to get one)" : "");
    } else if (strcmp(sub, "run") == 0 && argc >= 3) {
        int rc = pkg_run(argv[2], argc - 2, argv + 2, 0, msg, sizeof(msg));
        if (rc < 0 && msg[0]) fail(argv[2], msg);
    } else if (strcmp(sub, "ps") == 0) {
        app_list();
    } else {
        terminal_writeln("usage: pkg install <file.bpk>...   install (or upgrade) apps");
        terminal_writeln("       pkg list                    installed apps");
        terminal_writeln("       pkg info <name|file.bpk>    details");
        terminal_writeln("       pkg remove <name>...        uninstall");
        terminal_writeln("       pkg verify [name...]        check the installed files; repair built-in apps");
        terminal_writeln("       pkg run <name> [args]       run one (or just type its name)");
        terminal_writeln("       pkg ps                      running apps");
        terminal_writeln("From repositories: apt update / search / install <name> / upgrade (or the App Store).");
        terminal_writeln("Apps are built on Linux with the Banana OS SDK (sdk/ in the source tree).");
    }
}


/* ── sound ────────────────────────────────────────────────────────── */

#ifndef __x86_64__                                  /* (64-bit: apps/soundtools) */
static void cmd_play(int argc, char** argv) {
    if (argc < 2) { terminal_writeln("usage: play <file.wav>     (play -s stops what is playing)"); return; }
    if (strcmp(argv[1], "-s") == 0 || strcmp(argv[1], "stop") == 0) { audio_stop(); say("stopped\n"); return; }
    char err[128];
    if (audio_play_wav(argv[1], err, sizeof(err)) != 0) { fail("play", err); return; }
    say("playing %s (%s) - it goes on in the background; `play -s` stops it\n", argv[1], audio_device_name());
}

/* mic | mic level [seconds] | mic record <seconds> <file.wav>: the
 * microphone (drivers/audioin.c) - what records, how loud it is, a .wav of it */
static void wav_header(uint8_t* h, uint32_t data_bytes) {
    static const uint8_t tmpl[44] = { 'R','I','F','F', 0,0,0,0, 'W','A','V','E', 'f','m','t',' ', 16,0,0,0, 1,0, 1,0,
                                      0x80,0xBB,0,0, 0x00,0x77,0x01,0, 2,0, 16,0, 'd','a','t','a', 0,0,0,0 };
    memcpy(h, tmpl, 44);                                 /* PCM, mono, 48000 Hz, 96000 B/s, 16-bit */
    uint32_t riff = data_bytes + 36;
    for (int i = 0; i < 4; i++) { h[4 + i] = (uint8_t)(riff >> (8 * i)); h[40 + i] = (uint8_t)(data_bytes >> (8 * i)); }
}

static void cmd_mic(int argc, char** argv) {
    if (!audio_in_available()) { fail("mic", "no microphone (QEMU: -device intel-hda -device hda-micro, or -device AC97)"); return; }
    int record = argc >= 4 && !strcmp(argv[1], "record");
    int level = argc >= 2 && !strcmp(argv[1], "level");
    if (argc >= 2 && !record && !level) { terminal_writeln("usage: mic | mic level [seconds] | mic record <seconds> <file.wav>"); return; }
    uint32_t secs = record ? 0 : level ? 5 : 1;
    if ((record || level) && argc >= 3) k_parse_u32(argv[2], &secs);
    if (secs < 1) secs = 1;
    if (secs > 60) { fail("mic", "60 seconds at most"); return; }
    uint32_t want = secs * AUDIO_IN_RATE, got = 0;
    int16_t* pcm = record ? (int16_t*)kmalloc(44 + want * 2) : NULL;
    if (record && !pcm) { fail("mic", "out of memory"); return; }
    int16_t chunk[2048];
    uint64_t cur;
    if (audio_in_open(&cur) != 0) { kfree(pcm); fail("mic", "the microphone does not start"); return; }
    say("mic: %s - %s %u s\n", audio_in_name(), record ? "recording" : "listening", secs);
    int peak = 0, shown = 0;
    uint32_t start = timer_ms(), next = start + 200;
    while (got < want && timer_ms() - start < secs * 1000u + 2000u) {
        int n = audio_in_read(&cur, chunk, 2048, 1);
        if (n < 0) break;
        for (int i = 0; i < n; i++) {
            int a = chunk[i] < 0 ? -chunk[i] : chunk[i];
            if (a > peak) peak = a;
            if (a > shown) shown = a;
        }
        uint32_t take = (uint32_t)n < want - got ? (uint32_t)n : want - got;
        if (pcm) memcpy((uint8_t*)pcm + 44 + got * 2, chunk, take * 2);
        got += take;
        if (level && timer_ms() >= next) {
            char bar[41];
            int k = shown * 40 / 32768;
            for (int i = 0; i < 40; i++) bar[i] = i < k ? '#' : '.';
            bar[40] = 0;
            say("  [%s] %5d\n", bar, shown);
            shown = 0;
            next += 200;
        }
        task_sleep_ms(10);                               /* (2048 frames a call: 4x what 10 ms record) */
    }
    audio_in_close();
    say("mic: %u of %u frames in %u ms, peak %d (%d%%)\n", got, want, timer_ms() - start, peak, peak * 100 / 32767);
    if (record) {
        wav_header((uint8_t*)pcm, got * 2);
        if (fs_write_path(argv[3], pcm, 44 + got * 2) < 0) fail("mic", "cannot write the file");
        else say("mic: saved %s (%u bytes, 48 kHz 16-bit mono) - `play %s` plays it\n", argv[3], 44 + got * 2, argv[3]);
        kfree(pcm);
    }
}

/* webcam | webcam snap <file>: the camera streams for a few seconds -
 * how many pictures came; snap saves the first one (.bmp, or the JPEG an
 * MJPEG camera sends) */
static void cmd_webcam(int argc, char** argv) {
    int snap = argc >= 3 && !strcmp(argv[1], "snap");
    if (argc >= 2 && !snap) { terminal_writeln("usage: webcam | webcam snap <file.bmp|file.jpg>"); return; }
    if (!camera_available()) { fail("webcam", "no camera (a USB webcam: USB Video Class, on an xHCI port)"); return; }
    int w = 0, h = 0;
    if (camera_open(&w, &h) != 0) { fail("webcam", "the camera does not start"); return; }
    uint32_t cap = camera_frame_bytes();
    uint8_t* buf = (uint8_t*)kmalloc(cap + 54);
    if (!buf) { camera_close(); fail("webcam", "out of memory"); return; }
    say("webcam: %s, %dx%d\n", camera_name(), w, h);
    camera_frame_t f;
    uint32_t seq = 0, got = 0, start = timer_ms();
    int saved = 0;
    while (timer_ms() - start < (snap ? 5000u : 3000u) && !(snap && saved)) {
        int rc = camera_frame(buf + 54, cap, &f, &seq);
        if (rc == 1 && got++ == 0) say("webcam: first picture after %u ms (%s, %u bytes)\n", timer_ms() - start,
                                      f.format == CAMERA_JPEG ? "JPEG" : "pixels", f.bytes);
        if (rc == 1 && snap) {
            int r;
            if (f.format == CAMERA_JPEG) r = fs_write_path(argv[2], buf + 54, f.bytes);
            else {
                /* a 32-bit BMP, rows bottom up: the pixels turned over in place */
                uint32_t* px = (uint32_t*)(buf + 54);
                for (int y = 0; y < f.height / 2; y++)
                    for (int x = 0; x < f.width; x++) {
                        uint32_t t = px[y * f.width + x];
                        px[y * f.width + x] = px[(f.height - 1 - y) * f.width + x];
                        px[(f.height - 1 - y) * f.width + x] = t;
                    }
                uint32_t img = (uint32_t)f.width * (uint32_t)f.height * 4u, file = 54 + img;
                memset(buf, 0, 54);
                buf[0] = 'B'; buf[1] = 'M';
                for (int i = 0; i < 4; i++) {
                    buf[2 + i] = (uint8_t)(file >> (8 * i));
                    buf[18 + i] = (uint8_t)((uint32_t)f.width >> (8 * i));
                    buf[22 + i] = (uint8_t)((uint32_t)f.height >> (8 * i));
                    buf[34 + i] = (uint8_t)(img >> (8 * i));
                }
                buf[10] = 54; buf[14] = 40; buf[26] = 1; buf[28] = 32;
                r = fs_write_path(argv[2], buf, file);
            }
            if (r < 0) fail("webcam", "cannot write the file");
            else say("webcam: saved %s\n", argv[2]);
            saved = 1;
        }
        task_sleep_ms(10);
    }
    uint32_t ms = timer_ms() - start;
    if (!snap) say("webcam: %u pictures in %u ms (%u.%u per second)\n", got, ms, ms ? got * 1000u / ms : 0,
                   ms ? (got * 10000u / ms) % 10 : 0);
    else if (!saved) fail("webcam", "no picture came");
    kfree(buf);
    camera_close();
}

static void cmd_beep(int argc, char** argv) {
    uint32_t hz = 880, ms = 200;
    if (argc >= 2) k_parse_u32(argv[1], &hz);
    if (argc >= 3) k_parse_u32(argv[2], &ms);
    audio_beep((int)hz, (int)ms);
}

static void cmd_volume(int argc, char** argv) {
    if (argc >= 2) {
        uint32_t v;
        if (!k_parse_u32(argv[1], &v) || v > 100) { fail("volume", "0 to 100"); return; }
        audio_set_volume((int)v);
        char vs[8];
        ksnprintf(vs, sizeof(vs), "%u", v);
        settings_set("volume", vs);
    }
    say("volume: %d%%\n", audio_get_volume());
}
#endif

int syscmd_try_app(const char* line) {
    char buf[1024];
    kstrlcpy(buf, line, sizeof(buf));
    char* argv[16];
    int argc = shell_split_args(buf, argv, 16);
    if (argc == 0) return 0;
    pkg_info_t p;
    if (pkg_get(argv[0], &p) != 0) return 0;
    char err[128];
    err[0] = 0;
    int rc = pkg_run(argv[0], argc, argv, 0, err, sizeof(err));
    if (rc < 0 && err[0]) fail(argv[0], err);
    return 1;
}
/* deskctl's LIST: paths a line each, read with the caller's rights; how many, -1 */
static int deskctl_read_list(const char* path, char (*out)[FS_PATH_LEN], int max) {
    int fi = fs_find_file(path);
    if (fi < 0 || !fs_access_entry(0, fi, 4)) return -1;
    fs_file_t* f = fs_get_file(fi);
    if (!f) return -1;
    int n = 0;
    const char* p = f->content ? f->content : "";
    const char* end = p + f->size;
    while (p < end && n < max) {
        const char* e = p;
        while (e < end && *e != '\n') e++;
        int len = (int)(e - p);
        if (len > 0 && len < FS_PATH_LEN) { memcpy(out[n], p, (size_t)len); out[n][len] = 0; n++; }
        p = e + 1;
    }
    return n;
}
int syscmd_dispatch(const char* line) {
    char buf[1024];
    kstrlcpy(buf, line, sizeof(buf));
    char* argv[16];
    int argc = shell_split_args(buf, argv, 16);
    if (argc == 0) return 0;
#ifndef __x86_64__                                  /* (64-bit: apps/disktools, apps/hwinfo) */
    if (strcmp(argv[0], "mount") == 0) { cmd_mount(argc, argv); return 1; }
    if (strcmp(argv[0], "lsblk") == 0) { cmd_lsblk(); return 1; }
    if (strcmp(argv[0], "umount") == 0 || strcmp(argv[0], "eject") == 0) { cmd_umount(argc, argv); return 1; }
#endif
    if (strcmp(argv[0], "fstest") == 0) return fstest_cmd(argc, argv);
    if (strcmp(argv[0], "crashtest") == 0) return crashtest_cmd(argc, argv);
    if (strcmp(argv[0], "selftest") == 0) return selftest_cmd(argc, argv);
    if (datecmd_dispatch(argc, argv)) return 1;
#ifndef __x86_64__                                  /* (64-bit: apps/desktools) */
    if (themecmd_dispatch(argc, argv)) return 1;
#endif
    if (devcmd_dispatch(argc, argv)) return 1;
    if (diskcmd_dispatch(argc, argv)) return 1;
    if (strcmp(argv[0], "diskbench") == 0) return diskbench_cmd(argc, argv);
#ifndef __x86_64__                                  /* (64-bit: apps/disktools) */
    if (strcmp(argv[0], "drop_caches") == 0) {
        /* as Linux's /proc/sys/vm/drop_caches: what RAM holds of the disk goes */
        uint32_t files = fs_evict(0xFFFFFFFFu, 0);
        uint32_t blocks = 0, entries = 0;
        if (ext4_mounted()) { ext4_flush(); blocks = ext4_cache_trim(ext4_cache_bytes()); }
        entries = fs_unload_idle(0);
        char line[160];
        ksnprintf(line, sizeof(line), "drop_caches: %u KB of file data, %u KB of disk blocks, %u entries of folders not in use",
                  files / 1024u, blocks / 1024u, entries);
        terminal_writeln(line);
        return 1;
    }
#endif
#ifndef __x86_64__                                  /* (64-bit: apps/pkgtools; pkg stays for the rescue shell) */
    if (strcmp(argv[0], "apt") == 0 || strcmp(argv[0], "apt-get") == 0) { cmd_apt(argc, argv); return 1; }
#endif
#ifndef __x86_64__                                  /* (64-bit: apps/phonetools) */
    if (strcmp(argv[0], "adb") == 0) { cmd_adb(argc, argv); return 1; }
    if (strcmp(argv[0], "fastboot") == 0) { cmd_fastboot(argc, argv); return 1; }
    if (strcmp(argv[0], "pkg") == 0 && argc >= 2 &&
        (!strcmp(argv[1], "update") || !strcmp(argv[1], "upgrade") || !strcmp(argv[1], "search") ||
         !strcmp(argv[1], "show") || !strcmp(argv[1], "autoremove") || !strcmp(argv[1], "sources"))) { cmd_apt(argc, argv); return 1; }
#endif
    if (strcmp(argv[0], "pkg") == 0) { cmd_pkg(argc, argv); return 1; }
#ifndef __x86_64__                                  /* (64-bit: apps/soundtools) */
    if (strcmp(argv[0], "play") == 0) { cmd_play(argc, argv); return 1; }
    if (strcmp(argv[0], "beep") == 0) { cmd_beep(argc, argv); return 1; }
    if (strcmp(argv[0], "volume") == 0) { cmd_volume(argc, argv); return 1; }
#endif
#ifndef __x86_64__                                  /* (64-bit: apps/hwinfo) */
    if (strcmp(argv[0], "lsaudio") == 0) { static char tx[8192]; textbuf_t tb = { tx, 0, sizeof(tx) }; tx[0] = 0; audio_print(&tb); terminal_write(tx); return 1; }
#endif
#ifndef __x86_64__                                  /* (64-bit: apps/soundtools) */
    if (strcmp(argv[0], "mic") == 0) { cmd_mic(argc, argv); return 1; }
    if (strcmp(argv[0], "webcam") == 0) { cmd_webcam(argc, argv); return 1; }
#endif
#ifndef __x86_64__                                  /* (64-bit: apps/hwinfo) */
    if (strcmp(argv[0], "lscam") == 0) { static char tx[8192]; textbuf_t tb = { tx, 0, sizeof(tx) }; tx[0] = 0; camera_print(&tb); terminal_write(tx); return 1; }
#endif
    if (strcmp(argv[0], "apps") == 0) {
        if (!gui_open_apps()) cmd_pkg(2, (char*[]){ "pkg", "list" });
        return 1;
    }
    if (sysinstall_command(argc, argv)) return 1;      /* the installer's (apps/installer): kernel/sysinstall.c */
    if (sysconf_command(argc, argv)) return 1;          /* Settings' (apps/settings): kernel/sysconf.c */
    if (strcmp(argv[0], "settings") == 0) {
        int apps = argc > 1 && strcmp(argv[1], "apps") == 0;           /* `settings apps [name]` */
        /* `settings time` / `settings keyboard`: that page */
        int page = argc > 1 && !strcmp(argv[1], "time") ? SETTINGS_PAGE_TIME :
                   argc > 1 && !strcmp(argv[1], "keyboard") ? SETTINGS_PAGE_KEYBOARD :
                   argc > 1 && !strcmp(argv[1], "themes") ? SETTINGS_PAGE_THEMES :
                   argc > 1 && !strcmp(argv[1], "about") ? SETTINGS_PAGE_ABOUT :
                   argc > 1 && !strcmp(argv[1], "wifi") ? SETTINGS_PAGE_WIFI :
                   argc > 1 && !strcmp(argv[1], "power") ? SETTINGS_PAGE_POWER :
                   argc > 1 && !strcmp(argv[1], "update") ? SETTINGS_PAGE_UPDATE :
                   argc > 1 && !strcmp(argv[1], "screen") ? SETTINGS_PAGE_SCREEN :
                   argc > 1 && !strcmp(argv[1], "mouse") ? SETTINGS_PAGE_MOUSE :
                   argc > 1 && !strcmp(argv[1], "network") ? SETTINGS_PAGE_NETWORK :
                   argc > 1 && !strcmp(argv[1], "firewall") ? SETTINGS_PAGE_FIREWALL :
                   argc > 1 && !strcmp(argv[1], "users") ? SETTINGS_PAGE_USERS : -1;
        if (argc > 1 && !apps && page < 0) { terminal_writeln("usage: settings [apps [name] | time | keyboard | themes | about | wifi | power | update | screen | mouse | network | firewall | users]"); return 1; }
        if (!(apps ? gui_open_settings_app(argc > 2 ? argv[2] : NULL) : page >= 0 ? gui_open_settings_page(page) : gui_open_settings()))
            terminal_writeln("settings: Settings is part of the desktop - run `startx` first");
        return 1;
    }
    if (strcmp(argv[0], "notify") == 0) {
        if (argc < 2 || argc > 3) terminal_writeln("usage: notify TITLE [BODY]");
        else if (notify_post("Shell", argv[1], argc == 3 ? argv[2] : "", -1) <= 0)
            terminal_writeln("notify: notification refused (rate limit)");
        return 1;
    }
    if (strcmp(argv[0], "taskmgr") == 0) {
        int what = argc > 1 && !strcmp(argv[1], "cores") ? 1 : argc > 1 && !strcmp(argv[1], "gpu") ? 2 : argc > 1 && !strcmp(argv[1], "cpu") ? 0 : -1;
        if (argc > 1 && what < 0) { terminal_writeln("usage: taskmgr [cpu | cores | gpu]"); return 1; }
        if (!gui_open_taskmgr(what >= 0 ? argv[1] : NULL)) terminal_writeln("taskmgr: the Task Manager is part of the desktop (startx) - try `top` here");
        return 1;
    }
    /* guikeys TEXT: keys typed into the desktop's front window, as if from
     * the keyboard (the tests of the desktop's apps; its user or root). In TEXT
     * \n Enter, \e Esc, \t Tab, \b Backspace, \xNN any byte (\x13 Ctrl+S);
     * \F10 alone: that key (they have a queue of their own) */
    if (strcmp(argv[0], "guikeys") == 0) {
        const fs_cred_t* c = fs_cred_current();
        if (c && c->uid != UID_ROOT && c->uid != session_uid()) { terminal_writeln("guikeys: only the desktop's user or root"); return 1; }
        if (argc != 2) { terminal_writeln("usage: guikeys TEXT   (\\n \\e \\t \\b \\xNN), or guikeys '\\F10'"); return 1; }
        if (argv[1][0] == '\\' && argv[1][1] == 'F' && argv[1][2] >= '1' && argv[1][2] <= '9') { keyboard_inject_fkey(argv[1][3] >= '0' && argv[1][3] <= '9' ? (argv[1][2] - '0') * 10 + argv[1][3] - '0' : argv[1][2] - '0'); return 1; }
        char out[256];
        int n = 0;
        for (const char* s = argv[1]; *s && n < (int)sizeof(out) - 1; s++) {
            char ch = *s;
            if (ch == '\\' && s[1]) {
                s++;
                if (*s == 'n') ch = '\n';
                else if (*s == 'e') ch = 27;
                else if (*s == 't') ch = '\t';
                else if (*s == 'b') ch = '\b';
                else if (*s == 'x' && s[1] && s[2]) {
                    int v = 0;
                    for (int d = 1; d <= 2; d++) {
                        char x = s[d];
                        v = v * 16 + (x >= 'a' ? x - 'a' + 10 : x >= 'A' ? x - 'A' + 10 : x - '0');
                    }
                    ch = (char)v;
                    s += 2;
                } else ch = *s;
            }
            out[n++] = ch;
        }
        out[n] = 0;
        keyboard_inject(out);
        return 1;
    }
    /* taskctl: what the Task Manager (apps/taskmgr, in ring 3) asks of the
     * desktop, as the user who runs it - an app or a window of another
     * user's only for root; the desktop's own windows only for its user */
    if (strcmp(argv[0], "taskctl") == 0) {
        uint32_t v;
        const fs_cred_t* c = fs_cred_current();
        uint32_t me = c ? c->uid : UID_ROOT;
        if (argc != 3 || !k_parse_u32(argv[2], &v) || (strcmp(argv[1], "end") && strcmp(argv[1], "close") && strcmp(argv[1], "activate"))) {
            terminal_writeln("usage: taskctl end APP | close WINDOW | activate WINDOW   (the ids in /proc/sysload)");
            return 1;
        }
        int id = (int)v;
        if (!strcmp(argv[1], "end")) {
            int u = app_uid(id);
            if (u < 0) { terminal_writeln("taskctl: no such app"); return 1; }
            if (me != UID_ROOT && (uint32_t)u != me) { terminal_writeln("taskctl: that app is another user's"); return 1; }
            app_kill(id);
            return 1;
        }
        int owner = gui_window_owner(id);
        int u = owner >= 0 ? app_uid(owner) : (int)session_uid();
        if (!strcmp(argv[1], "close") && me != UID_ROOT && u >= 0 && (uint32_t)u != me) {
            terminal_writeln("taskctl: that window is another user's");
            return 1;
        }
        if (!strcmp(argv[1], "close")) gui_window_close(id);
        else gui_window_activate(id);
        return 1;
    }
    /* deskctl: what Files (apps/files, in ring 3) asks of the desktop, as the
     * user who runs it - the desktop's user or root */
    if (strcmp(argv[0], "deskctl") == 0) {
        const fs_cred_t* c = fs_cred_current();
        if (c && c->uid != UID_ROOT && c->uid != session_uid()) { terminal_writeln("deskctl: only the desktop's user or root"); return 1; }
        const char* sub = argc > 1 ? argv[1] : "";
        if (!strcmp(sub, "terminal") && argc == 3) {          /* a terminal window in that folder */
            char cmd[FS_PATH_LEN + 16];
            ksnprintf(cmd, sizeof(cmd), "cd \"%s\"\n", argv[2]);
            gui_terminal_run(cmd);
            return 1;
        }
        if (!strcmp(sub, "open") && argc == 3) {              /* a shortcut (.link: what it points to), a folder, a file */
            char t[FS_PATH_LEN];
            const char* target = argv[2];
            if (shortcut_is(argv[2])) {
                int fi = fs_find_file(argv[2]);
                if (fi < 0 || !fs_access_entry(0, fi, 4) || !shortcut_read(argv[2], t, sizeof(t))) {
                    terminal_writeln("deskctl: this shortcut points to something that is not there any more");
                    return 1;
                }
                target = t;
            }
            if (!gui_open_target(target)) terminal_writeln("deskctl: this shortcut points to something that is not there any more");
            return 1;
        }
        if (!strcmp(sub, "shortcut") && argc == 4) {          /* NAME TARGET: a shortcut on the desktop */
            if (gui_desktop_shortcut(argv[2], argv[3]) != 0) { terminal_writeln("deskctl: no shortcut made"); }
            return 1;
        }
        if (!strcmp(sub, "font") && argc == 3) {
            char msg[112];
            settings_install_font(argv[2], msg, sizeof(msg));
            terminal_writeln(msg);
            return 1;
        }
        /* drag LIST / clip copy|cut LIST / clip clear: the paths in the file
         * LIST (read with the caller's rights), a line each */
        int drag = !strcmp(sub, "drag") && argc == 3;
        int clip = !strcmp(sub, "clip") && argc == 4 && (!strcmp(argv[2], "copy") || !strcmp(argv[2], "cut"));
        if (!strcmp(sub, "clip") && argc == 3 && !strcmp(argv[2], "clear")) { fileops_clip_set(NULL, 0, 0); return 1; }
        if (drag || clip) {
            static char paths[CLIP_MAX][FS_PATH_LEN];
            int n = deskctl_read_list(argv[argc - 1], paths, CLIP_MAX);
            if (n < 0) { terminal_writeln("deskctl: cannot read that list"); return 1; }
            if (drag) { if (n) gui_drag_begin((const char (*)[FS_PATH_LEN])paths, n, GUI_DRAG_FILES); return 1; }
            const char* ptrs[CLIP_MAX];
            for (int i = 0; i < n; i++) ptrs[i] = paths[i];
            fileops_clip_set(ptrs, n, !strcmp(argv[2], "cut"));
            return 1;
        }
        /* the Start menu's (apps/startmenu) */
        if (!strcmp(sub, "action") && argc == 3) {
            if (gui_desktop_action(argv[2]) != 0) terminal_writeln("deskctl: no such action or app");
            return 1;
        }
        if (!strcmp(sub, "show") && argc == 3) {
            if (gui_show_path(argv[2]) != 0) terminal_writeln("deskctl: not a path");
            return 1;
        }
        if ((!strcmp(sub, "pin") || !strcmp(sub, "unpin")) && argc == 3) {
            if (gui_pin_target(argv[2], !strcmp(sub, "pin")) != 0) terminal_writeln("deskctl: not app:NAME");
            return 1;
        }
        if (!strcmp(sub, "menu") && argc == 2) {
            char out[1024];
            gui_menu_info(out, sizeof(out));
            terminal_write(out);
            return 1;
        }
        terminal_writeln("usage: deskctl terminal DIR | open TARGET | shortcut NAME TARGET | font FILE | drag LIST | clip copy|cut LIST | clip clear | action WHAT | show PATH | pin|unpin app:NAME | menu");
       
        return 1;
    }
    /* fileop LIST: Files' steps the user's rights refused, done with the
     * system's once an administrator allowed it (kernel/elevate.c). A step a
     * line: mkdir P, mkfile P, trash P, delete P, delsrc P, rename A<TAB>B,
     * copy A<TAB>DIR, move A<TAB>DIR. Prints "done N of M". */
    if (strcmp(argv[0], "fileop") == 0) {
        if (argc != 2) { terminal_writeln("usage: fileop LIST"); return 1; }
        int fi = fs_find_file(argv[1]);
        fs_file_t* f = fi >= 0 ? fs_get_file(fi) : NULL;
        if (!f || !f->content) { terminal_writeln("fileop: cannot read that list"); return 1; }
        uint32_t len = f->size < 16384 ? f->size : 16384;
        char* buf = (char*)kmalloc(len + 1);
        if (!buf) return 1;
        memcpy(buf, f->content, len);
        buf[len] = 0;
        int done = 0, total = 0;
        char err[64];
        fileops_as_admin(1);
        for (char* line = buf; line && *line; ) {
            char* nl = strchr(line, '\n');
            if (nl) *nl = 0;
            char* sp = strchr(line, ' ');
            if (sp) {
                *sp = 0;
                char* a = sp + 1;
                char* b = strchr(a, '\t');
                if (b) *b++ = 0;
                int ok = 0;
                total++;
                if (!strcmp(line, "mkdir")) ok = fs_find_dir(a) >= 0 || fs_mkdir(a) >= 0;
                else if (!strcmp(line, "mkfile")) ok = fs_find_file(a) >= 0 || fs_write_path(a, "", 0) >= 0;
                else if (!strcmp(line, "trash")) ok = trash_put(a) == 0;
                else if (!strcmp(line, "delete")) ok = fileops_delete(a) == 0;
                else if (!strcmp(line, "delsrc")) ok = (fs_find_dir(a) < 0 && fs_find_file(a) < 0) || fileops_delete(a) == 0;
                else if (!strcmp(line, "rename") && b) ok = fs_find_file(b) < 0 && fs_find_dir(b) < 0 && fs_move(a, b) >= 0;
                else if ((!strcmp(line, "copy") || !strcmp(line, "move")) && b)
                    ok = fileops_transfer(a, b, line[0] == 'c', NULL, 0, err, sizeof(err)) == 0;
                done += ok;
            }
            line = nl ? nl + 1 : NULL;
        }
        fileops_as_admin(0);
        kfree(buf);
        char msg[48];
        ksnprintf(msg, sizeof(msg), "done %d of %d", done, total);
        terminal_writeln(msg);
        return 1;
    }
    return 0;
}

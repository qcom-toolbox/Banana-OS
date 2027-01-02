/* SPDX-License-Identifier: GPL-3.0-or-later */
/* /proc/setup (setupctl.h) */
#ifdef __x86_64__
#include "setupctl.h"
#include "app.h"
#include "buildinfo.h"
#include "profiles.h"
#include "disk.h"
#include "fsdisk.h"
#include "kstring.h"
#include "sysinfo.h"
#include "sysinstall.h"
#include "task.h"
#include "users.h"

enum { NOTHING, COMPARE, INSTALL, UPDATE, CHECK };
static const char* const JOBS[] = { "none", "compare", "install", "update", "check" };

static ata_disk_t   g_disks[DISK_MAX], g_self, g_to;
static uint8_t      g_holds[DISK_MAX];
static int          g_n, g_has_self, g_profile;
static char         g_where[120], g_build[48], g_why[200];
static int          g_source;
static uint32_t     g_room;
/* the work (one at a time, in a task of its own) */
static volatile int g_running, g_ran, g_job, g_result;

static void line(textbuf_t* tb, const char* fmt, ...) __attribute__((format(printf, 2, 3)));
static void line(textbuf_t* tb, const char* fmt, ...) {
    char b[400];
    __builtin_va_list ap;
    __builtin_va_start(ap, fmt);
    kvsnprintf(b, sizeof(b), fmt, ap);
    __builtin_va_end(ap);
    tb_line(tb, b);
}

int setupctl_running(void) { return g_running; }

static void disk_line(textbuf_t* tb, const char* kind, const char* n, int holds, const ata_disk_t* d) {
    char where[48];
    disk_describe(d, where, sizeof(where));
    line(tb, "%s %s %d %u\t%s\t%s", kind, n, holds, (uint32_t)(d->sectors / 2048u), where, d->model[0] ? d->model : "(unknown model)");
}

void setupctl_text(textbuf_t* tb) {
    uint32_t done = 0, total = 0;
    fsdisk_timing_t t;
    int live = sysinfo_live_boot();
    line(tb, "live %d installed %d build %s", live, fsdisk_is_installed() && !live, banana_build());
    if (g_running) fsdisk_progress(&done, &total);
    line(tb, "state %d %d %s %d %u %u", g_running, g_ran, JOBS[g_job], g_result, done, total);
    if (g_running && fsdisk_copies_apps()) line(tb, "apps 1");
    line(tb, "why %s", g_running ? "" : g_why);
    fsdisk_timing(&t);
    line(tb, "timing %u %u %u %u %u %u %u", t.image_bytes, t.written_bytes, t.total_ms, t.read_ms, t.disk_ms, t.files_ms, t.apps_ms);
    line(tb, "grows %d layout %d", fsdisk_update_grows(), fsdisk_install_layout());
    for (int i = 0; i < PROFILE_COUNT; i++) line(tb, "profile %d\t%s\t%s", i, builtin_profile_name(i), builtin_profile_apps(i));
    if (g_source) line(tb, "source\t%s\t%s", g_where, g_build);
    for (int i = 0; i < g_n; i++) {
        char n[8];
        ksnprintf(n, sizeof(n), "%d", i);
        disk_line(tb, "disk", n, g_holds[i], &g_disks[i]);
    }
    if (g_has_self) disk_line(tb, "self", "-", 1, &g_self);
    if (g_room) line(tb, "room %u", g_room);
}

static int scan(const char* file) {
    int r = fsdisk_set_update_file(*file ? file : NULL);
    if (*file && r != FSDISK_OK) return -22;
    g_n = fsdisk_targets(g_disks, DISK_MAX);
    for (int i = 0; i < g_n; i++) g_holds[i] = fsdisk_holds_banana(&g_disks[i]) ? 1 : fsdisk_banana_unreadable(&g_disks[i]) ? 2 : 0;
    g_has_self = fsdisk_is_installed() && !sysinfo_live_boot() && fsdisk_find_install(&g_self) > 0;
    g_room = fsdisk_image_room();
    g_source = fsdisk_source_info(g_where, sizeof(g_where), g_build, sizeof(g_build));
    return 0;
}

static void work(void) {
    int r = 0;
    switch (g_job) {
    case COMPARE: r = fsdisk_compare_boot(); break;
    case INSTALL:
        if (g_profile != PROFILE_FULL) builtin_profile_apply(g_profile);
        r = fsdisk_install_to(&g_to);
        break;
    case UPDATE:  r = fsdisk_update_on(&g_to); break;
    case CHECK:   r = fsdisk_check_medium(g_why, sizeof(g_why)); break;
    }
    if (g_job != CHECK) kstrlcpy(g_why, r == FSDISK_ERR_SOURCE_READ || r == FSDISK_ERR_BAD_SOURCE ? fsdisk_medium_why() : "", sizeof(g_why));
    g_result = r;
    g_ran = 1;
    __sync_synchronize();
    g_running = 0;
}

static int start(int job) {
    g_job = job;
    g_ran = 0;
    g_result = 0;
    g_running = 1;
    if (task_create("setup", work) >= 0) return 0;
    g_running = 0;
    return -11;
}

static const char* skip(const char* p) { while (*p == ' ') p++; return p; }

int setupctl_write(const char* order) {
    char w[16] = "";
    const char* p = order;
    uint32_t uid = app_caller_uid(), v, prof = 0;
    int n = 0;
    while (*p && *p != ' ' && n < (int)sizeof(w) - 1) w[n++] = *p++;
    w[n] = 0;
    p = skip(p);
    int look = !strcmp(w, "scan"), inst = !strcmp(w, "install");
    if (uid != UID_ROOT && !((look || inst) && sysinfo_live_boot() && uid == session_uid())) return -13;
    if (look && *p && *p != '/') return -22;
    if (g_running || sysinstall_running()) return -16;
    if (look) return scan(p);
    if (!strcmp(w, "compare")) return *p ? -22 : start(COMPARE);
    if (!strcmp(w, "check")) return *p ? -22 : start(CHECK);
    if (!strcmp(w, "update") && !strcmp(p, "self")) {
        if (!g_has_self) return -19;
        g_to = g_self;
        return start(UPDATE);
    }
    char num[12] = "";
    for (n = 0; p[n] && p[n] != ' ' && n < (int)sizeof(num) - 1; n++) num[n] = p[n];
    num[n] = 0;
    p = skip(p + n);
    if (!k_parse_u32(num, &v)) return -22;
    if ((int)v >= g_n) return -19;
    if (inst) {
        if (!k_parse_u32(p, &prof) || prof >= PROFILE_COUNT) return -22;
        g_profile = (int)prof;
        g_to = g_disks[v];
        return start(INSTALL);
    }
    if (*p) return -22;
    if (!strcmp(w, "update") && g_holds[v] == 1) { g_to = g_disks[v]; return start(UPDATE); }
    if (!strcmp(w, "repair") && g_holds[v] == 1) {
        int r = fsdisk_request_repair(&g_disks[v]);
        return r == FSDISK_OK ? 0 : r == FSDISK_ERR_NO_INSTALL ? -95 : -5;
    }
    return !strcmp(w, "update") || !strcmp(w, "repair") ? -19 : -22;
}
#endif

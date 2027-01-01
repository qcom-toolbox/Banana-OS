/* SPDX-License-Identifier: GPL-3.0-or-later */
/* profiles.h */
#include "profiles.h"
#include "fs.h"
#include "kstring.h"
#include "pkg.h"
#include "repo.h"
#include "serial.h"
#include "types.h"

static const char* const PROFILE_NAMES[PROFILE_COUNT] = { "Full", "Standard", "Minimal" };
static const char* const PROFILE_APPS[PROFILE_COUNT] = {
    "every app: App Store, Media Player, Music, Photos, Camera, Amethyst Music, Banana Code, Writer, Sheets, and the examples",
    "the everyday apps: App Store, Media Player, Music, Photos, Camera, Writer, Sheets",
    "the App Store only - the other apps can be installed from it",
};
/* what each profile leaves out (package names; "" ends the list) */
static const char* const PROFILE_OUT[PROFILE_COUNT][9] = {
    { "" },
    { "amethyst", "code", "" },
    { "mediaplayer", "music", "photos", "camera", "amethyst", "code", "sheets", "writer", "" },
};

const char* builtin_profile_name(int p) { return p >= 0 && p < PROFILE_COUNT ? PROFILE_NAMES[p] : ""; }
const char* builtin_profile_apps(int p) { return p >= 0 && p < PROFILE_COUNT ? PROFILE_APPS[p] : ""; }

static int skipped(const char* line) {
    int fi = fs_find_file(APPS_SKIP);
    fs_file_t* f = fi >= 0 ? fs_get_file(fi) : NULL;
    if (!f || !f->content) return 0;
    for (const char* p = f->content; (p = strstr(p, line)); p++)
        if (p == f->content || p[-1] == '\n') return 1;
    return 0;
}

int builtin_profile_apply(int p) {
    if (p <= PROFILE_FULL || p >= PROFILE_COUNT) return 0;
    int removed = 0;
    for (int k = 0; PROFILE_OUT[p][k][0]; k++) {
        const char* name = PROFILE_OUT[p][k];
        pkg_info_t have;
        char msg[160], line[40];
        ksnprintf(line, sizeof(line), "%s\n", name);
        if (!skipped(line)) {                          /* not put back at the next boots */
            int fi = fs_find_file(APPS_SKIP);
            if (fi < 0) { fs_mkdir_p("/etc"); fi = fs_create(APPS_SKIP); }
            if (fi >= 0) fs_append(fi, line, (uint32_t)strlen(line));
        }
        if (pkg_get(name, &have) != 0) continue;
        if (pkg_remove(name, msg, sizeof(msg)) == 0) removed++;
        else klog("install profile %s: %s stays: %s\n", PROFILE_NAMES[p], name, msg);
    }
    /* the examples: in the App Store (builtin:), not in the home folder */
    if (fs_find_dir("/home/banana/Examples") >= 0) fs_delete("/home/banana/Examples", 1);
#ifndef __x86_64__                                    /* (64-bit: apps/repod, as it starts) */
    char msg[96];
    repo_remove_source("file:///home/banana/Examples", msg, sizeof(msg));
#endif
    klog("install profile %s: %d apps left out (installable from the App Store)\n", PROFILE_NAMES[p], removed);
    return removed;
}

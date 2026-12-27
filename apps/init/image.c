/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The apps that come with the system, put where they are used - before
 * anything is started. They are folders of the image (/system: the live CD
 * or stick, or the installed disk's boot area; tools/mk_sysapps.py), and
 * /apps/NAME is a link to one, its unpack= folder another; their commands
 * and libraries are links as for any app. So the first start of a system,
 * live or installed or updated, has them all at once. On an installed one
 * repod then makes each a folder of its own on the disk (apps/repod/image.c).
 *
 * This looks at them once for each image: STATE is the list they were last
 * linked from, and LINKED the links they had. A newer version from a
 * repository stays, and an app that the user removed stays out (IMAGE_SKIPS).
 * REPAIRS names some that are damaged ("*": all of them): the image's again. */
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "../repod/files.h"
#include "bpk.h"
#include "image.h"
#include "repo.h"

#define STATE   "/var/lib/pkg/image"
#define LINKED  "/var/lib/pkg/image-links"
#define REPAIRS "/etc/builtin-apps-repair"

int sys_swap(const char* neu, const char* at_, const char* old) { return move(at_, old) == 0 && move(neu, at_) == 0 ? 0 : -1; }

/* a power cut between the two steps of take_place (here, or in repod): what
 * went aside is back in its place. At every start */
static void put_back(const tree_t* t, int n) {
    char was[PATHN], p[PATHN];
    int moved;
    do {
        DIR* d = opendir(AT(PKG_DIR));
        moved = 0;
        for (struct dirent* e; d && !moved && (e = readdir(d));) {
            int l = (int)strlen(e->d_name) - 4;
            if (e->d_name[0] != '.' || l < 2 || strcmp(e->d_name + l, ".was")) continue;
            put(p, PKG_DIR "/%.*s", l - 1, e->d_name + 1);
            moved = !kind(p) && move(put(was, PKG_DIR "/%s", e->d_name), p) == 0;
            if (moved) sys_log("%s: put back", p);
        }
        if (d) closedir(d);
    } while (moved);
    for (int i = 0; i < n; i++)
        if (t[i].folder[0] && !kind(t[i].folder) && kind(beside(was, t[i].folder, ".was"))) move(was, t[i].folder);
}

/* its version, when it is no folder an image had */
static int newer(const tree_t* t) {
    char p[PATHN];
    uint32_t len;
    pkg_info_t info;
    if (kind(put(p, PKG_DIR "/%s/.builtin", t->name))) return 0;
    char* mf = slurp(put(p, PKG_DIR "/%s/manifest", t->name), &len);
    memset(&info, 0, sizeof(info));
    if (mf) bpk_manifest(mf, len, &info);
    free(mf);
    return mf && repo_vercmp(info.version, t->version) > 0;
}

/* ── a disk from before (until build 583) ──
 * The kernel unpacked the apps, and wrote what it had put there: one that is
 * not there any more was removed by the user, and stays out. */
static void before(const tree_t* t, int n) {
    static const char* const LISTS[] = { "/etc/builtin-apps", "/etc/image-apps" };
    static const char* const GONE[] = { "/etc/builtin-apps", "/etc/image-apps", "/etc/banana-extras", "/etc/builtin-apps-kernel", "/var/lib/pkg/builtin", "/usr/share/builtin" };
    char p[PATHN], want[40];
    uint32_t len;
    for (int l = 0; l < 3; l++) {
        char* had = slurp(l < 2 ? LISTS[l] : "/etc/banana-extras", &len);
        for (int i = 0; had && i < n; i++) {
            snprintf(want, sizeof(want), "%s=", t[i].name);
            const char* at_ = l < 2 ? had : strcmp(t[i].name, "java") ? NULL : strstr(had, "JAVA.BPK");
            while (l < 2 && at_ && (at_ = strstr(at_, want)) && at_ != had && at_[-1] != '\n') at_++;
            if (at_ && !t[i].opt && !kind(put(p, PKG_DIR "/%s", t[i].name))) names_set(IMAGE_SKIPS, t[i].name, 1);
        }
        free(had);
    }
    for (unsigned i = 0; i < sizeof(GONE) / sizeof(GONE[0]); i++) wipe(GONE[i]);
    /* the examples were in the home folder once: only when nothing else is there */
    static const char* const EX[] = { "gl3test", "glinfo", "gles2", "hello", "languages", "guess", "paint", "clock", "tones", "mandel", "threads",
                                      "webview", "gears", "cltest", "systest", "posixtest", "mousetest", "shelltest" };
    DIR* d = opendir(AT("/home/banana/Examples"));
    struct dirent* e;
    int others = !d;
    while (d && (e = readdir(d))) {
        int known = e->d_name[0] == '.' && (!e->d_name[1] || !strcmp(e->d_name, ".."));
        for (unsigned i = 0; i < sizeof(EX) / sizeof(EX[0]); i++) {
            snprintf(want, sizeof(want), "%s.bpk", EX[i]);
            known |= !strcmp(e->d_name, want);
        }
        others |= !known;
    }
    if (d) closedir(d);
    if (!others) wipe("/home/banana/Examples");
}

/* an app of earlier images whose commands another one has now: gone, or they
 * would stay its (a copy of it on the disk is as an app from elsewhere) */
static void replaced(const tree_t* t, int n) {
    static const char* const BY[][2] = { { "netget", "curl" } };     /* (curl and wget, until build 599) */
    char p[PATHN];
    for (unsigned i = 0; i < sizeof(BY) / sizeof(BY[0]); i++)
        for (int k = 0; k < n; k++)
            if (!strcmp(t[k].name, BY[i][1]) && kind(put(p, PKG_DIR "/%s", BY[i][0])) && wipe(p) == 0) sys_log("%s: %s has its place", BY[i][0], BY[i][1]);
}

/* the links the apps had with the image before, and with this one do not: gone
 * (its app here is this image's; another version has its own) */
static void old_links(const tree_t* t, int n) {
    uint32_t len;
    char *old = slurp(LINKED, &len), *now = slurp(SYS_LINKS, &len), *s;
    for (char* l = old && now ? strtok(old, "\n") : NULL; l; l = strtok(NULL, "\n")) {
        char want[PATHN], to[PATHN];
        const char *app = strtok_r(l, " ", &s), *how = strtok_r(NULL, " ", &s), *link = strtok_r(NULL, " ", &s), *target = strtok_r(NULL, " ", &s);
        if (!app || !how || !target || strstr(now, put(want, " %s /", link)) || !goes_to(link, to) || strcmp(to, target)) continue;
        for (int i = 0; i < n; i++) if (!strcmp(t[i].name, app) && tree_here(&t[i]) == 1) unlink(AT(link));
    }
    free(old);
    if (now) write_file(LINKED, now, len);
    free(now);
}

void image_apps(void) {
    uint32_t len, wlen, rlen;
    char p[PATHN], was[PATHN];
    char* text = slurp(SYS_TREES, &len);
    if (!text) { sys_log("the system's apps cannot be read from " SYS_TREES); return; }
    char *last = slurp(STATE, &wlen), *repair = slurp(REPAIRS, &rlen);
    char* keep = malloc(len + 1);
    if (keep) memcpy(keep, text, len + 1);
    int n, m = 0, linked = 0, kept = 0, out = 0, all = repair && names_have(repair, "*");
    tree_t* t = trees_of(text, &n);
    if (t) put_back(t, n);
    if (last && keep && !repair && wlen == len && !memcmp(last, keep, len)) { free(t); free(keep); free(text); free(last); return; }
    if (t) before(t, n);
    char* skips = slurp(IMAGE_SKIPS, &rlen);
    make_dirs(PKG_DIR);
    for (int i = 0; t && i < n; i++) {
        const tree_t* a = &t[i];
        int is = tree_here(a), named = repair && names_have(repair, a->name), again = all || named;
        if (is < 0 && !named && (a->opt || (skips && names_have(skips, a->name) && !banana_system_component(a->name)))) { out++; continue; }
        if (is == 1 && (!again || tree_linked(a->name))) continue;
        if (is == 0 && !again && newer(a)) { kept++; continue; }
        if (tree_link(a) == 0) linked++;
    }
    /* what the image before had and this one has not, while it was a link only */
    tree_t* o = last ? trees_of(last, &m) : NULL;
    for (int i = 0; o && i < m; i++) {
        const tree_t* now = NULL;
        for (int k = 0; t && k < n; k++) if (!strcmp(t[k].name, o[i].name)) now = &t[k];
        if (!now && tree_linked(o[i].name)) unlink(AT(put(p, PKG_DIR "/%s", o[i].name)));
        if (o[i].folder[0] && (!now || strcmp(now->folder, o[i].folder)) && goes_to(o[i].folder, was) && !strcmp(was, put(p, SYS_UNPACK "/%s", o[i].name)))
            unlink(AT(o[i].folder));
    }
    make_dirs("/var/lib/pkg");
    if (t) { replaced(t, n); tree_links(t, n, NULL); old_links(t, n); }
    /* the CA certificates (ports/openssl), where programs from elsewhere look for them */
    if (kind("/usr/lib/ssl") && !kind("/etc/ssl") && symlink("/usr/lib/ssl", AT("/etc/ssl")) != 0) sys_log("/etc/ssl cannot be made");
    /* the names programs with a resolver of their own look for (Go's); one's own are added to it */
    static const char HOSTS[] = "127.0.0.1\tlocalhost\n::1\tlocalhost ip6-localhost ip6-loopback\n";
    if (!kind("/etc/hosts") && write_file(AT("/etc/hosts"), HOSTS, sizeof(HOSTS) - 1) != 0) sys_log("/etc/hosts cannot be made");
    sync();
    if (keep && t && write_file(STATE, keep, len) == 0) unlink(AT(REPAIRS));
    sys_log("%d apps come with the system: %d linked to its image, %d newer from a repository, %d left out", n, linked, kept, out);
    free(o);
    free(t);
    free(text);
    free(keep);
    free(last);
    free(repair);
    free(skips);
}

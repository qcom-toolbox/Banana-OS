/* SPDX-License-Identifier: GPL-3.0-or-later */
/* What a confined program keeps (kernel/confined.h): its list of paths */
#include "confined.h"
#include "kstring.h"
#include "kheap.h"
#include "fs.h"
#include "../sdk/include/banana_api.h"

/* what every program may do with its own: the null device, its terminal, its
 * descriptors, and in /proc itself and what the machine is */
static const char* const ALWAYS[] = {
    "w/dev/null", "w/dev/zero", "w/dev/full", "r/dev/random", "r/dev/urandom", "w/dev/tty",
    "w/dev/fd", "w/dev/stdin", "w/dev/stdout", "w/dev/stderr",
    "r/proc/self", "r/proc/thread-self", "r/proc/cpuinfo", "r/proc/meminfo", "r/proc/stat", "r/proc/uptime",
    "r/proc/loadavg", "r/proc/version", "r/proc/filesystems", "r/proc/sys/kernel",
    "r/etc/localtime", "r/usr/share/zoneinfo",
};
#define NALWAYS (sizeof(ALWAYS) / sizeof(ALWAYS[0]))

/* ... and what comes with something it keeps (the network: what looking names up reads) */
static const struct { uint32_t keep; const char* rule; } WITH[] = {
    { BANANA_KEEP_GPU, "w/dev/dri" }, { BANANA_KEEP_IPC, "w/dev/shm" },
    { BANANA_KEEP_NET | BANANA_KEEP_UDP, "r/etc/hosts" }, { BANANA_KEEP_NET | BANANA_KEEP_UDP, "r/etc/resolv.conf" },
    { BANANA_KEEP_NET | BANANA_KEEP_UDP, "r/proc/net/pnp" },
};
#define NWITH (sizeof(WITH) / sizeof(WITH[0]))

static uint8_t may_of(char c) { return c == 'r' ? 4 : c == 'x' ? 5 : c == 'w' ? 6 : 0; }

/* an absolute path without "//", "/./", "/../" or a slash at its end, as it is
 * written (no link followed): its length, or 0 */
static uint32_t tidy(const char* p, char* out, uint32_t cap) {
    uint32_t n = 0;
    if (*p != '/') return 0;
    while (*p) {
        while (*p == '/') p++;
        const char* e = p;
        while (*e && *e != '/') e++;
        uint32_t l = (uint32_t)(e - p);
        if (!l || (l == 1 && p[0] == '.')) { p = e; continue; }
        if (l == 2 && p[0] == '.' && p[1] == '.') return 0;
        if (n + l + 2 > cap) return 0;
        out[n++] = '/';
        memcpy(out + n, p, l);
        n += l;
        p = e;
    }
    if (!n) out[n++] = '/';
    out[n] = 0;
    return n;
}

/* where path is once its links are followed, as far as it is there: 0 when that
 * is as it is written */
static uint32_t followed(const char* path, char* out, uint32_t cap) {
    char p[FS_PATH_LEN];
    kstrlcpy(p, path, sizeof(p));
    uint32_t n = (uint32_t)strlen(p), cut = n;
    for (;;) {
        int d = fs_find_dir(p), f = d < 0 ? fs_find_file(p) : -1;
        if (d >= 0) fs_dir_path(d, out, (int)cap);
        else if (f >= 0) fs_file_path(f, out, (int)cap);
        if (d >= 0 || f >= 0) break;
        while (cut && p[cut] != '/') cut--;
        if (!cut) return 0;
        p[cut] = 0;
    }
    uint32_t l = (uint32_t)strlen(out);
    if (l == 1) l = 0;
    if (l + (n - cut) + 1 > cap) return 0;
    memcpy(out + l, path + cut, n - cut + 1);           /* (what is not there yet) */
    l += n - cut;
    return l && strcmp(out, path) ? l : 0;
}

confine_t* confine_ref(confine_t* c) {
    if (c) __sync_add_and_fetch(&c->refs, 1);
    return c;
}

void confine_put(confine_t* c) {
    while (c && !__sync_sub_and_fetch(&c->refs, 1)) {
        confine_t* up = c->up;
        kfree(c);
        c = up;
    }
}

/* adds a rule (its text at t, room for it there): the next free place */
static char* add(confine_t* c, char* t, uint8_t may, const char* path, uint32_t len) {
    memcpy(t, path, len);
    t[len] = 0;
    c->rule[c->n++] = (confine_rule_t){ t, (uint16_t)(len == 1 ? 0 : len), may };
    return t + len + 1;
}

confine_t* confine_new(confine_t* up, uint32_t keep, const char* rules, uint32_t len, int* err) {
    char path[FS_PATH_LEN], real[FS_PATH_LEN];
    uint32_t n = 0, room = 0;
    *err = -22;
    if (len > CONFINE_TEXT || (len && rules[len - 1])) return NULL;
    if (up && up->deep + 1 >= CONFINE_DEEP) { *err = -7; return NULL; }
    /* how much room they take (twice: as written, and where that leads) */
    for (uint32_t i = 0; i < len; i += (uint32_t)strlen(rules + i) + 1) {
        if (!may_of(rules[i]) || !tidy(rules + i + 1, path, sizeof(path))) return NULL;
        if (++n > CONFINE_RULES) { *err = -7; return NULL; }
        room += (uint32_t)strlen(path) + 1 + followed(path, real, sizeof(real)) + 1;
    }
    for (uint32_t i = 0; i < NALWAYS; i++) room += (uint32_t)strlen(ALWAYS[i]);      /* (the letter's place: the NUL's) */
    for (uint32_t i = 0; i < NWITH; i++) room += (uint32_t)strlen(WITH[i].rule);
    uint32_t most = 2 * n + NALWAYS + NWITH;
    confine_t* c = (confine_t*)kzalloc(sizeof(*c) + most * sizeof(confine_rule_t) + room);
    *err = -12;
    if (!c) return NULL;
    char* t = (char*)&c->rule[most];
    char* end = t + room;
    c->refs = 1;
    c->deep = up ? up->deep + 1 : 0;
    c->keep = up ? keep & up->keep : keep;
    for (uint32_t i = 0; i < len; i += (uint32_t)strlen(rules + i) + 1) {
        uint32_t l = tidy(rules + i + 1, path, sizeof(path)), r = followed(path, real, sizeof(real));
        if (t + l + r + 2 > end) { kfree(c); return NULL; }      /* (a link changed meanwhile) */
        t = add(c, t, may_of(rules[i]), path, l);
        /* (both: an app of the system's image is a link into it until it is copied to the disk) */
        if (r) t = add(c, t, may_of(rules[i]), real, r);
    }
    for (uint32_t i = 0; i < NALWAYS; i++) {
        if (t + strlen(ALWAYS[i]) > end) { kfree(c); return NULL; }
        t = add(c, t, may_of(ALWAYS[i][0]), ALWAYS[i] + 1, (uint32_t)strlen(ALWAYS[i] + 1));
    }
    for (uint32_t i = 0; i < NWITH; i++) {
        if (!(c->keep & WITH[i].keep)) continue;
        if (t + strlen(WITH[i].rule) > end) { kfree(c); return NULL; }
        t = add(c, t, may_of(WITH[i].rule[0]), WITH[i].rule + 1, (uint32_t)strlen(WITH[i].rule + 1));
    }
    c->up = up;
    *err = 0;
    return c;
}

int confine_selftest(void) {
    static const char R[] = "r/etc/../etc/passwd";
    static const char A[] = "r/usr/share\0w/home//x/./work/\0x/bin";
    static const char B[] = "r/home/x/work/in\0w/usr/share";
    int err, bad = 0;
#define MUST(x) do { if (!(x)) bad++; } while (0)
    MUST(!confine_new(NULL, 0, R, sizeof(R), &err) && err == -22);
    MUST(!confine_new(NULL, 0, "rfoo", 5, &err) && err == -22);
    MUST(!confine_new(NULL, 0, "q/foo", 6, &err) && err == -22);
    MUST(!confine_new(NULL, 0, "r/foo", 5, &err) && err == -22);     /* (no end) */
    confine_t* a = confine_new(NULL, BANANA_KEEP_NET | BANANA_KEEP_GPU, A, sizeof(A), &err);
    MUST(a && !err);
    if (!a) return bad;
    MUST(confine_path(a, "/usr/share", 4) && confine_path(a, "/usr/share/a/b", 4) && !confine_path(a, "/usr/share/a", 2));
    MUST(!confine_path(a, "/usr/shared", 4) && !confine_path(a, "/usr/shared", 0) && !confine_path(a, "/usr", 4) && confine_path(a, "/usr", 0));
    MUST(confine_path(a, "/", 0) && !confine_path(a, "/", 4) && confine_path(a, "/home", 0) && !confine_path(a, "/home/y", 0));
    MUST(confine_path(a, "/home/x/work/new", 6) && !confine_path(a, "/home/x/work/new", 1) && !confine_path(a, "/home/x/.ssh", 0));
    MUST(confine_path(a, "/bin/ls", 1) && confine_path(a, "/bin/ls", 5) && !confine_path(a, "/bin/ls", 2));
    MUST(confine_path(a, "/dev/null", 6) && confine_path(a, "/proc/self/maps", 4) && !confine_path(a, "/proc/1/maps", 0) && !confine_path(a, "/proc/self/mem", 2));
    MUST(confine_path(a, "/dev/dri/card0", 6) && !confine_path(a, "/dev/shm/x", 0) && !confine_path(a, "/dev/screen", 0));
    MUST(confine_path(a, "/etc/resolv.conf", 4) && !confine_path(a, "/etc/resolv.conf", 2) && !confine_path(a, "/etc/passwd", 0));
    /* more given up: what both have; the rest stays given up */
    confine_t* b = confine_new(a, ~0u, B, sizeof(B), &err);
    MUST(b && !err && b->keep == (BANANA_KEEP_NET | BANANA_KEEP_GPU));
    if (b) {
        MUST(confine_path(b, "/home/x/work/in/a", 4) && !confine_path(b, "/home/x/work/in/a", 2) && !confine_path(b, "/home/x/work/b", 4));
        MUST(confine_path(b, "/usr/share/a", 4) && !confine_path(b, "/usr/share/a", 2) && !confine_path(b, "/bin/ls", 1));
        confine_ref(b);
        confine_put(b);
        confine_put(b);                                  /* (and a with it) */
    } else confine_put(a);
    /* everything, and nothing */
    confine_t* all = confine_new(NULL, 0, "w/", 3, &err);
    MUST(all && confine_path(all, "/", 6) && confine_path(all, "/etc/x", 6) && !confine_path(all, "/etc/x", 1));
    confine_t* none = confine_new(NULL, 0, "", 0, &err);
    MUST(none && !confine_path(none, "/etc/hosts", 0) && !confine_path(none, "/home/x", 0) && confine_path(none, "/dev/zero", 4));
    confine_put(all);
    confine_put(none);
#undef MUST
    return bad;
}

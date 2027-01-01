/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The apps that come with the system put in place, on this computer, in a
 * folder: tools/test_sysapps.py runs it. Two programs:
 *   init ROOT                       apps/init/image.c, as at a start
 *   repod ROOT later | settle | next | builtin NAME | install FILE | remove NAME
 * STEP=n: gone at the n-th change of a name, as in a power cut. */
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "types.h"

size_t kstrlcpy(char* d, const char* s, size_t n) {
    size_t l = strlen(s);
    if (n) { size_t c = l < n - 1 ? l : n - 1; memcpy(d, s, c); d[c] = 0; }
    return l;
}
int ksnprintf(char* b, size_t n, const char* f, ...) {
    va_list ap;
    va_start(ap, f);
    int r = vsnprintf(b, n, f, ap);
    va_end(ap);
    return r;
}
int k_isdigit(int c) { return c >= 48 && c <= 57; }
void* kmalloc(size_t n) { return malloc(n ? n : 1); }
void* krealloc(void* p, size_t n) { return realloc(p, n); }
void  kfree(void* p) { free(p); }

/* each change of a name is a step */
static int g_step, g_stop;
static void step(void) { if (++g_step == g_stop) _exit(42); }
int __real_rename(const char* a, const char* b);
int __real_symlink(const char* a, const char* b);
int __real_unlink(const char* a);
int __real_rmdir(const char* a);
int __wrap_rename(const char* a, const char* b) { step(); return __real_rename(a, b); }
int __wrap_symlink(const char* a, const char* b) { step(); return __real_symlink(a, b); }
int __wrap_unlink(const char* a) { step(); return __real_unlink(a); }
int __wrap_rmdir(const char* a) { step(); return __real_rmdir(a); }

#ifdef INIT_SIDE
#include "../../apps/init/image.h"
#include "../../apps/repod/files.h"
#else
#define sleep(n) ((void)(n))
#include "../../apps/repod/image.c"

void inst_step(void) {}
void repod_apps_lock(void) {}
void repod_apps_unlock(void) {}
void sys_notify(const char* text) { printf("notify %s\n", text); }
void sys_copying(uint32_t done, uint32_t all) { printf("copying %u %u\n", (unsigned)done, (unsigned)all); }
int  sys_driver(const char* name, char* err, int ecap) { (void)name; snprintf(err, (size_t)ecap, "none here"); return -1; }
int  sys_in_ram(void) { return getenv("RAM") != NULL; }
int  sys_swap(const char* neu, const char* at_, const char* old) {
    /* (the kernel's is one step for the programs there are, two for the disk) */
    if (kind(old)) { errno = EEXIST; return -1; }
    return move(at_, old) == 0 && move(neu, at_) == 0 ? 0 : -1;
}
#endif

void sys_log(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    printf("log ");
    vprintf(fmt, ap);
    printf("\n");
    va_end(ap);
}

int main(int argc, char** argv) {
    static char root[4096];
    setvbuf(stdout, NULL, _IONBF, 0);
    if (argc < 2) return 2;
    if (getenv("STEP")) g_stop = atoi(getenv("STEP"));
    /* (the process that copies is this program again, without its environment: in the folder) */
    if (argv[1][0] != '-' && chdir(argv[1]) != 0) return 2;
    if (!getcwd(root, sizeof(root))) return 2;
    inst_root = root;
#ifdef INIT_SIDE
    image_apps();
    return 0;
#else
    char msg[300] = "";
    int rc = 0;
    if (argv[1][0] == '-') return image_main(argc - 1, argv + 1);
    if (argc < 3) return 2;
    inst_recover();
    if (!strcmp(argv[2], "later")) later(NULL);
    else if (!strcmp(argv[2], "settle")) rc = image_settle(msg, sizeof(msg));
    else if (!strcmp(argv[2], "next")) {
        rc = image_next(msg, sizeof(msg));
        later(NULL);                              /* (the start was just before the update: its copies stay) */
    }
    else if (argc < 4) return 2;
    else if (!strcmp(argv[2], "builtin")) rc = image_install(argv[3], msg, sizeof(msg));
    else if (!strcmp(argv[2], "install")) rc = inst_package(argv[3], msg, sizeof(msg));
    else if (!strcmp(argv[2], "remove")) rc = inst_remove(argv[3], msg, sizeof(msg));
    printf("%s\n", msg);
    return rc ? 1 : 0;
#endif
}

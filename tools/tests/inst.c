/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The package installer (apps/repod/inst.c, inflate.c) on this computer, in
 * a folder: tools/test_inst.py runs it.
 *   inst ROOT install FILE | remove NAME | recover      (ROOT: "" is /)
 *   inst - inflate                                       stdin -> stdout
 * STEP=n: gone at the n-th step, as in a power cut. */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "../../apps/repod/files.h"
#include "../../apps/repod/inst.h"
#include "../../apps/repod/inflate.h"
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

static int g_step, g_stop;
void inst_step(void) { if (++g_step == g_stop) _exit(42); }

int sys_swap(const char* neu, const char* at_, const char* old) { return move(at_, old) == 0 && move(neu, at_) == 0 ? 0 : -1; }
int sys_driver(const char* name, char* err, int ecap) {
    printf("driver %s\n", name);
    if (!strcmp(name, "baddrv")) { snprintf(err, (size_t)ecap, "it does not start"); return -1; }
    return 0;
}
int sys_in_ram(void) { return getenv("RAM") != NULL; }
void sys_log(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    printf("log ");
    vprintf(fmt, ap);
    printf("\n");
    va_end(ap);
}

static int in(void* ctx, uint8_t* b, int cap) { (void)ctx; return (int)read(0, b, (size_t)(cap > 777 ? 777 : cap)); }
static int out(void* ctx, const uint8_t* d, uint32_t n) { (void)ctx; return fwrite(d, 1, n, stdout) == n ? 0 : -1; }

int main(int argc, char** argv) {
    char msg[200] = "";
    if (argc > 2 && !strcmp(argv[2], "inflate")) return inflate_raw(in, out, NULL) ? 1 : 0;
    if (argc < 3) return 2;
    if (getenv("STEP")) g_stop = atoi(getenv("STEP"));
    setvbuf(stdout, NULL, _IONBF, 0);
    inst_root = argv[1];
    int rc = 0;
    if (!strcmp(argv[2], "recover")) inst_recover();
    else rc = !strcmp(argv[2], "install") ? inst_package(argv[3], msg, sizeof(msg)) : inst_remove(argv[3], msg, sizeof(msg));
    printf("rc %d steps %d\n%s\n", rc, g_step, msg);
    return rc ? 1 : 0;
}

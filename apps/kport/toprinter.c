/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "toprinter.h"
#include <banana.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int print_there(void) { return !access("/apps/printgui", X_OK); }

const char* print_temp(void) {
    static char p[32];
    strcpy(p, "/tmp/print-XXXXXX");
    int f = mkstemp(p);
    if (f < 0) return NULL;
    close(f);
    return p;
}

int print_start(const char* title, const char* path, int once, char* err, int cap) {
    char* a[6];
    int n = 0;
    a[n++] = (char*)"printgui";
    if (once) a[n++] = (char*)"-r";
    if (title) { a[n++] = (char*)"-t"; a[n++] = (char*)title; }
    a[n++] = (char*)path;
    if (cap > 0) *err = 0;
    int bad = __banana->app_run("printgui", n, a, err, cap) < 0;
    if (bad && once) unlink(path);
    return bad ? -1 : 0;
}

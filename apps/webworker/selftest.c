/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * webworker --selftest: the engine's offline checks (web/framework_test.c) in
 * the program that shows the pages, on the libraries and pages that come with
 * its package. `selftest browser` runs it on the 64-bit system, whose kernel
 * has no HTML, CSS or script code of its own.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../web/framework_test.h"
#include "../../web/framework_fixtures.h"
#include "../../web/framework_files.h"

int worker_selftest(void);

/* each file read once: the checks keep pointers into it */
int framework_fixture(const char* url, const char** text, uint32_t* len, const char** type) {
    static struct { const char* file; char* text; uint32_t len; } had[32];
    const char* file = framework_file(url, type);
    if (!file) return 0;
    unsigned i = 0;
    while (i < sizeof(had) / sizeof(had[0]) && had[i].file && strcmp(had[i].file, file)) i++;
    if (i == sizeof(had) / sizeof(had[0])) return 0;
    if (!had[i].file) {
        char path[160];
        snprintf(path, sizeof(path), "%s/%s", FRAMEWORK_DIR, file);
        FILE* f = fopen(path, "rb");
        if (!f) { printf("webworker: no %s\n", path); return 0; }
        long n = -1;
        if (!fseek(f, 0, SEEK_END)) n = ftell(f);
        rewind(f);
        char* b = n >= 0 && n < (8 << 20) ? malloc((size_t)n + 1) : NULL;
        if (!b || fread(b, 1, (size_t)n, f) != (size_t)n) {
            printf("webworker: cannot read %s\n", path);
            free(b);
            fclose(f);
            return 0;
        }
        fclose(f);
        b[n] = 0;
        had[i].file = file;
        had[i].text = b;
        had[i].len = (uint32_t)n;
    }
    *text = had[i].text;
    *len = had[i].len;
    return 1;
}

static int g_ok, g_failed;

static void report(const char* name, int ok, const char* note) {
    printf("  %s  %s%s%s\n", ok ? "ok  " : "FAIL", name, note && *note ? " - " : "", note ? note : "");
    fflush(stdout);
    if (ok) g_ok++; else g_failed++;
}

int worker_selftest(void) {
    framework_tests_run(report);
    printf("webworker: %d passed, %d failed\n", g_ok, g_failed);
    return g_failed ? 1 : g_ok ? 0 : 2;
}

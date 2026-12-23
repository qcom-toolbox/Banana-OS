/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef FRAMEWORK_FILES_H
#define FRAMEWORK_FILES_H
/*
 * The pages of about:frameworks as files: on the 64-bit system they come with
 * the web worker's package (apps/webworker/Makefile, DATA), whose --selftest
 * loads them, and the browser's tabs show them from there. The 32-bit kernel
 * has them inside (kernel/frameworkbin.asm, web/framework_fixtures.c).
 */
#define FRAMEWORK_DIR "/apps/webworker"

/* the file's name in FRAMEWORK_DIR, NULL if no such page; its type */
static inline const char* framework_file(const char* url, const char** type) {
    static const struct { const char *url, *file, *type; } F[] = {
        { "", "react.html", "text/html" },
        { "/", "react.html", "text/html" },
        { "/vue", "vue.html", "text/html" },
        { "/alpine", "alpine.html", "text/html" },
        { "/licenses", "licenses.html", "text/html" },
        { "/react.js", "react.js", "application/javascript" },
        { "/react-dom.js", "react-dom.js", "application/javascript" },
        { "/vue.js", "vue.js", "application/javascript" },
        { "/alpine.js", "alpine.js", "application/javascript" },
        { "/tailwind.css", "tailwind.css", "text/css" },
        { "/tests/mutations", "mutation_observer.html", "text/html" },
        { "/tests/mutations-async", "mutation_observer_async.html", "text/html" },
        { "/tests/mutations-limits", "mutation_observer_limits.html", "text/html" },
        { "/astro", "index.html", "text/html" },
        { "/astro/", "index.html", "text/html" },
        { "/astro/index.html", "index.html", "text/html" },
        { "/astro/_astro/Counter.B955c7t-.js", "Counter.B955c7t-.js", "application/javascript" },
        { "/astro/_astro/client.CCCce9oZ.js", "client.CCCce9oZ.js", "application/javascript" },
        { "/astro/_astro/hooks.module.CE5GZLJD.js", "hooks.module.CE5GZLJD.js", "application/javascript" },
        { "/astro/_astro/preact.module.BYSHj7yn.js", "preact.module.BYSHj7yn.js", "application/javascript" },
        { "/astro/_astro/signals.module.BUJf7v_P.js", "signals.module.BUJf7v_P.js", "application/javascript" },
    };
    static const char base[] = "about:frameworks";
    if (strncmp(url, base, sizeof(base) - 1) != 0) return 0;
    for (unsigned i = 0; i < sizeof(F) / sizeof(F[0]); i++)
        if (!strcmp(url + sizeof(base) - 1, F[i].url)) { *type = F[i].type; return F[i].file; }
    return 0;
}
#endif

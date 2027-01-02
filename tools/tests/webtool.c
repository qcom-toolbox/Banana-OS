/* SPDX-License-Identifier: GPL-3.0-or-later */
/* One web view, or a browser's tab, driven from the command line: what
 * tools/test_webhost_vm.py runs. Its words, one after the other:
 *   tab | view            opens one (400 x 300)
 *   load URL, html TEXT   -> what the call says
 *   title TEXT            waits for that title (20 s): "title TEXT 123 ms", or "no title: ..."
 *   eval JS               -> "eval RC TEXT 123 ms" (a view only)
 *   px                    -> "px N": how many pixels are not white
 *   state                 -> a tab's: "state LOADING ERROR STATUS"
 *   where                 -> "where URL"
 *   again                 loads it again (web_go 0)
 *   sleep MS, say TEXT, touch FILE, close */
#include <banana.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#define W 400
#define H 300
static unsigned int g_px[W * H];
static char g_text[65536], g_title[512], g_url[8192];

int main(int argc, char** argv) {
    const banana_api_t* b = banana_api();
    int v = -1, tab = 0;
    setvbuf(stdout, NULL, _IONBF, 0);
    for (int i = 1; i < argc; i++) {
        const char *w = argv[i], *a = i + 1 < argc ? argv[i + 1] : "";
        unsigned t0 = b->ticks_ms();
        if (!strcmp(w, "view")) { v = b->web_open(W, H); tab = 0; printf("view %s\n", v < 0 ? "none" : "open"); }
        else if (!strcmp(w, "tab")) {
            int wh[2] = { W, H };
            v = b->web_ctl(0, BANANA_WEBCTL_OPEN, wh, sizeof(wh), NULL, 0);
            tab = 1;
            if (v >= 0) b->web_ctl(v, BANANA_WEBCTL_SHOW, "1", 1, NULL, 0);
            printf("tab %s\n", v < 0 ? "none" : "open");
        }
        else if (!strcmp(w, "load")) { printf("load %d\n", b->web_load(v, a)); i++; }
        else if (!strcmp(w, "html")) { printf("html %d\n", b->web_load_html(v, a, NULL)); i++; }
        else if (!strcmp(w, "title")) {
            int ok = 0;
            while (!ok && b->ticks_ms() - t0 < 20000) {
                b->web_poll(v);
                g_title[0] = 0;
                int loading = b->web_info(v, g_title, sizeof(g_title), g_url, sizeof(g_url));
                ok = !loading && !strcmp(g_title, a);
                if (!ok) b->sleep_ms(10);
            }
            printf(ok ? "title %s %u ms\n" : "no title: %s %u ms\n", g_title, b->ticks_ms() - t0);
            i++;
        }
        else if (!strcmp(w, "eval")) {
            g_text[0] = 0;
            int rc = b->web_eval(v, a, g_text, sizeof(g_text));
            printf("eval %d %.300s %u ms\n", rc, g_text, b->ticks_ms() - t0);
            i++;
        }
        else if (!strcmp(w, "px")) {
            int n = 0;
            while (!n && b->ticks_ms() - t0 < 5000) {      /* (its picture comes a moment after its title) */
                b->web_poll(v);
                for (int k = 0; k < W * H; k++) g_px[k] = 0xFFFFFF;
                b->web_draw(v, g_px, W, 0, 0, W, H);
                for (int k = 0; k < W * H; k++) n += (g_px[k] & 0xFFFFFF) != 0xFFFFFF;
                if (!n) b->sleep_ms(20);
            }
            printf("px %d\n", n);
        }
        else if (!strcmp(w, "state") && tab) {
            banana_webstate_t st;
            int rc = b->web_ctl(v, BANANA_WEBCTL_STATE, NULL, 0, &st, sizeof(st));
            if (rc) printf("state: %d\n", rc); else printf("state %d %d %s %u ms\n", st.loading, st.status_err, st.status, b->ticks_ms() - t0);
        }
        else if (!strcmp(w, "where")) { g_url[0] = 0; b->web_info(v, NULL, 0, g_url, sizeof(g_url)); printf("where %s\n", g_url); }
        else if (!strcmp(w, "again")) b->web_go(v, 0);
        else if (!strcmp(w, "sleep")) { b->sleep_ms(atoi(a)); i++; }
        else if (!strcmp(w, "until")) { while (access(a, F_OK) != 0 && b->ticks_ms() - t0 < 60000) b->sleep_ms(50); i++; }      /* (a file is there) */
        else if (!strcmp(w, "say")) { printf("%s\n", a); i++; }
        else if (!strcmp(w, "touch")) { FILE* f = fopen(a, "w"); if (f) fclose(f); i++; }
        else if (!strcmp(w, "close")) { b->web_close(v); v = -1; }
        else { printf("webtool: %s?\n", w); return 2; }
    }
    return 0;
}

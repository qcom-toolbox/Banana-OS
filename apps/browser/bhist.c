/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The pages the Browser showed (what its address bar suggests while you
 * type): kernel/bhistory.c's, in the app - kept in ~/.config/browser-history
 * (the same file, the same lines: hits TAB url TAB title). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include "bhist.h"

#define BH_MAX 120

typedef struct {
    char     url[BH_URL];
    char     title[BH_TITLE];
    unsigned hits, seq;             /* how often, and when last (a counter) */
} visit_t;

static visit_t g_v[BH_MAX];
static int g_n, g_loaded;
static unsigned g_seq;

static void path(char* out, int cap, int dir) {
    const char* home = getenv("HOME");
    snprintf(out, (size_t)cap, "%s/.config%s", home && home[0] ? home : "/home/banana", dir ? "" : "/browser-history");
}

static void save(void) {
    char p[512];
    path(p, sizeof(p), 1);
    mkdir(p, 0755);
    path(p, sizeof(p), 0);
    FILE* f = fopen(p, "w");
    if (!f) return;
    for (int i = 0; i < g_n; i++) fprintf(f, "%u\t%s\t%s\n", g_v[i].hits, g_v[i].url, g_v[i].title);
    fclose(f);
}

static void load(void) {
    if (g_loaded) return;
    g_loaded = 1;
    char p[512];
    path(p, sizeof(p), 0);
    FILE* f = fopen(p, "r");
    if (!f) return;
    char line[BH_URL + BH_TITLE + 32];
    while (g_n < BH_MAX && fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = 0;
        char* t1 = strchr(line, '\t');
        char* t2 = t1 ? strchr(t1 + 1, '\t') : NULL;
        if (!t2) continue;
        *t1 = *t2 = 0;
        visit_t* v = &g_v[g_n++];
        v->hits = (unsigned)strtoul(line, NULL, 10);
        snprintf(v->url, sizeof(v->url), "%s", t1 + 1);
        snprintf(v->title, sizeof(v->title), "%s", t2 + 1);
        v->seq = ++g_seq;
    }
    fclose(f);
}

void bh_visit(const char* url, const char* title) {
    if (strncasecmp(url, "http://", 7) && strncasecmp(url, "https://", 8) && strncasecmp(url, "file://", 7)) return;
    if (strlen(url) >= BH_URL) return;
    load();
    int i = 0;
    for (; i < g_n; i++) if (!strcmp(g_v[i].url, url)) break;
    if (i == g_n) {
        if (g_n == BH_MAX) {                      /* full: the one least used, longest ago, goes */
            int worst = 0;
            for (int k = 1; k < g_n; k++)
                if (g_v[k].hits < g_v[worst].hits || (g_v[k].hits == g_v[worst].hits && g_v[k].seq < g_v[worst].seq)) worst = k;
            i = worst;
        } else g_n++;
        memset(&g_v[i], 0, sizeof(g_v[i]));
        snprintf(g_v[i].url, sizeof(g_v[i].url), "%s", url);
    }
    g_v[i].hits++;
    g_v[i].seq = ++g_seq;
    for (const char* p = title; p && *p; p++)        /* (one line in the file) */
        if (*p == '\t' || *p == '\n') { title = NULL; break; }
    if (title && title[0]) snprintf(g_v[i].title, sizeof(g_v[i].title), "%s", title);
    save();
}

static int has(const char* s, const char* q, int qn) {
    for (; *s; s++) if (!strncasecmp(s, q, (size_t)qn)) return 1;
    return 0;
}

int bh_match(const char* q, int* out, int max) {
    load();
    int qn = (int)strlen(q), n = 0;
    if (!qn) return 0;
    for (int i = 0; i < g_n; i++) {
        const char* u = g_v[i].url;
        const char* bare = strstr(u, "://") ? strstr(u, "://") + 3 : u;
        if (strncasecmp(bare, "www.", 4) == 0) bare += 4;
        int score;
        if (!strncasecmp(bare, q, (size_t)qn) || !strncasecmp(u, q, (size_t)qn)) score = 3;     /* starts with it */
        else if (has(u, q, qn)) score = 2;
        else if (has(g_v[i].title, q, qn)) score = 1;
        else continue;
        /* in order: score, then visits, then how recent */
        int at = n;
        while (at > 0) {
            visit_t* o = &g_v[out[at - 1] & 0xFFFF];
            int os = out[at - 1] >> 16;
            if (os > score || (os == score && (o->hits > g_v[i].hits || (o->hits == g_v[i].hits && o->seq > g_v[i].seq)))) break;
            at--;
        }
        if (at >= max) continue;
        if (n < max) n++;
        for (int k = n - 1; k > at; k--) out[k] = out[k - 1];
        out[at] = score << 16 | i;
    }
    for (int k = 0; k < n; k++) out[k] &= 0xFFFF;
    return n;
}

const char* bh_url(int i)   { return i >= 0 && i < g_n ? g_v[i].url : ""; }
const char* bh_title(int i) { return i >= 0 && i < g_n ? g_v[i].title : ""; }

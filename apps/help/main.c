/* SPDX-License-Identifier: GPL-3.0-or-later */
/* help, man and apropos: the pages of the system's commands
 * (shell/help_pages.h), which the kernel showed before.
 *
 *   help                 the commands by topic, and how to get more
 *   help <command>       its page (also: man <command>, <command> --help)
 *   help <topic>         a topic's commands, a line each (files, network...)
 *   help -k <word>       commands whose name or text has the word (apropos)
 *   help -a              every command, a line each (page by page on a terminal) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>
#include "../../shell/help_pages.h"

#define YELLOW "93"
#define GREEN  "92"
#define CYAN   "96"
#define GREY   "90"
#define WHITE  "97"
#define PLAIN  ""

static int g_color, g_cols = 80, g_rows = 24;

static void put(const char* col, const char* s) {
    if (g_color && *col) printf("\x1b[%sm%s\x1b[0m", col, s);
    else fputs(s, stdout);
}
static void line(const char* col, const char* s) { put(col, s); putchar('\n'); }
static void heading(const char* s) { line(YELLOW, s); }

/* text wrapped to the screen, every line indented by indent spaces */
static void wrapped(const char* p, int indent, const char* col) {
    int width = g_cols - 1 - indent;
    char b[160];
    while (*p) {
        while (*p == ' ') p++;
        if (!*p) break;
        int n = 0, space = -1;
        while (p[n] && p[n] != '\n' && n < width) { if (p[n] == ' ') space = n; n++; }
        int take = p[n] && p[n] != '\n' && p[n] != ' ' && space > 0 ? space : n;
        snprintf(b, sizeof(b), "%*s%.*s", indent, "", take, p);
        line(col, b);
        p += take;
        if (*p == '\n') p++;
    }
}

static const page_t* find_page(const char* name) {
    for (int i = 0; i < NPAGES; i++) if (!strcmp(PAGES[i].name, name)) return &PAGES[i];
    return NULL;
}
static const topic_t* find_topic(const char* key) {
    for (int i = 0; i < NTOPICS; i++) if (!strcmp(TOPICS[i].key, key)) return &TOPICS[i];
    return NULL;
}

/* the installed system: / is its disk's */
static int installed(void) {
    static int r = -1;
    if (r >= 0) return r;
    r = 0;
    FILE* f = fopen("/proc/mounts", "r");
    char dev[128], dir[128], type[32];
    while (f && fscanf(f, "%127s %127s %31s%*[^\n]", dev, dir, type) == 3) if (!strcmp(dir, "/")) r = !strcmp(type, "ext4");
    if (f) fclose(f);
    return r;
}

/* the live CD's own commands are not listed on an installed system */
static int shown(const page_t* p) {
    return !installed() || (strcmp(p->name, "install") && strcmp(p->name, "installer") && strcmp(p->name, "update") && strcmp(p->name, "repair"));
}

/* "  name           brief" */
static void brief_line(const page_t* p) {
    char b[64];
    int room = g_cols - 17;
    snprintf(b, sizeof(b), "  %-13s ", p->name);
    put(GREEN, b);
    if ((int)strlen(p->brief) > room) printf("%.*s...\n", room - 3, p->brief);
    else puts(p->brief);
}

/* the next line of *s, up to an end character; "" at the end */
static void cut(const char** s, char* out, size_t cap, const char* ends) {
    size_t n = strcspn(*s, ends);
    snprintf(out, cap, "%.*s", (int)n, *s);
    *s += n;
}

static void show_page(const page_t* p) {
    char a[64], b[200];
    heading("NAME");
    printf("    %s - %s\n", p->name, p->brief);
    heading("SYNOPSIS");
    wrapped(p->synopsis, 4, GREEN);
    if (p->desc) { heading("DESCRIPTION"); wrapped(p->desc, 4, PLAIN); }
    if (p->opts) {
        heading("OPTIONS");
        for (const char* s = p->opts; *s;) {
            cut(&s, a, sizeof(a), "|\n");
            if (*s == '|') s++;
            cut(&s, b, sizeof(b), "\n");
            if (*s) s++;
            char o[80];
            snprintf(o, sizeof(o), "    %-14s ", a);
            put(CYAN, o);
            puts(b);
        }
    }
    if (p->examples) {
        heading("EXAMPLES");
        for (const char* s = p->examples; *s;) {
            cut(&s, b, sizeof(b), "\n");
            if (*s) s++;
            put(GREY, "    $ ");
            line(WHITE, b);
        }
    }
    const topic_t* t = find_topic(p->topic);
    if (p->see || t) {
        heading("SEE ALSO");
        printf("    %s%shelp %s\n", p->see ? p->see : "", p->see ? "; " : "", t ? t->key : "");
    }
}

static void overview(void) {
    line(YELLOW, "Banana OS 0.6 - the commands, by topic");
    for (int t = 0; t < NTOPICS; t++) {
        char b[48];
        snprintf(b, sizeof(b), "%-9s", TOPICS[t].key);
        put(CYAN, b);
        int x = 9;
        for (int i = 0; i < NPAGES; i++) {
            const page_t* p = &PAGES[i];
            if (strcmp(p->topic, TOPICS[t].key) || !shown(p)) continue;
            int l = (int)strlen(p->name) + 1;
            if (x + l >= g_cols - 1) { printf("\n         "); x = 9; }
            printf(" %s", p->name);
            x += l;
        }
        putchar('\n');
    }
    putchar('\n');
    line(GREY, "  help <command>   a command's page (also: man <command>, <command> --help)");
    line(GREY, "  help <topic>     a topic's commands with a line each (help files, help network...)");
    line(GREY, "  help -k <word>   search the commands;  help -a: all of them, a line each");
}

static int apropos(const char* w) {
    int n = 0;
    for (int i = 0; i < NPAGES; i++) {
        const page_t* p = &PAGES[i];
        if (!shown(p)) continue;
        if (!strcasestr(p->name, w) && !strcasestr(p->brief, w) && !(p->desc && strcasestr(p->desc, w)) && !strcasestr(p->synopsis, w)) continue;
        brief_line(p);
        n++;
    }
    if (!n) printf("apropos: nothing about %s\n", w);
    return !n;
}

/* 1: go on; 0: stop */
static int more(void) {
    struct termios old, raw;
    char c = 'q';
    fputs(g_color ? "\x1b[7m-- more: any key, q to stop --\x1b[0m" : "-- more: any key, q to stop --", stdout);
    fflush(stdout);
    if (tcgetattr(0, &old) != 0) return 1;
    raw = old;
    raw.c_lflag &= ~(tcflag_t)(ICANON | ECHO | ISIG);
    raw.c_cc[VMIN] = 1;
    raw.c_cc[VTIME] = 0;
    tcsetattr(0, TCSANOW, &raw);
    if (read(0, &c, 1) != 1) c = 'q';
    tcsetattr(0, TCSANOW, &old);
    putchar('\n');
    return c != 'q' && c != 'Q' && c != 3 && c != 4;
}

static void all_commands(void) {
    int pager = isatty(0) && isatty(1), room = g_rows - 2, row = 0;
    for (int t = 0; t < NTOPICS; t++) {
        if (pager && row && row + 2 > room) { if (!more()) return; row = 0; }
        heading(TOPICS[t].title);
        row++;
        for (int i = 0; i < NPAGES; i++) {
            if (strcmp(PAGES[i].topic, TOPICS[t].key) || !shown(&PAGES[i])) continue;
            if (pager && row >= room) { if (!more()) return; row = 0; }
            brief_line(&PAGES[i]);
            row++;
        }
    }
}

/* letters to change to get from a to b (two swapped count one) */
static int distance(const char* a, const char* b) {
    int la = (int)strlen(a), lb = (int)strlen(b), d[26][26];
    if (la > 24 || lb > 24) return 99;
    for (int i = 0; i <= la; i++) d[i][0] = i;
    for (int j = 0; j <= lb; j++) d[0][j] = j;
    for (int i = 1; i <= la; i++)
        for (int j = 1; j <= lb; j++) {
            int v = d[i - 1][j - 1] + (a[i - 1] != b[j - 1]);
            if (d[i - 1][j] + 1 < v) v = d[i - 1][j] + 1;
            if (d[i][j - 1] + 1 < v) v = d[i][j - 1] + 1;
            if (i > 1 && j > 1 && a[i - 1] == b[j - 2] && a[i - 2] == b[j - 1] && d[i - 2][j - 2] + 1 < v) v = d[i - 2][j - 2] + 1;
            d[i][j] = v;
        }
    return d[la][lb];
}

static void suggest(const char* w) {
    int n = 0;
    for (int dd = 1; dd <= (strlen(w) <= 3 ? 1 : 2); dd++)
        for (int i = 0; i < NPAGES && n < 3; i++) {
            if (!shown(&PAGES[i]) || distance(w, PAGES[i].name) != dd) continue;
            if (n++) printf(", "); else put(YELLOW, "Did you mean: ");
            put(GREEN, PAGES[i].name);
        }
    if (n) putchar('\n');
}

int main(int argc, char** argv) {
    const char* me = strrchr(argv[0], '/');
    me = me ? me + 1 : argv[0];
    struct winsize ws;
    if (isatty(1)) {
        g_color = !getenv("NO_COLOR");
        if (ioctl(1, TIOCGWINSZ, &ws) == 0 && ws.ws_col) { g_cols = ws.ws_col; g_rows = ws.ws_row; }
        if (g_cols < 40) g_cols = 40;
        if (g_cols > 132) g_cols = 132;
    }
    int man = !strcmp(me, "man");
    if (!strcmp(me, "apropos") || (argc > 1 && !strcmp(argv[1], "-k"))) {
        const char* w = !strcmp(me, "apropos") ? argv[1] : argc > 2 ? argv[2] : NULL;
        if (!w || !*w) { fprintf(stderr, "usage: apropos <word>   (or help -k <word>)\n"); return 2; }
        return apropos(w);
    }
    if (argc < 2) {
        if (man) { fprintf(stderr, "What manual page do you want? (man <command>; help lists them)\n"); return 1; }
        overview();
        return 0;
    }
    const char* a = argv[argc > 2 && man ? 2 : 1];      /* (man 1 ls: the section goes) */
    if (!man) {
        const topic_t* t = find_topic(a);
        if (!strcmp(a, "-a") || !strcmp(a, "all")) { all_commands(); return 0; }
        if (t) {
            heading(t->title);
            for (int i = 0; i < NPAGES; i++) if (!strcmp(PAGES[i].topic, a) && shown(&PAGES[i])) brief_line(&PAGES[i]);
            return 0;
        }
    }
    const page_t* p = find_page(a);
    if (p) { show_page(p); return 0; }
    printf(man ? "No manual entry for %s\n" : "help: no command or topic called %s\n", a);
    suggest(a);
    return 1;
}

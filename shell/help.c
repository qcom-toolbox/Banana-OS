/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "help.h"
#include "../gui/terminal.h"
#include "../drivers/keyboard.h"
#include "../kernel/kstring.h"
#include "../kernel/kheap.h"
#include "../kernel/sysinfo.h"
#include "../kernel/task.h"
#include "../kernel/tty.h"
#include "../gui/gui.h"

#ifdef __x86_64__
/* The pages are a program's (apps/help: /bin/help, man, apropos). Here, for
 * the kernel's rescue shell: the names of its commands */
static const char* const* g_known;
void help_set_known(const char* const* names) { g_known = names; }
int  help_show_page(const char* cmd) { (void)cmd; return 0; }
void help_suggest(const char* word) { (void)word; }
void help_man(const char* args) { help_command(args); }
void help_apropos(const char* args) { help_command(args); }
void help_command(const char* args) {
    (void)args;
    terminal_writeln("The commands of the built-in shell (their pages: `help` in bash). repair: the system's apps back.");
    int x = 0;
    for (int i = 0; g_known && g_known[i]; i++) {
        int l = (int)strlen(g_known[i]) + 1;
        if (x + l > 78) { terminal_putchar('\n'); x = 0; }
        terminal_write(g_known[i]);
        terminal_putchar(' ');
        x += l;
    }
    terminal_putchar('\n');
}
#else
#include "help_pages.h"

static const char* const* g_known;

void help_set_known(const char* const* names) { g_known = names; }

/* ── output ───────────────────────────────────────────────────────────── */

static int cols(void) {
    const uint32_t* ch;
    const uint8_t* co;
    int w = 80, h = 25, stride = 80;
    terminal_vt_get_buffer(terminal_vt_get_active(), &ch, &co, &w, &h, &stride);
    if (w < 40) w = 40;
    if (w > 132) w = 132;
    return w;
}

static void color_line(const char* s, uint8_t fg) {
    terminal_write_color(s, fg, VGA_COLOR_BLACK);
    terminal_putchar('\n');
}

/* text wrapped to the screen, every line indented by indent spaces */
static void wrapped(const char* text, int indent, uint8_t fg) {
    int width = cols() - 1 - indent;
    if (width < 20) width = 20;
    char line[160];
    const char* p = text;
    while (*p) {
        while (*p == ' ') p++;
        if (!*p) break;
        int n = 0, last_space = -1;
        const char* q = p;
        while (*q && *q != '\n' && n < width) {
            if (*q == ' ') last_space = n;
            n++;
            q++;
        }
        int take = n;
        if (*q && *q != '\n' && last_space > 0) take = last_space;
        int k = 0;
        for (; k < indent && k < (int)sizeof(line) - 1; k++) line[k] = ' ';
        for (int i = 0; i < take && k < (int)sizeof(line) - 1; i++) line[k++] = p[i];
        line[k] = 0;
        color_line(line, fg);
        p += take;
        if (*p == '\n') p++;
    }
}

static const page_t* find_page(const char* name) {
    for (int i = 0; i < NPAGES; i++) if (strcmp(PAGES[i].name, name) == 0) return &PAGES[i];
    return NULL;
}

static const topic_t* find_topic(const char* key) {
    for (int i = 0; i < NTOPICS; i++)
        if (strcmp(TOPICS[i].key, key) == 0) return &TOPICS[i];
    return NULL;
}

/* commands of the live CD only are not shown on an installed system */
static int shown(const page_t* p) {
    if (sysinfo_live_boot()) return 1;
    return strcmp(p->name, "install") && strcmp(p->name, "installer") && strcmp(p->name, "update") &&
           strcmp(p->name, "repair");
}

/* "  name           brief" */
static void brief_line(const page_t* p) {
    char b[160];
    ksnprintf(b, sizeof(b), "  %-13s ", p->name);
    terminal_write_color(b, VGA_COLOR_LIGHT_GREEN, VGA_COLOR_BLACK);
    int room = cols() - 17;
    char d[140];
    kstrlcpy(d, p->brief, sizeof(d));
    if (room > 10 && (int)strlen(d) > room) { d[room - 3] = '.'; d[room - 2] = '.'; d[room - 1] = 0; }
    terminal_writeln(d);
}

static void heading(const char* s) { color_line(s, VGA_COLOR_YELLOW); }

static void show_page(const page_t* p) {
    heading("NAME");
    char b[200];
    ksnprintf(b, sizeof(b), "    %s - %s", p->name, p->brief);
    terminal_writeln(b);
    heading("SYNOPSIS");
    wrapped(p->synopsis, 4, VGA_COLOR_LIGHT_GREEN);
    if (p->desc) { heading("DESCRIPTION"); wrapped(p->desc, 4, VGA_COLOR_LIGHT_GREY); }
    if (p->opts) {
        heading("OPTIONS");
        const char* s = p->opts;
        while (*s) {
            char opt[48], what[140];
            int n = 0;
            while (*s && *s != '|' && *s != '\n' && n < (int)sizeof(opt) - 1) opt[n++] = *s++;
            opt[n] = 0;
            n = 0;
            if (*s == '|') s++;
            while (*s && *s != '\n' && n < (int)sizeof(what) - 1) what[n++] = *s++;
            what[n] = 0;
            if (*s == '\n') s++;
            ksnprintf(b, sizeof(b), "    %-14s ", opt);
            terminal_write_color(b, VGA_COLOR_LIGHT_CYAN, VGA_COLOR_BLACK);
            terminal_writeln(what);
        }
    }
    if (p->examples) {
        heading("EXAMPLES");
        const char* s = p->examples;
        while (*s) {
            char ex[160];
            int n = 0;
            while (*s && *s != '\n' && n < (int)sizeof(ex) - 1) ex[n++] = *s++;
            ex[n] = 0;
            if (*s == '\n') s++;
            terminal_write("    ");
            terminal_write_color("$ ", VGA_COLOR_DARK_GREY, VGA_COLOR_BLACK);
            color_line(ex, VGA_COLOR_WHITE);
        }
    }
    const topic_t* t = find_topic(p->topic);
    if (p->see || t) {
        heading("SEE ALSO");
        ksnprintf(b, sizeof(b), "    %s%shelp %s", p->see ? p->see : "", p->see ? "; " : "", t ? t->key : "");
        terminal_writeln(b);
    }
}

int help_show_page(const char* cmd) {
    const page_t* p = find_page(cmd);
    if (!p) return 0;
    show_page(p);
    return 1;
}

static void overview(void) {
    color_line("Banana OS 0.6 - the commands, by topic", VGA_COLOR_YELLOW);
    int width = cols();
    for (int t = 0; t < NTOPICS; t++) {
        char b[48];
        ksnprintf(b, sizeof(b), "%-9s", TOPICS[t].key);
        terminal_write_color(b, VGA_COLOR_LIGHT_CYAN, VGA_COLOR_BLACK);
        int x = 9;
        for (int i = 0; i < NPAGES; i++) {
            const page_t* p = &PAGES[i];
            if (strcmp(p->topic, TOPICS[t].key) || !shown(p)) continue;
            int l = (int)strlen(p->name) + 1;
            if (x + l >= width - 1) { terminal_putchar('\n'); terminal_write("         "); x = 9; }
            terminal_write(" ");
            terminal_write(p->name);
            x += l;
        }
        terminal_putchar('\n');
    }
    terminal_putchar('\n');
    color_line("  help <command>   a command's page (also: man <command>, <command> --help)", VGA_COLOR_DARK_GREY);
    color_line("  help <topic>     a topic's commands with a line each (help files, help network...)", VGA_COLOR_DARK_GREY);
    color_line("  help -k <word>   search the commands;  help -a: all of them, a line each", VGA_COLOR_DARK_GREY);
    color_line("  Shell: cmd > file, cmd >> file, cmd1; cmd2, cmd1 && cmd2, $VAR, !!", VGA_COLOR_DARK_GREY);
}

static void topic_list(const topic_t* t) {
    heading(t->title);
    for (int i = 0; i < NPAGES; i++)
        if (strcmp(PAGES[i].topic, t->key) == 0 && shown(&PAGES[i])) brief_line(&PAGES[i]);
}

/* case-insensitive substring */
static int has_word(const char* hay, const char* w) {
    if (!hay) return 0;
    int wl = (int)strlen(w);
    for (const char* h = hay; *h; h++) {
        int k = 0;
        while (k < wl && h[k]) {
            char a = h[k], b = w[k];
            if (a >= 'A' && a <= 'Z') a = (char)(a + 32);
            if (b >= 'A' && b <= 'Z') b = (char)(b + 32);
            if (a != b) break;
            k++;
        }
        if (k == wl) return 1;
    }
    return 0;
}

void help_apropos(const char* w) {
    while (*w == ' ') w++;
    if (!*w) { terminal_writeln("usage: apropos <word>   (or help -k <word>)"); return; }
    int n = 0;
    for (int i = 0; i < NPAGES; i++) {
        const page_t* p = &PAGES[i];
        if (!shown(p)) continue;
        if (has_word(p->name, w) || has_word(p->brief, w) || has_word(p->desc, w) || has_word(p->synopsis, w)) {
            brief_line(p);
            n++;
        }
    }
    if (!n) {
        terminal_write("apropos: nothing about ");
        terminal_writeln(w);
    }
}

/* ── help -a: every command, with a pager on the local screen ─────────── */

static int key_wait(void) {
    int my_vt = terminal_vt_get_active();
    for (;;) {
        gui_poll();
        terminal_vt_set_active(my_vt);
        if (tty_current() < 0 && gui_focused_vt() != my_vt) { task_sleep_ms(10); continue; }
        char c = keyboard_try_getchar();
        if (c) return c;
        task_sleep_ms(10);
    }
}

static void all_commands(void) {
    const uint32_t* ch;
    const uint8_t* co;
    int w = 80, h = 25, stride = 80;
    terminal_vt_get_buffer(terminal_vt_get_active(), &ch, &co, &w, &h, &stride);
    int page_rows = h - 2, row = 0;
    int pager = !terminal_is_capturing();
    for (int t = 0; t < NTOPICS; t++) {
        for (int pass = 0; pass < 2; pass++) {
            if (pass == 0) {
                if (pager && row && row + 2 > page_rows) {
                    terminal_write_color("-- more: any key, q to stop --", VGA_COLOR_BLACK, VGA_COLOR_LIGHT_GREY);
                    int c = key_wait();
                    terminal_putchar('\n');
                    if (c == 'q' || c == 'Q' || c == 3) return;
                    row = 0;
                }
                heading(TOPICS[t].title);
                row++;
                continue;
            }
            for (int i = 0; i < NPAGES; i++) {
                const page_t* p = &PAGES[i];
                if (strcmp(p->topic, TOPICS[t].key) || !shown(p)) continue;
                if (pager && row >= page_rows) {
                    terminal_write_color("-- more: any key, q to stop --", VGA_COLOR_BLACK, VGA_COLOR_LIGHT_GREY);
                    int c = key_wait();
                    terminal_putchar('\n');
                    if (c == 'q' || c == 'Q' || c == 3) return;
                    row = 0;
                }
                brief_line(p);
                row++;
            }
        }
    }
}

static void check(void) {
    int missing = 0;
    for (int i = 0; g_known && g_known[i]; i++) {
        if (find_page(g_known[i])) continue;
        terminal_write("help: no page for ");
        terminal_writeln(g_known[i]);
        missing++;
    }
    int dup = 0;
    for (int i = 0; i < NPAGES; i++)
        for (int j = i + 1; j < NPAGES; j++)
            if (strcmp(PAGES[i].name, PAGES[j].name) == 0) { terminal_write("help: two pages for "); terminal_writeln(PAGES[i].name); dup++; }
    char b[96];
    ksnprintf(b, sizeof(b), "help: %d pages, %d commands without one, %d duplicates", NPAGES, missing, dup);
    terminal_writeln(b);
}

void help_man(const char* args) {
    while (*args == ' ') args++;
    if (!*args) { terminal_writeln("What manual page do you want? (man <command>; help lists them)"); return; }
    if (!help_show_page(args)) {
        terminal_write("No manual entry for ");
        terminal_writeln(args);
        help_suggest(args);
    }
}

void help_command(const char* args) {
    while (*args == ' ') args++;
    char a[48];
    kstrlcpy(a, args, sizeof(a));
    for (int i = (int)strlen(a) - 1; i >= 0 && a[i] == ' '; i--) a[i] = 0;
    if (!a[0]) { overview(); return; }
    if (strcmp(a, "-a") == 0 || strcmp(a, "all") == 0) { all_commands(); return; }
    if (strcmp(a, "--check") == 0) { check(); return; }
    if (strncmp(a, "-k ", 3) == 0) { help_apropos(a + 3); return; }
    const topic_t* t = find_topic(a);
    if (t) { topic_list(t); return; }
    if (help_show_page(a)) return;
    terminal_write("help: no command or topic called ");
    terminal_writeln(a);
    help_suggest(a);
}

/* ── did you mean ...? ───────────────────────────────────────────────── */

/* Damerau-Levenshtein distance (adjacent swaps count 1), short names only */
static int distance(const char* a, const char* b) {
    int la = (int)strlen(a), lb = (int)strlen(b);
    if (la > 24 || lb > 24) return 99;
    int d[26][26];
    for (int i = 0; i <= la; i++) d[i][0] = i;
    for (int j = 0; j <= lb; j++) d[0][j] = j;
    for (int i = 1; i <= la; i++)
        for (int j = 1; j <= lb; j++) {
            int cost = a[i - 1] == b[j - 1] ? 0 : 1;
            int v = d[i - 1][j] + 1;
            if (d[i][j - 1] + 1 < v) v = d[i][j - 1] + 1;
            if (d[i - 1][j - 1] + cost < v) v = d[i - 1][j - 1] + cost;
            if (i > 1 && j > 1 && a[i - 1] == b[j - 2] && a[i - 2] == b[j - 1] && d[i - 2][j - 2] + 1 < v) v = d[i - 2][j - 2] + 1;
            d[i][j] = v;
        }
    return d[la][lb];
}

void help_suggest(const char* word) {
    char w[32];
    int n = 0;
    while (word[n] && word[n] != ' ' && n < (int)sizeof(w) - 1) { w[n] = word[n]; n++; }
    w[n] = 0;
    if (!w[0]) return;
    const char* best[3] = { 0, 0, 0 };
    int bestd[3] = { 99, 99, 99 };
    int limit = n <= 3 ? 1 : 2;
    for (int i = 0; i < NPAGES; i++) {
        const char* c = PAGES[i].name;
        if (!shown(&PAGES[i])) continue;
        int dd = distance(w, c);
        if (dd > limit || dd == 0) continue;
        for (int k = 0; k < 3; k++) {
            if (dd < bestd[k]) {
                for (int m = 2; m > k; m--) { best[m] = best[m - 1]; bestd[m] = bestd[m - 1]; }
                best[k] = c;
                bestd[k] = dd;
                break;
            }
        }
    }
    if (!best[0]) return;
    terminal_write_color("Did you mean: ", VGA_COLOR_YELLOW, VGA_COLOR_BLACK);
    for (int k = 0; k < 3 && best[k]; k++) {
        if (k) terminal_write(", ");
        terminal_write_color(best[k], VGA_COLOR_LIGHT_GREEN, VGA_COLOR_BLACK);
    }
    terminal_putchar('\n');
}
#endif

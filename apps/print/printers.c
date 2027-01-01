/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Which printers there are: lines "printer NAME ADDRESS" and "usual NAME" */
#include "print.h"
#include <ctype.h>
#include <errno.h>
#include <pwd.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#define EVERYBODY "/etc/printers.conf"

static int own_file(char* out, size_t cap) {
    const char* h = getenv("HOME");
    struct passwd* pw;
    if ((!h || h[0] != '/') && (pw = getpwuid(getuid()))) h = pw->pw_dir;
    if (!h || h[0] != '/') return -1;
    return (size_t)snprintf(out, cap, "%s/.config/printers.conf", h) < cap ? 0 : -1;
}
static int root(void) { return geteuid() == 0; }
static const char* everybody(void) { const char* t = getenv("PRINTERS_CONF"); return t && !root() ? t : EVERYBODY; }     /* (tests) */

int printer_name_ok(const char* s) {
    size_t n = strlen(s);
    if (!n || n >= sizeof(((printer_t*)0)->name) || s[0] == '-' || s[0] == '.') return 0;
    for (; *s; s++) if ((unsigned char)*s <= ' ' || *s == 127 || strchr("/\\#'\"`$&|;<>()*?[]{}~!,:@", *s)) return 0;
    return 1;
}

static int index_of(const printers_t* l, const char* name) {
    for (int i = 0; i < l->n; i++) if (!strcasecmp(l->p[i].name, name)) return i;
    return -1;
}

static void read_file(printers_t* l, const char* path, int mine) {
    FILE* f = fopen(path, "r");
    char b[640], what[16], name[64], uri[420];
    uri_t u;
    if (!f) return;
    while (fgets(b, sizeof(b), f)) {
        int k = sscanf(b, "%15s %63s %419s", what, name, uri);
        if (k == 3 && !strcmp(what, "printer") && printer_name_ok(name) && uri_parse(uri, &u) && l->n < PRINTERS_MAX && index_of(l, name) < 0) {
            printer_t* p = &l->p[l->n++];
            strcpy(p->name, name);
            strcpy(p->uri, uri);
            p->mine = mine;
        } else if (k >= 2 && !strcmp(what, "usual") && !l->usual[0]) strcpy(l->usual, name);
    }
    fclose(f);
}

void printers_read(printers_t* l) {
    char own[512];
    memset(l, 0, sizeof(*l));
    if (!root() && own_file(own, sizeof(own)) == 0) read_file(l, own, 1);
    read_file(l, everybody(), root());
}

/* l's own printers written back: a new file in the old one's place */
static int write_back(const printers_t* l, char* err, size_t cap) {
    char path[512], tmp[540];
    if (root()) strcpy(path, EVERYBODY);
    else {
        if (own_file(path, sizeof(path)) != 0) { snprintf(err, cap, _("no home folder")); return -1; }
        char* slash = strrchr(path, '/');
        *slash = 0;
        mkdir(path, 0700);
        *slash = '/';
    }
    snprintf(tmp, sizeof(tmp), "%s.new", path);
    FILE* f = fopen(tmp, "w");
    if (!f) { snprintf(err, cap, "%s: %s", tmp, strerror(errno)); return -1; }
    fprintf(f, "# Printers (`printers` shows and changes them): printer NAME ADDRESS, usual NAME\n");
    for (int i = 0; i < l->n; i++) if (l->p[i].mine) fprintf(f, "printer %s %s\n", l->p[i].name, l->p[i].uri);
    if (l->usual[0]) fprintf(f, "usual %s\n", l->usual);
    int bad = ferror(f) | fflush(f) | fsync(fileno(f));
    if (root()) fchmod(fileno(f), 0644);
    if (fclose(f) || bad || rename(tmp, path) != 0) {
        snprintf(err, cap, "%s: %s", path, strerror(errno));
        unlink(tmp);
        return -1;
    }
    return 0;
}

int printers_add(const char* name, const char* uri, char* err, size_t cap) {
    printers_t l;
    uri_t u;
    printers_read(&l);
    if (!printer_name_ok(name)) { snprintf(err, cap, _("%s cannot be a printer's name: letters, digits, - and _"), name); return -1; }
    if (strlen(uri) >= sizeof(l.p[0].uri) || !uri_parse(uri, &u)) { snprintf(err, cap, _("%s is not a printer's address (ipp://...)"), uri); return -1; }
    int i = index_of(&l, name);
    if (i >= 0 && !l.p[i].mine) {                        /* (one's own comes before everybody's) */
        memmove(&l.p[i], &l.p[i + 1], (size_t)(l.n - i - 1) * sizeof(l.p[0]));
        l.n--;
        i = -1;
    }
    if (i < 0 && l.n == PRINTERS_MAX) { snprintf(err, cap, _("there are %d printers already"), PRINTERS_MAX); return -1; }
    if (i < 0) i = l.n++;
    snprintf(l.p[i].name, sizeof(l.p[i].name), "%s", name);
    snprintf(l.p[i].uri, sizeof(l.p[i].uri), "%s", uri);
    l.p[i].mine = 1;
    if (!l.usual[0]) strcpy(l.usual, l.p[i].name);
    return write_back(&l, err, cap);
}

int printers_remove(const char* name, char* err, size_t cap) {
    printers_t l;
    printers_read(&l);
    int i = index_of(&l, name);
    if (i < 0) { snprintf(err, cap, _("no printer is called %s"), name); return -1; }
    if (!l.p[i].mine) { snprintf(err, cap, _("%s is everybody's: doas printers remove %s"), l.p[i].name, l.p[i].name); return -1; }
    if (!strcasecmp(l.usual, l.p[i].name)) l.usual[0] = 0;
    memmove(&l.p[i], &l.p[i + 1], (size_t)(l.n - i - 1) * sizeof(l.p[0]));
    l.n--;
    return write_back(&l, err, cap);
}

int printers_usual(const char* name, char* err, size_t cap) {
    printers_t l;
    printers_read(&l);
    int i = index_of(&l, name);
    if (i < 0) { snprintf(err, cap, _("no printer is called %s"), name); return -1; }
    strcpy(l.usual, l.p[i].name);
    return write_back(&l, err, cap);
}

void printer_name(const found_t* f, char* out, size_t cap) {
    size_t n = 0;
    if (cap > sizeof(((printer_t*)0)->name)) cap = sizeof(((printer_t*)0)->name);
    for (const char* s = f->name; *s && n + 1 < cap; s++) {
        int c = (unsigned char)*s, good = c >= 0x80 || isalnum(c) || c == '-' || c == '_' || c == '.';
        if (!good && (!n || out[n - 1] == '_')) continue;
        out[n++] = good ? (char)c : '_';
    }
    if (n + 1 == cap) while (n && (out[n - 1] & 0x80)) n--;          /* (half a letter at the end) */
    while (n && (out[n - 1] == '_' || out[n - 1] == '.')) n--;
    out[n] = 0;
    if (!printer_name_ok(out)) snprintf(out, cap, "printer");
}

int printer_choose(const char* want, printer_t* p, char* err, size_t cap) {
    printers_t l;
    uri_t u;
    printers_read(&l);
    const char* from = NULL;
    memset(p, 0, sizeof(*p));
    if (!want && (want = getenv("LPDEST")) && *want) from = "LPDEST";
    if (!from && (!want || !*want) && (want = getenv("PRINTER")) && *want) from = "PRINTER";
    if (want && !*want) want = NULL;
    if (!want && l.usual[0]) want = l.usual;
    if (want && strstr(want, "://")) {
        if (strlen(want) >= sizeof(p->uri) || !uri_parse(want, &u)) { snprintf(err, cap, _("%s is not a printer's address (ipp://...)"), want); return -1; }
        snprintf(p->name, sizeof(p->name), "%.63s", u.host);
        strcpy(p->uri, want);
        return 0;
    }
    int i = want ? index_of(&l, want) : l.n == 1 ? 0 : -1;
    if (i >= 0) { *p = l.p[i]; return 0; }
    if (!want && l.n) { snprintf(err, cap, _("which printer? -d NAME, or `printers usual NAME` once")); return -1; }
    /* one of the network, without having been added */
    found_t* f = (found_t*)calloc(PRINTERS_MAX, sizeof(found_t));
    int n = f ? mdns_printers(f, PRINTERS_MAX, 2400, NULL) : 0, hit = -1;
    for (int k = 0; k < n; k++) {
        char name[64];
        printer_name(&f[k], name, sizeof(name));
        if (want ? !strcasecmp(name, want) || !strcasecmp(f[k].name, want) : n == 1) { hit = k; strcpy(p->name, name); strcpy(p->uri, f[k].uri); break; }
    }
    free(f);
    if (hit >= 0) return 0;
    if (want) snprintf(err, cap, _("no printer is called %s%s%s%s"), want, from ? " (from " : "", from ? from : "", from ? ")" : "");
    else if (n > 1) snprintf(err, cap, _("which printer? `printers find` lists the %d of this network, -d NAME takes one"), n);
    else snprintf(err, cap, _("no printer was found on this network; `printers add NAME ipp://ADDRESS/ipp/print` adds one by its address"));
    return -1;
}

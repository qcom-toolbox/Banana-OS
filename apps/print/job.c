/* SPDX-License-Identifier: GPL-3.0-or-later */
/* What a printer can do, and jobs for it */
#include "print.h"
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

static void add(char* out, size_t cap, const char* s) {
    size_t n = strlen(out);
    if (n + strlen(s) + 3 < cap) snprintf(out + n, cap - n, "%s%s", n ? ", " : "", s);
}

static void add_dpi(raster_t* r, long dpi) { if (r->n < 8 && dpi >= 72 && dpi <= 2400) r->dpi[r->n++] = (int)dpi; }
/* "RS300-600", "W8", "SRGB24", "DM3" ...: what an AirPrint printer takes */
static void urf_word(raster_t* r, const char* t) {
    if (!strncmp(t, "RS", 2)) for (const char* s = t + 1; s; s = strchr(s, '-')) add_dpi(r, strtol(++s, NULL, 10));
    else if (!strcmp(t, "W8") || !strncmp(t, "W8-", 3)) r->colors |= 1;
    else if (!strncmp(t, "SRGB24", 6)) r->colors |= 2;
    else if (!strncmp(t, "DM", 2) && t[2] >= '1' && t[2] <= '4') r->back = t[2] - '1';
}

int printer_ask(const char* uri, caps_t* c, char* err, size_t cap) {
    static const char* const WANT[] = {
        "printer-info", "printer-make-and-model", "printer-location", "printer-state", "printer-state-reasons", "printer-is-accepting-jobs",
        "queued-job-count", "document-format-supported", "media-default", "media-ready", "sides-supported", "print-color-mode-supported",
        "color-supported", "copies-supported", "operations-supported", "multiple-document-jobs-supported",
        "pwg-raster-document-resolution-supported", "pwg-raster-document-type-supported", "pwg-raster-document-sheet-back", "urf-supported",
    };
    msg_t m = { 0 };
    reply_t r;
    attr_t a;
    char t[160], usual[96] = "";
    memset(c, 0, sizeof(*c));
    ipp_begin(&m, OP_PRINTER, uri, 0);
    for (size_t i = 0; i < sizeof(WANT) / sizeof(WANT[0]); i++) ipp_text(&m, T_KEYWORD, i ? "" : "requested-attributes", WANT[i]);
    int rc = ipp_ask(uri, &m, -1, 0, &r, err, cap), several = 0, ops = 0;
    free(m.d);
    if (rc) return -1;
    if (r.status >= 0x100) { snprintf(err, cap, "%s", ipp_status(r.status)); free(r.d); return -1; }
    c->copies = 1;
    for (ipp_first(&a, &r); ipp_next(&a); ) {
        if (a.group != G_PRINTER) continue;
        ipp_copy(&a, t, sizeof(t));
#define IS(s) (!strcmp(a.path, s))
        if (IS("printer-info")) snprintf(c->info, sizeof(c->info), "%.127s", t);
        else if (IS("printer-make-and-model")) snprintf(c->make, sizeof(c->make), "%.127s", t);
        else if (IS("printer-location")) snprintf(c->where, sizeof(c->where), "%.127s", t);
        else if (IS("printer-state")) c->state = (int)ipp_number(&a, 0);
        else if (IS("printer-state-reasons")) { if (strcmp(t, "none")) add(c->reasons, sizeof(c->reasons), t); }
        else if (IS("printer-is-accepting-jobs")) c->refuses = !ipp_number(&a, 0);
        else if (IS("queued-job-count")) c->jobs = (int)ipp_number(&a, 0);
        else if (IS("media-default")) snprintf(usual, sizeof(usual), "%.95s", t);
        else if (IS("media-ready")) { if (!c->paper[0]) snprintf(c->paper, sizeof(c->paper), "%.95s", t); else if (!strcmp(t, usual)) strcpy(c->paper, usual); }
        else if (IS("color-supported")) c->color |= ipp_number(&a, 0) != 0;
        else if (IS("print-color-mode-supported")) c->color |= !strcmp(t, "color");
        else if (IS("copies-supported")) { long most = ipp_number(&a, a.tag == T_RANGE); c->copies = most > 9999 ? 9999 : most < 1 ? 1 : (int)most; }
        else if (IS("sides-supported")) { c->long_edge |= !strcmp(t, "two-sided-long-edge"); c->short_edge |= !strcmp(t, "two-sided-short-edge"); }
        else if (IS("urf-supported")) urf_word(&c->urf, t);
        else if (IS("pwg-raster-document-type-supported")) c->pwg.colors |= !strcmp(t, "sgray_8") ? 1 : !strcmp(t, "srgb_8") ? 2 : 0;
        else if (IS("pwg-raster-document-sheet-back")) c->pwg.back = !strcmp(t, "flipped") ? 1 : !strcmp(t, "rotated") ? 2 : !strcmp(t, "manual-tumble") ? 3 : 0;
        else if (IS("pwg-raster-document-resolution-supported")) { if (a.tag == T_RESOLUTION && a.n == 9) add_dpi(&c->pwg, a.v[8] == 4 ? ipp_number(&a, 0) * 254 / 100 : ipp_number(&a, 0)); }
        else if (IS("operations-supported")) { long o = ipp_number(&a, 0); ops |= o == OP_CREATE_JOB ? 1 : o == OP_SEND_DOCUMENT ? 2 : 0; }
        else if (IS("multiple-document-jobs-supported")) several = ipp_number(&a, 0) != 0;
        else if (IS("document-format-supported")) c->formats |=
            !strcasecmp(t, "application/pdf") ? F_PDF : !strcasecmp(t, "image/jpeg") ? F_JPEG : !strncasecmp(t, "text/plain", 10) ? F_TEXT
            : !strcasecmp(t, "application/postscript") ? F_PS : !strcasecmp(t, "image/pwg-raster") ? F_PWG : !strcasecmp(t, "image/urf") ? F_URF
            : !strcasecmp(t, "application/octet-stream") ? F_ANY : 0;
#undef IS
    }
    free(r.d);
    if (!c->paper[0]) strcpy(c->paper, usual);
    c->create = several && ops == 3;
    if (!c->state && !c->formats) { snprintf(err, cap, _("it does not say what it prints")); return -1; }
    return 0;
}

const char* reason_text(const char* reason, char* out, size_t cap) {
    static const struct { const char *r, *t; } ALL[] = {
        { "media-empty", N_("no paper") }, { "media-needed", N_("it wants paper") }, { "media-low", N_("little paper left") }, { "media-jam", N_("a paper jam") },
        { "toner-empty", N_("no toner") }, { "toner-low", N_("little toner left") }, { "marker-supply-empty", N_("no ink") }, { "marker-supply-low", N_("little ink left") },
        { "cover-open", N_("a cover is open") }, { "door-open", N_("a door is open") }, { "input-tray-missing", N_("a paper tray is missing") },
        { "output-area-full", N_("the output tray is full") }, { "output-tray-missing", N_("the output tray is missing") }, { "paused", N_("paused") },
        { "offline", N_("off line") }, { "shutdown", N_("off") }, { "connecting-to-device", N_("connecting") }, { "spool-area-full", N_("its memory is full") },
        { "marker-waste-full", N_("its waste container is full") }, { "opc-life-over", N_("its drum is worn out") }, { "fuser-over-temp", N_("too hot") },
    };
    size_t n = strcspn(reason, ",");
    snprintf(out, cap, "%.*s", (int)n, reason);
    static const char* const END[] = { "-error", "-warning", "-report" };
    for (int i = 0; i < 3; i++) {
        size_t l = strlen(out), e = strlen(END[i]);
        if (l > e && !strcmp(out + l - e, END[i])) out[l - e] = 0;
    }
    for (size_t i = 0; i < sizeof(ALL) / sizeof(ALL[0]); i++) if (!strcmp(out, ALL[i].r)) { snprintf(out, cap, "%s", _(ALL[i].t)); break; }
    return out;
}

/* ── options ── */

static int number(const char* s, int lo, int hi, int* out) {
    char* e;
    long v = strtol(s, &e, 10);
    if (e == s || *e || v < lo || v > hi) return 0;
    *out = (int)v;
    return 1;
}

int option_set(options_t* o, const char* text, char* err, size_t cap) {
    static const struct { const char *word, *paper; } PAPER[] = {
        { "a3", "iso_a3_297x420mm" }, { "a4", "iso_a4_210x297mm" }, { "a5", "iso_a5_148x210mm" }, { "a6", "iso_a6_105x148mm" }, { "b5", "iso_b5_176x250mm" },
        { "letter", "na_letter_8.5x11in" }, { "legal", "na_legal_8.5x14in" }, { "ledger", "na_ledger_11x17in" }, { "tabloid", "na_ledger_11x17in" },
        { "executive", "na_executive_7.25x10.5in" }, { "4x6", "na_index-4x6_4x6in" }, { "dl", "iso_dl_110x220mm" }, { "c5", "iso_c5_162x229mm" },
    };
    char name[64], value[128] = "";
    const char* eq = strchr(text, '=');
    size_t n = eq ? (size_t)(eq - text) : strlen(text);
    if (!n || n >= sizeof(name) || (eq && strlen(eq + 1) >= sizeof(value))) { snprintf(err, cap, _("option %s: what is it?"), text); return -1; }
    memcpy(name, text, n);
    name[n] = 0;
    if (eq) strcpy(value, eq + 1);
#define NO(why) do { snprintf(err, cap, _("option %s: %s"), text, why); return -1; } while (0)
    if (!eq) {
        if (!strcmp(name, "landscape")) o->landscape = 1;
        else if (!strcmp(name, "portrait")) o->landscape = 0;
        else if (!strcmp(name, "duplex") || !strcmp(name, "two-sided")) o->sides = 2;
        else if (!strcmp(name, "simplex") || !strcmp(name, "one-sided")) o->sides = 1;
        else if (!strcmp(name, "color") || !strcmp(name, "colour")) o->color = 1;
        else if (!strcmp(name, "mono") || !strcmp(name, "monochrome") || !strcmp(name, "gray")) o->color = 2;
        else if (!strcmp(name, "draft")) o->quality = 3;
        else if (!strcmp(name, "normal")) o->quality = 4;
        else if (!strcmp(name, "high") || !strcmp(name, "best")) o->quality = 5;
        else if (!strcmp(name, "raw")) o->raw = 1;
        else {
            for (size_t i = 0; i < sizeof(PAPER) / sizeof(PAPER[0]); i++) if (!strcasecmp(name, PAPER[i].word)) { strcpy(o->paper, PAPER[i].paper); return 0; }
            NO("not known; NAME=VALUE gives the printer any other");
        }
        return 0;
    }
    if (!strcmp(name, "media") || !strcmp(name, "paper")) {
        for (size_t i = 0; i < sizeof(PAPER) / sizeof(PAPER[0]); i++) if (!strcasecmp(value, PAPER[i].word)) { strcpy(o->paper, PAPER[i].paper); return 0; }
        if (!value[0] || strlen(value) >= sizeof(o->paper)) NO("a paper: a4, letter, na_index-4x6_4x6in ...");
        strcpy(o->paper, value);
    } else if (!strcmp(name, "copies")) { if (!number(value, 1, 9999, &o->copies)) NO("1 to 9999"); }
    else if (!strcmp(name, "sides")) {
        o->sides = !strcmp(value, "one-sided") ? 1 : !strcmp(value, "two-sided-long-edge") ? 2 : !strcmp(value, "two-sided-short-edge") ? 3 : 0;
        if (!o->sides) NO("one-sided, two-sided-long-edge or two-sided-short-edge");
    } else if (!strcmp(name, "print-color-mode")) {
        o->color = !strcmp(value, "color") ? 1 : !strcmp(value, "monochrome") ? 2 : 0;
        if (!o->color) NO("color or monochrome");
    } else if (!strcmp(name, "print-quality")) { if (!number(value, 3, 5, &o->quality)) NO("3 draft, 4 normal, 5 high"); }
    else if (!strcmp(name, "page-ranges") || !strcmp(name, "pages")) {
        int a, b = 0;
        char* dash = strchr(value, '-');
        if (dash) *dash++ = 0;
        if (!number(value, 1, 1 << 24, &a) || (dash && *dash && !number(dash, a, 1 << 24, &b))) NO("pages as 3, 2-5 or 4-");
        o->from = a;
        o->to = !dash ? a : *dash ? b : 1 << 24;
    } else if (!strcmp(name, "orientation-requested")) {
        int v;
        if (!number(value, 3, 6, &v)) NO("3 portrait, 4 landscape");
        o->landscape = v == 4 || v == 5;
    } else {
        for (const char* s = name; *s; s++) if (!strchr("abcdefghijklmnopqrstuvwxyz0123456789-_.", *s)) NO("not an option's name");
        if (!value[0]) NO("it has no value");
        if (o->nmore == OPTIONS_MAX) NO("too many options");
        strcpy(o->more[o->nmore].name, name);
        strcpy(o->more[o->nmore++].value, value);
    }
#undef NO
    return 0;
}

/* ── sending ── */

static void job_options(msg_t* m, const options_t* o, int drawn) {
    static const char* const SIDES[] = { 0, "one-sided", "two-sided-long-edge", "two-sided-short-edge" };
    ipp_group(m, G_JOB);
    if (o->copies > 1) ipp_int(m, T_INTEGER, "copies", o->copies);
    if (o->sides) ipp_text(m, T_KEYWORD, "sides", SIDES[o->sides]);
    if (o->color) ipp_text(m, T_KEYWORD, "print-color-mode", o->color == 1 ? "color" : "monochrome");
    if (o->quality) ipp_int(m, T_ENUM, "print-quality", o->quality);
    if (o->paper[0]) ipp_text(m, T_KEYWORD, "media", o->paper);
    if (o->landscape && !drawn) ipp_int(m, T_ENUM, "orientation-requested", 4);
    if (o->from && !drawn) ipp_range(m, "page-ranges", o->from, o->to);
    for (int i = 0; i < o->nmore; i++) {
        int v;
        if (number(o->more[i].value, -2147483647, 2147483647, &v)) ipp_int(m, T_INTEGER, o->more[i].name, v);
        else if (!strcmp(o->more[i].value, "true") || !strcmp(o->more[i].value, "false")) ipp_int(m, T_BOOLEAN, o->more[i].name, o->more[i].value[0] == 't');
        else ipp_text(m, T_KEYWORD, o->more[i].name, o->more[i].value);
    }
}

/* the answer's job number, 0 with why */
static int job_number(reply_t* r, char* err, size_t cap) {
    attr_t a;
    int id = 0;
    char t[160];
    err[0] = 0;
    for (ipp_first(&a, r); ipp_next(&a); ) {
        if (a.group == G_JOB && !strcmp(a.path, "job-id")) id = (int)ipp_number(&a, 0);
        if (r->status >= 0x100 && a.group == G_OPERATION && !strcmp(a.path, "status-message") && a.n) snprintf(err, cap, "%s", ipp_copy(&a, t, sizeof(t)));
    }
    if (r->status >= 0x100) {
        char b[160];
        snprintf(b, sizeof(b), "%.159s", err);
        snprintf(err, cap, b[0] ? "%s (%s)" : "%s", ipp_status(r->status), b);
        id = 0;
    } else if (id <= 0) { snprintf(err, cap, _("it gave the job no number")); id = 0; }
    free(r->d);
    return id;
}

/* (again and again while it is busy with another's: a minute, then the user hears of it) */
static int ask_busy(const char* uri, int (*make)(msg_t*, const void*), const void* with, document_t* d, reply_t* r, char* err, size_t cap) {
    for (int turn = 0; ; turn++) {
        msg_t m = { 0 };
        make(&m, with);
        if (d && fseek(d->f, 0, SEEK_SET) != 0) { snprintf(err, cap, _("the document could not be read")); free(m.d); return -1; }
        if (d) fflush(d->f);
        int rc = ipp_ask(uri, &m, d ? fileno(d->f) : -1, d ? d->size : 0, r, err, cap);
        free(m.d);
        if (rc || (r->status != 0x0507 && r->status != 0x0505) || turn == 12) return rc;
        free(r->d);
        sleep(5);
    }
}

typedef struct { const printer_t* p; const options_t* o; const document_t* d; int op, id, last; } ask_t;
static int make_job(msg_t* m, const void* with) {
    const ask_t* q = (const ask_t*)with;
    ipp_begin(m, q->op, q->p->uri, q->id);
    if (q->op != OP_SEND_DOCUMENT) ipp_text(m, T_NAME, "job-name", q->o->title[0] ? q->o->title : q->d->title);
    if (q->op != OP_CREATE_JOB) {
        ipp_text(m, T_NAME, "document-name", q->d->title);
        ipp_text(m, T_MIME, "document-format", q->d->type);
    }
    if (q->op == OP_SEND_DOCUMENT) ipp_int(m, T_BOOLEAN, "last-document", q->last); else job_options(m, q->o, q->d->drawn);
    return 0;
}

int job_send(const printer_t* p, const caps_t* c, const options_t* o, document_t* d, int n, int* ids, char* err, size_t cap) {
    reply_t r;
    int jobs = 0;
    if (n > 1 && c->create) {
        ask_t q = { p, o, d, OP_CREATE_JOB, 0, 0 };
        if (ask_busy(p->uri, make_job, &q, NULL, &r, err, cap) != 0) return -1;
        int id = job_number(&r, err, cap);
        if (!id) return -1;
        for (int i = 0; i < n; i++) {
            ask_t s = { p, o, &d[i], OP_SEND_DOCUMENT, id, i == n - 1 };
            char none[160];
            if (ask_busy(p->uri, make_job, &s, &d[i], &r, err, cap) != 0 || !job_number(&r, err, cap)) { job_cancel(p, id, none, sizeof(none)); return -1; }
        }
        ids[0] = id;
        return 1;
    }
    for (int i = 0; i < n; i++) {
        ask_t q = { p, o, &d[i], OP_PRINT_JOB, 0, 0 };
        if (ask_busy(p->uri, make_job, &q, &d[i], &r, err, cap) != 0) return -1;
        int id = job_number(&r, err, cap);
        if (!id) return -1;
        ids[jobs++] = id;
    }
    return jobs;
}

int job_state(const printer_t* p, int id, char* err, size_t cap) {
    msg_t m = { 0 };
    reply_t r;
    attr_t a;
    int state = 0;
    ipp_begin(&m, OP_JOB, p->uri, id);
    ipp_text(&m, T_KEYWORD, "requested-attributes", "job-state");
    int rc = ipp_ask(p->uri, &m, -1, 0, &r, err, cap);
    free(m.d);
    if (rc) return -1;
    for (ipp_first(&a, &r); ipp_next(&a); ) if (a.group == G_JOB && !strcmp(a.path, "job-state")) state = (int)ipp_number(&a, 0);
    /* (a job it has forgotten was done: they keep the last few only) */
    if (r.status == 0x0406 || r.status == 0x0407) state = 9;
    else if (r.status >= 0x100) { snprintf(err, cap, "%s", ipp_status(r.status)); state = -1; }
    free(r.d);
    return state ? state : -1;
}

int job_cancel(const printer_t* p, int id, char* err, size_t cap) {
    msg_t m = { 0 };
    reply_t r;
    ipp_begin(&m, OP_CANCEL_JOB, p->uri, id);
    int rc = ipp_ask(p->uri, &m, -1, 0, &r, err, cap);
    free(m.d);
    if (rc) return -1;
    if (r.status >= 0x100) { snprintf(err, cap, "%s", ipp_status(r.status)); rc = -1; }
    free(r.d);
    return rc;
}

int jobs_read(const printer_t* p, int mine, int done, job_t* out, int max, char* err, size_t cap) {
    static const char* const WANT[] = { "job-id", "job-state", "job-k-octets", "job-originating-user-name", "job-name" };
    msg_t m = { 0 };
    reply_t r;
    attr_t a;
    int n = 0;
    ipp_begin(&m, OP_JOBS, p->uri, 0);
    ipp_int(&m, T_INTEGER, "limit", max);
    for (size_t i = 0; i < sizeof(WANT) / sizeof(WANT[0]); i++) ipp_text(&m, T_KEYWORD, i ? "" : "requested-attributes", WANT[i]);
    ipp_text(&m, T_KEYWORD, "which-jobs", done ? "completed" : "not-completed");
    if (mine) ipp_int(&m, T_BOOLEAN, "my-jobs", 1);
    int rc = ipp_ask(p->uri, &m, -1, 0, &r, err, cap);
    free(m.d);
    if (rc) return -1;
    if (r.status >= 0x100) { snprintf(err, cap, "%s", ipp_status(r.status)); free(r.d); return -1; }
    /* a group each - a new one begins where an attribute comes again */
    memset(out, 0, (size_t)max * sizeof(*out));
    const uint8_t* last = NULL;
    job_t* j = NULL;
    for (ipp_first(&a, &r); ipp_next(&a); last = a.p) {
        if (a.group != G_JOB) continue;
        int fresh = !j || (!strcmp(a.path, "job-id") && j->id) || (last && *last == G_JOB);
        if (fresh) { if (n == max) break; j = &out[n++]; }
        if (!strcmp(a.path, "job-id")) j->id = (int)ipp_number(&a, 0);
        else if (!strcmp(a.path, "job-state")) j->state = (int)ipp_number(&a, 0);
        else if (!strcmp(a.path, "job-k-octets")) j->kb = (int)ipp_number(&a, 0);
        else if (!strcmp(a.path, "job-originating-user-name")) ipp_copy(&a, j->user, sizeof(j->user));
        else if (!strcmp(a.path, "job-name")) ipp_copy(&a, j->title, sizeof(j->title));
    }
    free(r.d);
    return n;
}

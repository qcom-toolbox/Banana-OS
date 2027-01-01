/* SPDX-License-Identifier: GPL-3.0-or-later */
/* "Choose a file" (filechooser.h): a panel inside another window. */
#include "filechooser.h"
#include "i18n.h"
#include "theme.h"
#include "fs.h"
#include "gfx.h"
#include "kstring.h"
#include "timer.h"
#include "fileicons.h"
#include "nameorder.h"
#include "kbnav.h"
#ifdef BANANA_USER_WORKER
#include <banana.h>
static uint32_t here(uint32_t utc) { return utc ? utc + (uint32_t)__banana->utc_offset(utc) : 0; }
#else
#include "tz.h"
static uint32_t here(uint32_t utc) { return utc ? tz_to_local(utc) : 0; }
#endif

#define C_BG     TC(0x1D232C)
#define C_LIST   TC(0x141920)
#define C_EDGE   TC(0x3A4452)
#define C_TEXT   TC(0xE8EEF6)
#define C_DIM    TC(0xAAB6C6)
#define C_HEAD   TC(0xFFFFFF)
#define C_ACCENT TC(0x3A7BD5)
#define C_SEL    TC(0x2C3E5C)
#define C_OVER   TC(0x222A35)
#define C_BTN    TC(0x303740)
#define C_MARK   TC(0x3A5F96)

#define BAR_Y    22                              /* the title is above it */
#define BTN_H    28
#define GAP      8
#define HEAD_H   24
#define ROW_H    24
#define MAX_ENT  400
#define MAX_PLACE 12
#define MAX_CRUMB 32

typedef struct { char name[FS_NAME_LEN]; int is_dir; uint32_t when, size; } ent_t;
/* a name being typed; whole: all of it is chosen, a letter takes its place */
typedef struct { char t[FS_NAME_LEN]; int at, whole, from; } edit_t;

static int         g_on;
static int         g_save;                      /* (fc_save) a name to type, a type to show, Save; a name that is taken asks first */
static edit_t      g_name;
static int         g_naming;                    /* a new folder's name is being typed, in the list's first row */
static edit_t      g_new;
static int         g_type;                      /* 0: the program's own files (g_ext), 1: all files */
static char        g_kind[40] = "Text Documents", g_ext[12] = ".txt";
static int         g_confirm;                   /* "already exists - replace it?" */
static char        g_cpath[FS_PATH_LEN];
static char        g_title[80];
static char        g_dir[FS_PATH_LEN];
static fc_filter_t g_filter;
static fc_done_t   g_done;
static ent_t       g_ent[MAX_ENT];
static int         g_n, g_sel = -1, g_top, g_by, g_back;   /* sorted by 0 name, 1 date, 2 size; g_back: the other way round */
static int         g_x, g_y, g_w, g_h;           /* where it was drawn */
static uint32_t    g_gen = 1;
static uint32_t    g_last_ms;
static int         g_last_row = -1;
static int         g_over, g_mx = -1, g_my = -1, g_held;   /* what the mouse is over (hot()), where it is; g_held: the scroll bar's thumb, held there */

typedef struct { char name[48]; char path[FS_PATH_LEN]; fileicon_t icon; } place_t;
static place_t     g_place[MAX_PLACE];
static int         g_nplace;
static struct { int x, w, len; } g_crumb[MAX_CRUMB];  /* the folder's path, a button a part: its first `len` letters */
static int         g_ncrumb;

static int inside(int mx, int my, int x, int y, int w, int h) { return mx >= x && mx < x + w && my >= y && my < y + h; }
static int least(int a, int b) { return a < b ? a : b; }
static int most(int a, int b) { return a > b ? a : b; }
static int mid(int y, int h) { return y + (h - 8) / 2; }  /* where a line of text is drawn in a box */

/* ── a name typed ── */
static int wid(const char* s, int from, int to) { return gfx_text_width_n(s + from, to - from); }
static int back(const char* s, int i) { do i--; while (i > 0 && ((unsigned char)s[i] & 0xC0) == 0x80); return i; }
static int next(const char* s, int i) { do i++; while (((unsigned char)s[i] & 0xC0) == 0x80); return i; }
static void ed_set(edit_t* e, const char* s, int whole) {
    kstrlcpy(e->t, s, sizeof(e->t));
    e->at = (int)strlen(e->t);
    e->whole = whole && e->at;
    e->from = 0;
}
static void ed_cut(edit_t* e, int a, int b) { memmove(e->t + a, e->t + b, strlen(e->t + b) + 1); e->at = a; }
static void ed_char(edit_t* e, char c) {
    int n = (int)strlen(e->t);
    if (e->whole) { ed_cut(e, 0, n); n = 0; }
    e->whole = 0;
    if (n >= (int)sizeof(e->t) - 1 || (c == '/' && e == &g_new)) return;     /* (Save: a whole path may be typed) */
    memmove(e->t + e->at + 1, e->t + e->at, (size_t)(n - e->at) + 1);
    e->t[e->at++] = c;
}
static void ed_erase(edit_t* e, int ahead) {
    int n = (int)strlen(e->t);
    if (e->whole) ed_cut(e, 0, n);
    else if (ahead && e->at < n) ed_cut(e, e->at, next(e->t, e->at));
    else if (!ahead && e->at > 0) ed_cut(e, back(e->t, e->at), e->at);
    e->whole = 0;
}
static int ed_nav(edit_t* e, int code) {
    int n = (int)strlen(e->t);
    switch (code) {
    case KB_LEFT: if (e->whole) e->at = 0; else if (e->at > 0) e->at = back(e->t, e->at); break;
    case KB_RIGHT: if (e->whole) e->at = n; else if (e->at < n) e->at = next(e->t, e->at); break;
    case KB_HOME: e->at = 0; break;
    case KB_END: e->at = n; break;
    case KB_DEL: ed_erase(e, 1); break;
    default: return 0;
    }
    e->whole = 0;
    g_gen++;
    return 1;
}
static void ed_draw(edit_t* e, int x, int y, int w, int h, int typed) {   /* typed: the keys go to it */
    int n = (int)strlen(e->t), room = w - 16;
    gfx_round_frame(x, y, w, h, 6, C_LIST, typed ? C_ACCENT : C_EDGE);
    if (e->from > e->at) e->from = e->at;
    while (e->from < e->at && wid(e->t, e->from, e->at) > room) e->from = next(e->t, e->from);
    while (e->from > 0 && wid(e->t, back(e->t, e->from), n) < room) e->from = back(e->t, e->from);
    char s[FS_NAME_LEN];
    int fits = gfx_text_fit(e->t + e->from, room);
    memcpy(s, e->t + e->from, (size_t)fits);
    s[fits] = 0;
    uint32_t bg = e->whole && typed ? C_MARK : C_LIST;
    if (bg != C_LIST) gfx_fill_rect(x + 7, y + 5, gfx_text_width(s) + 2, h - 10, bg);
    gfx_draw_text(x + 8, mid(y, h), s, C_HEAD, bg);
    if (!e->whole && typed) gfx_fill_rect(x + 8 + wid(e->t, e->from, e->at), y + 6, 1, h - 12, C_HEAD);
}
static void ed_click(edit_t* e, int x, int mx) {
    e->whole = 0;
    e->at = e->from + gfx_text_fit(e->t + e->from, mx - x - 5);
}

/* ── the folder ── */
static int ends(const char* s, const char* with) { size_t a = strlen(s), b = strlen(with); return a >= b && !strcasecmp(s + a - b, with); }

/* the folders first, then the files */
static int before(const ent_t* a, const ent_t* b) {
    if (a->is_dir != b->is_dir) return a->is_dir;
    if (g_by == 1 && a->when != b->when) return (a->when > b->when) != g_back;      /* (the newest first) */
    if (g_by == 2 && a->size != b->size) return (a->size > b->size) != g_back;
    int c = name_order(a->name, b->name);
    return g_by == 0 && g_back ? c > 0 : c < 0;
}
static void sort(void) {
    char keep[FS_NAME_LEN] = "";
    if (g_sel >= 0 && g_sel < g_n) kstrlcpy(keep, g_ent[g_sel].name, sizeof(keep));
    for (int i = 1; i < g_n; i++)
        for (int j = i; j > 0 && before(&g_ent[j], &g_ent[j - 1]); j--) {
            static ent_t t;
            t = g_ent[j]; g_ent[j] = g_ent[j - 1]; g_ent[j - 1] = t;
        }
    for (int i = 0; *keep && i < g_n; i++) if (!strcmp(g_ent[i].name, keep)) g_sel = i;
}
static void load(const char* dir) {
    static char d[FS_PATH_LEN];
    static int idx[MAX_ENT];
    kstrlcpy(d, fs_find_dir(dir) < 0 ? "/" : dir, sizeof(d));
    size_t l = strlen(d);
    while (l > 1 && d[l - 1] == '/') d[--l] = 0;
    kstrlcpy(g_dir, d, sizeof(g_dir));
    g_n = 0;
    g_sel = g_last_row = -1;
    g_top = g_naming = 0;
    int nd = fs_list_dirs(g_dir, idx, MAX_ENT);
    for (int i = 0; i < nd && g_n < MAX_ENT; i++) {
        const fs_dir_t* f = fs_get_dir(idx[i]);
        if (!f || f->name[0] == '.') continue;
        ent_t* e = &g_ent[g_n++];
        kstrlcpy(e->name, f->name, FS_NAME_LEN);
        e->is_dir = 1; e->when = f->mtime; e->size = 0;
    }
    int nf = fs_list_files(g_dir, idx, MAX_ENT);
    for (int i = 0; i < nf && g_n < MAX_ENT; i++) {
        const fs_file_t* f = fs_file_info(idx[i]);
        if (!f || f->name[0] == '.' || (g_filter && !g_filter(f->name)) || (g_save && g_type == 0 && !ends(f->name, g_ext))) continue;
        ent_t* e = &g_ent[g_n++];
        kstrlcpy(e->name, f->name, FS_NAME_LEN);
        e->is_dir = 0; e->when = f->mtime; e->size = f->size;
    }
    sort();
    g_gen++;
}
static void child(const char* name, char* out, int cap) {
    if (!strcmp(g_dir, "/")) ksnprintf(out, (uint32_t)cap, "/%s", name);
    else ksnprintf(out, (uint32_t)cap, "%s/%s", g_dir, name);
}
static void up(void) {
    char p[FS_PATH_LEN], was[FS_NAME_LEN];
    kstrlcpy(p, g_dir, sizeof(p));
    char* s = strrchr(p, '/');
    kstrlcpy(was, s ? s + 1 : "", sizeof(was));
    if (!s || s == p) kstrlcpy(p, "/", sizeof(p)); else *s = 0;
    load(p);
    for (int i = 0; i < g_n; i++) if (g_ent[i].is_dir && !strcmp(g_ent[i].name, was)) g_sel = i;   /* (where one was) */
}

/* the places on the left: the user's folders, each drive, the whole system */
static void place(const char* name, const char* path, fileicon_t icon, int always) {
    if (g_nplace >= MAX_PLACE || (!always && fs_find_dir(path) < 0)) return;
    place_t* p = &g_place[g_nplace++];
    kstrlcpy(p->name, name, sizeof(p->name));
    kstrlcpy(p->path, path, sizeof(p->path));
    p->icon = icon;
}
static void places(void) {
    static int idx[MAX_PLACE];
    g_nplace = 0;
    place(_("Home"), fs_home_path(), FI_HOME, 1);
    place(_("Documents"), fs_home_join("/Documents"), FI_DOCUMENTS, 0);
    place(_("Pictures"), fs_home_join("/Pictures"), FI_PICTURES, 0);
    place(_("Downloads"), fs_home_join("/Downloads"), FI_DOWNLOADS, 0);
    int n = fs_list_dirs("/mnt", idx, MAX_PLACE);
    for (int i = 0; i < n && i < MAX_PLACE && g_nplace < MAX_PLACE - 1; i++) {
        const fs_dir_t* d = fs_get_dir(idx[i]);
        char p[FS_PATH_LEN], name[48];
        if (!d || d->name[0] == '.') continue;
        kstrlcpy(name, d->name, sizeof(name));
        ksnprintf(p, sizeof(p), "/mnt/%s", d->name);
        place(name, p, !strncmp(name, "usb", 3) || !strncmp(name, "sd", 2) ? FI_USB : FI_DISK, 1);
    }
    place(_("Computer"), "/", FI_COMPUTER, 1);
}

/* ── what it ends with ── */
static void finish(const char* path) {
    static char p[FS_PATH_LEN];
    fc_done_t done = g_done;
    kstrlcpy(p, path, sizeof(p));
    fc_close();
    if (done) done(p);
}
/* Save: the name typed (or chosen) in this folder; a folder's name opens
 * it; the type's ".txt" added to a name without one; a name taken asks */
static void save_attempt(void) {
    char p[FS_PATH_LEN];
    if (!g_name.t[0]) {
        if (g_sel >= 0 && g_sel < g_n && g_ent[g_sel].is_dir) { child(g_ent[g_sel].name, p, sizeof(p)); load(p); }
        return;
    }
    if (g_name.t[0] == '/') kstrlcpy(p, g_name.t, sizeof(p));
    else if (g_name.t[0] == '~' && g_name.t[1] == '/') kstrlcpy(p, fs_home_join(g_name.t + 1), sizeof(p));
    else child(g_name.t, p, sizeof(p));
    if (fs_find_dir(p) >= 0) { load(p); ed_set(&g_name, "", 0); return; }
    const char* base = strrchr(p, '/') ? strrchr(p, '/') + 1 : p;
    if (g_type == 0 && !strchr(base, '.') && strlen(p) + strlen(g_ext) < sizeof(p)) kstrlcat(p, g_ext, sizeof(p));
    if (fs_find_file(p) >= 0) { kstrlcpy(g_cpath, p, sizeof(g_cpath)); g_confirm = 1; g_gen++; return; }
    finish(p);
}
/* opens the folder chosen, or takes the file chosen */
static void choose(void) {
    char p[FS_PATH_LEN];
    if (g_save) { save_attempt(); return; }
    if (g_sel < 0 || g_sel >= g_n) return;
    child(g_ent[g_sel].name, p, sizeof(p));
    if (g_ent[g_sel].is_dir) load(p); else finish(p);
}
static void folder_named(int keep) {                                 /* the new folder's name is typed */
    char p[FS_PATH_LEN], name[FS_NAME_LEN];
    g_naming = 0;
    g_gen++;
    kstrlcpy(name, g_new.t, sizeof(name));
    if (!keep || !name[0] || !strcmp(name, ".") || !strcmp(name, "..")) return;
    child(name, p, sizeof(p));
    if (fs_find_dir(p) < 0 && (fs_find_file(p) >= 0 || fs_mkdir(p) < 0)) return;
    load(p);                                                         /* (in it: that is what it was made for) */
}
static void new_folder(void) {
    char p[FS_PATH_LEN], name[64];
    kstrlcpy(name, _("New folder"), sizeof(name));
    child(name, p, sizeof(p));
    for (int n = 2; (fs_find_dir(p) >= 0 || fs_find_file(p) >= 0) && n < 100; n++) { ksnprintf(name, sizeof(name), "%s (%d)", _("New folder"), n); child(name, p, sizeof(p)); }
    ed_set(&g_new, name, 1);
    g_naming = 1;
    g_top = 0;
    g_gen++;
}

static void open_it(const char* title, const char* dir, fc_filter_t filter, fc_done_t done, int save) {
    kstrlcpy(g_title, title, sizeof(g_title));
    g_filter = filter;
    g_done = done;
    g_save = save;
    g_confirm = g_naming = g_held = 0;
    g_on = 1;
    places();
    load(dir && *dir ? dir : fs_home_path());
}
void fc_open(const char* title, const char* start_dir, fc_filter_t filter, fc_done_t done) { open_it(title, start_dir, filter, done, 0); }
void fc_types(const char* kind, const char* ext) {
    kstrlcpy(g_kind, kind, sizeof(g_kind));
    kstrlcpy(g_ext, ext, sizeof(g_ext));
}
void fc_save(const char* title, const char* start_dir, const char* name, fc_done_t done) {
    ed_set(&g_name, name ? name : "", 1);
    g_type = !g_name.t[0] || ends(g_name.t, g_ext) ? 0 : 1;          /* (another kind of file: all files) */
    open_it(title, start_dir, NULL, done, 1);
}
int  fc_active(void) { return g_on; }
void fc_close(void) { g_on = g_naming = g_held = 0; g_gen++; }
uint32_t fc_generation(void) { return g_gen ^ (uint32_t)g_sel << 20 ^ (uint32_t)g_top << 10; }

/* ── where things are ── */
typedef struct { int x, y, w, h; } rect_t;
#define IN(r) inside(mx, my, (r).x, (r).y, (r).w, (r).h)
static int     btn_w(const char* s) { return most(84, gfx_text_width(s) + 28); }
static int     wide(void) { return g_w >= 430; }                     /* room for words on the button */
static rect_t  r_up(void) { return (rect_t){ g_x, g_y + BAR_Y, 30, BTN_H }; }
static rect_t  r_new(void) { int w = wide() ? gfx_text_width(_("New folder")) + 24 : 30; return (rect_t){ g_x + g_w - w, g_y + BAR_Y, w, BTN_H }; }
static rect_t  r_path(void) { int x = g_x + 30 + GAP; return (rect_t){ x, g_y + BAR_Y, r_new().x - GAP - x, BTN_H }; }
static rect_t  r_ok(void) { int w = btn_w(g_save ? _("Save") : _("Open")); return (rect_t){ g_x + g_w - w, g_y + g_h - BTN_H, w, BTN_H }; }
static rect_t  r_no(void) { int w = btn_w(_("Cancel")); return (rect_t){ r_ok().x - GAP - w, g_y + g_h - BTN_H, w, BTN_H }; }
static rect_t  r_type(void) { return (rect_t){ g_x, g_y + g_h - BTN_H, least(230, r_no().x - GAP - g_x), BTN_H }; }
static int     label_w(void) { return least(gfx_text_width(_("File name:")) + 10, g_w / 3); }
static rect_t  r_name(void) { int l = label_w(); return (rect_t){ g_x + l, g_y + g_h - 2 * BTN_H - GAP, g_w - l, BTN_H }; }
static int     body_y(void) { return g_y + BAR_Y + BTN_H + GAP; }
static int     body_h(void) { return most(HEAD_H + ROW_H, g_y + g_h - (g_save ? 2 : 1) * (BTN_H + GAP) - body_y()); }
static rect_t  r_side(void) {
    int w = 90;
    for (int i = 0; i < g_nplace; i++) w = most(w, gfx_text_width(g_place[i].name) + 42);
    return (rect_t){ g_x, body_y(), least(w, g_w / 3), body_h() };
}
static rect_t  r_place(int i) { rect_t s = r_side(); int h = most(20, least(26, (s.h - 2) / most(1, g_nplace))); return (rect_t){ s.x + 4, s.y + (h == 26 ? 4 : 1) + i * h, s.w - 8, h - 1 }; }
static rect_t  r_list(void) { rect_t s = r_side(); int x = s.x + s.w + GAP; return (rect_t){ x, s.y, g_x + g_w - x, s.h }; }
static int     rows(void) { return most(1, (r_list().h - HEAD_H - 4) / ROW_H); }
static int     shown(void) { return g_n + g_naming; }                /* (the new folder's row is the first) */
static rect_t  r_row(int i) { rect_t l = r_list(); return (rect_t){ l.x + 3, l.y + HEAD_H + 2 + (i + g_naming - g_top) * ROW_H, l.w - 16, ROW_H }; }
static int     date_w(void) { return gfx_text_width("2028-08-28 08:58") + 16; }
static int     size_w(void) { return most(gfx_text_width("888.8 MB"), gfx_text_width(_("Size")) + 12) + 16; }
static int     cols(void) { int w = r_list().w; return w > 180 + date_w() + size_w() ? 2 : w > 180 + date_w() ? 1 : 0; }
static int     date_x(void) { rect_t l = r_list(); return l.x + l.w - 14 - date_w() - (cols() > 1 ? size_w() : 0); }
static int     size_x(void) { rect_t l = r_list(); return l.x + l.w - 14 - size_w(); }
static rect_t  r_thumb(void) {
    rect_t l = r_list();
    int room = l.h - HEAD_H - 8, r = rows(), n = most(shown(), 1), h = n > r ? most(20, room * r / n) : 0;
    return (rect_t){ l.x + l.w - 10, l.y + HEAD_H + 4 + (n > r ? (room - h) * g_top / (n - r) : 0), 6, h };
}
static rect_t  r_ask(void) { int w = least(g_w - 24, 420); return (rect_t){ g_x + (g_w - w) / 2, g_y + (g_h - 112) / 2, w, 112 }; }
static rect_t  r_no2(void) { rect_t a = r_ask(); int w = btn_w(_("Cancel")); return (rect_t){ a.x + a.w - 14 - w, a.y + a.h - 14 - BTN_H, w, BTN_H }; }
static rect_t  r_yes(void) { rect_t n = r_no2(); int w = btn_w(_("Replace")); return (rect_t){ n.x - GAP - w, n.y, w, BTN_H }; }

static void top_within(void) { g_top = most(0, least(g_top, shown() - rows())); }
static void show_sel(void) {
    int i = g_sel + g_naming;
    if (i < g_top) g_top = i;
    if (i >= g_top + rows()) g_top = i - rows() + 1;
    top_within();
}

/* what is at a place: the same number, the same thing (0: nothing) */
enum { H_UP = 1, H_NEW, H_OK, H_NO, H_TYPE, H_NAME, H_YES, H_NO2, H_THUMB, H_BY_NAME, H_BY_DATE, H_BY_SIZE, H_CRUMB = 50, H_PLACE = 100, H_ROW = 1000 };
static int hot(int mx, int my) {
    if (g_confirm) return IN(r_yes()) ? H_YES : IN(r_no2()) ? H_NO2 : 0;
    if (IN(r_up())) return H_UP;
    if (IN(r_new())) return H_NEW;
    for (int i = 0; i < g_ncrumb; i++) if (inside(mx, my, g_crumb[i].x, g_y + BAR_Y, g_crumb[i].w, BTN_H)) return H_CRUMB + i;
    if (IN(r_ok())) return H_OK;
    if (IN(r_no())) return H_NO;
    if (g_save && IN(r_type())) return H_TYPE;
    if (g_save && IN(r_name())) return H_NAME;
    for (int i = 0; i < g_nplace; i++) { rect_t r = r_place(i), s = r_side(); if (r.y + r.h <= s.y + s.h && IN(r)) return H_PLACE + i; }
    rect_t l = r_list();
    if (!IN(l)) return 0;
    if (my < l.y + HEAD_H) return cols() > 1 && mx >= size_x() ? H_BY_SIZE : cols() && mx >= date_x() ? H_BY_DATE : H_BY_NAME;
    if (mx >= l.x + l.w - 12) return shown() > rows() ? H_THUMB : 0;
    int i = g_top + (my - l.y - HEAD_H - 2) / ROW_H;
    return i < g_top + rows() && i >= 0 && i < shown() ? H_ROW + i : 0;
}

/* ── drawn ── */
static uint32_t over(uint32_t c, int id) { return g_over == id ? gfx_mix(c, C_HEAD, 24) : c; }
static void button(rect_t r, const char* label, int kind, int id) {  /* kind: 0 plain, 1 the one meant, 2 not now */
    uint32_t c = kind == 1 ? C_ACCENT : C_BTN, t = kind == 1 ? 0xFFFFFF : kind == 2 ? gfx_mix(C_BTN, C_TEXT, 90) : C_TEXT;
    if (kind != 2) c = over(c, id);
    gfx_round_rect(r.x, r.y, r.w, r.h, 6, c);
    if (label) gfx_draw_text(r.x + (r.w - gfx_text_width(label)) / 2, mid(r.y, r.h), label, t, c);
}
static void arrow(int x, int y, int dx, int dy, int n, uint32_t c) { /* a chevron n wide that points to dx, dy */
    int s = 16 * n / 2;
    x = x * 16 + 8; y = y * 16 + 8;
    for (int k = 0; k < 2; k++) {
        int o = k * 8;
        if (dy) { gfx_line_aa16(x - s, y - dy * s / 2 + o, x, y + dy * s / 2 + o, c); gfx_line_aa16(x, y + dy * s / 2 + o, x + s, y - dy * s / 2 + o, c); }
        else { gfx_line_aa16(x - dx * s / 2 + o, y - s, x + dx * s / 2 + o, y, c); gfx_line_aa16(x + dx * s / 2 + o, y, x - dx * s / 2 + o, y + s, c); }
    }
}
static void path_draw(void) {
    rect_t r = r_path();
    const char* home = fs_home_path();
    size_t hl = strlen(home);
    gfx_round_frame(r.x, r.y, r.w, r.h, 6, C_LIST, C_EDGE);
    /* the parts: Home or Computer, then a folder each */
    int ends_at[MAX_CRUMB], starts[MAX_CRUMB], n = 1, at_home = hl > 1 && !strncmp(g_dir, home, hl) && (!g_dir[hl] || g_dir[hl] == '/');
    const char* first = at_home ? _("Home") : _("Computer");
    ends_at[0] = at_home ? (int)hl : 1;
    starts[0] = 0;
    for (int i = at_home ? (int)hl : 0; g_dir[i] && g_dir[i + 1] && n < MAX_CRUMB; n++) {
        int e = i + 1;
        while (g_dir[e] && g_dir[e] != '/') e++;
        starts[n] = i + 1;
        ends_at[n] = e;
        i = e;
    }
    /* as many of the last as there is room for */
    int from = n, w = 0, room = r.w - 12;
    while (from > 0) {
        int p = (from - 1 ? gfx_text_width_n(g_dir + starts[from - 1], ends_at[from - 1] - starts[from - 1]) : gfx_text_width(first)) + 24;
        if (w + p > room && from < n) break;
        w += p;
        from--;
    }
    g_ncrumb = 0;
    int x = r.x + 4;
    for (int i = from; i < n; i++) {
        char s[FS_NAME_LEN];
        if (i) { int l = least(ends_at[i] - starts[i], (int)sizeof(s) - 1); memcpy(s, g_dir + starts[i], (size_t)l); s[l] = 0; } else kstrlcpy(s, first, sizeof(s));
        int pw = least(gfx_text_width(s) + 12, r.x + r.w - 4 - x), last = i == n - 1;
        uint32_t bg = g_over == H_CRUMB + g_ncrumb ? C_OVER : C_LIST;
        if (pw < 14) break;
        if (bg != C_LIST) gfx_round_rect(x, r.y + 3, pw, r.h - 6, 5, bg);
        gfx_draw_text_clip(x + 6, mid(r.y, r.h), s, pw - 10, last ? C_HEAD : C_DIM, bg);
        g_crumb[g_ncrumb].x = x; g_crumb[g_ncrumb].w = pw; g_crumb[g_ncrumb++].len = ends_at[i];
        x += pw + 12;
        if (!last) arrow(x - 7, r.y + r.h / 2, 1, 0, 6, C_DIM);
    }
}
static void size_text(uint32_t n, char* out, int cap) {
    static const char* const U[] = { "KB", "MB", "GB" };
    if (n < 1000) { ksnprintf(out, (uint32_t)cap, "%u B", n); return; }
    int u = 0;
    while (n >= 1000u * 1024 && u < 2) { n /= 1024; u++; }
    uint32_t t = (n / 1024) * 10 + (n % 1024) * 10 / 1024;
    if (t < 100) ksnprintf(out, (uint32_t)cap, "%u.%u %s", t / 10, t % 10, U[u]); else ksnprintf(out, (uint32_t)cap, "%u %s", (t + 5) / 10, U[u]);
}
static void date_text(uint32_t utc, char* out, int cap) {
    uint32_t t = here(utc), days = t / 86400, m = t % 86400 / 60;
    if (!utc) { *out = 0; return; }
    uint32_t z = days + 719468, era = z / 146097, doe = z % 146097, yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365, doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153;
    uint32_t month = mp < 10 ? mp + 3 : mp - 9;
    ksnprintf(out, (uint32_t)cap, "%u-%02u-%02u %02u:%02u", yoe + era * 400 + (month <= 2), month, doy - (153 * mp + 2) / 5 + 1, m / 60, m % 60);
}
static void column(int x, int w, const char* name, int by, int right) {
    rect_t l = r_list();
    int tw = gfx_text_width(name), tx = right ? x + w - tw - 14 : x;
    uint32_t c = g_over == H_BY_NAME + by || g_by == by ? C_TEXT : C_DIM;
    gfx_draw_text_clip(tx, mid(l.y, HEAD_H), name, w, c, C_LIST);
    if (g_by == by) arrow(tx + tw + 9, l.y + HEAD_H / 2, 0, g_back == (by == 0) ? 1 : -1, 6, c);
}
static void list_draw(void) {
    rect_t l = r_list();
    int nc = cols(), r = rows(), name_w = (nc ? date_x() - 10 : l.x + l.w - 14) - l.x - 34;
    gfx_round_frame(l.x, l.y, l.w, l.h, 8, C_LIST, C_EDGE);
    column(l.x + 30, name_w, _("Name"), 0, 0);
    if (nc) column(date_x(), date_w(), _("Changed"), 1, 0);
    if (nc > 1) column(size_x(), size_w() + 8, _("Size"), 2, 1);
    gfx_fill_rect(l.x + 1, l.y + HEAD_H - 1, l.w - 2, 1, C_EDGE);
    if (!shown()) {
        const char* s = g_filter || (g_save && g_type == 0) ? _("No folders or matching files here.") : _("This folder is empty.");
        gfx_draw_text_clip(l.x + most(8, (l.w - gfx_text_width(s)) / 2), l.y + HEAD_H + most(8, (l.h - HEAD_H) / 2 - 10), s, l.w - 16, C_DIM, C_LIST);
    }
    if (g_naming && !g_top) {
        rect_t q = r_row(-1);
        fileicon_draw(FI_FOLDER, q.x + 6, q.y + 4, 16);
        ed_draw(&g_new, q.x + 26, q.y, least(q.w - 28, 320), ROW_H, !g_confirm);
    }
    for (int i = most(0, g_top - g_naming); i < g_n && i + g_naming < g_top + r; i++) {
        const ent_t* e = &g_ent[i];
        rect_t q = r_row(i);
        int sel = i == g_sel, ty = mid(q.y, q.h);
        uint32_t bg = sel ? C_SEL : g_over == H_ROW + i + g_naming ? C_OVER : C_LIST, t = sel ? C_HEAD : C_TEXT, d = sel ? C_TEXT : C_DIM;
        char s[40];
        if (bg != C_LIST) gfx_round_rect(q.x, q.y, q.w, q.h, 5, bg);
        fileicon_draw(e->is_dir ? FI_FOLDER : fileicon_for_name(e->name), q.x + 6, q.y + 4, 16);
        gfx_draw_text_clip(l.x + 30, ty, e->name, name_w, t, bg);
        if (nc) { date_text(e->when, s, sizeof(s)); gfx_draw_text_clip(date_x(), ty, s, date_w() - 4, d, bg); }
        if (nc > 1 && !e->is_dir) { size_text(e->size, s, sizeof(s)); gfx_draw_text(size_x() + size_w() - 6 - gfx_text_width(s), ty, s, d, bg); }
    }
    rect_t b = r_thumb();
    if (b.h) gfx_round_rect(b.x, b.y, b.w, b.h, 3, g_held || g_over == H_THUMB ? TC(0x7A889C) : TC(0x596678));
}
void fc_draw(int x, int y, int w, int h) {
    if (!g_on) return;
    g_x = x; g_y = y; g_w = w; g_h = h;
    top_within();
    gfx_fill_rect(x, y, w, h, C_BG);
    gfx_draw_text_clip(x, y + 3, g_title, w, C_HEAD, C_BG);

    rect_t r = r_up();
    button(r, NULL, 0, H_UP);
    arrow(r.x + r.w / 2, r.y + r.h / 2, 0, -1, 10, strcmp(g_dir, "/") ? C_TEXT : C_DIM);
    path_draw();
    r = r_new();
    button(r, wide() ? _("New folder") : "+", g_naming ? 2 : 0, H_NEW);

    r = r_side();
    for (int i = 0; i < g_nplace; i++) {
        rect_t p = r_place(i);
        if (p.y + p.h > r.y + r.h) break;
        int on = !strcmp(g_dir, g_place[i].path);
        uint32_t bg = on ? C_SEL : g_over == H_PLACE + i ? C_OVER : C_BG;
        if (bg != C_BG) gfx_round_rect(p.x, p.y, p.w, p.h, 6, bg);
        fileicon_draw(g_place[i].icon, p.x + 6, p.y + (p.h - 16) / 2, 16);
        gfx_draw_text_clip(p.x + 28, mid(p.y, p.h), g_place[i].name, p.w - 32, on ? C_HEAD : C_TEXT, bg);
    }
    list_draw();

    if (g_save) {
        r = r_name();
        gfx_draw_text_clip(x, mid(r.y, r.h), _("File name:"), label_w() - 6, C_TEXT, C_BG);
        ed_draw(&g_name, r.x, r.y, r.w, r.h, !g_confirm && !g_naming);
        r = r_type();
        if (r.w > 60) {
            char s[64];
            uint32_t bg = over(C_LIST, H_TYPE);
            if (g_type == 0) ksnprintf(s, sizeof(s), "%s (*%s)", _(g_kind), g_ext); else kstrlcpy(s, _("All files"), sizeof(s));
            gfx_round_frame(r.x, r.y, r.w, r.h, 6, bg, C_EDGE);
            gfx_draw_text_clip(r.x + 10, mid(r.y, r.h), s, r.w - 34, C_TEXT, bg);
            arrow(r.x + r.w - 14, r.y + r.h / 2, 0, 1, 8, C_DIM);
        }
    } else if (g_sel >= 0 && g_sel < g_n && !g_ent[g_sel].is_dir) gfx_draw_text_clip(x, mid(r_no().y, BTN_H), g_ent[g_sel].name, r_no().x - x - GAP, C_DIM, C_BG);
    button(r_no(), _("Cancel"), 0, H_NO);
    button(r_ok(), g_save ? _("Save") : _("Open"), (g_save ? g_name.t[0] != 0 : g_sel >= 0 && g_sel < g_n) ? 1 : 2, H_OK);

    if (g_confirm) {
        char s[FS_NAME_LEN + 40];
        const char* b = strrchr(g_cpath, '/');
        r = r_ask();
        gfx_blend_rect(x, y, w, h, C_BG, 150);
        gfx_soft_shadow(r.x, r.y, r.w, r.h, 10, 14, 4, 140);
        gfx_round_frame(r.x, r.y, r.w, r.h, 10, TC(0x262C36), C_EDGE);
        ksnprintf(s, sizeof(s), _("%s already exists."), b ? b + 1 : g_cpath);
        gfx_draw_text_clip(r.x + 16, r.y + 20, s, r.w - 32, C_HEAD, TC(0x262C36));
        gfx_draw_text_clip(r.x + 16, r.y + 42, _("Do you want to replace it?"), r.w - 32, C_TEXT, TC(0x262C36));
        button(r_yes(), _("Replace"), 1, H_YES);
        button(r_no2(), _("Cancel"), 0, H_NO2);
    }
}

/* ── the mouse ── */
int fc_mouse(int mx, int my, int down) {
    if (!g_on) return 0;
    int was = g_over, top = g_top;
    if (!down) g_held = 0;
    g_mx = mx; g_my = my;
    if (g_held) {
        rect_t l = r_list(), b = r_thumb();
        int room = l.h - HEAD_H - 8 - b.h, n = shown() - rows();
        if (room > 0) g_top = ((my - g_held + 1 - l.y - HEAD_H - 4) * n + room / 2) / room;
        top_within();
    }
    g_over = hot(mx, my);
    if (g_over == was && g_top == top) return 0;
    g_gen++;
    return 1;
}
int fc_click(int mx, int my) {
    if (!g_on || !inside(mx, my, g_x, g_y, g_w, g_h)) return 0;
    int id = hot(mx, my);
    char p[FS_PATH_LEN];
    g_gen++;
    if (g_confirm) {                                                 /* (it takes every click) */
        if (id == H_YES) { g_confirm = 0; finish(g_cpath); } else if (id == H_NO2) g_confirm = 0;
        return 1;
    }
    if (g_naming) {                                                  /* (a click elsewhere: no folder; the next one counts) */
        rect_t q = r_row(-1);
        if (id == H_ROW && !g_top) { ed_click(&g_new, q.x + 26, mx); return 1; }
        folder_named(id == H_OK);
        return 1;
    }
    switch (id) {
    case H_UP: up(); return 1;
    case H_NEW: new_folder(); return 1;
    case H_OK: choose(); return 1;
    case H_NO: fc_close(); return 1;
    case H_TYPE:                                                     /* the other one */
        g_type ^= 1;
        load(g_dir);
        return 1;
    case H_NAME: ed_click(&g_name, r_name().x, mx); return 1;
    case H_BY_NAME: case H_BY_DATE: case H_BY_SIZE: {
        int by = id - H_BY_NAME;
        g_back = g_by == by ? !g_back : 0;
        g_by = by;
        sort();
        if (g_sel >= 0) show_sel(); else g_top = 0;
        return 1;
    }
    case H_THUMB: {
        rect_t b = r_thumb();
        if (my >= b.y && my < b.y + b.h) g_held = my - b.y + 1; else { g_top += my < b.y ? -rows() : rows(); top_within(); }
        return 1;
    }
    }
    if (id >= H_ROW) {
        int row = id - H_ROW;
        uint32_t now = timer_ms();
        int dbl = row == g_last_row && now - g_last_ms < 450;
        g_sel = row;
        g_last_row = row;
        g_last_ms = now;
        if (g_save && !g_ent[row].is_dir) ed_set(&g_name, g_ent[row].name, 1);   /* (its name to save over) */
        if (!dbl) return 1;
        if (g_ent[row].is_dir) { child(g_ent[row].name, p, sizeof(p)); load(p); } else choose();
        return 1;
    }
    if (id >= H_PLACE) { load(g_place[id - H_PLACE].path); return 1; }
    if (id >= H_CRUMB) {
        int l = least(g_crumb[id - H_CRUMB].len, (int)sizeof(p) - 1);
        memcpy(p, g_dir, (size_t)l);
        p[l] = 0;
        load(p);
        return 1;
    }
    if (inside(mx, my, r_list().x, r_list().y, r_list().w, r_list().h)) g_sel = -1;
    return 1;
}
void fc_wheel(int dz) {
    if (!g_on || g_confirm) return;
    g_top += dz * 3;
    top_within();
    g_over = hot(g_mx, g_my);
    g_gen++;
}

/* ── the keys ── */
int fc_nav(int code) {
    if (!g_on) return 0;
    int r = rows();
    if (g_confirm) {                                                 /* Replace (Enter), or not (Esc) */
        if (code == KB_ENTER) { g_confirm = 0; finish(g_cpath); }
        else if (code == KB_ESC) { g_confirm = 0; g_gen++; }
        return 1;
    }
    if (g_naming) {
        if (code == KB_ENTER || code == KB_ESC) folder_named(code == KB_ENTER);
        else if (code == KB_SPACE) return 0;
        else ed_nav(&g_new, code);
        return 1;
    }
    if (g_save && ed_nav(&g_name, code)) return 1;
    switch (code) {
    case KB_UP: g_sel = most(0, g_sel - 1); break;
    case KB_DOWN: g_sel++; break;
    case KB_PGUP: g_sel = most(0, g_sel - r); break;
    case KB_PGDN: g_sel += r; break;
    case KB_HOME: g_sel = 0; break;
    case KB_END: g_sel = g_n - 1; break;
    case KB_LEFT: up(); show_sel(); return 1;
    case KB_RIGHT: case KB_ENTER: choose(); return 1;
    case KB_ESC: fc_close(); return 1;
    case KB_TAB: case KB_BACKTAB: {                                  /* the places, in turn */
        int i = code == KB_TAB ? -1 : 0;
        for (int k = 0; k < g_nplace; k++) if (!strcmp(g_dir, g_place[k].path)) i = k;
        if (g_nplace) load(g_place[(i + (code == KB_TAB ? 1 : g_nplace - 1)) % g_nplace].path);
        return 1;
    }
    default: return 0;
    }
    g_sel = least(g_sel, g_n - 1);
    if (g_sel >= 0) show_sel();
    if (g_save && g_sel >= 0 && !g_ent[g_sel].is_dir) ed_set(&g_name, g_ent[g_sel].name, 1);
    g_gen++;
    return 1;
}
void fc_key(char c) {
    if (!g_on) return;
    g_gen++;
    if (g_confirm) {                                                 /* y / Enter: replace; n / Esc: not */
        if (c == 'y' || c == 'Y' || c == '\n') { g_confirm = 0; finish(g_cpath); }
        else if (c == 'n' || c == 'N' || c == 27) g_confirm = 0;
        return;
    }
    if (g_naming || g_save) {                                        /* the keys type a name */
        edit_t* e = g_naming ? &g_new : &g_name;
        if (c == 27) { if (g_naming) folder_named(0); else fc_close(); }
        else if (c == '\n') { if (g_naming) folder_named(1); else save_attempt(); }
        else if (c == 1) e->whole = e->t[0] != 0;
        else if (c == '\b' || c == 127) ed_erase(e, c == 127);
        else if ((unsigned char)c >= 32) ed_char(e, c);
        return;
    }
    if (c == 27) { fc_close(); return; }
    if (c == '\n') { choose(); return; }
    if (c == '\b') { up(); show_sel(); return; }
    /* a letter: the next entry starting with it */
    for (int k = 1; (unsigned char)c > ' ' && k <= g_n; k++) {
        int i = (most(g_sel, 0) + k - (g_sel < 0)) % g_n;
        if (k_tolower((unsigned char)g_ent[i].name[0]) == k_tolower((unsigned char)c)) { g_sel = i; show_sel(); break; }
    }
}

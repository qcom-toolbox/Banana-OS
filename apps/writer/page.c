/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Writer's pages on the screen: drawing them, what is chosen, pictures,
 * scrolling. Everything is in 1/96 inch (layout.h) until Z() */
#include "ui.h"
#include "font.h"

view_t L;
int    g_zoom = 100;
static int g_top, g_left;                /* how far it is scrolled, pixels */
enum { D_NONE, D_VBAR, D_HBAR, D_SIZE };
static int g_drag, g_grip;
static int g_px, g_py, g_pw, g_ph, g_pnew;                            /* the picture that is chosen, on the screen (g_pw 0: none); its width while its corner is dragged */
static struct pic { uint32_t* px; int w, h, bad; } *g_pic;             /* of each one: as last shown */
static int g_npic;

#define GAP     14                       /* between pages */
#define C_BACK  TC(0x12151A)
#define PAPER   0xFFFFFF
#define INK     0x000000
#define CHOSEN  0xB4D2FF

static int Z(int u) { return u >= 0 ? (u * g_zoom + 50) / 100 : -((-u * g_zoom + 50) / 100); }
static int U(int p) { return p * 100 / g_zoom; }
int page_room(void) { return most(D->page_w - D->left - D->right, 60); }

static int page_y(int i) { int y = GAP; for (int k = 0; k < i && k < L.pages; k++) y += Z(L.page[k]) + GAP; return y; }
static int all_h(void) { return page_y(L.pages); }
static int all_w(void) { return Z(D->page_w) + 2 * GAP; }
static int view_w(void) { return VIEW_R; }
static int wide(void) { return all_w() > view_w(); }
static int view_b(void) { return VIEW_B - (wide() ? SB : 0); }
static int view_h(void) { return view_b() - TOP; }
static int page_x(void) { return wide() ? GAP - g_left : (view_w() - Z(D->page_w)) / 2; }
static void keep(void) {
    g_top = most(0, least(g_top, all_h() - view_h()));
    g_left = most(0, least(g_left, all_w() - view_w()));
}
void page_take(void) {
    for (int i = 0; i < g_npic; i++) free(g_pic[i].px);
    free(g_pic);
    g_pic = NULL;
    g_npic = 0;
    lay_end(&L);
    g_top = g_left = g_drag = 0;
}
void page_scroll(int dx, int dy) { lay_doc(&L, D); g_left += dx; g_top += dy; keep(); g_gen++; }
int page_spot(int* x, int* y, int* h) {
    lay_doc(&L, D);
    spot_t s = lay_find(&L, D, g_at, g_end);
    *x = page_x() + Z(s.x);
    *y = TOP + page_y(s.page) - g_top + Z(s.y);
    *h = most(Z(s.h), 4);
    return *y + *h > TOP && *y < view_b();
}
void page_show(void) {
    int x, y, h, m;
    page_spot(&x, &y, &h);
    m = least(24, most(0, (view_h() - h) / 2));
    if (y - m < TOP) g_top -= TOP - (y - m); else if (y + h + m > view_b()) g_top += y + h + m - view_b();
    if (wide()) { if (x < 40) g_left -= 40 - x; else if (x > view_w() - 40) g_left += x - (view_w() - 40); }
    keep();
    g_gen++;
}
void page_zoom(int percent) {
    int x, y, h, seen = page_spot(&x, &y, &h);
    if (!percent) percent = (view_w() - 2 * GAP) * 100 / D->page_w;
    g_zoom = least(most(percent, 40), 250);
    if (seen) { int y2; page_spot(&x, &y2, &h); g_top += y2 - y; }   /* (the cursor stays where it is) */
    keep();
    g_gen++;
}
int page_hit(int x, int y, pos_t* at, int* end) {
    lay_doc(&L, D);
    int inside = y >= TOP && y < view_b() && x < view_w(), v = y - TOP + g_top, i = 0, py = GAP;
    while (i < L.pages - 1 && v >= py + Z(L.page[i]) + GAP / 2) py += Z(L.page[i++]) + GAP;
    *at = lay_hit(&L, D, i, U(x - page_x()), U(v - py), end);
    return inside;
}

/* ── pictures ── */
static void picture_draw(int image, int x, int y, int w, int h) {
    if (image > g_npic) {
        struct pic* m = realloc(g_pic, (size_t)image * sizeof(*m));
        if (!m) return;
        g_pic = m;
        memset(m + g_npic, 0, (size_t)(image - g_npic) * sizeof(*m));
        g_npic = image;
    }
    struct pic* p = &g_pic[image - 1];
    if (!p->bad && (!p->px || ((p->w != w || p->h != h) && g_drag != D_SIZE))) {
        uint32_t* n = picture_read(D->image[image - 1].d, D->image[image - 1].n, w, h);
        if (n) { free(p->px); p->px = n; p->w = w; p->h = h; } else if (!p->px) p->bad = 1;
    }
    if (!p->px) {                                                    /* (a kind it cannot show: its place) */
        box(x, y, x + w, y + h, 0xF0F2F5);
        gfx_round_frame(most(x, 0), most(y, TOP), most(0, least(x + w, W) - most(x, 0)), most(0, least(y + h, H) - most(y, TOP)), 1, 0xF0F2F5, 0xC4CAD4);
        text_at(x + 8, y + 6, x, most(y, TOP), x + w, least(y + h, view_b()), _("Picture"), 0, 1, 13, 0x6A7484);
        return;
    }
    for (int r = most(0, TOP - y); r < h && y + r < view_b(); r++) {
        const uint32_t* s = p->px + (size_t)(p->h == h ? r : r * p->h / h) * (size_t)p->w;
        uint32_t* o = PX + (size_t)(y + r) * (size_t)W;
        for (int c = most(0, -x), e = least(w, view_w() - x); c < e; c++) o[x + c] = s[p->w == w ? c : c * p->w / w];
    }
}
int picture_at(int x, int y, pos_t* at) {
    int e;
    pos_t p;
    if (!page_hit(x, y, &p, &e)) return 0;
    const para_t* q = D->p[p.p];
    for (int o = p.o - 3; o <= p.o; o += 3) {                        /* (the place is before or after it) */
        if (o < 0 || o >= q->n || !doc_look_of(q, o).image || memcmp(q->t + o, "\xEF\xBF\xBC", 3)) continue;
        pos_t was = g_at;
        int end = g_end, px, py, h, qx, qy, qh;
        g_at = (pos_t){ p.p, o }; g_end = 0; page_spot(&px, &py, &h);
        g_at.o += 3; g_end = 1; page_spot(&qx, &qy, &qh);
        g_at = was; g_end = end;
        if (py == qy && x >= px && x < qx && y >= py && y < py + h) { *at = (pos_t){ p.p, o }; return doc_look_of(q, o).image; }
    }
    return 0;
}

/* ── drawing ── */
static void words(const char* t, int n, const frag_t* f, int x, int foot, int italic, uint32_t c) {
    if (g_zoom == 100) { text_foot(x, foot, 0, TOP, view_w(), view_b(), t, n, f->face, italic, f->px, c); return; }
    /* (larger letters are not wider by just as much: each word begins where it does at 100%) */
    for (int i = 0, s; i < n; ) {
        for (s = i; s < n && t[s] == ' '; s++) {}
        for (i = s; i < n && t[i] != ' '; i++) {}
        if (i > s) text_foot(x + Z(lay_width(f->face, f->px, t, s)), foot, 0, TOP, view_w(), view_b(), t + s, i - s, f->face, italic, most(Z(f->px), 2), c);
    }
}
static void slot_draw(const slot_t* s, int x0, int y0, int some, pos_t a, pos_t b) {
    static frag_t f[256];
    const para_t* p = D->p[s->p];
    style_t st = lay_style(D, p);
    int left = s->x + lay_left(D, p), from = some && s->p >= a.p && s->p <= b.p ? (s->p == a.p ? a.o : 0) : 0, to = some && s->p >= a.p && s->p <= b.p ? (s->p == b.p ? b.o : p->n + 1) : 0;
    for (int k = s->l0; k < s->l1; k++) {
        const line_t* l = &p->lay->l[k];
        int ly = s->y + l->y - p->lay->l[s->l0].y, top = y0 + Z(ly), bottom = y0 + Z(ly + l->h), foot = y0 + Z(ly + l->base), end = left + l->x;
        if (bottom + 20 < TOP) continue;
        if (top > view_b()) break;
        int n = lay_frags(D, p, l, f, 256);
        for (int i = 0; i < n; i++) {
            const look_t* o = &f[i].look;
            int u = left + f[i].x, x = x0 + Z(u), w = x0 + Z(u + f[i].w) - x;
            const char* t = p->t + f[i].from;
            int len = f[i].to - f[i].from, q = most(f[i].from, from), r = least(f[i].to, to), flags = doc_flags(D, p, o);
            end = u + f[i].w;
            if (o->mark != NO_COLOR && !o->image) box(x, most(top, TOP), x + w, least(bottom, view_b()), o->mark);
            if (q < r) {
                int xa = q == f[i].from || o->image ? u : u + lay_width(f[i].face, f[i].px, t, q - f[i].from), xb = r == f[i].to || o->image ? u + f[i].w : u + lay_width(f[i].face, f[i].px, t, r - f[i].from);
                box(x0 + Z(xa), most(top, TOP), x0 + Z(xb), least(bottom, view_b()), CHOSEN);
            }
            if (o->image) {
                const image_t* m = &D->image[o->image - 1];
                int iw = f[i].w, ih = most(1, (int)((long)m->h * f[i].w / most(m->w, 1))), alone = some && q == f[i].from && r == f[i].to && a.p == b.p && b.o - a.o == 3;
                if (alone && g_drag == D_SIZE) { iw = g_pnew; ih = most(1, (int)((long)m->h * iw / most(m->w, 1))); }
                int py = foot - Z(ih);
                picture_draw(o->image, x, py, Z(iw), Z(ih));
                if (alone) {
                    g_px = x; g_py = py; g_pw = Z(iw); g_ph = Z(ih);
                    int e = x + g_pw, d = py + g_ph, t1 = TOP, b1 = view_b();
                    box(x - 2, most(py - 2, t1), e + 2, least(py, b1), 0x3A7BD5); box(x - 2, most(d, t1), e + 2, least(d + 2, b1), 0x3A7BD5);
                    box(x - 2, most(py, t1), x, least(d, b1), 0x3A7BD5); box(e, most(py, t1), e + 2, least(d, b1), 0x3A7BD5);
                    box(e - 6, most(d - 6, t1), e + 6, least(d + 6, b1), 0x3A7BD5);
                    box(e - 4, most(d - 4, t1), e + 4, least(d + 4, b1), 0xFFFFFF);
                } else if (q < r) shade(x, most(py, TOP), x + Z(iw), least(py + Z(ih), view_b()), CHOSEN, 110);
                continue;
            }
            uint32_t c = o->color != NO_COLOR ? o->color : o->link ? 0x1F5FBF : st.color != NO_COLOR ? st.color : INK;
            int ft = foot - Z(f[i].up), thick = most(1, Z(f[i].px) / 14);
            if (*t != '\t') words(t, len, &f[i], x, ft, flags & TF_ITALIC, c);
            if (flags & TF_UNDERLINE || o->link) box(x, most(ft + 1 + thick, TOP), x + w, least(ft + 1 + 2 * thick, view_b()), c);
            if (flags & TF_STRIKE) { int y = ft - Z(f[i].px) * 3 / 10; box(x, most(y, TOP), x + w, least(y + thick, view_b()), c); }
        }
        if (to > p->n && k == p->lay->n - 1) box(x0 + Z(end), most(top, TOP), x0 + Z(end + 6), least(bottom, view_b()), CHOSEN);       /* (the paragraph's end is chosen too) */
        if (!k && p->s.list) {
            char t[40];
            look_t o = p->r[0].look;
            int face, px = lay_px(D, p, &o, &face), w;
            lay_label(D, &L, s->p, t, sizeof(t));
            if (p->s.list == PL_BULLET) face = FACE_SANS;
            w = lay_width(face, px, t, (int)strlen(t));
            frag_t g = { .px = px, .face = face };
            int lx = most(left - 24, 0);
            if (lx + w > left - 4) lx = left - 4 - w;
            words(t, (int)strlen(t), &g, x0 + Z(lx), foot, 0, o.color != NO_COLOR ? o.color : st.color != NO_COLOR ? st.color : INK);
        }
    }
    if (p->s.style == PS_QUOTE && s->l1 > s->l0) {
        int y = y0 + Z(s->y), e = y0 + Z(s->y + p->lay->l[s->l1 - 1].y + p->lay->l[s->l1 - 1].h - p->lay->l[s->l0].y);
        box(x0 + Z(left - 12), most(y, TOP), x0 + Z(left - 9), least(e, view_b()), 0xC4CAD4);
    }
}
static void row_draw(const row_t* r, int x0, int y0) {
    const table_t* t = &D->table[r->table - 1];
    int y = y0 + Z(r->y), e = y0 + Z(r->y + r->h), x = r->x, all = 0;
    uint32_t c = t->lines ? 0x8A94A4 : 0xE2E6EC;                     /* (without lines: where the cells are, all the same) */
    if (e < TOP || y > view_b()) return;
    for (int i = 0; i < t->cols; i++) all += t->w[i];
    box(x0 + Z(x), most(y, TOP), x0 + Z(x + all) + 1, least(y + 1, view_b()), c);
    box(x0 + Z(x), most(e, TOP), x0 + Z(x + all) + 1, least(e + 1, view_b()), c);
    for (int i = 0; i <= t->cols; x += i < t->cols ? t->w[i] : 0, i++) box(x0 + Z(x), most(y, TOP), x0 + Z(x) + 1, least(e + 1, view_b()), c);
}
static void bar(int down, int* at, int* len) {
    int room = down ? view_h() : view_w(), all = down ? all_h() : all_w(), where = down ? g_top : g_left;
    *len = all <= room ? room : most(28, (int)((long long)room * room / all));
    *at = all <= room ? 0 : (int)((long long)(room - *len) * where / (all - room));
}
void page_draw(void) {
    pos_t a, b;
    int some = chosen(&a, &b), at, len;
    lay_doc(&L, D);
    keep();
    g_pw = 0;
    box(0, TOP, view_w(), view_b(), C_BACK);
    int x0 = page_x(), w = Z(D->page_w), y = TOP + GAP - g_top, lo = 0, hi = L.ns, r = 0;
    for (int i = 0; i < L.pages && y < view_b(); y += Z(L.page[i++]) + GAP) {
        int h = Z(L.page[i]);
        if (y + h < TOP) continue;
        box(x0 - 1, most(y - 1, TOP), x0 + w + 1, least(y + h + 2, view_b()), TC(0x0B0D10));
        box(x0, most(y, TOP), x0 + w, least(y + h, view_b()), PAPER);
        for (lo = 0, hi = L.ns; lo < hi; ) { int m = (lo + hi) / 2; if (L.s[m].page < i) lo = m + 1; else hi = m; }
        for (int k = lo; k < L.ns && L.s[k].page == i; k++) slot_draw(&L.s[k], x0, y, some, a, b);
        for (; r < L.nr && L.r[r].page < i; r++) {}
        for (; r < L.nr && L.r[r].page == i; r++) row_draw(&L.r[r], x0, y);
    }
    int cx, cy, ch;
    if (!some && page_spot(&cx, &cy, &ch)) box(cx - (g_zoom > 130), most(cy, TOP), cx + 1 + (g_zoom > 70), least(cy + ch, view_b()), INK);
    bar(1, &at, &len);
    box(view_w(), TOP, W, VIEW_B, C_BAR);
    if (len < view_h()) gfx_round_rect(view_w() + 3, TOP + at + 2, SB - 5, len - 4, 3, g_drag == D_VBAR ? C_SEL : C_EDGE);
    if (wide()) {
        bar(0, &at, &len);
        box(0, view_b(), view_w(), VIEW_B, C_BAR);
        gfx_round_rect(at + 2, view_b() + 3, len - 4, SB - 5, 3, g_drag == D_HBAR ? C_SEL : C_EDGE);
    }
}

/* ── the mouse ── */
int page_busy(void) { return g_drag; }
int page_down(int x, int y) {
    int at, len;
    if (g_pw && in(x, y, g_px + g_pw - 8, g_py + g_ph - 8, 16, 16)) { g_drag = D_SIZE; g_pnew = U(g_pw); g_grip = g_px + g_pw - x; return 1; }
    if (x >= view_w() && y >= TOP && y < VIEW_B) {
        bar(1, &at, &len);
        if (y - TOP < at || y - TOP >= at + len) page_scroll(0, y - TOP < at ? 40 - view_h() : view_h() - 40); else { g_drag = D_VBAR; g_grip = y - TOP - at; }
        return 1;
    }
    if (wide() && y >= view_b() && y < VIEW_B) {
        bar(0, &at, &len);
        if (x < at || x >= at + len) page_scroll(x < at ? 40 - view_w() : view_w() - 40, 0); else { g_drag = D_HBAR; g_grip = x - at; }
        return 1;
    }
    return 0;
}
void page_drag(int x, int y) {
    int at, len;
    if (g_drag == D_VBAR) { bar(1, &at, &len); if (view_h() > len) g_top = (int)((long long)(y - TOP - g_grip) * (all_h() - view_h()) / (view_h() - len)); }
    if (g_drag == D_HBAR) { bar(0, &at, &len); if (view_w() > len) g_left = (int)((long long)(x - g_grip) * (all_w() - view_w()) / (view_w() - len)); }
    if (g_drag == D_SIZE) g_pnew = least(most(U(x + g_grip - g_px), 12), page_room());
    keep();
    g_gen++;
}
void page_up(void) {
    int was = g_drag, i = picture();
    g_drag = D_NONE;
    g_gen++;
    if (was != D_SIZE || !i) return;
    const image_t* m = &D->image[i - 1];
    pos_t a, b;
    chosen(&a, &b);
    if (g_pnew != m->w) doc_resize(D, a, g_pnew, most(1, (int)((long)m->h * g_pnew / most(m->w, 1))));
}

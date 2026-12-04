/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "../web/framework_fixtures.h"
#include "browser.h"
#include "../web/image_decode.h"
#include "utf8.h"
#include "gfx.h"
#include "fs.h"
#include "kstring.h"
#include "kheap.h"
#include "timer.h"
#include "task.h"
#include "spinlock.h"
#include "image.h"
#include "rtc.h"
#include "serial.h"
#include "app.h"
#include "gui.h"
#include "../net/http.h"
#include "../web/page.h"
#include "../web/render.h"
#include "media.h"
#include "dlmgr.h"
#include "remote_page.h"
#include "web_policy.h"
#include "../sdk/include/banana_api.h"

/*
 * The web browser's engine. Everything that touches a page (loading,
 * scripts, layout, rendering) happens in restricted user processes; the
 * "browser" task brokers their requests (the network, cookies, downloads)
 * and keeps the validated pixels of each tab. The window - tabs, address
 * bar, menus, history - is an app (apps/browser): it opens tabs here
 * (web_ctl BANANA_WEBCTL_OPEN), shows their pictures (web_draw) and passes
 * them the mouse and keys (web_event, web_ctl). A tab reads and writes
 * files (file://, uploads, downloads) as the user its app runs as.
 *
 * Tabs: each holds its own page, history, scroll position and status;
 * the ones shown are laid out and drawn, every tab's timers keep running.
 */

#define MAX_TABS  16                    /* (all apps' tabs together) */
#define BV_BASE   64                    /* tab n is view BV_BASE + n (web_* calls; webview.c's are below) */

#define HOME_URL  "about:home"
#define HIST_MAX  24
#define URL_MAX   HTTP_URL_MAX        /* addresses can carry kilobytes (challenge tokens) */
#define MAX_DOC   (8u << 20)

enum { CMD_NONE = 0, CMD_CLICK, CMD_GO, CMD_BACK, CMD_FWD, CMD_RELOAD, CMD_KEY, CMD_DOWNLOAD,
       CMD_PICK, CMD_PASTE, CMD_LIVE };

typedef struct { int kind, x, y; char* str; } cmd_t;
#define TAB_CMDS 32

typedef struct {
    int      used, owner, closing;
    fs_cred_t cred;                       /* its app's user: files read and written as that one */
    page_t*  page;
    char     addr[URL_MAX];               /* where it is (or is going) */
    char     title[128];
    char     status[160];
    int      status_err;
    int      loading;
    int      scroll, page_h;
    char     hist[HIST_MAX][URL_MAX];
    int      hist_n, hist_pos;
    /* its picture: w x h asked for, pw x ph made; laid out and drawn while shown */
    int      w, h, shown;
    uint32_t* px;
    int      pw, ph, render_req;
    int      flags;                       /* BANANA_WEB_* for web_poll */
    cmd_t    cmds[TAB_CMDS];
    int      chead, ctail;
    /* what the page asks of the window */
    char     alert[256];
    char     newtab[URL_MAX];
    int      newtab_on;
    int      pick_on;                     /* an <input type=file> wants a file: BANANA_WEBCTL_PICK */
    dom_node_t* pick_node;
    /* text selection, in page coordinates */
    int      sel_on, sx0, sy0, sx1, sy1;
    /* keydown / keyup for games: the page was told it is down, and its keydown prevented the default */
    uint8_t  live_down[256], live_prev[256];
    int      dl_follow;                   /* the download its status line follows */
    uint32_t gen;                         /* changes with what web_ctl STATE says */
} tab_t;

static int        g_task = -1;
static tab_t*     g_tabs[MAX_TABS];
static spinlock_t g_tabs_lock;           /* (opening and closing: the apps' calls and the task) */
static tab_t*     g_status_tab;          /* the tab a load reports to */
static tab_t*     g_work_tab;            /* whose page the engine works on (engine_crashed, set_status) */

static page_env_t g_env;
static uint32_t   g_page_mem = 48u << 20;
#ifdef __x86_64__
static int g_use_libjs=1;
#else
static int g_use_libjs;
#endif
int browser_uses_libjs(void){return g_use_libjs;}
int browser_use_libjs(int enabled){
    if(enabled&&fs_find_file("/apps/libjsworker/app-x86_64")<0)return -1;
    g_use_libjs=!!enabled;return 0;
}
static page_t* browser_new_page(void){
    return g_use_libjs?remote_page_new_libjs(&g_env,g_page_mem):remote_page_new(&g_env,g_page_mem);
}


/* ══ cookies ══════════════════════════════════════════════════════════
 * A jar of name=value per host (or per Domain=), sent back to that host
 * and its subdomains. Cookies with Expires / Max-Age (a site's "remember
 * me", Google's consent choice...) are kept in ~/.config/browser/cookies,
 * so they survive a reboot on an installed system; session cookies are
 * forgotten when the browser closes. */

#define COOKIES     128
#define COOKIE_FILE fs_home_join("/.config/browser/cookies")
typedef struct { char domain[96]; char name[64]; char value[1024]; int persist; int httponly; } cookie_t;
static cookie_t g_cookies[COOKIES];
static int g_ncookies;
static int g_cookies_dirty, g_cookies_loaded;

static void url_host(const char* url, char* host, int cap) {
    const char* p = strstr(url, "://");
    p = p ? p + 3 : url;
    int n = 0;
    while (p[n] && p[n] != '/' && p[n] != ':' && p[n] != '?' && p[n] != '#' && n < cap - 1) { host[n] = p[n]; n++; }
    host[n] = 0;
    for (char* c = host; *c; c++) if (*c >= 'A' && *c <= 'Z') *c += 32;
}

static int domain_match(const char* host, const char* domain) {
    size_t h = strlen(host), d = strlen(domain);
    if (h < d) return 0;
    if (strcmp(host + h - d, domain) != 0) return 0;
    return h == d || host[h - d - 1] == '.';
}

static void cookie_header(const char* url, char* out, int cap) {
    char host[96];
    url_host(url, host, sizeof(host));
    out[0] = 0;
    int any = 0;
    for (int i = 0; i < g_ncookies; i++) {
        if (!domain_match(host, g_cookies[i].domain)) continue;
        if (!any) kstrlcat(out, "Cookie: ", (size_t)cap);
        else kstrlcat(out, "; ", (size_t)cap);
        kstrlcat(out, g_cookies[i].name, (size_t)cap);
        kstrlcat(out, "=", (size_t)cap);
        kstrlcat(out, g_cookies[i].value, (size_t)cap);
        any = 1;
    }
    if (any) kstrlcat(out, "\r\n", (size_t)cap);
}

/* http.c asks for every request of a redirect chain: a consent page that
 * sets a cookie and redirects back must see it sent on the next hop */
static char g_cookie_hdr[8192];
static const char* headers_for(void* ctx, const char* url) {
    (void)ctx;
    cookie_header(url, g_cookie_hdr, sizeof(g_cookie_hdr));
    return g_cookie_hdr[0] ? g_cookie_hdr : NULL;
}

/* "Wed, 21 Oct 2015 07:28:00 GMT": 1 if that is before now (rough: the
 * RTC keeps local time, a day either way is fine for cookies) */
static int expires_past(const char* s) {
    static const char* const mon[12] = { "jan", "feb", "mar", "apr", "may", "jun", "jul", "aug", "sep", "oct", "nov", "dec" };
    while (*s && !k_isdigit(*s)) s++;
    uint32_t day = 0, year = 0;
    s += k_parse_u32(s, &day);
    while (*s == ' ' || *s == '-') s++;
    int m = -1;
    for (int i = 0; i < 12; i++) if (strncasecmp(s, mon[i], 3) == 0) m = i;
    while (*s && !k_isdigit(*s)) s++;
    k_parse_u32(s, &year);
    if (year < 100) year += 2000;
    if (m < 0 || !year) return 0;
    rtc_datetime_t now;
    uint32_t utc = rtc_now_utc();                   /* (a cookie's date is GMT's) */
    if (!utc) return 0;
    rtc_split_time(utc, &now);
    uint32_t a = year * 400 + (uint32_t)m * 32 + day, b = now.year * 400u + (now.month - 1u) * 32u + now.day;
    return a < b;
}

/* from_js: document.cookie - it can neither make nor change an HttpOnly cookie */
static void cookie_set(const char* host, const char* line, int from_js) {
    /* name=value; Domain=x; Path=/; Expires=...; Max-Age=...; HttpOnly */
    char name[64], value[1024], domain[96];
    int n = 0;
    while (line[n] && line[n] != '=' && line[n] != ';' && n < 63) { name[n] = line[n]; n++; }
    name[n] = 0;
    while (n && name[n - 1] == ' ') name[--n] = 0;
    if (line[n] != '=' || !name[0]) return;
    const char* v = strchr(line, '=') + 1;
    int vn = 0;
    while (v[vn] && v[vn] != ';' && vn < (int)sizeof(value) - 1) { value[vn] = v[vn]; vn++; }
    value[vn] = 0;
    kstrlcpy(domain, host, sizeof(domain));
    int expired = 0, persist = 0, httponly = 0;
    for (const char* a = strchr(line, ';'); a; a = strchr(a + 1, ';')) {
        const char* s = a + 1;
        while (*s == ' ') s++;
        if (strncasecmp(s, "httponly", 8) == 0 && !from_js) httponly = 1;
        else if (strncasecmp(s, "domain=", 7) == 0) {
            s += 7;
            if (*s == '.') s++;
            int k = 0;
            while (s[k] && s[k] != ';' && k < 95) { domain[k] = (char)(s[k] >= 'A' && s[k] <= 'Z' ? s[k] + 32 : s[k]); k++; }
            domain[k] = 0;
            if (!domain_match(host, domain)) return;          /* not for another site */
        } else if (strncasecmp(s, "max-age=", 8) == 0) {
            if (s[8] == '0' || s[8] == '-') expired = 1;
            else persist = 1;
        } else if (strncasecmp(s, "expires=", 8) == 0) {
            if (expires_past(s + 8)) expired = 1;
            else persist = 1;
        }
    }
    g_cookies_dirty = 1;
    for (int i = 0; i < g_ncookies; i++) {
        if (strcmp(g_cookies[i].name, name) == 0 && strcmp(g_cookies[i].domain, domain) == 0) {
            if (from_js && g_cookies[i].httponly) return;
            if (expired) { g_cookies[i] = g_cookies[--g_ncookies]; return; }
            kstrlcpy(g_cookies[i].value, value, sizeof(g_cookies[i].value));
            g_cookies[i].persist = persist;
            g_cookies[i].httponly = httponly;
            return;
        }
    }
    if (expired) return;
    if (g_ncookies == COOKIES) { memmove(&g_cookies[0], &g_cookies[1], sizeof(cookie_t) * (COOKIES - 1)); g_ncookies--; }
    cookie_t* c = &g_cookies[g_ncookies++];
    kstrlcpy(c->domain, domain, sizeof(c->domain));
    kstrlcpy(c->name, name, sizeof(c->name));
    kstrlcpy(c->value, value, sizeof(c->value));
    c->persist = persist;
    c->httponly = httponly;
}

/* document.cookie: what the page's scripts may read */
static void env_cookie_get(void* ctx, const char* url, char* out, int cap) {
    (void)ctx;
    char host[96];
    url_host(url, host, sizeof(host));
    out[0] = 0;
    for (int i = 0; i < g_ncookies; i++) {
        if (g_cookies[i].httponly || !domain_match(host, g_cookies[i].domain)) continue;
        if (out[0]) kstrlcat(out, "; ", (size_t)cap);
        kstrlcat(out, g_cookies[i].name, (size_t)cap);
        kstrlcat(out, "=", (size_t)cap);
        kstrlcat(out, g_cookies[i].value, (size_t)cap);
    }
}

static void env_cookie_set(void* ctx, const char* url, const char* line) {
    (void)ctx;
    char host[96];
    url_host(url, host, sizeof(host));
    if (host[0]) cookie_set(host, line, 1);
}

/* the persistent cookies, one per line: domain TAB name TAB value */
static void cookies_save(void) {
    if (!g_cookies_dirty) return;
    g_cookies_dirty = 0;
    uint32_t cap = 256, n = 0;
    for (int i = 0; i < g_ncookies; i++) cap += (uint32_t)(strlen(g_cookies[i].domain) + strlen(g_cookies[i].name) + strlen(g_cookies[i].value) + 14);
    char* buf = (char*)kmalloc(cap);
    if (!buf) return;
    buf[0] = 0;
    for (int i = 0; i < g_ncookies; i++) {
        if (!g_cookies[i].persist) continue;
        n += (uint32_t)ksnprintf(buf + n, cap - n, "%s%s\t%s\t%s\n", g_cookies[i].httponly ? "#HttpOnly_" : "",
                                 g_cookies[i].domain, g_cookies[i].name, g_cookies[i].value);
    }
    fs_mkdir_p(fs_home_join("/.config/browser"));
    fs_write_path(COOKIE_FILE, buf, n);
    kfree(buf);
}

static const char* tab_in(const char* s, char c, size_t n) {
    for (size_t i = 0; i < n; i++) if (s[i] == c) return s + i;
    return NULL;
}

static void cookies_load(void) {
    if (g_cookies_loaded) return;
    g_cookies_loaded = 1;
    int fi = fs_find_file(COOKIE_FILE);
    if (fi < 0) return;
    fs_file_t* f = fs_get_file(fi);
    if (!f) return;
    const char* p = f->content;
    while (*p && g_ncookies < COOKIES) {
        const char* e = strchr(p, '\n');
        if (!e) e = p + strlen(p);
        const char* t1 = tab_in(p, '\t', (size_t)(e - p));
        const char* t2 = t1 ? tab_in(t1 + 1, '\t', (size_t)(e - t1 - 1)) : NULL;
        if (t1 && t2) {
            cookie_t* c = &g_cookies[g_ncookies++];
            memset(c, 0, sizeof(*c));
            int dl = (int)(t1 - p), nl = (int)(t2 - t1 - 1), vl = (int)(e - t2 - 1);
            if (dl > 95) dl = 95;
            if (nl > 63) nl = 63;
            if (vl > 1023) vl = 1023;
            memcpy(c->domain, p, (size_t)dl);
            memcpy(c->name, t1 + 1, (size_t)nl);
            memcpy(c->value, t2 + 1, (size_t)vl);
            c->persist = 1;
            if (strncmp(c->domain, "#HttpOnly_", 10) == 0) {
                memmove(c->domain, c->domain + 10, strlen(c->domain + 10) + 1);
                c->httponly = 1;
            }
        }
        p = *e ? e + 1 : e;
    }
}

/* ══ downloads ════════════════════════════════════════════════════════
 * A page load whose answer is not something to show (a program, an
 * archive, a .bpk, "Content-Disposition: attachment") is saved to
 * ~/Downloads instead; "Save link as" / "Save page as" always save. */

#define DOWNLOAD_DIR fs_home_join("/Downloads")

typedef struct {
    int      force;          /* save whatever comes */
    int      ram;            /* wanted in RAM (a sound for a page), not saved */
    int      handoff;        /* a page load: a download goes to the download manager (dlmgr.c) */
    int      handed;         /* ... and did: this fetch was stopped at its first bytes */
    int      active;         /* the answer turned out to be a download */
    char     name[96];       /* from Content-Disposition */
    uint32_t reported;       /* bytes at the last progress message */
    /* a download goes straight into its file in ~/Downloads as it comes (it
     * was all kept in RAM first: the free memory capped its size) */
    int      open;           /* the file is made: fidx, path */
    int      fidx;
    int      werr;           /* the file could not be written */
    uint32_t got;
    char     path[FS_PATH_LEN];
    char     fname[FS_NAME_LEN];   /* its name, from the answer's address and type */
    char     ctype[96];            /* (kept from the headers for its first bytes) */
} dl_t;

typedef struct { char* buf; uint32_t n, cap; int too_big; uint32_t limit; dl_t* dl; } body_t;

static void set_status(const char* s, int err);
static void download_name(const char* url, const char* hint, const char* ctype, char* out, int cap);
static void download_path(const char* name, char* path, int cap);
static void download_done(const char* path, uint32_t len);

/* the download's file, made when the answer turns out to be one */
static void dl_open(dl_t* dl) {
    if (dl->open || !dl->fname[0]) return;
    download_path(dl->fname, dl->path, sizeof(dl->path));
    dl->fidx = fs_create(dl->path);
    if (dl->fidx < 0 || fs_write(dl->fidx, "", 0) != 0) { dl->fidx = -1; return; }   /* (else: in RAM, as before) */
    dl->open = 1;
}

/* a download that did not finish: its part goes */
static void dl_abort(dl_t* dl) {
    if (!dl || !dl->open) return;
    fs_delete(dl->path, 0);
    dl->open = 0;
}

static int displayable(const char* ct) {
    if (!ct[0]) return 1;
    static const char* const show[] = {
        "text/", "image/", "application/xhtml", "application/json", "application/javascript",
        "application/x-javascript", "application/xml", "application/rss", "application/atom", "application/ld+json",
    };
    for (unsigned i = 0; i < sizeof(show) / sizeof(show[0]); i++)
        if (strncasecmp(ct, show[i], strlen(show[i])) == 0) return 1;
    return 0;
}

/* files (by their name) that are downloaded whatever the server calls
 * them: videos, sound, archives, documents, programs, disk images */
static int download_ext(const char* url) {
    static const char* const EXT[] = {
        "mp4", "m4v", "mkv", "webm", "avi", "mov", "wmv", "flv", "mpg", "mpeg", "ts", "3gp", "ogv",
        "mp3", "m4a", "aac", "flac", "ogg", "oga", "opus", "wav", "wma",
        "zip", "7z", "rar", "gz", "tgz", "bz2", "xz", "tar", "iso", "img", "dmg",
        "pdf", "doc", "docx", "xls", "xlsx", "ppt", "pptx", "odt", "ods", "epub",
        "exe", "msi", "deb", "rpm", "apk", "bin", "bpk",
    };
    const char* p = strstr(url, "://");
    p = p ? p + 3 : url;
    const char* path = strchr(p, '/');
    if (!path) return 0;
    const char* end = path;
    while (*end && *end != '?' && *end != '#') end++;
    const char* dot = NULL;
    for (const char* q = path; q < end; q++) { if (*q == '.') dot = q; if (*q == '/') dot = NULL; }
    if (!dot) return 0;
    int n = (int)(end - dot - 1);
    for (unsigned i = 0; i < sizeof(EXT) / sizeof(EXT[0]); i++)
        if ((int)strlen(EXT[i]) == n && strncasecmp(dot + 1, EXT[i], (size_t)n) == 0) return 1;
    return 0;
}

/* filename="x" (or filename=x) from a Content-Disposition header, if any */
static int disposition(const char* raw, char* name, int cap, int* attachment) {
    *attachment = 0;
    name[0] = 0;
    for (const char* l = raw; l && *l; ) {
        const char* e = strchr(l, '\n');
        if (strncasecmp(l, "Content-Disposition:", 20) == 0) {
            const char* v = l + 20;
            const char* end = e ? e : v + strlen(v);
            while (*v == ' ') v++;
            if (strncasecmp(v, "attachment", 10) == 0) *attachment = 1;
            for (const char* p = v; p < end; p++) {
                if (strncasecmp(p, "filename=", 9) != 0) continue;
                p += 9;
                int q = *p == '"';
                if (q) p++;
                int n = 0;
                while (p < end && *p != '\r' && (q ? *p != '"' : *p != ';') && n < cap - 1) name[n++] = *p++;
                name[n] = 0;
                break;
            }
            return 1;
        }
        l = e ? e + 1 : NULL;
    }
    return 0;
}

/* every response's headers (redirects included): keep its cookies */
static void on_headers(void* ctx, const http_response_t* r, const char* raw) {
    body_t* b = (body_t*)ctx;
    if (b && b->dl && r->status >= 200 && r->status < 300) {
        int attach;
        char fname[96];
        disposition(raw, fname, sizeof(fname), &attach);
        if (b->dl->force || attach || !displayable(r->content_type) || download_ext(r->final_url)) {
            b->dl->active = 1;
            b->limit = FS_MAX_FILE_SIZE;
            if (fname[0]) kstrlcpy(b->dl->name, fname, sizeof(b->dl->name));
        }
        /* what its file would be called (the answer may still turn out to be one) */
        kstrlcpy(b->dl->ctype, r->content_type, sizeof(b->dl->ctype));
        download_name(r->final_url, b->dl->name, r->content_type, b->dl->fname, sizeof(b->dl->fname));
    }
    char host[96];
    url_host(r->final_url, host, sizeof(host));
    for (const char* l = raw; l && *l; ) {
        const char* e = strchr(l, '\n');
        if (strncasecmp(l, "Set-Cookie:", 11) == 0) {
            char line[2048];
            const char* v = l + 11;
            while (*v == ' ') v++;
            int n = 0;
            while (v + n < (e ? e : v + strlen(v)) && v[n] != '\r' && n < 2047) { line[n] = v[n]; n++; }
            line[n] = 0;
            cookie_set(host, line, 0);
        }
        l = e ? e + 1 : NULL;
    }
}


/* ══ clock for Date / PHP date() ══════════════════════════════════════ */

static void kernel_clock(script_tm_t* tm) {
    rtc_datetime_t dt;
    memset(tm, 0, sizeof(*tm));
    if (rtc_read_datetime(&dt) != 0) { tm->year = 2026; tm->month = 1; tm->day = 1; return; }
    tm->year = dt.year;
    tm->month = dt.month;
    tm->day = dt.day;
    tm->hour = dt.hour;
    tm->minute = dt.minute;
    tm->second = dt.second;
    /* Zeller-style weekday, 0 = Sunday */
    int y = dt.year, m = dt.month;
    if (m < 3) { m += 12; y--; }
    int k = y % 100, j = y / 100;
    int h = (dt.day + 13 * (m + 1) / 5 + k + k / 4 + j / 4 + 5 * j) % 7;   /* 0 = Saturday */
    tm->wday = (h + 6) % 7;
}

void web_init(void) {
    script_clock = kernel_clock;
}

/* ══ small helpers ════════════════════════════════════════════════════ */

/* a web view or a media stream is fetching: not the browser's business - its
 * own task stays quiet (the browser's task, loading a page meanwhile, not) */
#define QUIET_MAX 8
static int g_quiet_pid[QUIET_MAX], g_quiet_n[QUIET_MAX];
static spinlock_t g_quiet_lock;
static void quiet_on(void) {
    int me = task_current_pid(), free_slot = -1;
    spin_lock(&g_quiet_lock);
    for (int i = 0; i < QUIET_MAX; i++) {
        if (g_quiet_n[i] && g_quiet_pid[i] == me) { g_quiet_n[i]++; spin_unlock(&g_quiet_lock); return; }
        if (!g_quiet_n[i] && free_slot < 0) free_slot = i;
    }
    if (free_slot >= 0) { g_quiet_pid[free_slot] = me; g_quiet_n[free_slot] = 1; }
    spin_unlock(&g_quiet_lock);
}
static void quiet_off(void) {
    int me = task_current_pid();
    spin_lock(&g_quiet_lock);
    for (int i = 0; i < QUIET_MAX; i++) if (g_quiet_n[i] && g_quiet_pid[i] == me) { g_quiet_n[i]--; break; }
    spin_unlock(&g_quiet_lock);
}
static int quiet(void) {
    int me = task_current_pid();
    for (int i = 0; i < QUIET_MAX; i++) if (g_quiet_n[i] && g_quiet_pid[i] == me) return 1;
    return 0;
}

static void set_status(const char* s, int err) {
    if (quiet()) return;
    tab_t* t = g_status_tab ? g_status_tab : g_work_tab;
    if (!t) return;
    kstrlcpy(t->status, s, sizeof(t->status));
    t->status_err = err;
    t->gen++;
}

/* growable text buffer for generated pages */
typedef struct { char* s; uint32_t n, cap; } sbuf_t;

static void sb_add(sbuf_t* b, const char* s, uint32_t n) {
    if (b->n + n + 1 > b->cap) {
        uint32_t cap = (b->n + n + 1) * 2 + 1024;
        char* ns = (char*)kmalloc(cap);
        if (!ns) return;
        if (b->s) { memcpy(ns, b->s, b->n); kfree(b->s); }
        b->s = ns;
        b->cap = cap;
    }
    memcpy(b->s + b->n, s, n);
    b->n += n;
    b->s[b->n] = 0;
}

static void sb_str(sbuf_t* b, const char* s) { sb_add(b, s, (uint32_t)strlen(s)); }

static void sb_esc(sbuf_t* b, const char* s, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) {
        char c = s[i];
        if (c == '<') sb_str(b, "&lt;");
        else if (c == '>') sb_str(b, "&gt;");
        else if (c == '&') sb_str(b, "&amp;");
        else if (c == '"') sb_str(b, "&quot;");
        else sb_add(b, &c, 1);
    }
}

/* ── about:downloads: the downloads, like Chrome's page ──────────────── */

static void fmt_bytes(uint32_t b, char* o, int cap) {
    if (b >= (1u << 30)) ksnprintf(o, (size_t)cap, "%u.%u GB", b >> 30, ((b >> 20) & 1023) * 10 / 1024);
    else if (b >= (10u << 20)) ksnprintf(o, (size_t)cap, "%u MB", (b + (1u << 19)) >> 20);
    else if (b >= (1u << 20)) ksnprintf(o, (size_t)cap, "%u.%u MB", b >> 20, ((b >> 10) & 1023) * 10 / 1024);
    else if (b >= 1024) ksnprintf(o, (size_t)cap, "%u KB", (b + 512) >> 10);
    else ksnprintf(o, (size_t)cap, "%u B", b);
}

static const char DL_CSS[] =
    "body{margin:0;background:#f1f3f4;font-family:sans-serif;color:#202124}"
    ".bar{background:#fff;padding:14px 24px;border-bottom:1px solid #dadce0;display:flex;align-items:center}"
    ".bar h1{font-size:20px;font-weight:normal;margin:0;flex:1}"
    ".bar a,.acts a{color:#1a73e8;text-decoration:none}"
    ".list{max-width:680px;margin:24px auto;padding:0 16px}"
    ".card{background:#fff;border-radius:8px;box-shadow:0 1px 3px rgba(60,64,67,.3);padding:14px 16px;margin-bottom:12px;display:flex}"
    ".icon{width:40px;height:40px;margin-right:16px;background:#e8f0fe;border-radius:6px;text-align:center;line-height:40px;color:#1a73e8;font-weight:bold;font-size:12px}"
    ".main{flex:1;min-width:0}"
    ".name{font-weight:bold;color:#1a73e8;text-decoration:none}"
    ".gone{color:#80868b;text-decoration:line-through;font-weight:bold}"
    ".url{color:#5f6368;font-size:13px;margin:2px 0 6px;overflow:hidden;white-space:nowrap}"
    ".st{font-size:13px;color:#5f6368;margin-bottom:6px}"
    ".err{color:#d93025}"
    ".prog{height:4px;background:#e8eaed;border-radius:2px;margin:8px 0}"
    ".prog div{height:4px;background:#1a73e8;border-radius:2px}"
    ".acts a{margin-right:18px;font-size:14px}"
    ".x{color:#5f6368;text-decoration:none;font-size:16px;margin-left:12px}"
    ".empty{text-align:center;color:#5f6368;margin-top:90px}";

static char* downloads_html(uint32_t* len) {
    sbuf_t b = { 0, 0, 0 };
    char t[160], s1[24], s2[24], s3[24];
    sb_str(&b, "<html><head><title>Downloads</title><style>");
    sb_str(&b, DL_CSS);
    sb_str(&b, "</style></head><body><div class=bar><h1>Downloads</h1>"
               "<a href=\"about:downloads?folder=1\">Open Downloads folder</a>&nbsp;&nbsp;&nbsp;"
               "<a href=\"about:downloads?clear=1\">Clear all</a></div><div class=list>");
    dlm_info_t d;
    int n = 0, running = 0;
    for (int i = 0; dlm_get(i, &d); i++, n++) {
        int live = d.state == DLM_RUNNING || d.state == DLM_QUEUED;
        running |= live;
        int gone = d.state == DLM_DONE && fs_find_file(d.path) < 0;
        /* the file's kind, as Chrome's icon */
        const char* dot = strrchr(d.name, '.');
        char ext[6] = "FILE";
        if (dot && dot[1] && strlen(dot + 1) <= 4) { kstrlcpy(ext, dot + 1, sizeof(ext)); for (char* p = ext; *p; p++) if (*p >= 'a' && *p <= 'z') *p -= 32; }
        sb_str(&b, "<div class=card><div class=icon>");
        sb_esc(&b, ext, (uint32_t)strlen(ext));
        sb_str(&b, "</div><div class=main>");
        if (d.state == DLM_DONE && !gone) {
            ksnprintf(t, sizeof(t), "<a class=name href=\"about:downloads?open=%d\">", d.id);
            sb_str(&b, t);
            sb_esc(&b, d.name, (uint32_t)strlen(d.name));
            sb_str(&b, "</a>");
        } else {
            sb_str(&b, gone || d.state == DLM_CANCELLED || d.state == DLM_FAILED ? "<span class=gone>" : "<span class=name>");
            sb_esc(&b, d.name, (uint32_t)strlen(d.name));
            sb_str(&b, "</span>");
        }
        sb_str(&b, "<div class=url>");
        sb_esc(&b, d.url, (uint32_t)strlen(d.url));
        sb_str(&b, "</div>");
        if (d.state == DLM_RUNNING) {
            fmt_bytes(d.got, s1, sizeof(s1));
            if (d.total) {
                fmt_bytes(d.total, s2, sizeof(s2));
                ksnprintf(t, sizeof(t), "<div class=prog><div style=\"width:%u%%\"></div></div>", (uint32_t)((uint64_t)d.got * 100 / d.total));
                sb_str(&b, t);
            }
            fmt_bytes(d.rate, s3, sizeof(s3));
            if (d.total && d.rate) {
                uint32_t left = (d.total - d.got) / d.rate;
                char eta[32];
                if (left >= 3600) ksnprintf(eta, sizeof(eta), "%u h %u min left", left / 3600, left / 60 % 60);
                else if (left >= 60) ksnprintf(eta, sizeof(eta), "%u min left", (left + 30) / 60);
                else ksnprintf(eta, sizeof(eta), "%u s left", left);
                ksnprintf(t, sizeof(t), "<div class=st>%s/s - %s of %s, %s</div>", s3, s1, s2, eta);
            } else if (d.total) ksnprintf(t, sizeof(t), "<div class=st>%s of %s</div>", s1, s2);
            else ksnprintf(t, sizeof(t), "<div class=st>%s%s%s</div>", s1, d.rate ? ", " : "", d.rate ? s3 : "");
            sb_str(&b, t);
        } else if (d.state == DLM_QUEUED) sb_str(&b, "<div class=st>Waiting for another download to finish...</div>");
        else if (d.state == DLM_DONE) {
            fmt_bytes(d.got, s1, sizeof(s1));
            ksnprintf(t, sizeof(t), "<div class=st>%s%s</div>", s1, gone ? " - Deleted" : "");
            sb_str(&b, t);
        } else if (d.state == DLM_FAILED) {
            sb_str(&b, "<div class=\"st err\">Failed - ");
            sb_esc(&b, d.err, (uint32_t)strlen(d.err));
            sb_str(&b, "</div>");
        } else sb_str(&b, "<div class=st>Cancelled</div>");
        sb_str(&b, "<div class=acts>");
        if (live) ksnprintf(t, sizeof(t), "<a href=\"about:downloads?cancel=%d\">Cancel</a>", d.id);
        else if (d.state == DLM_DONE && !gone) ksnprintf(t, sizeof(t), "<a href=\"about:downloads?show=%d\">Show in folder</a>", d.id);
        else ksnprintf(t, sizeof(t), "<a href=\"about:downloads?retry=%d\">Retry</a>", d.id);
        sb_str(&b, t);
        sb_str(&b, "</div></div>");
        if (!live) {
            ksnprintf(t, sizeof(t), "<a class=x href=\"about:downloads?remove=%d\" title=\"Remove from list\">X</a>", d.id);
            sb_str(&b, t);
        }
        sb_str(&b, "</div>");
    }
    if (!n) sb_str(&b, "<div class=empty>Files you download appear here</div>");
    sb_str(&b, "</div>");
    if (running) sb_str(&b, "<script>setTimeout(function(){location.reload()},1000)</script>");
    sb_str(&b, "</body></html>");
    *len = b.n;
    return b.s;
}

/* a button of about:downloads: "cancel=3", "open=3", "clear=1"... */
static void downloads_action(const char* q) {
    const char* eq = strchr(q, '=');
    uint32_t id = 0;
    if (eq) k_parse_u32(eq + 1, &id);
    dlm_info_t d;
    if (!strncmp(q, "cancel=", 7)) dlm_cancel((int)id);
    else if (!strncmp(q, "retry=", 6)) dlm_retry((int)id);
    else if (!strncmp(q, "remove=", 7)) dlm_remove((int)id);
    else if (!strncmp(q, "clear=", 6)) dlm_clear();
    else if (!strncmp(q, "folder=", 7)) { fs_mkdir_p(DOWNLOAD_DIR); gui_open_files(DOWNLOAD_DIR); }
    else if (!strncmp(q, "open=", 5) && dlm_find((int)id, &d) && d.state == DLM_DONE) gui_launch_file(d.path);
    else if (!strncmp(q, "show=", 5) && dlm_find((int)id, &d)) {
        char dir[FS_PATH_LEN];
        kstrlcpy(dir, d.path, sizeof(dir));
        char* sl = strrchr(dir, '/');
        if (sl) *sl = 0;
        gui_open_files_at(dir, d.name);
    }
}

/* ══ built-in pages ═══════════════════════════════════════════════════ */

static const char HOME_HTML[] =
    "<!DOCTYPE html><html><head><title>Banana Browser</title>\n"
    "<style>\n"
    " body { background: #fdf6d8; color: #222; margin: 0; }\n"
    " .top { background: #f4d35e; padding: 14px 20px; border-bottom: 3px solid #c9a227; }\n"
    " .top h1 { margin: 0; font-size: 28px; color: #4a3b00; }\n"
    " .main { padding: 6px 20px; }\n"
    " .card { background: #fff; border: 1px solid #e0d39a; padding: 8px 12px; margin: 10px 0; }\n"
    " h2 { font-size: 16px; color: #6b5300; margin: 2px 0 6px 0; }\n"
    " a { color: #1a5fb4; }\n"
    " #clock { font-weight: bold; color: #2a7a3a; }\n"
    " code { background: #f1ead0; }\n"
    "</style></head><body>\n"
    "<div class=\"top\"><h1>Banana Browser</h1>The web browser of Banana OS</div>\n"
    "<div class=\"main\">\n"
    "<div class=\"card\"><h2>Start here</h2><ul>\n"
    " <li><a href=\"http://localhost/\">http://localhost/</a> - this machine's web server (start it with <code>httpd start</code>)</li>\n"
    " <li><a href=\"http://localhost/demo.php\">http://localhost/demo.php</a> - a PHP page run by httpd</li>\n"
    " <li><a href=\"http://example.com/\">http://example.com/</a> - a page on the Internet</li>\n"
    " <li><a href=\"file:///home/banana\">file:///home/banana</a> - your files</li>\n"
    " <li><a href=\"about:frameworks\">Framework demos</a> - React, Vue, Alpine, Astro and Tailwind CSS (offline)</li>\n"
    " <li><a href=\"https://swm.mxtpasontop.fr/\">SuperWebManager</a> - the real-site browser compatibility test target</li>\n"
    "</ul></div>\n"
    "<div class=\"card\"><h2>JavaScript</h2>\n"
    "<p>The time is <span id=\"clock\">...</span>. You clicked <b id=\"n\">0</b> times.\n"
    "<button onclick=\"document.getElementById('n').textContent = ++clicks\">Click me</button></p>\n"
    "<p><input id=\"who\" placeholder=\"Type your name\" oninput=\"hello()\"> <span id=\"hi\"></span></p>\n"
    "</div>\n"
    "<div class=\"card\"><h2>Keys</h2>Ctrl+L: address bar - Ctrl+N: new tab - Ctrl+W: close tab - "
    "Backspace: back - arrows, space, PgUp, PgDn: scroll - Ctrl+R: reload - drag over text to select it, "
    "Ctrl+C: copy - Ctrl+V: paste - right-click: a menu (open a link in a new tab, save a link, back, reload, page source...) - files that are not web pages (apps, archives...) are saved to ~/Downloads</div>\n"
    "</div>\n"
    "<script>\n"
    "var clicks = 0;\n"
    "function pad(n) { return (n < 10 ? '0' : '') + n; }\n"
    "function tick() { var d = new Date(); document.getElementById('clock').textContent ="
    " pad(d.getHours()) + ':' + pad(d.getMinutes()) + ':' + pad(d.getSeconds()); }\n"
    "function hello() { var v = document.getElementById('who').value;"
    " document.getElementById('hi').innerHTML = v ? 'Hello, <b>' + v + '</b>!' : ''; }\n"
    "tick(); setInterval(tick, 1000);\n"
    "</script></body></html>\n";

static char* error_page(const char* url, const char* why, uint32_t* len) {
    sbuf_t b = { 0, 0, 0 };
    sb_str(&b, "<html><head><title>Problem loading page</title><style>body{background:#2b2f36;color:#eee;"
               "padding:20px} h1{color:#f4d35e} code{color:#9cf}</style></head><body><h1>Cannot open this page</h1><p><code>");
    sb_esc(&b, url, (uint32_t)strlen(url));
    sb_str(&b, "</code></p><p>");
    sb_esc(&b, why, (uint32_t)strlen(why));
    sb_str(&b, "</p><p><a href=\"about:home\">Go to the start page</a></p></body></html>");
    *len = b.n;
    return b.s;
}

/* file:///path - a file, or a folder listing */
static int fetch_file(const char* path, char** data, uint32_t* len, char* ctype, int ccap, char* err, int ecap) {
    char p[FS_PATH_LEN];
    kstrlcpy(p, *path ? path : "/", sizeof(p));
    /* %20 and friends */
    char* w = p;
    for (const char* r = p; *r; r++) {
        if (*r == '%' && r[1] && r[2]) {
            int hi = r[1] <= '9' ? r[1] - '0' : (r[1] | 32) - 'a' + 10;
            int lo = r[2] <= '9' ? r[2] - '0' : (r[2] | 32) - 'a' + 10;
            *w++ = (char)(hi * 16 + lo);
            r += 2;
        } else if (*r == '?' || *r == '#') {
            break;
        } else {
            *w++ = *r;
        }
    }
    *w = 0;
    size_t pl = strlen(p);
    while (pl > 1 && p[pl - 1] == '/') p[--pl] = 0;
    int fi = fs_find_file(p);
    /* (a tab's: with its app's user's rights - another user's private file is not shown) */
    if (fi >= 0 && !fs_access_entry(0, fi, 4)) { kstrlcpy(err, "permission denied", (size_t)ecap); return -1; }
    if (fi >= 0) {
        fs_file_t* f = fs_get_file(fi);
        if(!f || f->size>MAX_DOC){kstrlcpy(err,"file exceeds the 8 MiB page quota",ecap);return -1;}
        char* buf = (char*)kmalloc(f->size + 1);
        if (!buf) { kstrlcpy(err, "out of memory", (size_t)ecap); return -1; }
        memcpy(buf, f->content, f->size);
        buf[f->size] = 0;
        *data = buf;
        *len = f->size;
        const char* dot = strrchr(f->name, '.');
        if (dot && (strcasecmp(dot, ".html") == 0 || strcasecmp(dot, ".htm") == 0)) kstrlcpy(ctype, "text/html", (size_t)ccap);
        else if (dot && strcasecmp(dot, ".css") == 0) kstrlcpy(ctype, "text/css", (size_t)ccap);
        else if (dot && strcasecmp(dot, ".js") == 0) kstrlcpy(ctype, "text/javascript", (size_t)ccap);
        else if (image_format((const uint8_t*)f->content, f->size)) kstrlcpy(ctype, "image/any", (size_t)ccap);
        else kstrlcpy(ctype, fs_is_binary(fi) ? "application/octet-stream" : "text/plain", (size_t)ccap);
        return 0;
    }
    int di = fs_find_dir(p);
    if (di < 0) { kstrlcpy(err, "no such file or folder", (size_t)ecap); return -1; }
    if (!fs_access_entry(1, di, 4)) { kstrlcpy(err, "permission denied", (size_t)ecap); return -1; }
    sbuf_t b = { 0, 0, 0 };
    sb_str(&b, "<html><head><title>");
    sb_esc(&b, p, (uint32_t)strlen(p));
    sb_str(&b, "</title><style>body{background:#fff} td{padding:1px 10px} .d a{font-weight:bold;color:#8a6d00}"
               " tr.odd{background:#f6f3e6}</style></head><body><h2>Index of ");
    sb_esc(&b, p, (uint32_t)strlen(p));
    sb_str(&b, "</h2><table>");
    const char* slash = strcmp(p, "/") == 0 ? "" : "/";
    if (strcmp(p, "/") != 0) sb_str(&b, "<tr class=\"d\"><td><a href=\"..\">..</a></td><td></td></tr>");
    int* idx = (int*)kmalloc(FS_LIST_MAX * sizeof(int));   /* (too big for a task's stack; given back below) */
    int nd = idx ? fs_list_dirs(p, idx, FS_LIST_MAX) : 0;
    int row = 0;
    for (int i = 0; i < nd; i++, row++) {
        const fs_dir_t* d = fs_get_dir(idx[i]);
        char link[FS_PATH_LEN + 16];
        ksnprintf(link, sizeof(link), "file://%s%s%s/", p, slash, d->name);
        sb_str(&b, row & 1 ? "<tr class=\"d odd\"><td><a href=\"" : "<tr class=\"d\"><td><a href=\"");
        sb_esc(&b, link, (uint32_t)strlen(link));
        sb_str(&b, "\">");
        sb_esc(&b, d->name, (uint32_t)strlen(d->name));
        sb_str(&b, "/</a></td><td>folder</td></tr>");
    }
    int nf = idx ? fs_list_files(p, idx, FS_LIST_MAX) : 0;
    for (int i = 0; i < nf; i++, row++) {
        fs_file_t* f = fs_file_info(idx[i]);
        char link[FS_PATH_LEN + 16], size[24];
        ksnprintf(link, sizeof(link), "file://%s%s%s", p, slash, f->name);
        ksnprintf(size, sizeof(size), "%u bytes", f->size);
        sb_str(&b, row & 1 ? "<tr class=\"odd\"><td><a href=\"" : "<tr><td><a href=\"");
        sb_esc(&b, link, (uint32_t)strlen(link));
        sb_str(&b, "\">");
        sb_esc(&b, f->name, (uint32_t)strlen(f->name));
        sb_str(&b, "</a></td><td>");
        sb_str(&b, size);
        sb_str(&b, "</td></tr>");
    }
    kfree(idx);
    sb_str(&b, "</table></body></html>");
    *data = b.s;
    *len = b.n;
    kstrlcpy(ctype, "text/html", (size_t)ccap);
    return 0;
}

static int on_body(void* ctx, const uint8_t* d, uint32_t n) {
    body_t* b = (body_t*)ctx;
    dl_t* dl = b->dl;
    /* a binary answer the server called text (or nothing): a file, found
     * by its first bytes, before any of it is kept as a page */
    if (dl && !dl->active && !dl->force && b->n == 0 && n && strncasecmp(dl->ctype, "image/", 6) != 0) {
        uint32_t k = n < 1024 ? n : 1024;
        for (uint32_t i = 0; i < k; i++) if (!d[i]) { dl->active = 1; b->limit = FS_MAX_FILE_SIZE; break; }
    }
    if (dl && dl->active && dl->handoff && !dl->force) { dl->handed = 1; return -1; }   /* (the manager fetches it again) */
    if (dl && dl->active && !dl->open && !dl->ram && b->n == 0) dl_open(dl);
    uint32_t total = (dl && dl->open ? dl->got : b->n) + n;
    if (dl && dl->active && total - dl->reported >= (256u << 10)) {
        char msg[96];
        dl->reported = total;
        ksnprintf(msg, sizeof(msg), "Downloading... %u.%u MB", total >> 20, ((total >> 10) & 1023) * 10 / 1024);
        set_status(msg, 0);
    }
    if (dl && dl->open) {                           /* into the file, not RAM */
        if ((uint64_t)dl->got + n > FS_MAX_FILE_SIZE) { b->too_big = 1; return -1; }
        if (fs_append(dl->fidx, d, n) != 0) { dl->werr = 1; return -1; }
        dl->got += n;
        return 0;
    }
    if ((uint64_t)b->n + n + 1 > b->limit) { b->too_big = 1; return -1; }
    if (b->n + n + 1 > b->cap) {
        uint64_t want = ((uint64_t)b->n + n + 1) * 2;
        uint32_t cap = want > b->limit ? b->limit : (uint32_t)want;
        char* nb = (char*)kmalloc(cap);
        if (!nb) { b->too_big = 2; return -1; }
        if (b->buf) { memcpy(nb, b->buf, b->n); kfree(b->buf); }
        b->buf = nb;
        b->cap = cap;
    }
    memcpy(b->buf + b->n, d, n);
    b->n += n;
    b->buf[b->n] = 0;
    return 0;
}

/* GET (or POST with a form body) url into a kmalloc'd buffer; 0 = ok */
/* method NULL: GET, or POST when there is a body (body_type NULL: a form) */
/* dl: a top-level load (may turn into a download), or NULL */
static int fetch_url(const char* url, const char* method, const char* post, uint32_t post_len, const char* body_type,
                     char** data, uint32_t* len, char* ctype, int ccap, char* final_url, int fcap, char* err, int ecap,
                     dl_t* dl) {
    ctype[0] = 0;
    err[0] = 0;
    kstrlcpy(final_url, url, (size_t)fcap);
    if (strcasecmp(url, "about:downloads") == 0) {
        *data = downloads_html(len);
        if (!*data) return -1;
        kstrlcpy(ctype, "text/html", (size_t)ccap);
        return 0;
    }
    if (strncasecmp(url, "about:", 6) == 0) {
        const char* src = strcasecmp(url, "about:home") == 0 ? HOME_HTML : "<html><body></body></html>";
        const char* type = "text/html";
        uint32_t n;
        if (!framework_fixture(url, &src, &n, &type)) n = (uint32_t)strlen(src);
        char* b = (char*)kmalloc(n + 1);
        if (!b) return -1;
        memcpy(b, src, n);
        b[n] = 0;
        *data = b;
        *len = n;
        kstrlcpy(ctype, type, (size_t)ccap);
        return 0;
    }
    if (strncasecmp(url, "file://", 7) == 0) return fetch_file(url + 7, data, len, ctype, ccap, err, ecap);
    if (strncasecmp(url, "http://", 7) != 0 && strncasecmp(url, "https://", 8) != 0) {
        kstrlcpy(err, "unsupported address (use http://, https://, file:// or about:)", (size_t)ecap);
        return -1;
    }
    char msg[200];
    ksnprintf(msg, sizeof(msg), "Loading %s ...", url);
    set_status(msg, 0);
    body_t b = { 0, 0, 0, 0, (dl && dl->force) ? FS_MAX_FILE_SIZE : MAX_DOC, dl };
    http_request_t req;
    memset(&req, 0, sizeof(req));
    req.method = method ? method : post ? "POST" : "GET";
    req.body = post;
    req.body_len = post_len;
    if (post) req.content_type = body_type ? body_type : "application/x-www-form-urlencoded";
    req.headers_for = headers_for;              /* cookies, recomputed for every redirect hop */
    req.on_headers = on_headers;
    req.follow_redirects = 1;
    req.max_redirects = 10;
    req.timeout_ms = 15000;
    req.user_agent = "Mozilla/5.0 (Banana OS; x86_64) BananaBrowser/2.0";
    req.ctx = &b;
    req.on_body = on_body;
    http_response_t* resp = (http_response_t*)kmalloc(sizeof(http_response_t));
    if (!resp) return -1;
    int rc = http_fetch(url, &req, resp, err, (uint32_t)ecap);
    if (dl && dl->handed) {                     /* a download: the manager's now (2) */
        if (resp->final_url[0]) kstrlcpy(final_url, resp->final_url, (size_t)fcap);
        kstrlcpy(ctype, resp->content_type, (size_t)ccap);
        if (b.buf) kfree(b.buf);
        kfree(resp);
        err[0] = 0;
        return 2;
    }
    if (rc != NET_OK || b.too_big) {
        if (dl && dl->werr) kstrlcpy(err, "the file could not be written (is the disk full?)", (size_t)ecap);
        else if (b.too_big == 2) kstrlcpy(err, "not enough memory for it", (size_t)ecap);
        else if (b.too_big) kstrlcpy(err, b.limit > MAX_DOC ? "the file is too big (2 GiB max)" : "the page is too big (8 MiB max)", (size_t)ecap);
        dl_abort(dl);
        if (b.buf) kfree(b.buf);
        kfree(resp);
        return -1;
    }
    kstrlcpy(ctype, resp->content_type, (size_t)ccap);
    if (resp->final_url[0]) kstrlcpy(final_url, resp->final_url, (size_t)fcap);
    if (resp->status >= 400 && !b.n) {
        ksnprintf(err, (size_t)ecap, "HTTP %d %s", resp->status, resp->reason);
        kfree(resp);
        return -1;
    }
    kfree(resp);
    if (!b.buf) { b.buf = (char*)kmalloc(1); if (!b.buf) return -1; b.buf[0] = 0; }
    *data = b.buf;
    *len = b.n;
    return 0;
}

/* A worker's network requests carry a principal fixed by the kernel.
 * Public cross-origin assets get no cookies; scripts may request only their
 * own origin. Every redirect and resolved endpoint is checked by http.c. */
typedef struct {
    body_t body;                         /* on_body accepts this prefix */
    const char* principal;
    int xhr;
    char headers[8192];
} worker_http_t;
static int worker_allow_url(void* ctx,const char* url) {
    worker_http_t* w=ctx;
    return web_network_url(url)&&(!w->xhr||web_same_origin(w->principal,url));
}
static int worker_allow_address(void* ctx,const char* host,uint16_t port,int family,const void* address) {
    worker_http_t* w=ctx;return web_endpoint_allowed(w->principal,host,port,family,address);
}
static const char* worker_headers(void* ctx,const char* url) {
    worker_http_t* w=ctx;w->headers[0]=0;
    if(web_same_origin(w->principal,url))cookie_header(url,w->headers,sizeof(w->headers));
    return w->headers[0]?w->headers:NULL;
}
static void worker_on_headers(void* ctx,const http_response_t* response,const char* raw) {
    worker_http_t* w=ctx;
    if(web_same_origin(w->principal,response->final_url))on_headers(&w->body,response,raw);
}
int browser_worker_fetch(const char* principal,int xhr,const char* url,const char* method,
    const char* body,unsigned int length,const char* content_type,char** data,unsigned int* size,
    char* type,int type_cap,char* final,int final_cap,char* error,int error_cap) {
    worker_http_t* w=kzalloc(sizeof(*w));http_response_t* response=kmalloc(sizeof(*response));
    if(!w||!response){kfree(w);kfree(response);return -1;}
    w->principal=principal;w->xhr=xhr;w->body.limit=MAX_DOC;
    http_request_t request;memset(&request,0,sizeof(request));
    request.ctx=w;request.method=method;
    if(strcmp(method,"GET")){request.body=body;request.body_len=length;request.content_type=content_type;}
    request.follow_redirects=1;request.max_redirects=6;request.timeout_ms=10000;
    request.user_agent="Mozilla/5.0 (Banana OS; x86_64) BananaBrowser/2.0";
    request.on_body=on_body;request.on_headers=worker_on_headers;request.headers_for=worker_headers;
    request.allow_url=worker_allow_url;request.allow_address=worker_allow_address;request.restricted=1;
    int rc=http_fetch(url,&request,response,error,error_cap);
    if(rc==NET_OK&&!w->body.too_big){
        if(!w->body.buf)w->body.buf=kzalloc(1);
        *data=w->body.buf;*size=w->body.n;
        kstrlcpy(type,response->content_type,type_cap);kstrlcpy(final,response->final_url,final_cap);
        rc=*data?0:-1;
    }else{if(w->body.buf)kfree(w->body.buf);rc=-1;}
    kfree(response);kfree(w);return rc;
}

static int env_fetch(void* ctx, const char* url, char** data, uint32_t* len, char* ctype, int ccap,
                     char* final_url, int fcap, char* err, int ecap) {
    (void)ctx;
    return fetch_url(url, NULL, NULL, 0, NULL, data, len, ctype, ccap, final_url, fcap, err, ecap, NULL);
}

/* fetch() / XMLHttpRequest with a method or a body */
static int env_request(void* ctx, const char* url, const char* method, const char* body, uint32_t blen,
                       const char* btype, char** data, uint32_t* len, char* rtype, int rcap, char* err, int ecap) {
    (void)ctx;
    char fin[URL_MAX];
    int rc = fetch_url(url, method, body ? body : "", body ? blen : 0, btype, data, len, rtype, rcap, fin, sizeof(fin),
                       err, ecap, NULL);
    if (rc == 0) set_status("", 0);              /* a script's request (an upload...) is done */
    return rc;
}


/* a file the user chose for an upload */
static int env_read_file(void* ctx, const char* path, char** data, uint32_t* len) {
    (void)ctx;
    int fi = fs_find_file(path);
    if (fi < 0 || !fs_access_entry(0, fi, 4)) return -1;   /* (a tab's: as its app's user) */
    fs_pin(fi);
    fs_file_t* f = fs_get_file(fi);
    if (!f || f->size>MAX_DOC || (!f->content && f->size)) { fs_unpin(fi); return -1; }
    char* d = (char*)kmalloc(f->size + 1);
    if (!d) { fs_unpin(fi); return -1; }
    if (f->size) memcpy(d, f->content, f->size);
    d[f->size] = 0;
    fs_unpin(fi);
    *data = d;
    *len = f->size;
    return 0;
}

static void env_log(void* ctx, const char* line) {
    (void)ctx;
    klog("browser: %s\n", line);
}


/* ══ the engine: each tab ══════════════════════════════════════════════ */

/* Keep the existing search provider until Google challenge compatibility passes. */
#define SEARCH_URL "https://duckduckgo.com/html/?q="
static int looks_like_address(const char* s) {
    if (strchr(s, ' ')) return 0;
    if (strncasecmp(s, "localhost", 9) == 0) return 1;
    const char* dot = strchr(s, '.');
    return dot && dot != s && dot[1] && dot[1] != '/';
}

static void normalize_url(const char* in, char* out, int cap) {
    while (*in == ' ') in++;
    if (!strstr(in, "://") && strncasecmp(in, "about:", 6) != 0 && in[0] != '/' && in[0] && !looks_like_address(in)) {
        static const char hx[] = "0123456789ABCDEF";
        kstrlcpy(out, SEARCH_URL, (size_t)cap);
        int n = (int)strlen(out);
        for (const unsigned char* s = (const unsigned char*)in; *s && n < cap - 4; s++) {
            if ((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z') || (*s >= '0' && *s <= '9') || *s == '-' || *s == '.' || *s == '_') out[n++] = (char)*s;
            else if (*s == ' ') out[n++] = '+';
            else { out[n++] = '%'; out[n++] = hx[*s >> 4]; out[n++] = hx[*s & 15]; }
        }
        while (n > 0 && out[n - 1] == '+') n--;
        out[n] = 0;
        return;
    }
    if (strstr(in, "://") || strncasecmp(in, "about:", 6) == 0) kstrlcpy(out, in, (size_t)cap);
    else if (in[0] == '/') ksnprintf(out, (size_t)cap, "file://%s", in);
    else ksnprintf(out, (size_t)cap, "http://%s", in);
    int n = (int)strlen(out);
    while (n > 0 && out[n - 1] == ' ') out[--n] = 0;
    /* on the wire, as other browsers send them: spaces and non-ASCII bytes
     * of an address percent-encoded ("Vidéo.mp4" -> "Vid%C3%A9o.mp4") */
    if (strncasecmp(out, "http://", 7) == 0 || strncasecmp(out, "https://", 8) == 0) {
        int need = 0;
        for (const unsigned char* c = (const unsigned char*)out; *c; c++) if (*c >= 0x80 || *c == ' ') need = 1;
        if (need) {
            static const char hx[] = "0123456789ABCDEF";
            char* t = kmalloc((size_t)cap);
            if (!t) return;
            int k = 0;
            for (const unsigned char* c = (const unsigned char*)out; *c && k < cap - 4; c++) {
                if (*c >= 0x80 || *c == ' ') { t[k++] = '%'; t[k++] = hx[*c >> 4]; t[k++] = hx[*c & 15]; }
                else t[k++] = (char)*c;
            }
            t[k] = 0;
            kstrlcpy(out, t, (size_t)cap);
            kfree(t);
        }
    }
}

static int starts_ci(const char* s, const char* p) { return strncasecmp(s, p, strlen(p)) == 0; }

/* plain text and pictures get a little HTML around them */
static char* wrap_content(const char* url, const char* ctype, char* data, uint32_t* len) {
    if (!ctype[0] || starts_ci(ctype, "text/html") || starts_ci(ctype, "application/xhtml")) return data;
    sbuf_t b = { 0, 0, 0 };
    if (starts_ci(ctype, "image/") || image_format((const uint8_t*)data, *len)) {
        sb_str(&b, "<html><head><title>");
        const char* slash = strrchr(url, '/');
        sb_esc(&b, slash ? slash + 1 : url, (uint32_t)strlen(slash ? slash + 1 : url));
        sb_str(&b, "</title></head><body style=\"background:#333;margin:8px;text-align:center\"><img src=\"");
        sb_esc(&b, url, (uint32_t)strlen(url));
        sb_str(&b, "\"></body></html>");
    } else if (starts_ci(ctype, "text/") || starts_ci(ctype, "application/json") || starts_ci(ctype, "application/javascript")) {
        sb_str(&b, "<html><body><pre>");
        sb_esc(&b, data, *len);
        sb_str(&b, "</pre></body></html>");
    } else {
        sb_str(&b, "<html><body><h2>Cannot show this file</h2><p>Type: ");
        sb_esc(&b, ctype, (uint32_t)strlen(ctype));
        sb_str(&b, "</p><p>Save it from a terminal with <code>wget</code> instead.</p></body></html>");
    }
    kfree(data);
    *len = b.n;
    return b.s;
}

/* a file name for a download: Content-Disposition's, else the URL's last part */
static void download_name(const char* url, const char* hint, const char* ctype, char* out, int cap) {
    char name[128];
    name[0] = 0;
    if (hint && hint[0]) {
        const char* s = strrchr(hint, '/');
        kstrlcpy(name, s ? s + 1 : hint, sizeof(name));
    } else {
        const char* p = strstr(url, "://");
        p = p ? p + 3 : url;
        const char* path = strchr(p, '/');
        const char* last = path ? path : "";
        for (const char* q = last; *q && *q != '?' && *q != '#'; q++) if (*q == '/') last = q + 1;
        int n = 0;
        for (const char* q = last; *q && *q != '?' && *q != '#' && n < 127; q++) {
            if (*q == '%' && q[1] && q[2]) {
                int hi = q[1] <= '9' ? q[1] - '0' : (q[1] | 32) - 'a' + 10;
                int lo = q[2] <= '9' ? q[2] - '0' : (q[2] | 32) - 'a' + 10;
                name[n++] = (char)(hi * 16 + lo);
                q += 2;
            } else {
                name[n++] = *q;
            }
        }
        name[n] = 0;
        if (!name[0]) {                    /* a site's front page */
            url_host(url, name, 100);
            kstrlcat(name, strncasecmp(ctype, "text/html", 9) == 0 ? ".html" : "", sizeof(name));
        }
    }
    for (char* c = name; *c; c++)
        if ((unsigned char)*c < 32 || strchr("/\\:*?\"<>|", *c)) *c = '_';
    if (!name[0]) kstrlcpy(name, "download", sizeof(name));
    /* the filesystem keeps 31 characters: keep the extension */
    int l = (int)strlen(name);
    if (l >= FS_NAME_LEN) {
        const char* dot = strrchr(name, '.');
        int el = dot ? (int)strlen(dot) : 0;
        if (el > 8) el = 0;
        char t[FS_NAME_LEN];
        int keep = FS_NAME_LEN - 1 - el;
        memcpy(t, name, (size_t)keep);
        if (el) memcpy(t + keep, dot, (size_t)el);
        t[keep + el] = 0;
        kstrlcpy(name, t, sizeof(name));
    }
    kstrlcpy(out, name, (size_t)cap);
}

/* ~/Downloads/name, or "name (2).ext"... when it is taken */
static void download_path(const char* name, char* path, int cap) {
    fs_mkdir_p(DOWNLOAD_DIR);
    ksnprintf(path, (size_t)cap, "%s/%s", DOWNLOAD_DIR, name);
    for (int n = 2; fs_find_file(path) >= 0 && n < 100; n++) {
        char base[FS_NAME_LEN];
        kstrlcpy(base, name, sizeof(base));
        char* dot = strrchr(base, '.');
        char ext[12] = "";
        if (dot && strlen(dot) < sizeof(ext)) { kstrlcpy(ext, dot, sizeof(ext)); *dot = 0; }
        base[FS_NAME_LEN - 8 - strlen(ext)] = 0;
        ksnprintf(path, (size_t)cap, "%s/%s (%d)%s", DOWNLOAD_DIR, base, n, ext);
    }
}

static void save_download(const char* url, const char* hint, const char* ctype, const char* data, uint32_t len) {
    char name[FS_NAME_LEN], path[FS_PATH_LEN], msg[160];
    download_name(url, hint, ctype, name, sizeof(name));
    download_path(name, path, sizeof(path));
    if (fs_write_path(path, data, len) < 0) {
        ksnprintf(msg, sizeof(msg), "Could not save %s (out of space?)", strrchr(path, '/') + 1);
        set_status(msg, 1);
        return;
    }
    download_done(path, len);
}

/* the status line once a download is in its file */
static void download_done(const char* path, uint32_t len) {
    char msg[160];
    const char* leaf = strrchr(path, '/') + 1;
    const char* tail = "";
    const char* dot = strrchr(leaf, '.');
    if (dot && strcasecmp(dot, ".bpk") == 0) tail = " - an app: install it from Files (right-click)";
    else if (dot && strcasecmp(dot, ".wav") == 0) tail = " - play it from Files";
    else if (dot && download_ext(leaf - 1 > path ? path : leaf)) tail = " - open it from Files";
    if (len >= (10u << 20))
        ksnprintf(msg, sizeof(msg), "Downloaded %s (%u MB) to ~/Downloads%s", leaf, (len + (1u << 19)) >> 20, tail);
    else
        ksnprintf(msg, sizeof(msg), "Downloaded %s (%u KB) to ~/Downloads%s", leaf, (len + 1023) / 1024, tail);
    set_status(msg, 0);
}

/* a finished download: already in its file, or saved from RAM now */
static void finish_download(dl_t* dl, const char* url, const char* ctype, const char* data, uint32_t len) {
    if (dl->open) download_done(dl->path, dl->got);
    else save_download(url, dl->name, ctype, data, len);
}

/* "Save link as" / "Save page as": always a download, the page stays */
/* a download for the manager (kernel/dlmgr.c): its file in ~/Downloads, its
 * entry on about:downloads; the tab goes on */
static void hand_to_manager(tab_t* t, const char* url, const char* fname) {
    char path[FS_PATH_LEN], msg[200];
    download_path(fname && fname[0] ? fname : "download", path, sizeof(path));
    g_status_tab = t;
    int id = dlm_start(url, path);
    if (id < 0) set_status("Cannot start the download (too many at once)", 1);
    else {
        ksnprintf(msg, sizeof(msg), "Downloading %s - the arrow (or Ctrl+J) shows your downloads", strrchr(path, '/') + 1);
        set_status(msg, 0);
        t->dl_follow = id;                       /* (the window follows its progress) */
    }
    g_status_tab = NULL;
    t->gen++;
}

static void download(tab_t* t, const char* url_in) {
    char url[URL_MAX], final_url[URL_MAX], ctype[96], err[200], msg[200];
    normalize_url(url_in, url, sizeof(url));
    if (!strncasecmp(url, "http://", 7) || !strncasecmp(url, "https://", 8)) {
        char name[FS_NAME_LEN];
        download_name(url, NULL, "", name, sizeof(name));
        hand_to_manager(t, url, name);
        return;
    }
    g_status_tab = t;
    ksnprintf(msg, sizeof(msg), "Downloading %s ...", url);
    set_status(msg, 0);
    dl_t dl;
    memset(&dl, 0, sizeof(dl));
    dl.force = 1;
    char* data = NULL;
    uint32_t len = 0;
    if (fetch_url(url, NULL, NULL, 0, NULL, &data, &len, ctype, sizeof(ctype), final_url, sizeof(final_url), err,
                  sizeof(err), &dl) != 0) {
        ksnprintf(msg, sizeof(msg), "Download failed: %s", err[0] ? err : "error");
        set_status(msg, 1);
    } else {
        finish_download(&dl, final_url, ctype, data, len);
        kfree(data);
    }
    g_status_tab = NULL;
}

static void env_setup(void);
int app_fs_cred(int id, fs_cred_t* out);       /* (kernel/app.c) */

/* the next load's POST body type (a multipart form: uploads) */
static char g_load_btype[128];

/* its picture follows the size asked for */
static void ensure_picture(tab_t* t) {
    if (t->px && t->pw == t->w && t->ph == t->h) return;
    uint32_t* np = (uint32_t*)kmalloc((uint32_t)t->w * (uint32_t)t->h * 4);
    if (!np) return;
    memset32(np, 0xFFFFFF, (size_t)t->w * (size_t)t->h);
    uint32_t* old = t->px;
    t->px = np;                         /* pointer and size change together (no yield here) */
    t->pw = t->w;
    t->ph = t->h;
    if (old) kfree(old);
    t->render_req = 1;
}

/* the text selection, mapped onto the layout's text runs */
static int map_selection(tab_t* t, layout_t* L) {
    L->sel_on = 0;
    if (!t->sel_on) return 0;
    int i0, o0, i1, o1;
    if (!layout_text_pos(L, t->sx0, t->sy0, &i0, &o0) || !layout_text_pos(L, t->sx1, t->sy1, &i1, &o1)) return 0;
    if (i0 == i1 && o0 == o1) return 0;
    L->sel_on = 1;
    L->sel_i0 = i0; L->sel_o0 = o0; L->sel_i1 = i1; L->sel_o1 = o1;
    return 1;
}

static void render(tab_t* t) {
    ensure_picture(t);
    if (!t->px) return;
    page_t* p = t->page;
    if (p && !t->loading) { p->view_h = t->ph; page_update(p, t->pw); }
    layout_t* L = p && !t->loading ? p->layout : NULL;
    t->page_h = L ? L->height : 0;
    int max = t->page_h - t->ph;
    if (t->scroll > max) t->scroll = max;
    if (t->scroll < 0) t->scroll = 0;
    if (L) map_selection(t, L);
    render_page(L, t->px, t->pw, t->pw, t->ph, 0, 0, t->pw, t->ph, t->scroll);
    t->render_req = 0;
    t->flags |= BANANA_WEB_DIRTY;
    t->gen++;
}

static void load(tab_t* t, const char* url_in, const char* post, uint32_t post_len, int add_history) {
    char url[URL_MAX], final_url[URL_MAX], ctype[96], err[200];
    g_work_tab = t;
    normalize_url(url_in, url, sizeof(url));
    /* about:downloads?cancel=3 and the like: the page's buttons; then the list again */
    if (!strncasecmp(url, "about:downloads?", 16)) {
        downloads_action(url + 16);
        kstrlcpy(url, "about:downloads", sizeof(url));
        if (t->page && !strcmp(t->page->url, "about:downloads")) add_history = 0;
    }
    char prev_addr[URL_MAX];
    kstrlcpy(prev_addr, t->page ? t->page->url : "", sizeof(prev_addr));
    kstrlcpy(t->addr, url, sizeof(t->addr));
    t->sel_on = 0;
    t->loading = 1;
    t->flags |= BANANA_WEB_TITLE;
    g_status_tab = t;
    set_status("Loading...", 0);

    char* data = NULL;
    uint32_t len = 0;
    dl_t dl;
    memset(&dl, 0, sizeof(dl));
    dl.handoff = !post;                          /* (a form's answer: kept in the tab) */
    /* view-source:URL shows the page's text */
    /* about:crash - the engine crashes on purpose (what a bad page could do): the
     * tab shows the crash, the rest of the system goes on */
    if (!strcmp(url, "about:crash")) __asm__ volatile("ud2");
    int vsrc = strncmp(url, "view-source:", 12) == 0;
    int frc = fetch_url(vsrc ? url + 12 : url, NULL, post, post_len, post && g_load_btype[0] ? g_load_btype : NULL,
                        &data, &len, ctype, sizeof(ctype), final_url, sizeof(final_url), err, sizeof(err), vsrc ? NULL : &dl);
    g_load_btype[0] = 0;
    if (frc == 2) {                               /* a download: the manager has it, the page stays */
        hand_to_manager(t, final_url, dl.fname);
        if (prev_addr[0]) kstrlcpy(t->addr, prev_addr, sizeof(t->addr));
        t->loading = 0;
        t->render_req = 1;
        g_status_tab = NULL;
        t->gen++;
        return;
    }
    if (frc == 0 && vsrc) {
        char fin[URL_MAX];
        ksnprintf(fin, sizeof(fin), "view-source:%s", final_url);
        kstrlcpy(final_url, fin, sizeof(final_url));
        kstrlcpy(ctype, "text/plain", sizeof(ctype));
    }
    /* a binary answer the server called text (or nothing): a file, not a page */
    if (frc == 0 && !vsrc && !dl.active && len && strncasecmp(ctype, "image/", 6) != 0) {
        uint32_t n = len < 1024 ? len : 1024;
        for (uint32_t i = 0; i < n; i++) if (!data[i]) { dl.active = 1; break; }
    }
    if (frc == 0 && dl.active) {
        /* not a page: save it, and stay on the page we were on */
        finish_download(&dl, final_url, ctype, data, len);
        kfree(data);
        if (prev_addr[0]) kstrlcpy(t->addr, prev_addr, sizeof(t->addr));
        t->loading = 0;
        g_status_tab = NULL;
        t->render_req = 1;
        t->gen++;
        return;
    }
    if (frc != 0) {
        data = error_page(url, err[0] ? err : "the page could not be loaded", &len);
        kstrlcpy(final_url, url, sizeof(final_url));
        kstrlcpy(ctype, "text/html", sizeof(ctype));
        set_status(err[0] ? err : "Error", 1);
    }
    if (data) data = wrap_content(final_url, ctype, data, &len);
    if (!data) { set_status("out of memory", 1); t->loading = 0; g_status_tab = NULL; return; }

    if (t->page) { page_free(t->page); t->page = NULL; }
    if (t->shown) render(t);                     /* blank while the new page loads */
    page_t* p = browser_new_page();
    if (!p) { kfree(data); set_status("Isolated renderer unavailable (quota or 64-bit kernel required)", 1); t->loading = 0; g_status_tab = NULL; return; }
    p->view_h = t->h;
    uint32_t t0 = timer_ms();
    page_load(p, final_url, data, len, t->w);
    kfree(data);
    t->page = p;
    t->scroll = p->scroll_req > 0 ? p->scroll_req : 0;
    p->scroll_req = -1;
    kstrlcpy(t->addr, final_url, sizeof(t->addr));
    kstrlcpy(t->title, p->title[0] ? p->title : final_url, sizeof(t->title));

    if (add_history) {
        if (t->hist_pos < t->hist_n - 1) t->hist_n = t->hist_pos + 1;   /* drop the forward part */
        if (t->hist_n == HIST_MAX) {
            for (int i = 1; i < HIST_MAX; i++) kstrlcpy(t->hist[i - 1], t->hist[i], sizeof(t->hist[0]));
            t->hist_n--;
        }
        kstrlcpy(t->hist[t->hist_n], final_url, sizeof(t->hist[0]));
        t->hist_pos = t->hist_n++;
    } else if (t->hist_pos >= 0) {
        kstrlcpy(t->hist[t->hist_pos], final_url, sizeof(t->hist[0]));
    }

    if (!t->status_err) {
        char msg[160];
        if (p->status[0]) ksnprintf(msg, sizeof(msg), "Script error: %s", p->status);
        else ksnprintf(msg, sizeof(msg), "Done (%u ms)%s", timer_ms() - t0, p->A.oom ? " - the page ran out of memory" : "");
        set_status(msg, p->status[0] != 0);
    }
    p->status[0] = 0;
    t->loading = 0;
    g_status_tab = NULL;
    t->flags |= BANANA_WEB_TITLE;
    if (t->shown) render(t);
    t->gen++;
}

/* after scripts or a click: navigation, alerts, titles, relayout */
static void after_page_event(tab_t* t) {
    page_t* p = t->page;
    if (!p) return;
    if (p->alert_pending) {
        kstrlcpy(t->alert, p->alert, sizeof(t->alert));     /* (the window shows it) */
        p->alert_pending = 0;
        t->gen++;
    }
    if (p->file_pick_pending) {
        p->file_pick_pending = 0;
        if (!t->pick_on && p->file_pick) {                    /* the window asks for a file */
            t->pick_node = p->file_pick;
            t->pick_on = 1;
            t->gen++;
        }
    }
    if (p->status[0]) {
        g_status_tab = t;
        char msg[200];
        ksnprintf(msg, sizeof(msg), "Script error: %s", p->status);
        set_status(msg, 1);
        g_status_tab = NULL;
        p->status[0] = 0;
    }
    if (p->title[0] && strcmp(p->title, t->title) != 0) {
        kstrlcpy(t->title, p->title, sizeof(t->title));
        t->flags |= BANANA_WEB_TITLE;
        t->gen++;
    }
    if (p->nav_pending) {
        p->nav_pending = 0;
        char nav[URL_MAX];
        kstrlcpy(nav, p->nav, sizeof(nav));
        if (p->nav_newtab) {                                  /* target=_blank: the window opens a tab */
            p->nav_newtab = 0;
            kstrlcpy(t->newtab, nav, sizeof(t->newtab));
            t->newtab_on = 1;
            t->gen++;
            return;
        }
        if (p->nav_post) {
            /* the body lives in the page's arena, which the load frees */
            uint32_t n = p->nav_post_len;
            char* body = (char*)kmalloc(n + 1);
            if (body) {
                memcpy(body, p->nav_post, n);
                body[n] = 0;
                kstrlcpy(g_load_btype, p->nav_post_type, sizeof(g_load_btype));
                load(t, nav, body, n, 1);
                kfree(body);
            }
            return;
        }
        load(t, nav, NULL, 0, 1);
        return;
    }
    if (!t->shown) return;                    /* hidden tabs lay out when shown */
    int changed = p->dirty;
    page_update(p, t->pw ? t->pw : t->w);
    if (p->scroll_req >= 0) {
        t->scroll = p->scroll_req;
        p->scroll_req = -1;
        changed = 1;
    }
    if (changed) t->render_req = 1;
}

static void history_go(tab_t* t, int delta) {
    if (delta == 0) {                         /* reload */
        char url[URL_MAX];
        if (t->hist_pos >= 0) { kstrlcpy(url, t->hist[t->hist_pos], sizeof(url)); load(t, url, NULL, 0, 0); }
        else load(t, HOME_URL, NULL, 0, 1);
        return;
    }
    int np = t->hist_pos + delta;
    if (np < 0 || np >= t->hist_n) return;
    t->hist_pos = np;
    char url[URL_MAX];
    kstrlcpy(url, t->hist[np], sizeof(url));
    load(t, url, NULL, 0, 0);
}

/* keys the page did not take: scrolling, Backspace back - unless a game's
 * keydown for that key prevented it (key code kc) */
static void key_default(tab_t* t, int k) {
    int kc = k == BANANA_KEY_UP ? 38 : k == BANANA_KEY_DOWN ? 40 : k == BANANA_KEY_PGUP ? 33 : k == BANANA_KEY_PGDN ? 34 :
             k == BANANA_KEY_HOME ? 36 : k == BANANA_KEY_END ? 35 : k == ' ' ? 32 : k == '\b' ? 8 : 0;
    if (kc && t->live_prev[kc]) return;
    int page = t->ph - 40;
    switch (k) {
    case BANANA_KEY_UP:   t->scroll -= 40; break;
    case BANANA_KEY_DOWN: t->scroll += 40; break;
    case BANANA_KEY_PGUP: t->scroll -= page; break;
    case BANANA_KEY_PGDN: case ' ': t->scroll += page; break;
    case BANANA_KEY_HOME: t->scroll = 0; break;
    case BANANA_KEY_END:  t->scroll = 1 << 28; break;
    case '\b': history_go(t, -1); return;
    default: return;
    }
    t->render_req = 1;
}

/* ── the commands an app's calls leave for the task ─────────────────── */

typedef struct {                       /* a command whose caller waits for its answer */
    volatile int done;
    char* out;
    int   cap, rc;
} wait_t;

static void run_cmd(tab_t* t, cmd_t* c) {
    page_t* p = t->page;
    switch (c->kind) {
    case CMD_GO: load(t, c->str ? c->str : HOME_URL, NULL, 0, 1); break;
    case CMD_BACK: history_go(t, -1); break;
    case CMD_FWD: history_go(t, 1); break;
    case CMD_RELOAD: history_go(t, 0); break;
    case CMD_CLICK:
        if (p && !t->loading) { page_click(p, c->x, c->y + t->scroll); after_page_event(t); t->render_req = 1; }
        break;
    case CMD_KEY:
        if (p && !t->loading && c->x > 0 && c->x < 0x100 && page_key(p, (char)c->x)) { after_page_event(t); break; }
        key_default(t, c->x);
        break;
    case CMD_LIVE: {                   /* keydown / keyup: x = key code | down << 8 | mods << 9, str "key\tcode" */
        int kc = c->x & 0xFF, down = (c->x >> 8) & 1, mods = c->x >> 9;
        if (!p || t->loading || !c->str) break;
        char* tab = strchr(c->str, '\t');
        if (!tab) break;
        *tab = 0;
        p->live_keys = 1;
        int pr = page_key_live(p, down, c->str, tab + 1, kc, mods);
        if (down) t->live_prev[kc] = (uint8_t)pr;
        t->live_down[kc] = (uint8_t)down;
        after_page_event(t);
        break;
    }
    case CMD_PASTE:
        if (p && !t->loading && p->focus && c->str) {
            for (const char* s = c->str; *s; s++) {
                char ch = *s;
                if (ch == '\r') continue;
                if (ch == '\n' && strcmp(p->focus->tag, "textarea") != 0) ch = ' ';
                page_key(p, ch);
            }
            after_page_event(t);
        } else {
            g_status_tab = t;
            set_status("Click a text field first, then paste", 0);
            g_status_tab = NULL;
        }
        break;
    case CMD_DOWNLOAD: if (c->str) download(t, c->str); break;
    case CMD_PICK:                     /* the file the window's chooser gave ("": none) */
        if (t->pick_on && p && !t->loading) {
            page_set_files(p, t->pick_node, c->str && c->str[0] ? c->str : NULL);
            after_page_event(t);
            t->render_req = 1;
        }
        t->pick_on = 0;
        t->gen++;
        break;
    }
}

/* ── the API's side: views BV_BASE.. are tabs (kernel/app.c) ───────── */

static tab_t* get_tab(int owner, int id) {
    id -= BV_BASE;
    if (id < 0 || id >= MAX_TABS) return NULL;
    tab_t* t = g_tabs[id];
    if (!t || !t->used || t->closing || t->owner != owner) return NULL;
    return t;
}

static char* dup_str(const char* s) {
    if (!s) s = "";
    uint32_t n = (uint32_t)strlen(s);
    char* d = (char*)kmalloc(n + 1);
    if (d) memcpy(d, s, n + 1);
    return d;
}

static int push(tab_t* t, int kind, int x, int y, const char* str) {
    spin_lock(&g_tabs_lock);
    int next = (t->chead + 1) % TAB_CMDS;
    if (next == t->ctail) { spin_unlock(&g_tabs_lock); return -1; }   /* full: dropped */
    char* s = str ? dup_str(str) : NULL;
    if (str && !s) { spin_unlock(&g_tabs_lock); return -1; }
    t->cmds[t->chead] = (cmd_t){ kind, x, y, s };
    t->chead = next;
    spin_unlock(&g_tabs_lock);
    return 0;
}

static void free_tab(tab_t* t) {
    while (t->ctail != t->chead) {
        if (t->cmds[t->ctail].str) kfree(t->cmds[t->ctail].str);
        t->ctail = (t->ctail + 1) % TAB_CMDS;
    }
    if (t->page) page_free(t->page);
    if (t->px) kfree(t->px);
    kfree(t);
}

static void browser_task(void);

/* a tab for app `owner`, w x h: its view id, or -1 */
static int bview_open(int owner, int w, int h) {
    if (w < 16 || h < 16 || w > 4096 || h > 4096) return -1;
    tab_t* t = (tab_t*)kzalloc(sizeof(tab_t));
    if (!t) return -1;
    t->used = 1;
    t->owner = owner;
    t->w = w;
    t->h = h;
    t->hist_pos = -1;
    t->render_req = 1;
    if (app_fs_cred(owner, &t->cred) != 0) { kfree(t); return -1; }
    kstrlcpy(t->addr, "about:blank", sizeof(t->addr));
    if (g_task < 0) {
        env_setup();
        g_task = task_create_stack("browser", browser_task, 8u << 20);
        if (g_task < 0) { kfree(t); return -1; }
    }
    spin_lock(&g_tabs_lock);
    int id = -1;
    for (int i = 0; i < MAX_TABS; i++) if (!g_tabs[i]) { id = i; break; }
    if (id >= 0) g_tabs[id] = t;
    spin_unlock(&g_tabs_lock);
    if (id < 0) { kfree(t); return -1; }
    return BV_BASE + id;
}

int bview_is(int id) { return id >= BV_BASE && id < BV_BASE + MAX_TABS; }

void bview_close(int owner, int id) {
    tab_t* t = get_tab(owner, id);
    if (t) t->closing = 1;                    /* the task frees it */
}

void bview_close_owner(int owner) {
    for (int i = 0; i < MAX_TABS; i++) {
        tab_t* t = g_tabs[i];
        if (t && t->owner == owner) t->closing = 1;
    }
}

int bview_load(int owner, int id, const char* url) {
    tab_t* t = get_tab(owner, id);
    if (!t || !url) return -1;
    t->loading = 1;
    return push(t, CMD_GO, 0, 0, url);
}

void bview_resize(int owner, int id, int w, int h) {
    tab_t* t = get_tab(owner, id);
    if (!t || w < 16 || h < 16 || w > 4096 || h > 4096) return;
    t->w = w;
    t->h = h;
    if (t->page) t->page->dirty = 1;
    t->render_req = 1;
}

int bview_poll(int owner, int id) {
    tab_t* t = get_tab(owner, id);
    if (!t) return 0;
    int f = t->flags & ~BANANA_WEB_LOADING;
    t->flags = 0;
    if (t->loading) f |= BANANA_WEB_LOADING;
    return f;
}

void bview_draw(int owner, int id, unsigned int* px, int stride, int x, int y, int w, int h) {
    tab_t* t = get_tab(owner, id);
    if (!t || !t->px || !px) return;
    uint32_t* src = t->px;
    int pw = t->pw, ph = t->ph;
    for (int r = 0; r < ph; r++) {
        int dy = y + r;
        if (dy < 0 || dy >= h) continue;
        int x0 = x < 0 ? -x : 0, x1 = pw;
        if (x + x1 > w) x1 = w - x;
        if (x1 <= x0) continue;
        memcpy(px + (size_t)dy * (size_t)stride + x + x0, src + (size_t)r * (size_t)pw + x0, (size_t)(x1 - x0) * 4);
    }
}

/* a click: the button went down and up without moving (a drag selects:
 * BANANA_WEBCTL_SELECT); a key: typed into the page, else scrolls */
static int g_press_id = -1, g_press_x, g_press_y;
void bview_event(int owner, int id, const banana_event_t* ev) {
    tab_t* t = get_tab(owner, id);
    if (!t || !ev) return;
    switch (ev->type) {
    case BANANA_EV_MOUSE_DOWN:
        if (ev->button == 1) { g_press_id = id; g_press_x = ev->x; g_press_y = ev->y; }
        break;
    case BANANA_EV_MOUSE_UP:
        if (ev->button == 1 && g_press_id == id) {
            g_press_id = -1;
            int dx = ev->x - g_press_x, dy = ev->y - g_press_y;
            if (dx * dx + dy * dy <= 25) push(t, CMD_CLICK, ev->x, ev->y, NULL);
        }
        break;
    case BANANA_EV_KEY:
        push(t, CMD_KEY, ev->key, 0, NULL);
        break;
    }
}

void bview_scroll(int owner, int id, int dy) {
    tab_t* t = get_tab(owner, id);
    if (!t) return;
    t->scroll += dy;
    t->render_req = 1;
}

void bview_go(int owner, int id, int delta) {
    tab_t* t = get_tab(owner, id);
    if (t) push(t, delta < 0 ? CMD_BACK : delta > 0 ? CMD_FWD : CMD_RELOAD, 0, 0, NULL);
}

int bview_info(int owner, int id, char* title, int tcap, char* url, int ucap) {
    tab_t* t = get_tab(owner, id);
    if (!t) return -1;
    if (title && tcap > 0) kstrlcpy(title, t->title, (size_t)tcap);
    if (url && ucap > 0) kstrlcpy(url, t->addr, (size_t)ucap);
    return t->loading;
}

/* the selected text into out (the task maps the selection onto the text) */
static int copy_text(tab_t* t, char* out, int cap) {
    page_t* p = t->page;
    if (!p || t->loading || !p->layout || cap <= 0) return -1;
    layout_t* L = p->layout;
    if (!map_selection(t, L)) return -1;
    uint32_t n = layout_text_range(L, L->sel_i0, L->sel_o0, L->sel_i1, L->sel_o1, out, (uint32_t)cap);
    if (n >= (uint32_t)cap) n = (uint32_t)cap - 1;
    out[n] = 0;
    return (int)n;
}

/* waits for the task to run fn on the tab (the page belongs to it) */
static spinlock_t g_sync_lock;
static volatile int g_sync_kind;       /* 1 copy, 2 link at */
static tab_t* volatile g_sync_tab;
static int g_sync_x, g_sync_y;
static wait_t* volatile g_sync;
static int sync_call(tab_t* t, int kind, int x, int y, char* out, int cap) {
    wait_t w = { 0, out, cap, -1 };
    spin_lock(&g_sync_lock);
    while (g_sync) { spin_unlock(&g_sync_lock); task_sleep_ms(2); spin_lock(&g_sync_lock); }
    g_sync_tab = t; g_sync_kind = kind; g_sync_x = x; g_sync_y = y;
    g_sync = &w;
    spin_unlock(&g_sync_lock);
    for (int i = 0; !w.done && i < 2500; i++) task_sleep_ms(2);   /* (the task answers within a pass) */
    spin_lock(&g_sync_lock);
    int done = w.done;
    if (!done) g_sync = NULL;          /* (gave up: the task no longer writes to w) */
    spin_unlock(&g_sync_lock);
    return done ? w.rc : -1;
}
static void run_sync(void) {
    spin_lock(&g_sync_lock);
    wait_t* w = g_sync;
    tab_t* t = g_sync_tab;
    spin_unlock(&g_sync_lock);
    if (!w) return;
    int rc = -1;
    char* buf = (char*)kmalloc((uint32_t)w->cap + 1);
    if (buf) {
        int ok = 0;
        for (int i = 0; i < MAX_TABS; i++) if (g_tabs[i] == t && !t->closing) ok = 1;
        if (ok && g_sync_kind == 1) rc = copy_text(t, buf, w->cap);
        else if (ok && g_sync_kind == 2 && t->page && !t->loading &&
                 page_link_at(t->page, g_sync_x, g_sync_y + t->scroll, buf, w->cap)) rc = (int)strlen(buf);
    }
    spin_lock(&g_sync_lock);
    if (g_sync == w) {                 /* (still waited for) */
        if (rc >= 0 && w->out) memcpy(w->out, buf, (size_t)rc + 1);
        w->rc = rc;
        w->done = 1;
        g_sync = NULL;
    }
    spin_unlock(&g_sync_lock);
    if (buf) kfree(buf);
}

/* web_ctl: what an app's browser window asks of a tab (BANANA_WEBCTL_*).
 * in / out are the caller's (checked by app.c), copied here. */
int bview_ctl(int owner, int id, int op, const void* in, unsigned int len, void* out, unsigned int cap) {
    if (op == BANANA_WEBCTL_OPEN) {
        if (len < 2 * sizeof(int) || !in) return -1;
        const int* wh = (const int*)in;
        return bview_open(owner, wh[0], wh[1]);
    }
    if (op == BANANA_WEBCTL_DOWNLOADS) {        /* (no tab) */
        if (!out || cap < sizeof(banana_webdls_t)) return -1;
        banana_webdls_t* d = (banana_webdls_t*)out;
        memset(d, 0, sizeof(*d));
        d->gen = dlm_gen();
        d->running = dlm_running(&d->got, &d->total);
        d->session_base = dlm_session_base();
        dlm_info_t f;
        for (int i = 0; i < BANANA_WEBDL_MAX && dlm_get(i, &f); i++) {
            banana_webdl_t* e = &d->d[d->n++];
            e->id = f.id; e->state = f.state;
            e->got = f.got; e->total = f.total; e->rate = f.rate;
            kstrlcpy(e->name, f.name, sizeof(e->name));
            kstrlcpy(e->err, f.err, sizeof(e->err));
        }
        if (len >= sizeof(int) && in) {          /* in: one more id to find (the one a status line follows) */
            int want = *(const int*)in;
            if (want > 0 && dlm_find(want, &f)) {
                banana_webdl_t* e = &d->follow;
                e->id = f.id; e->state = f.state;
                e->got = f.got; e->total = f.total; e->rate = f.rate;
                kstrlcpy(e->name, f.name, sizeof(e->name));
                kstrlcpy(e->err, f.err, sizeof(e->err));
            }
        }
        return d->n;
    }
    tab_t* t = get_tab(owner, id);
    if (!t) return -1;
    char* s = NULL;                              /* in as a string */
    if (in && len) {
        s = (char*)kmalloc(len + 1);
        if (!s) return -1;
        memcpy(s, in, len);
        s[len] = 0;
    }
    int rc = 0;
    switch (op) {
    case BANANA_WEBCTL_STATE: {
        if (!out || cap < sizeof(banana_webstate_t)) { rc = -1; break; }
        banana_webstate_t* st = (banana_webstate_t*)out;
        memset(st, 0, sizeof(*st));
        page_t* p = t->page;
        st->loading = t->loading;
        st->status_err = t->status_err;
        st->scroll = t->scroll;
        st->page_h = t->page_h;
        st->can_back = t->hist_pos > 0;
        st->can_fwd = t->hist_pos < t->hist_n - 1;
        st->alert = t->alert[0] != 0;
        st->pick = t->pick_on;
        st->newtab = t->newtab_on;
        st->sel_on = t->sel_on;
        st->live = p && !t->loading && p->js && !p->focus;
        st->field = p && !t->loading && p->focus;
        st->dl_follow = t->dl_follow;
        st->gen = t->gen;
        kstrlcpy(st->status, t->status, sizeof(st->status));
        break;
    }
    case BANANA_WEBCTL_SHOW:
        t->shown = s && s[0] == '1';
        if (t->shown) { if (t->page) t->page->dirty = 1; t->render_req = 1; }
        break;
    case BANANA_WEBCTL_ALERT:
        if (!t->alert[0]) { rc = -1; break; }
        if (out && cap) kstrlcpy((char*)out, t->alert, cap);
        rc = (int)strlen(t->alert);
        t->alert[0] = 0;
        break;
    case BANANA_WEBCTL_NEWTAB:
        if (!t->newtab_on) { rc = -1; break; }
        if (out && cap) kstrlcpy((char*)out, t->newtab, cap);
        rc = (int)strlen(t->newtab);
        t->newtab_on = 0;
        break;
    case BANANA_WEBCTL_PICK: rc = push(t, CMD_PICK, 0, 0, s ? s : ""); break;
    case BANANA_WEBCTL_SELECT: {
        if (len < 5 * sizeof(int) || !in) { rc = -1; break; }
        const int* v = (const int*)in;
        t->sel_on = v[0];
        t->sx0 = v[1]; t->sy0 = v[2];             /* (page coordinates: it stays where it was as the page scrolls) */
        t->sx1 = v[3]; t->sy1 = v[4];
        t->render_req = 1;
        t->gen++;
        break;
    }
    case BANANA_WEBCTL_COPY: rc = out && cap ? sync_call(t, 1, 0, 0, (char*)out, (int)cap) : -1; break;
    case BANANA_WEBCTL_LINK:
        if (len < 2 * sizeof(int) || !in || !out || !cap) { rc = -1; break; }
        rc = sync_call(t, 2, ((const int*)in)[0], ((const int*)in)[1], (char*)out, (int)cap);
        break;
    case BANANA_WEBCTL_KEY: {
        if (len < sizeof(banana_webkey_t) || !in) { rc = -1; break; }
        banana_webkey_t k;
        memcpy(&k, in, sizeof(k));
        k.key[sizeof(k.key) - 1] = 0;
        k.code[sizeof(k.code) - 1] = 0;
        if (k.keycode <= 0 || k.keycode > 255) { rc = -1; break; }
        char kc[64];
        ksnprintf(kc, sizeof(kc), "%s\t%s", k.key, k.code);
        rc = push(t, CMD_LIVE, (k.keycode & 0xFF) | (k.down ? 0x100 : 0) | ((k.mods & 0xFF) << 9), 0, kc);
        break;
    }
    case BANANA_WEBCTL_PASTE: rc = push(t, CMD_PASTE, 0, 0, s ? s : ""); break;
    case BANANA_WEBCTL_DOWNLOAD: rc = s && s[0] ? push(t, CMD_DOWNLOAD, 0, 0, s) : -1; break;
    case BANANA_WEBCTL_STATUS:                   /* in: "0text" / "1text" (an error) */
        if (!s || !s[0]) { rc = -1; break; }
        kstrlcpy(t->status, s + 1, sizeof(t->status));
        t->status_err = s[0] == '1';
        t->gen++;
        break;
    case BANANA_WEBCTL_SCROLLTO:
        if (len < sizeof(int) || !in) { rc = -1; break; }
        t->scroll = *(const int*)in;
        t->render_req = 1;
        break;
    default: rc = -1; break;
    }
    if (s) kfree(s);
    return rc;
}

/* The web engine crashed - a CPU exception in this task, on something a
 * page did - while working on g_work_tab's page. That page goes (its memory
 * freed if that works too) and the tab says what happened; the other tabs,
 * and the system, go on. */
static void engine_crashed(void) {
    static kjmp_buf_t again;
    tab_t* volatile t = NULL;
    for (int i = 0; i < MAX_TABS; i++) if (g_tabs[i] && g_tabs[i] == g_work_tab) t = g_tabs[i];
    g_work_tab = NULL;
    g_status_tab = NULL;
    fs_cred_swap(NULL);
    if (!t) return;
    page_t* p = t->page;
    t->page = NULL;
    t->loading = 0;
    t->pick_on = 0;
    t->alert[0] = 0;
    if (p && !kjmp_set(&again)) {
        task_set_recover(&again);
        page_free(p);
    }
    task_set_recover(NULL);
    char why[200];
    ksnprintf(why, sizeof(why), "This page crashed the browser's engine, so it was closed - the rest of "
              "Banana OS was not touched. (%s)", task_crash_msg());
    uint32_t len = 0;
    char* data = error_page(t->addr, why, &len);
    page_t* np = data ? browser_new_page() : NULL;
    if (np) {
        np->view_h = t->h;
        page_load(np, "about:crashed", data, len, t->w);
        t->page = np;
        t->scroll = 0;
        kstrlcpy(t->title, "Page crashed", sizeof(t->title));
        t->flags |= BANANA_WEB_TITLE;
    }
    if (data) kfree(data);
    g_work_tab = t;
    set_status("The page crashed and was closed", 1);
    g_work_tab = NULL;
    t->render_req = 1;
    t->gen++;
}

static void browser_task(void) {
    env_setup();
    static kjmp_buf_t recover;
    while (kjmp_set(&recover)) engine_crashed();      /* (and armed again) */
    for (;;) {
        int busy = 0;
        task_set_recover(&recover);         /* (engine_crashed used it) */
        run_sync();
        for (int i = 0; i < MAX_TABS; i++) {
            tab_t* t = g_tabs[i];
            if (!t) continue;
            if (t->closing) {
                spin_lock(&g_tabs_lock);
                g_tabs[i] = NULL;
                spin_unlock(&g_tabs_lock);
                free_tab(t);
                continue;
            }
            busy = 1;
            g_work_tab = t;
            const fs_cred_t* oc = fs_cred_swap(&t->cred);   /* (its files: as its app's user) */
            while (t->ctail != t->chead && !t->closing) {
                spin_lock(&g_tabs_lock);
                cmd_t c = t->cmds[t->ctail];
                t->ctail = (t->ctail + 1) % TAB_CMDS;
                spin_unlock(&g_tabs_lock);
                run_cmd(t, &c);
                if (c.str) kfree(c.str);
                run_sync();                 /* (a copy waits for the clicks before it) */
            }
            if (t->page && !t->loading && !t->closing) {   /* every tab's timers run */
                if (page_tick(t->page)) t->page->dirty = 1;
                if (t->page->dirty || t->page->nav_pending || t->page->alert_pending || t->page->status[0] ||
                    t->page->file_pick_pending)
                    after_page_event(t);
            }
            if (t->shown && !t->closing && (t->render_req || t->pw != t->w || t->ph != t->h)) render(t);
            fs_cred_swap(oc);
            g_work_tab = NULL;
        }
        cookies_save();                 /* new long-lived cookies (no-op otherwise) */
        task_sleep_ms(busy ? 10 : 100);
    }
}

static void env_setup(void) {
    static int done;
    if (done) return;
    done = 1;
    cookies_load();                 /* the cookies kept from earlier sessions */
    dlm_set_cookies(cookie_header);     /* the download manager sends them too */
    g_env.fetch = env_fetch;
    g_env.request = env_request;
    g_env.decode_image = NULL;                 /* decoding belongs to the worker */
    g_env.now_ms = timer_ms;
    g_env.yield = task_maybe_yield;     /* a long script must not freeze the desktop */
    web_yield_hook = task_maybe_yield;  /* nor parsing, styling and layout */
    g_env.log = env_log;
    g_env.cookie_get = env_cookie_get;
    g_env.cookie_set = env_cookie_set;
    /* Untrusted page media never enters the kernel decoders. */
    g_env.read_file = env_read_file;
    g_env.ctx = NULL;
    /* a page may use a share of the heap (big pages, images, script-heavy
     * sites like GitHub need ~200 MB), within reason */
    uint32_t heap = kheap_total_bytes();
    g_page_mem = heap / 3;
    if (g_page_mem > (384u << 20)) g_page_mem = 384u << 20;
    if (g_page_mem < (16u << 20)) g_page_mem = 16u << 20;
}

/* ── for web views (webview.c): the same network, cookies and images ── */

struct page_env* browser_env(void) { env_setup(); return &g_env; }
uint32_t    browser_page_mem(void) { env_setup(); return g_page_mem; }
void        browser_cookies_save(void) { cookies_save(); }

/* a sound file (in RAM: as big as the memory allows), with the browser's cookies; 0, or -1 with err */
int browser_fetch_media(const char* url_in, char** data, uint32_t* len, char* err, int ecap) {
    env_setup();
    char url[URL_MAX], ctype[96], fin[URL_MAX];
    normalize_url(url_in, url, sizeof(url));
    dl_t dl;
    memset(&dl, 0, sizeof(dl));
    dl.force = 1;                                    /* (the big limit) */
    dl.ram = 1;
    quiet_on();
    int rc = fetch_url(url, NULL, NULL, 0, NULL, data, len, ctype, sizeof(ctype), fin, sizeof(fin), err, ecap, &dl);
    quiet_off();
    return rc;
}

/* url (or a search) as a document page_load can take: the page, an
 * error page, or a text / image / listing wrapped as HTML. *data is
 * kmalloc'd; final_url is where it ended up after redirects */
int browser_fetch_document(const char* url_in, const char* post, uint32_t post_len,
                           char** data, uint32_t* len, char* final_url, int fcap) {
    env_setup();
    char url[URL_MAX], ctype[96], err[200];
    normalize_url(url_in, url, sizeof(url));
    quiet_on();
    int rc = fetch_url(url, NULL, post, post_len, NULL, data, len, ctype, sizeof(ctype), final_url, fcap,
                       err, sizeof(err), NULL);
    quiet_off();
    if (rc != 0) {
        *data = error_page(url, err[0] ? err : "the page could not be loaded", len);
        kstrlcpy(final_url, url, (size_t)fcap);
        kstrlcpy(ctype, "text/html", sizeof(ctype));
    }
    if (*data) *data = wrap_content(final_url, ctype, *data, len);
    return *data ? rc : -1;
}

/* ── the desktop's requests to the open browser (apps/browser) ─────────
 * `browser URL`, a web shortcut, a link from another app: the window that
 * is open takes them from /proc/browserreq ("req N\tURL", the last 8; N
 * counts up, URL "" just brings it up) */
#define REQ_MAX 8
static char       g_req_url[REQ_MAX][URL_MAX];
static uint32_t   g_req_n;
static spinlock_t g_req_lock;

uint32_t browser_request(const char* url) {
    spin_lock(&g_req_lock);
    uint32_t n = ++g_req_n;
    kstrlcpy(g_req_url[n % REQ_MAX], url ? url : "", sizeof(g_req_url[0]));
    spin_unlock(&g_req_lock);
    return n;
}

uint32_t browser_request_seq(void) { return g_req_n; }

void browser_req_print(char* buf, uint32_t cap) {
    uint32_t at = 0;
    buf[0] = 0;
    spin_lock(&g_req_lock);
    uint32_t last = g_req_n;
    for (uint32_t n = last >= REQ_MAX ? last - REQ_MAX + 1 : 1; n <= last && n; n++) {
        int k = ksnprintf(buf + at, cap - at, "req %u\t%s\n", n, g_req_url[n % REQ_MAX]);
        if (k < 0 || at + (uint32_t)k >= cap) break;
        at += (uint32_t)k;
    }
    if (!last) ksnprintf(buf, cap, "req 0\t\n");
    spin_unlock(&g_req_lock);
}

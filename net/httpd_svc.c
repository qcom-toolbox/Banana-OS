/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The web server on the 64-bit system: Apache HTTP Server (ports/apache2),
 * in ring 3 as www-data, started and watched here behind the same calls as
 * the kernel's own server (net/httpd.h) - `httpd start`, Settings > Remote
 * access, boot. The 32-bit kernel keeps its own server (net/httpd.c). */
#ifdef __x86_64__
#include "httpd.h"
#include "svc.h"
#include "users.h"
#include "fs.h"
#include "kstring.h"
#include "terminal.h"
#include "serial.h"
#include "config.h"

#define APACHE_BIN  "/apps/apache2/app-x86_64"
#define CONFIG      "/etc/apache2/httpd.conf"
#define RUNDIR      "/run/apache2"
#define PIDFILE     RUNDIR "/httpd.pid"
#define LOGDIR      "/var/log/apache2"
#define ERRLOG      LOGDIR "/error.log"
#define ACCESSLOG   LOGDIR "/access.log"
#define SHOWN       8

static svc_t    g_svc = SVC_NONE;
static uint16_t g_port;

static const char DEFAULT_INDEX[] =
    "<!DOCTYPE html>\n"
    "<html><head><meta charset=\"utf-8\"><title>Banana OS</title>\n"
    "<style>body{font-family:sans-serif;max-width:40em;margin:3em auto;padding:0 1em;"
    "background:#1d232c;color:#e8eef6}code{background:#2a323e;padding:.1em .3em}"
    "a{color:#f4d35e}</style></head>\n"
    "<body><h1>&#127820; Banana OS web server</h1>\n"
    "<p>It works! This page is <code>/var/www/index.html</code> on the Banana OS machine, "
    "served by Apache.</p>\n"
    "<p>Put your own files in <code>/var/www</code> - for example "
    "<code>echo \"hello\" &gt; /var/www/hello.txt</code> or "
    "<code>wget -O /var/www/pic.jpg https://...</code> - and they are served here. "
    "Folders without an <code>index.html</code> get a file listing. "
    "Apache's settings are in <code>/etc/apache2/httpd.conf</code>.</p>\n"
    "</body></html>\n";

static void copy_file(const char* from, const char* to) {
    int fi = fs_find_file(from);
    if (fi < 0) return;
    fs_pin(fi);
    fs_file_t* f = fs_get_file(fi);
    fs_write_path(to, f->content, f->size);
    fs_unpin(fi);
    fs_chmod(to, 0644);
}

/* a folder of www-data's (logs, pid file) */
static void www_dir(const char* path) {
    if (fs_find_dir(path) < 0) fs_mkdir_p(path);
    fs_chown(path, (int)UID_WWW, (int)UID_WWW);
    fs_chmod(path, 0755);
}

static int prepare(char* err, int errcap) {
    if (fs_find_file(APACHE_BIN) < 0) { ksnprintf(err, (size_t)errcap, "Apache is not installed (%s)", APACHE_BIN); return -1; }
    /* the pages: a new, empty document root gets a welcome page */
    if (fs_find_dir(HTTPD_ROOT) < 0) fs_mkdir_p(HTTPD_ROOT);
    int dirs[1], files[1];
    if (fs_list_files(HTTPD_ROOT, files, 1) == 0 && fs_list_dirs(HTTPD_ROOT, dirs, 1) == 0)
        fs_write_path(HTTPD_ROOT "/index.html", DEFAULT_INDEX, sizeof(DEFAULT_INDEX) - 1);
    fs_mkdir_p("/etc/apache2");
    if (fs_find_file(CONFIG) < 0) copy_file("/apps/apache2/httpd.conf", CONFIG);
    www_dir(RUNDIR);
    www_dir(LOGDIR);
    if (fs_find_file(ERRLOG) < 0) svc_own_file(ERRLOG, UID_WWW);
    if (fs_find_file(ACCESSLOG) < 0) svc_own_file(ACCESSLOG, UID_WWW);
    cfg_persist();
    return 0;
}

int httpd_start(uint16_t port, char* err, int errcap) {
    if (svc_up(&g_svc)) {
        if (port == g_port) return 0;
        svc_stop(&g_svc);
    }
    if (prepare(err, errcap) != 0) return -1;
    char listen[24];
    ksnprintf(listen, sizeof(listen), "Listen %u", port);
    char* argv[] = { "httpd", "-DFOREGROUND", "-f", CONFIG, "-C", listen };
    if (svc_start(&g_svc, UID_WWW, APACHE_BIN, 6, argv, PIDFILE, ERRLOG, 15000, err, errcap) != 0) return -1;
    g_port = port;
    return 0;
}

void httpd_stop(void) { svc_stop(&g_svc); }
int httpd_running(void) { return svc_up(&g_svc); }
uint16_t httpd_port(void) { return g_port; }

void httpd_print_status(void) {
    char line[160];
    if (!svc_up(&g_svc)) {
        terminal_writeln("httpd: stopped");
        return;
    }
    netif_t* nif = net_if();
    char ip[16];
    ip4_to_str(nif->ip, ip);
    char url[40];
    if (g_port == 80) ksnprintf(url, sizeof(url), "http://%s/", ip);
    else ksnprintf(url, sizeof(url), "http://%s:%u/", ip, g_port);
    ksnprintf(line, sizeof(line), "httpd: running on port %u, serving %s - %s", g_port, HTTPD_ROOT, url);
    terminal_writeln(line);
    ksnprintf(line, sizeof(line), "       Apache, in ring 3 as www-data (app %d); settings: %s", g_svc.app, CONFIG);
    terminal_writeln(line);
    /* the requests: access.log's lines, the last few shown */
    int fi = fs_find_file(ACCESSLOG);
    if (fi < 0) return;
    fs_pin(fi);
    fs_file_t* f = fs_get_file(fi);
    uint32_t requests = 0;
    const char* last[SHOWN] = { 0 };
    int lens[SHOWN] = { 0 };
    if (f && f->content) {
        uint32_t start = 0;
        for (uint32_t i = 0; i < f->size; i++)
            if (f->content[i] == '\n') {
                last[requests % SHOWN] = f->content + start;
                lens[requests % SHOWN] = (int)(i - start);
                requests++;
                start = i + 1;
            }
    }
    ksnprintf(line, sizeof(line), "       %u requests in %s", requests, ACCESSLOG);
    terminal_writeln(line);
    if (requests) terminal_writeln("       recent:");
    for (uint32_t k = requests > SHOWN ? requests - SHOWN : 0; k < requests; k++) {
        int i = (int)(k % SHOWN), n = lens[i] < 120 ? lens[i] : 120;
        char one[124];
        memcpy(one, last[i], (size_t)n);
        one[n] = 0;
        ksnprintf(line, sizeof(line), "         %s", one);
        terminal_writeln(line);
    }
    fs_unpin(fi);
}
#endif

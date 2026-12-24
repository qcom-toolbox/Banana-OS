/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The kernel's side of init (apps/init, process 1): started here, asked
 * here for a service (kernel/svc.h) */
#include "svc.h"
#include "app.h"
#include "fs.h"
#include "kstring.h"
#include "task.h"
#include "timer.h"
#include "serial.h"

#ifdef __x86_64__

#define INIT_APP "/apps/init/app-x86_64"
#define INIT_SYS "/system" INIT_APP      /* (the image's own) */
#define RUN      "/run/init"

static volatile int g_wanted;           /* it runs, or is started again */
static volatile int g_ended;            /* times it ended by itself */

/* at boot it is the image's: the one of the system that starts - in /apps
 * there may still be the one before an update, or nothing. Later the one in
 * /apps: the image may be replaced meanwhile (an update) */
static int spawn_init(int boot) {
    const char* const bin[2] = { boot ? INIT_SYS : INIT_APP, boot ? INIT_APP : INIT_SYS };
    char err[96];
    char* argv[] = { "init" };
    for (int i = 0; i < 2; i++) {
        if (fs_find_file(bin[i]) < 0) continue;
        if (app_spawn_init(bin[i], 1, argv, err, sizeof(err)) >= 0) { klog("init: process 1 started\n"); return 0; }
        klog("init: %s: %s\n", bin[i], err);
    }
    return -1;
}

/* a kernel task: init, for as long as the system runs */
static void init_task(void) {
    while (g_wanted) {
        if (app_pid_alive(1)) { task_sleep_ms(1000); continue; }
        int n = ++g_ended;
        klog("init: process 1 ended (%d) - started again\n", n);
        task_sleep_ms(n < 5 ? 50 : 10000);
        spawn_init(0);
    }
}

void init_start(void) {
    if (g_wanted) return;
    if (fs_find_file(INIT_SYS) < 0 && fs_find_file(INIT_APP) < 0) { klog("init: %s is not there - no apps, no services\n", INIT_SYS); return; }
    /* (what the last boot left, on an installed system's disk: other processes) */
    if (fs_find_dir(RUN) >= 0) fs_delete(RUN, 1);
    fs_mkdir_p(RUN);
    fs_chown(RUN, 0, 0);
    fs_chmod(RUN, 0755);
    if (spawn_init(1) != 0) return;
    g_wanted = 1;
    task_create("init-watch", init_task);
    /* the apps that come with the system are in place (apps/init/image.c) */
    uint32_t t0 = timer_ms();
    while (fs_find_file(RUN "/apps") < 0) {
        if (timer_ms() - t0 > 30000) { klog("init: the system's apps are not in place after 30 s\n"); return; }
        task_sleep_ms(2);
    }
    klog("init: the system's apps are in place (%u ms)\n", timer_ms() - t0);
}

void init_go(void) { if (g_wanted) fs_write_path(RUN "/go", "", 0); }

static int small_file(const char* path, char* out, int cap) {
    out[0] = 0;
    int fi = fs_find_file(path);
    if (fi < 0) return -1;
    fs_pin(fi);
    fs_file_t* f = fs_get_file(fi);
    int n = 0;
    if (f && f->content) {
        n = (int)f->size < cap - 1 ? (int)f->size : cap - 1;
        memcpy(out, f->content, (size_t)n);
    }
    out[n] = 0;
    fs_unpin(fi);
    return n;
}

/* the next word of *p into w ("" at the end) */
static void word(const char** p, char* w, int cap) {
    int n = 0;
    while (**p == ' ') (*p)++;
    while (**p && **p != ' ' && **p != '\n') { if (n < cap - 1) w[n++] = **p; (*p)++; }
    w[n] = 0;
}

static int number(const char* w) {
    int v = 0;
    while (*w >= '0' && *w <= '9') v = v * 10 + (*w++ - '0');
    return v;
}

/* /run/init/NAME.state: "ID STATE PID PORT RESTARTS MESSAGE" */
static int state(const char* name, char* id, int idcap, char* st, int stcap, int* pid, int* port, char* msg, int mcap) {
    char path[64], b[300], w[16];
    ksnprintf(path, sizeof(path), RUN "/%s.state", name);
    if (small_file(path, b, sizeof(b)) <= 0) return -1;
    const char* p = b;
    word(&p, id, idcap);
    word(&p, st, stcap);
    word(&p, w, sizeof(w)); *pid = number(w);
    word(&p, w, sizeof(w)); *port = number(w);
    word(&p, w, sizeof(w));
    if (*p == ' ') p++;
    int n = 0;
    while (p[n] && p[n] != '\n' && n < mcap - 1) { msg[n] = p[n]; n++; }
    msg[n] = 0;
    return 0;
}

int svc_up(const char* name, int* pid, int* port) {
    char id[32], st[16], msg[8];
    int a, b;
    if (state(name, id, sizeof(id), st, sizeof(st), &a, &b, msg, sizeof(msg)) != 0) return 0;
    if (strcmp(st, "up") != 0 || !app_pid_alive(a)) return 0;
    if (pid) *pid = a;
    if (port) *port = b;
    return 1;
}

int svc_ask(const char* name, int up, uint16_t port, uint32_t wait_ms, char* err, int errcap) {
    static volatile int serial;
    char path[64], want[64], mine[32], id[32], st[16], msg[160];
    int a, b;
    if (!g_wanted) { ksnprintf(err, (size_t)errcap, "init does not run"); return -1; }
    ksnprintf(mine, sizeof(mine), "k%d.%u", __sync_add_and_fetch(&serial, 1), timer_ms());
    int n = ksnprintf(want, sizeof(want), "%s %s %u\n", mine, up ? "up" : "down", port);
    ksnprintf(path, sizeof(path), RUN "/%s.want", name);
    fs_write_path(path, want, (uint32_t)n);
    app_signal_init(1);                                 /* SIGHUP: look */
    for (uint32_t t0 = timer_ms(); timer_ms() - t0 < wait_ms;) {
        if (state(name, id, sizeof(id), st, sizeof(st), &a, &b, msg, sizeof(msg)) == 0 && !strcmp(id, mine)) {
            if (!strcmp(st, up ? "up" : "down")) return 0;
            if (!strcmp(st, "failed")) { ksnprintf(err, (size_t)errcap, "%s", msg[0] ? msg : "it did not start"); return -1; }
        }
        task_sleep_ms(10);
    }
    ksnprintf(err, (size_t)errcap, "no answer from init in %u s", wait_ms / 1000);
    return -1;
}

int init_running(void) { return g_wanted; }

void init_consoles(const char* line) {
    char b[96];
    int n = ksnprintf(b, sizeof(b), "%s\n", line);
    fs_write_path(RUN "/consoles", b, (uint32_t)n);
    app_signal_init(1);
}

int init_console_broken(char* why, int cap) {
    if (fs_find_file(RUN "/consoles.broken") < 0) return 0;
    small_file(RUN "/consoles.broken", why, cap);
    for (char* p = why; *p; p++) if (*p == '\n') { *p = 0; break; }
    return 1;
}

void svc_shutdown(void) {
    if (!g_wanted || !app_pid_alive(1)) return;
    app_signal_init(15);
    for (uint32_t t0 = timer_ms(); timer_ms() - t0 < 5000 && fs_find_file(RUN "/down") < 0;) task_sleep_ms(10);
}

#endif

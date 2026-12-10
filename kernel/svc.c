/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Ring-3 servers started and watched by the kernel (kernel/svc.h) */
#include "svc.h"
#include "app.h"
#include "fs.h"
#include "kstring.h"
#include "task.h"
#include "timer.h"
#include "serial.h"

#ifdef __x86_64__

int svc_up(const svc_t* s) { return s->app >= 0 && app_seq(s->app) == s->seq; }

void svc_last_line(const char* path, char* out, int cap) {
    out[0] = 0;
    int fi = fs_find_file(path);
    if (fi < 0) return;
    fs_pin(fi);
    fs_file_t* f = fs_get_file(fi);
    if (f && f->content && f->size) {
        int end = (int)f->size;
        while (end > 0 && (f->content[end - 1] == '\n' || f->content[end - 1] == '\r')) end--;
        int start = end;
        while (start > 0 && f->content[start - 1] != '\n') start--;
        int n = end - start < cap - 1 ? end - start : cap - 1;
        memcpy(out, f->content + start, (size_t)n);
        out[n] = 0;
    }
    fs_unpin(fi);
}

void svc_own_file(const char* path, uint32_t uid) {
    fs_write_path(path, "", 0);
    fs_chown(path, (int)uid, -1);
    fs_chmod(path, 0644);
}

int svc_start(svc_t* s, uint32_t uid, const char* path, int argc, char** argv,
              const char* ready_file, const char* log, uint32_t wait_ms, char* err, int errcap) {
    if (fs_find_file(ready_file) >= 0) fs_delete(ready_file, 0);
    int id = app_spawn_as(uid, path, argc, argv, err, errcap);
    if (id < 0) return -1;
    s->app = id;
    s->seq = app_seq(id);
    uint32_t t0 = timer_ms();
    for (;;) {
        if (fs_find_file(ready_file) >= 0) break;
        if (!svc_up(s)) {
            char last[160];
            last[0] = 0;
            if (log) svc_last_line(log, last, sizeof(last));
            ksnprintf(err, (size_t)errcap, "%s", last[0] ? last : "it ended at its start");
            s->app = -1;
            return -1;
        }
        if (timer_ms() - t0 > wait_ms) {
            ksnprintf(err, (size_t)errcap, "it did not start listening in %u s", wait_ms / 1000);
            svc_stop(s);
            return -1;
        }
        task_sleep_ms(10);
    }
    klog("svc: %s up (app %d, uid %u)\n", path, id, uid);
    return 0;
}

void svc_stop(svc_t* s) {
    if (svc_up(s)) {
        /* SIGTERM first: a server ends its own children (Apache's) */
        app_signal(s->app, 15);
        for (uint32_t t0 = timer_ms(); svc_up(s) && timer_ms() - t0 < 10000;) task_sleep_ms(10);
        if (svc_up(s)) {
            klog("svc: app %d did not end on SIGTERM in 10 s: killed\n", s->app);
            app_kill(s->app);
            for (uint32_t t0 = timer_ms(); svc_up(s) && timer_ms() - t0 < 3000;) task_sleep_ms(10);
            /* (and what it left of its own: its process group, started as it) */
            int n = app_signal_pgrp(s->seq, 9);
            if (n > 0) klog("svc: %d of its processes killed\n", n);
        }
    }
    s->app = -1;
}

int svc_run(uint32_t uid, const char* path, int argc, char** argv, uint32_t wait_ms) {
    char err[64];
    svc_t s = SVC_NONE;
    int id = app_spawn_as(uid, path, argc, argv, err, sizeof(err));
    if (id < 0) return -1;
    s.app = id;
    s.seq = app_seq(id);
    uint32_t t0 = timer_ms();
    while (svc_up(&s)) {
        if (timer_ms() - t0 > wait_ms) { svc_stop(&s); return -1; }
        task_sleep_ms(10);
    }
    return app_exit_code(s.seq);
}

#endif

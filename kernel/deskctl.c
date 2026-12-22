/* SPDX-License-Identifier: GPL-3.0-or-later */
/* /proc/deskctl (deskctl.h) */
#ifdef __x86_64__
#include "deskctl.h"
#include "app.h"
#include "ctl.h"
#include "kheap.h"
#include "kstring.h"
#include "users.h"

#define ANSWER 16384

/* who: 0 the desktop's user or root; 1 the verb checks for itself */
static const struct { const char* verb; int who; } VERBS[] = {
    /* what the desktop does for its apps */
    { "deskctl", 1 }, { "taskctl", 1 }, { "guikeys", 1 }, { "sysconf", 1 }, { "sysadm", 1 }, { "fileop", 1 },
    { "sysinstall", 1 }, { "notify", 1 },
    { "startx", 0 }, { "stopx", 0 },
    /* its windows */
    { "apps", 0 }, { "settings", 0 }, { "files", 0 }, { "browser", 0 }, { "notepad", 0 }, { "installer", 0 },
    { "taskmgr", 0 }, { "diskmgmt.msc", 0 }, { "devmgmt.msc", 0 },
    /* the screen's picture, the clipboard's history, the administrator's prompt */
    { "screenshot", 0 }, { "clip", 0 }, { "elevation", 1 },
};

static ctl_t g_ctl;

int deskctl_write(const char* order) {
    uint32_t uid = app_caller_uid();
    int n = 0, v = -1;
    while (order[n] && order[n] != ' ') n++;
    for (unsigned i = 0; i < sizeof(VERBS) / sizeof(VERBS[0]); i++)
        if (!strncmp(order, VERBS[i].verb, (size_t)n) && !VERBS[i].verb[n]) v = (int)i;
    if (v < 0) return -22;
    char* text = (char*)kmalloc(ANSWER);
    if (!text) return -12;
    text[0] = 0;
    if (!VERBS[v].who && uid != UID_ROOT && uid != session_uid()) {
        ksnprintf(text, ANSWER, "%s: only the desktop's user or root\n", VERBS[v].verb);
        ctl_keep(&g_ctl, text);
        return -13;
    }
    int rc = app_kcmd_text(order, text, ANSWER);
    ctl_keep(&g_ctl, text);
    return rc == 127 ? -22 : rc == 126 ? -13 : rc < 0 ? rc : 0;
}

void deskctl_answer(textbuf_t* tb) { ctl_answer(&g_ctl, tb); }
#endif

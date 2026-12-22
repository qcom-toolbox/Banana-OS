/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The answers to orders (ctl.h) */
#ifdef __x86_64__
#include "ctl.h"
#include "app.h"
#include "kheap.h"
#include "kstring.h"


void ctl_keep(ctl_t* c, char* text) {
    int pid = app_caller_seq(), k = 0;
    uint32_t len = (uint32_t)strlen(text);
    char* fit = (char*)kmalloc(len + 1);        /* (most say a word or nothing) */
    if (fit) { memcpy(fit, text, len + 1); kfree(text); text = fit; }
    for (int i = 0; i < CTL_ANSWERS; i++) {
        if (c->said[i].text && c->said[i].pid == pid) { k = i; break; }
        if (c->said[i].used < c->said[k].used) k = i;
    }
    char* old = c->said[k].text;
    c->said[k].pid = pid;
    c->said[k].used = ++c->tick;
    c->said[k].text = text;
    kfree(old);
}

void ctl_answer(ctl_t* c, textbuf_t* tb) {
    int pid = app_caller_seq();
    for (int i = 0; i < CTL_ANSWERS; i++)
        if (c->said[i].text && c->said[i].pid == pid) { tb_put(tb, c->said[i].text); break; }
}
#endif

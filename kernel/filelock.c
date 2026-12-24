/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Advisory file locks (kernel/filelock.h). Taken on the boot core, where the
 * file tables are; dropped wherever a description is closed. */
#include "filelock.h"
#include "kfile.h"
#include "kheap.h"
#include "spinlock.h"
#include "../fs/fs.h"

#define MAX_LOCKS 8192

typedef struct node { struct node* next; flk_t l; } node_t;

static node_t*      g_locks;
static volatile int g_n;
static spinlock_t   g_lock;

static struct { int pid, on; } g_wait[64];       /* who waits for whom (the boot core's) */

static int same(int64_t a, int64_t b) {
    if (a == b) return 1;
    return a >= 0 && b >= 0 && a <= 0x7FFFFFFF && b <= 0x7FFFFFFF && fs_same_file((int)a, (int)b);
}

static int mine(const flk_t* a, const flk_t* b) { return a->ranges == b->ranges && a->owner == b->owner && same(a->file, b->file); }
static int meet(const flk_t* a, const flk_t* b) { return a->from <= b->to && b->from <= a->to; }

static const flk_t* in_the_way(const flk_t* w) {
    for (node_t* n = g_locks; n; n = n->next)
        if (n->l.ranges == w->ranges && (n->l.excl || w->excl) && n->l.owner != w->owner && meet(&n->l, w) && same(n->l.file, w->file)) return &n->l;
    return 0;
}

/* w's owner has nothing in w's range any more. What it had on both sides of
 * it becomes two: *spare is the second (at most one is needed: an owner's
 * locks do not overlap). What is left over goes to *old */
static void cut(const flk_t* w, node_t** spare, node_t** old) {
    for (node_t** at = &g_locks; *at;) {
        node_t* n = *at;
        if (!mine(&n->l, w) || !meet(&n->l, w)) { at = &n->next; continue; }
        int left = n->l.from < w->from, right = n->l.to > w->to;
        if (left && right) {
            node_t* s = *spare;
            *spare = s->next;
            s->l = n->l;
            s->l.from = w->to + 1;
            s->next = n->next;
            n->next = s;
            g_n++;
        }
        if (left) n->l.to = w->from - 1;
        else if (right) n->l.from = w->to + 1;
        else {
            *at = n->next;
            n->next = *old;
            *old = n;
            g_n--;
            continue;
        }
        at = &n->next;
    }
}

static void let_go(node_t* n) { while (n) { node_t* x = n->next; kfree(n); n = x; } }

static node_t* two(void) {
    node_t* a = (node_t*)kmalloc(sizeof(node_t));
    node_t* b = (node_t*)kmalloc(sizeof(node_t));
    if (!a || !b) { kfree(a); kfree(b); return 0; }
    a->next = b;
    b->next = 0;
    return a;
}

int flk_set(const flk_t* want, int* by) {
    node_t* spare = two();
    if (!spare) return -12;
    node_t* old = 0;
    int rc = 0;
    uintptr_t fl = spin_lock_irq(&g_lock);
    const flk_t* o = in_the_way(want);
    if (o) { rc = -11; *by = o->pid; }
    else if (g_n + 2 > MAX_LOCKS) rc = -37;
    else {
        cut(want, &spare, &old);
        node_t* n = spare;
        spare = n->next;
        n->l = *want;
        /* (one with what it touches: a database that locks byte after byte has one) */
        for (node_t** at = &g_locks; *at;) {
            node_t* m = *at;
            if (mine(&m->l, want) && m->l.excl == want->excl && (m->l.to + 1 == n->l.from || n->l.to + 1 == m->l.from)) {
                if (m->l.from < n->l.from) n->l.from = m->l.from;
                if (m->l.to > n->l.to) n->l.to = m->l.to;
                *at = m->next;
                m->next = old;
                old = m;
                g_n--;
            } else at = &m->next;
        }
        n->next = g_locks;
        g_locks = n;
        g_n++;
    }
    spin_unlock_irq(&g_lock, fl);
    let_go(spare);
    let_go(old);
    if (!rc) kfile_changed();                      /* (one made shared, or smaller: others may go on) */
    return rc;
}

void flk_clear(const flk_t* what) {
    node_t* spare = two(), * old = 0;
    flk_t all = *what;
    if (!spare) { all.from = 0; all.to = FLK_END; }    /* (no memory to keep two halves of one: the whole of it goes) */
    uintptr_t fl = spin_lock_irq(&g_lock);
    cut(&all, &spare, &old);
    spin_unlock_irq(&g_lock, fl);
    let_go(spare);
    let_go(old);
    kfile_changed();
}

int flk_find(const flk_t* want, flk_t* got) {
    uintptr_t fl = spin_lock_irq(&g_lock);
    const flk_t* o = in_the_way(want);
    if (o) *got = *o;
    spin_unlock_irq(&g_lock, fl);
    return o != 0;
}

void flk_drop(const void* owner, int64_t file) {
    node_t* old = 0;
    uintptr_t fl = spin_lock_irq(&g_lock);
    for (node_t** at = &g_locks; *at;) {
        node_t* n = *at;
        if (n->l.owner != owner || (file != FLK_ANY && !same(n->l.file, file))) { at = &n->next; continue; }
        *at = n->next;
        n->next = old;
        old = n;
        g_n--;
    }
    spin_unlock_irq(&g_lock, fl);
    if (!old) return;
    let_go(old);
    kfile_changed();
}

void flk_waits(int pid, int on) {
    int slot = -1;
    for (int i = 0; i < 64; i++) {
        if (g_wait[i].pid == pid) { slot = i; break; }
        if (!g_wait[i].pid && slot < 0) slot = i;
    }
    if (slot < 0) return;                          /* (more than 64 wait: a circle of them may not be seen) */
    g_wait[slot].pid = on ? pid : 0;
    g_wait[slot].on = on;
}

int flk_circle(int pid, int on) {
    for (int steps = 0; on && steps < 64; steps++) {
        if (on == pid) return 1;
        int next = 0;
        for (int i = 0; i < 64; i++) if (g_wait[i].pid == on) next = g_wait[i].on;
        on = next;
    }
    return 0;
}

int flk_count(void) { return g_n; }

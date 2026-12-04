/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "catalog.h"
#include <banana_components.h>
#include <string.h>

static void copy(char* d, const char* s, unsigned cap) {
    unsigned i = 0;
    for (; s[i] && i + 1 < cap; i++) d[i] = s[i];
    d[i] = 0;
}

int launcher_pick(const banana_pkg_t* pkgs, int n, launcher_app_t* out, int max) {
    int k = 0;
    for (int i = 0; i < n && k < max; i++) {
        const banana_pkg_t* p = &pkgs[i];
        if (!p->installed[0] || strcmp(p->type, "gui") || banana_system_component(p->name)) continue;
        copy(out[k].name, p->name, sizeof(out[k].name));
        copy(out[k].title, p->title[0] ? p->title : p->name, sizeof(out[k].title));
        copy(out[k].type, p->type, sizeof(out[k].type));
        k++;
    }
    return k;
}

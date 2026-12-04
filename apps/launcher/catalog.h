/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef LAUNCHER_CATALOG_H
#define LAUNCHER_CATALOG_H
#include <banana_api.h>

typedef struct { char name[25], title[48], type[8]; } launcher_app_t;

/* the packages the Apps window shows: installed, with a window of their own
 * (gui), not one of the system's own parts (banana_components.h); up to max
 * into out, how many */
int launcher_pick(const banana_pkg_t* pkgs, int n, launcher_app_t* out, int max);

#endif

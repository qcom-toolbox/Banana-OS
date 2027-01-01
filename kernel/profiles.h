/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef PROFILES_H
#define PROFILES_H

/* ── install profiles (the installer, `install --minimal`) ──────────── */
#define PROFILE_FULL     0     /* every app that comes with the system */
#define PROFILE_STANDARD 1     /* the everyday apps: App Store, Media Player, Music, Photos, Writer, Sheets */
#define PROFILE_MINIMAL  2     /* the App Store only: the rest can be installed from it */
#define PROFILE_COUNT    3
const char* builtin_profile_name(int profile);        /* "Full", "Standard", "Minimal" */
const char* builtin_profile_apps(int profile);        /* what it installs, in a line */
/* removes from this system what the profile leaves out: they stay out at the
 * next boots (APPS_SKIP), and installable from the App Store; how many apps
 * were removed */
int         builtin_profile_apply(int profile);

/* "name\n" of each app an install profile, or the user, left out */
#define APPS_SKIP "/etc/builtin-apps-skip"

#endif

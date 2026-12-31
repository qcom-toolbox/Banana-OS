/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REPO_H
#define REPO_H

#include "types.h"
#include "pkg.h"

/*
 * Package repositories, apt style: `apt update` fetches each source's
 * package index, `apt install <name>` downloads a package (and what it
 * depends on) and installs it with pkg. The App Store uses the same calls.
 *
 * Sources: /etc/pkg/sources.list, one per line -
 *
 *     repo https://packages.example.org/banana key=<64 hex digits>
 *     repo file:///mnt/usb/repo trusted
 *     repo file:///home/banana/Examples trusted
 *
 * A repository is a folder served over http(s) (or a local one) with
 *
 *     Packages        the index: one stanza per package ("Key: value"
 *                     lines, a blank line between them - see below)
 *                     (its last line: "#signature <128 hex digits>", the
 *                     Ed25519 signature of all before it)
 *     Packages.sig    the whole file's signature, for older systems - and
 *                     for an index without that line
 *     pool/...        the .bpk files
 *     icons/...       pictures for the App Store (optional)
 *
 * made by tools/repo/banana-repo on Linux. A source with key= must have
 * a good signature - of any of its keys, when there are more (key=A,B: one
 * in use, one kept away for the day that one is lost). "# Serial: N" at the
 * top is when it was made (seconds since 1970): an older index than the last
 * one is not taken. One
 * marked trusted needs none of it (local folders). A
 * local folder without an index is read as a flat repository: its .bpk
 * files are the packages.
 *
 *     Package: paint            Version: 1.2           Arch: i686 x86_64
 *     Title: Paint              Type: gui              Category: Graphics
 *     Description: Draw with the mouse
 *     Author: ...               Depends: libfoo (>= 1.0), bar | baz
 *     Filename: pool/paint_1.2.bpk   Size: 41234   SHA256: <hex>
 *     Icon: icons/paint.png
 *
 * "banana-os (>= 612)" in Depends is the system itself: the build it needs
 * at least. A package this system is too old for is not offered.
 */

#define REPO_SOURCES "/etc/pkg/sources.list"
#define REPO_LISTS   "/var/lib/pkg/lists"
#define REPO_ICONS   "/var/cache/pkg/icons"
/* the official repository, https://github.com/qcom-toolbox/Banana-Packages: a
 * source of every 64-bit system, once (one that the user removes stays out).
 * Its CI signs with the first key; the second is kept offline */
#define REPO_OFFICIAL      "https://qcom-toolbox.github.io/Banana-Packages"
/* ... wherever it is by then: GitHub's number for it, which stays when its
 * owner's name or its own changes (the address above does not) */
#define REPO_OFFICIAL_NOW  "https://api.github.com/repositories/1519482853"
#define REPO_OFFICIAL_KEYS "1e14c68e1adaf10b20c717976d198b2dd60a1e2bbe6d636ad43527d0bb75718c," \
                           "c0e010790e7a1c770e4adc8be57f540917b61651cb363b09c9fb4ec5a88ae10c"
#define REPO_BUILTIN "/system/index"     /* (64-bit) the index of the packages that come with the system */

typedef struct {
    char     name[PKG_NAME_MAX];
    char     version[24];
    char     title[48];
    char     type[8];
    char     category[24];
    char     description[160];
    char     author[48];
    char     depends[128];
    char     arch[32];
    char     filename[160];      /* relative to the source's URL (or a full URL) */
    char     icon[96];
    char     sha256[65];
    uint32_t size;
    int      source;             /* index in the sources */
    int      newer;              /* 1: it needs a newer Banana OS than this one */
} repo_pkg_t;

#define REPO_KEYS 3

typedef struct {
    char    url[200];
    uint8_t key[REPO_KEYS][32];
    int     has_key, trusted;    /* has_key: how many */
} repo_source_t;

/* lines of what is going on (apt prints them), may be NULL */
typedef void (*repo_log_t)(void* ctx, const char* line);

/* the sources (re-read from sources.list each time) */
int  repo_sources(repo_source_t* out, int max);
/* adds a line to sources.list (key_hex: a key, or more with commas): 0, or -1
 * with msg. "official" (64-bit) is the official repository, with its keys */
int  repo_add_source(const char* url, const char* key_hex, int trusted, char* msg, int mcap);
/* removes the source with this URL (or number, 1-based; or "official"): 0, or -1 */
int  repo_remove_source(const char* which, char* msg, int mcap);

/* fetches every source's index: how many packages are known, or -1 */
int  repo_update(repo_log_t log, void* ctx, char* msg, int mcap);
/* at boot: the builtin: source (the kernel's own apps and examples) is listed
 * and its package list is up to date - no apt update needed for it. (And the
 * official one is a source, the first time) */
void repo_builtin_refresh(void);
/* the known packages (from the last update): count, and each by index */
int  repo_count(void);
const repo_pkg_t* repo_at(int i);
/* the version to install for this computer (newest, right CPU), or NULL */
const repo_pkg_t* repo_candidate(const char* name);
/* its version: 1, or 0 (no repository has it) */
int  repo_newest(const char* name, char* out, int cap);
/* 1 if the lists were never fetched */
int  repo_never_updated(void);

/* installs name and what it needs (or upgrades it): 0, or -1 with msg */
int  repo_install(const char* name, int reinstall, repo_log_t log, void* ctx, char* msg, int mcap);
/* every installed package with a newer version: how many were upgraded, -1 */
int  repo_upgrade(repo_log_t log, void* ctx, char* msg, int mcap);
/* how many installed packages have a newer version known */
int  repo_upgradable(void);
/* removes a package (and keeps nothing): 0, or -1 */
int  repo_remove(const char* name, char* msg, int mcap);
/* removes what was only installed for others and nothing needs any more */
int  repo_autoremove(repo_log_t log, void* ctx, char* msg, int mcap);
/* 1 if name was installed only as something another package needs */
int  repo_is_auto(const char* name);

/* a picture for the package (installed app's icon.png, or the repository's,
 * downloaded once): 0 with its path, or -1 */
int  repo_icon(const char* name, char* path, int cap);

/* what an update / install is doing: percent (0-100), or -1 when idle */
int  repo_status(char* msg, int mcap);

/* Debian-style version order: <0, 0, >0 */
int  repo_vercmp(const char* a, const char* b);

#endif

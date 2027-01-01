/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Scheduled tasks: crontab, at and batch (POSIX), and crond, which runs them.
 *
 *   /var/spool/cron/crontabs/USER     what `crontab` installed
 *   /etc/crontab, /etc/cron.d/NAME    the system's (a user's name before the command)
 *   /var/spool/at/ID                  a job of `at`: a header, then its script
 *   /var/mail/USER                    what a task printed (`mail` reads it)
 *
 * All of it is root's: the commands have no rights of their own, they ask
 * crond through a socket, which knows who asks (SO_PEERCRED). A request is a
 * line, then as many bytes as it says; the answer, "ok" or what is wrong,
 * then more lines. */
#ifndef CRON_H
#define CRON_H
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>
#include <time.h>

#define CRON_SOCK "/run/cron.sock"
#define CRON_TABS "/var/spool/cron/crontabs"
#define CRON_AT   "/var/spool/at"
#define CRON_MAIL "/var/mail"
#define TAB_MAX   (256 * 1024)
#define JOB_MAX   (1024 * 1024)
#define ASK_MAX   200                        /* a request's line */

/* ── a table (tab.c) ── */
typedef struct {
    uint64_t min;                            /* bit n: at minute n */
    uint32_t hour, dom, month;               /* (days and months: bit 1 is the first) */
    uint8_t  dow;                            /* bit 0: Sunday */
    uint8_t  any_dom, any_dow;               /* the field began with *: only the other one counts */
    uint8_t  reboot;                         /* @reboot */
    char*    cmd;                            /* up to the first %: what follows is its input */
    char*    input;
    char     user[33];                       /* the system's tables */
    int      env;                            /* how many of the table's settings come before it */
} entry_t;

typedef struct {
    entry_t* e;
    int      n;
    char**   env;                            /* NAME=value, in the order of the file */
    int      nenv;
} tab_t;

/* -1 and a message with the line's number in err */
int  tab_parse(tab_t* t, const char* text, int with_user, char* err, size_t cap);
void tab_free(tab_t* t);
int  tab_due(const entry_t* e, const struct tm* tm);

/* ── at's words (when.c): "5pm tomorrow", "now + 2 hours", "noon jan 5" ── */
int  when_parse(const char* words, time_t now, time_t* out, char* err, size_t cap);
int  when_stamp(const char* s, time_t now, time_t* out);       /* -t [[CC]YY]MMDDhhmm[.SS] */

int  crond_main(int argc, char** argv);
int  crontab_main(int argc, char** argv);
int  at_main(int argc, char** argv);
int  mail_main(int argc, char** argv);

/* the command's name, for what it says on stderr */
extern const char* cron_me;

/* ── small things they share (client.c) ── */
int   cron_ask(const char* line, const char* data, size_t n, char** answer, size_t* len);     /* 0, or 1 after saying what is wrong */
char* read_all(int fd, size_t max, size_t* n);                 /* malloc'ed, ends with 0; NULL: more than max, or an error */
int   write_all(int fd, const void* p, size_t n);
#endif

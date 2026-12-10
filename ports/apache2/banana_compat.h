/* SPDX-License-Identifier: GPL-3.0-or-later */
/* What Apache and APR need that the SDK headers lack (ports/apache2/build.sh
 * gives it to every file with -include) */
#ifndef BANANA_APACHE_COMPAT_H
#define BANANA_APACHE_COMPAT_H
#ifndef SIOCATMARK
#define SIOCATMARK 0x8905       /* (Linux number: the ioctl fails, apr_socket_atmark says so) */
#endif
/* syslog facilities (the SDK sends every message to standard error) */
#ifndef LOG_AUTH
#define LOG_KERN     (0 << 3)
#define LOG_MAIL     (2 << 3)
#define LOG_AUTH     (4 << 3)
#define LOG_SYSLOG   (5 << 3)
#define LOG_LPR      (6 << 3)
#define LOG_NEWS     (7 << 3)
#define LOG_UUCP     (8 << 3)
#define LOG_CRON     (9 << 3)
#define LOG_AUTHPRIV (10 << 3)
#define LOG_FTP      (11 << 3)
#define LOG_LOCAL0   (16 << 3)
#define LOG_LOCAL1   (17 << 3)
#define LOG_LOCAL2   (18 << 3)
#define LOG_LOCAL3   (19 << 3)
#define LOG_LOCAL4   (20 << 3)
#define LOG_LOCAL5   (21 << 3)
#define LOG_LOCAL6   (22 << 3)
#define LOG_LOCAL7   (23 << 3)
#endif
#endif

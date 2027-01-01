/* SPDX-License-Identifier: GPL-3.0-or-later */
/* getconf: the system's limits and what it has, by their names in POSIX */
#include "tools.h"
#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

typedef struct { const char* name; int id; } name_t;
#define S(n) { #n, _SC_##n },
#define P(n) { "_POSIX_" #n, _SC_##n },
#define X(n) { "_" #n, _SC_##n },
static const name_t SYS[] = {
    S(AIO_LISTIO_MAX)
    S(AIO_MAX)
    S(AIO_PRIO_DELTA_MAX)
    S(ARG_MAX)
    S(ATEXIT_MAX)
    S(BC_BASE_MAX)
    S(BC_DIM_MAX)
    S(BC_SCALE_MAX)
    S(BC_STRING_MAX)
    S(CHILD_MAX)
    S(CLK_TCK)
    S(COLL_WEIGHTS_MAX)
    S(DELAYTIMER_MAX)
    S(EXPR_NEST_MAX)
    S(HOST_NAME_MAX)
    S(IOV_MAX)
    S(LINE_MAX)
    S(LOGIN_NAME_MAX)
    S(MQ_OPEN_MAX)
    S(MQ_PRIO_MAX)
    S(NGROUPS_MAX)
    S(OPEN_MAX)
    S(PAGE_SIZE)
    S(PAGESIZE)
    S(RE_DUP_MAX)
    S(RTSIG_MAX)
    S(SEM_NSEMS_MAX)
    S(SEM_VALUE_MAX)
    S(SIGQUEUE_MAX)
    S(STREAM_MAX)
    S(SYMLOOP_MAX)
    S(TIMER_MAX)
    S(TTY_NAME_MAX)
    S(TZNAME_MAX)
    { "GETGR_R_SIZE_MAX", _SC_GETGR_R_SIZE_MAX }, { "GETPW_R_SIZE_MAX", _SC_GETPW_R_SIZE_MAX }, { "NSS_BUFLEN_PASSWD", _SC_GETPW_R_SIZE_MAX },
    { "PTHREAD_DESTRUCTOR_ITERATIONS", _SC_THREAD_DESTRUCTOR_ITERATIONS }, { "PTHREAD_KEYS_MAX", _SC_THREAD_KEYS_MAX },
    { "PTHREAD_STACK_MIN", _SC_THREAD_STACK_MIN }, { "PTHREAD_THREADS_MAX", _SC_THREAD_THREADS_MAX },
    P(ADVISORY_INFO)
    P(ASYNCHRONOUS_IO)
    P(BARRIERS)
    P(CLOCK_SELECTION)
    P(CPUTIME)
    P(FSYNC)
    P(IPV6)
    P(JOB_CONTROL)
    P(MAPPED_FILES)
    P(MEMLOCK)
    P(MEMLOCK_RANGE)
    P(MEMORY_PROTECTION)
    P(MESSAGE_PASSING)
    P(MONOTONIC_CLOCK)
    P(PRIORITIZED_IO)
    P(PRIORITY_SCHEDULING)
    P(RAW_SOCKETS)
    P(READER_WRITER_LOCKS)
    P(REALTIME_SIGNALS)
    P(REGEXP)
    P(SAVED_IDS)
    P(SEMAPHORES)
    P(SHARED_MEMORY_OBJECTS)
    P(SHELL)
    P(SPAWN)
    P(SPIN_LOCKS)
    P(SPORADIC_SERVER)
    P(SYNCHRONIZED_IO)
    P(THREAD_ATTR_STACKADDR)
    P(THREAD_ATTR_STACKSIZE)
    P(THREAD_CPUTIME)
    P(THREAD_PRIO_INHERIT)
    P(THREAD_PRIO_PROTECT)
    P(THREAD_PRIORITY_SCHEDULING)
    P(THREAD_PROCESS_SHARED)
    P(THREAD_SAFE_FUNCTIONS)
    P(THREAD_SPORADIC_SERVER)
    P(THREADS)
    P(TIMEOUTS)
    P(TIMERS)
    P(TYPED_MEMORY_OBJECTS)
    P(VERSION)
    X(NPROCESSORS_CONF)
    X(NPROCESSORS_ONLN)
    X(PHYS_PAGES)
    X(AVPHYS_PAGES)
    X(XOPEN_VERSION)
    X(XOPEN_UNIX)
    X(XOPEN_CRYPT)
    X(XOPEN_ENH_I18N)
    X(XOPEN_SHM)
    X(XOPEN_REALTIME)
    X(XOPEN_REALTIME_THREADS)
    { "POSIX2_C_BIND", _SC_2_C_BIND }, { "_POSIX2_C_BIND", _SC_2_C_BIND },
    { "POSIX2_C_DEV", _SC_2_C_DEV }, { "_POSIX2_C_DEV", _SC_2_C_DEV },
    { "POSIX2_CHAR_TERM", _SC_2_CHAR_TERM }, { "_POSIX2_CHAR_TERM", _SC_2_CHAR_TERM },
    { "POSIX2_FORT_DEV", _SC_2_FORT_DEV }, { "_POSIX2_FORT_DEV", _SC_2_FORT_DEV },
    { "POSIX2_FORT_RUN", _SC_2_FORT_RUN }, { "_POSIX2_FORT_RUN", _SC_2_FORT_RUN },
    { "POSIX2_LOCALEDEF", _SC_2_LOCALEDEF }, { "_POSIX2_LOCALEDEF", _SC_2_LOCALEDEF },
    { "POSIX2_SW_DEV", _SC_2_SW_DEV }, { "_POSIX2_SW_DEV", _SC_2_SW_DEV },
    { "POSIX2_UPE", _SC_2_UPE }, { "_POSIX2_UPE", _SC_2_UPE },
    { "POSIX2_VERSION", _SC_2_VERSION }, { "_POSIX2_VERSION", _SC_2_VERSION },
    { "POSIX2_PBS", _SC_2_PBS }, { "_POSIX2_PBS", _SC_2_PBS },
};
static const name_t PATHS[] = {
    { "FILESIZEBITS", _PC_FILESIZEBITS }, { "LINK_MAX", _PC_LINK_MAX }, { "MAX_CANON", _PC_MAX_CANON }, { "MAX_INPUT", _PC_MAX_INPUT },
    { "NAME_MAX", _PC_NAME_MAX }, { "PATH_MAX", _PC_PATH_MAX }, { "PIPE_BUF", _PC_PIPE_BUF }, { "POSIX2_SYMLINKS", _PC_2_SYMLINKS },
    { "POSIX_ALLOC_SIZE_MIN", _PC_ALLOC_SIZE_MIN }, { "POSIX_REC_INCR_XFER_SIZE", _PC_REC_INCR_XFER_SIZE },
    { "POSIX_REC_MAX_XFER_SIZE", _PC_REC_MAX_XFER_SIZE }, { "POSIX_REC_MIN_XFER_SIZE", _PC_REC_MIN_XFER_SIZE },
    { "POSIX_REC_XFER_ALIGN", _PC_REC_XFER_ALIGN }, { "SYMLINK_MAX", _PC_SYMLINK_MAX }, { "_POSIX_ASYNC_IO", _PC_ASYNC_IO },
    { "_POSIX_CHOWN_RESTRICTED", _PC_CHOWN_RESTRICTED }, { "_POSIX_NO_TRUNC", _PC_NO_TRUNC }, { "_POSIX_PRIO_IO", _PC_PRIO_IO },
    { "_POSIX_SYNC_IO", _PC_SYNC_IO }, { "_POSIX_VDISABLE", _PC_VDISABLE },
};
/* numbers of <limits.h> and the names of what cannot change */
static const struct { const char* name; long long v; } FIXED[] = {
    { "CHAR_BIT", CHAR_BIT }, { "CHAR_MAX", CHAR_MAX }, { "CHAR_MIN", CHAR_MIN }, { "INT_MAX", INT_MAX }, { "INT_MIN", INT_MIN },
    { "LONG_BIT", sizeof(long) * CHAR_BIT }, { "LONG_MAX", LONG_MAX }, { "LONG_MIN", LONG_MIN }, { "SCHAR_MAX", SCHAR_MAX },
    { "SCHAR_MIN", SCHAR_MIN }, { "SHRT_MAX", SHRT_MAX }, { "SHRT_MIN", SHRT_MIN }, { "SSIZE_MAX", SSIZE_MAX }, { "UCHAR_MAX", UCHAR_MAX },
    { "UINT_MAX", UINT_MAX }, { "USHRT_MAX", USHRT_MAX }, { "WORD_BIT", sizeof(int) * CHAR_BIT },
    { "_POSIX_AIO_LISTIO_MAX", 2 }, { "_POSIX_AIO_MAX", 1 }, { "_POSIX_ARG_MAX", 4096 }, { "_POSIX_CHILD_MAX", 25 }, { "_POSIX_DELAYTIMER_MAX", 32 },
    { "_POSIX_HOST_NAME_MAX", 255 }, { "_POSIX_LINK_MAX", 8 }, { "_POSIX_LOGIN_NAME_MAX", 9 }, { "_POSIX_MAX_CANON", 255 }, { "_POSIX_MAX_INPUT", 255 },
    { "_POSIX_MQ_OPEN_MAX", 8 }, { "_POSIX_MQ_PRIO_MAX", 32 }, { "_POSIX_NAME_MAX", 14 }, { "_POSIX_NGROUPS_MAX", 8 }, { "_POSIX_OPEN_MAX", 20 },
    { "_POSIX_PATH_MAX", 256 }, { "_POSIX_PIPE_BUF", 512 }, { "_POSIX_RE_DUP_MAX", 255 }, { "_POSIX_RTSIG_MAX", 8 }, { "_POSIX_SEM_NSEMS_MAX", 256 },
    { "_POSIX_SEM_VALUE_MAX", 32767 }, { "_POSIX_SIGQUEUE_MAX", 32 }, { "_POSIX_SSIZE_MAX", 32767 }, { "_POSIX_STREAM_MAX", 8 },
    { "_POSIX_SYMLINK_MAX", 255 }, { "_POSIX_SYMLOOP_MAX", 8 }, { "_POSIX_TIMER_MAX", 32 }, { "_POSIX_TTY_NAME_MAX", 9 }, { "_POSIX_TZNAME_MAX", 6 },
    { "POSIX2_BC_BASE_MAX", 99 }, { "POSIX2_BC_DIM_MAX", 2048 }, { "POSIX2_BC_SCALE_MAX", 99 }, { "POSIX2_BC_STRING_MAX", 1000 },
    { "POSIX2_COLL_WEIGHTS_MAX", 2 }, { "POSIX2_EXPR_NEST_MAX", 32 }, { "POSIX2_LINE_MAX", 2048 }, { "POSIX2_RE_DUP_MAX", 255 },
};
#define LEN(a) (sizeof(a) / sizeof((a)[0]))

static int say(const char* pre, long v, int e) {
    if (v == -1 && e) { fprintf(stderr, "getconf: %s\n", strerror(e)); return 1; }
    if (v == -1) printf("%sundefined\n", pre); else printf("%s%ld\n", pre, v);
    return 0;
}
/* (_NPROCESSORS_ONLN: without its underscore too, as BSD has it) */
static int is(const char* a, const char* name) { return !strcmp(a, name) || (*name == '_' && !strcmp(a, name + 1)) || (!strncmp(a, "_SC_", 4) && !strcmp(a + 4, name)) || (!strncmp(a, "_PC_", 4) && !strcmp(a + 4, name)); }

int getconf_main(int argc, char** argv) {
    int all = 0, c;
    while ((c = getopt(argc, argv, "+av:")) != -1) {
        if (c == 'a') all = 1;
        else if (c == 'v') {
            if (!strstr(optarg, "LP64")) { fprintf(stderr, "getconf: %s: programs are LP64 here\n", optarg); return 1; }
        } else goto usage;
    }
    char pre[64], path[256];
    if (all) {
        for (size_t i = 0; i < LEN(FIXED); i++) printf("%-34s %lld\n", FIXED[i].name, FIXED[i].v);
        for (size_t i = 0; i < LEN(SYS); i++) { snprintf(pre, sizeof(pre), "%-34s ", SYS[i].name); errno = 0; say(pre, sysconf(SYS[i].id), 0); }
        for (size_t i = 0; i < LEN(PATHS); i++) {
            snprintf(pre, sizeof(pre), "%-34s ", PATHS[i].name);
            say(pre, pathconf(optind < argc ? argv[optind] : "/", PATHS[i].id), 0);
        }
        if (confstr(_CS_PATH, path, sizeof(path))) printf("%-34s %s\n", "PATH", path);
        return 0;
    }
    if (argc - optind < 1 || argc - optind > 2) {
usage:
        fputs("usage: getconf NAME\n       getconf NAME PATH\n       getconf -a\n", stderr);
        return 2;
    }
    const char* n = argv[optind];
    if (argc - optind == 2) {
        for (size_t i = 0; i < LEN(PATHS); i++)
            if (is(n, PATHS[i].name)) { errno = 0; long v = pathconf(argv[optind + 1], PATHS[i].id); return say("", v, errno); }
    } else {
        if (is(n, "PATH") || !strcmp(n, "_CS_PATH")) { if (!confstr(_CS_PATH, path, sizeof(path))) return 1; puts(path); return 0; }
        for (size_t i = 0; i < LEN(FIXED); i++) if (!strcmp(n, FIXED[i].name)) { printf("%lld\n", FIXED[i].v); return 0; }
        for (size_t i = 0; i < LEN(SYS); i++) if (is(n, SYS[i].name)) { errno = 0; long v = sysconf(SYS[i].id); return say("", v, errno); }
        static const char* const WIDTHS[] = { "POSIX_V6_LP64_OFF64", "POSIX_V7_LP64_OFF64", "POSIX_V8_LP64_OFF64", "XBS5_LP64_OFF64" };
        for (size_t i = 0; i < LEN(WIDTHS); i++) if (!strcmp(n + (*n == '_'), WIDTHS[i])) { puts("1"); return 0; }
        for (size_t i = 0; i < LEN(PATHS); i++)
            if (is(n, PATHS[i].name)) { fprintf(stderr, "getconf: %s: for which file? (getconf %s PATH)\n", n, n); return 2; }
    }
    fprintf(stderr, "getconf: %s is not known (getconf -a lists the names)\n", n);
    return 2;
}

#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Checks for libraries that run with either C library, mlibc or the SDK's
(README.md here):

    check.py types             the types, structs and numbers of the headers
                               such a library is built with fit both
    check.py imports LIB...    every function LIB takes from the program that
                               loads it is one both give (or another LIB does)
"""
import os
import re
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.normpath(HERE + "/../../..")
MLIBC = os.environ.get("MLIBC") or os.path.normpath(HERE + "/../build/sysroot")

# types a library makes and hands to the C library by address: at least as big as both
OPAQUE = """pthread_mutex_t pthread_cond_t pthread_attr_t pthread_once_t pthread_barrier_t
pthread_mutexattr_t pthread_condattr_t pthread_rwlock_t pthread_spinlock_t sem_t jmp_buf fpos_t mbstate_t""".split()
# types whose fields it reads or fills: the same in both
SAME = """pthread_t pthread_key_t cpu_set_t sigset_t siginfo_t stack_t time_t off_t mode_t dev_t ino_t nlink_t wchar_t
wint_t Dl_info size_t socklen_t""".split()
STRUCTS = {
    "sigaction": "sa_mask sa_flags sa_handler", "stat": "st_dev st_ino st_mode st_nlink st_uid st_gid st_rdev st_size st_blksize st_blocks st_atim st_mtim st_ctim",
    "dirent": "d_ino d_reclen d_type d_name", "timespec": "tv_sec tv_nsec", "timeval": "tv_sec tv_usec",
    "tm": "tm_sec tm_year tm_isdst tm_gmtoff tm_zone", "utsname": "sysname release version machine",
    "sockaddr_in": "sin_port sin_addr", "sockaddr_in6": "sin6_port sin6_addr sin6_scope_id", "sockaddr_storage": "ss_family",
    "msghdr": "msg_name msg_iov msg_iovlen msg_control msg_controllen msg_flags", "cmsghdr": "cmsg_len cmsg_level cmsg_type",
    "addrinfo": "ai_flags ai_family ai_addrlen ai_addr ai_canonname ai_next", "pollfd": "fd events revents", "linger": "l_onoff l_linger",
    "passwd": "pw_name pw_uid pw_gid pw_dir pw_shell", "group": "gr_name gr_gid gr_mem", "termios": "c_iflag c_lflag c_cc",
    "rusage": "ru_utime ru_maxrss", "rlimit": "rlim_cur rlim_max", "statvfs": "f_bsize f_frsize f_blocks f_bavail f_flag f_namemax",
    "tms": "tms_utime tms_cutime", "iovec": "iov_base iov_len", "ifaddrs": "ifa_next ifa_name ifa_flags ifa_addr ifa_netmask",
}
# (dl_phdr_info: a callback reads its first fields only)
FIELDS = {"dl_phdr_info": "dlpi_addr dlpi_name dlpi_phdr dlpi_phnum"}
NUMBERS = """ENOENT EINTR EAGAIN ENOMEM EINVAL ETIMEDOUT EBUSY ENOSYS ENOTSUP EINPROGRESS ECONNREFUSED EOVERFLOW ENOTEMPTY ELOOP EALREADY
O_RDONLY O_WRONLY O_RDWR O_CREAT O_EXCL O_TRUNC O_APPEND O_NONBLOCK O_CLOEXEC O_DIRECTORY O_NOFOLLOW O_SYNC O_DSYNC
F_GETFL F_SETFL F_DUPFD F_DUPFD_CLOEXEC F_SETFD F_GETFD F_SETLK F_SETLKW F_GETLK FD_CLOEXEC AT_FDCWD
PROT_READ PROT_WRITE PROT_EXEC MAP_SHARED MAP_PRIVATE MAP_FIXED MAP_ANONYMOUS MAP_NORESERVE MADV_DONTNEED MADV_FREE MS_SYNC MFD_CLOEXEC
CLOCK_REALTIME CLOCK_MONOTONIC CLOCK_PROCESS_CPUTIME_ID CLOCK_THREAD_CPUTIME_ID TIMER_ABSTIME
_SC_PAGESIZE _SC_NPROCESSORS_ONLN _SC_NPROCESSORS_CONF _SC_PHYS_PAGES _SC_AVPHYS_PAGES _SC_CLK_TCK _SC_OPEN_MAX _SC_GETPW_R_SIZE_MAX
_SC_THREAD_STACK_MIN _SC_IOV_MAX PTHREAD_MUTEX_NORMAL PTHREAD_MUTEX_RECURSIVE PTHREAD_MUTEX_ERRORCHECK PTHREAD_CREATE_DETACHED
PTHREAD_CREATE_JOINABLE PTHREAD_BARRIER_SERIAL_THREAD SCHED_OTHER SCHED_BATCH SCHED_IDLE SIG_BLOCK SIG_UNBLOCK SIG_SETMASK SIGSEGV SIGBUS
SIGSYS SIGUSR1 SIGUSR2 SIGCHLD SIGTRAP SIGPIPE SA_SIGINFO SA_RESTART SA_ONSTACK SA_NODEFER SA_RESETHAND FPE_INTDIV SEGV_ACCERR
S_IFMT S_IFREG S_IFDIR S_IFLNK DT_DIR DT_REG DT_LNK SEEK_SET SEEK_END R_OK EOF WNOHANG LC_ALL LC_CTYPE LC_CTYPE_MASK LC_NUMERIC_MASK
SOL_SOCKET SO_REUSEADDR SO_KEEPALIVE SO_ERROR SO_RCVTIMEO SO_SNDBUF SO_LINGER SO_BROADCAST SO_REUSEPORT AF_INET AF_INET6 AF_UNIX
SOCK_STREAM SOCK_DGRAM SOCK_CLOEXEC SOCK_NONBLOCK IPPROTO_IPV6 IPV6_V6ONLY TCP_NODELAY MSG_PEEK MSG_NOSIGNAL MSG_DONTWAIT POLLIN POLLOUT
POLLERR AI_CANONNAME AI_PASSIVE AI_NUMERICHOST EAI_NONAME EAI_AGAIN EAI_SYSTEM EAI_MEMORY
RTLD_LAZY RTLD_NOW RTLD_GLOBAL RTLD_LOCAL RTLD_NOLOAD RLIMIT_NOFILE RUSAGE_SELF FIONREAD FIONBIO VMIN VTIME ICANON ECHO""".split()
HEADERS = """stddef.h stdio.h stdlib.h string.h errno.h fcntl.h time.h unistd.h pthread.h semaphore.h signal.h setjmp.h sched.h dirent.h
locale.h wchar.h poll.h dlfcn.h link.h sys/stat.h sys/mman.h sys/ioctl.h sys/utsname.h sys/wait.h sys/socket.h sys/time.h sys/resource.h
sys/statvfs.h sys/uio.h netinet/in.h netinet/tcp.h netdb.h ifaddrs.h pwd.h grp.h termios.h sys/times.h""".split()


def values(tmp, name, include):
    """the sizes, offsets and numbers these headers give, read from an object's data"""
    items = [("sizeof " + t, "sizeof(%s)" % t) for t in OPAQUE + SAME]
    items += [("sizeof struct " + s, "sizeof(struct %s)" % s) for s in STRUCTS]
    items += [("struct %s.%s" % (s, f), "offsetof(struct %s, %s)" % (s, f)) for s, fs in {**STRUCTS, **FIELDS}.items() for f in fs.split()]
    items += [(n, n) for n in NUMBERS]
    src = os.path.join(tmp, name + ".c")
    with open(src, "w") as f:
        f.write("#define _GNU_SOURCE\n" + "".join("#include <%s>\n" % h for h in HEADERS))
        f.write("const long long either_values[] __attribute__((section(\"either\"))) = {\n" + "".join("(long long)(%s),\n" % e for _, e in items) + "};\n")
    gccinc = subprocess.check_output(["gcc", "-print-file-name=include"], text=True).strip()
    obj = src[:-2] + ".o"
    subprocess.run(["gcc", "-w", "-nostdinc"] + [x for d in include + [gccinc] for x in ("-isystem", d)] +
                   ["-D__BANANA_OS__", "-c", src, "-o", obj], check=True)
    raw = obj + ".bin"
    subprocess.run(["objcopy", "-O", "binary", "-j", "either", obj, raw], check=True)
    data = open(raw, "rb").read()
    return {n: int.from_bytes(data[i * 8:i * 8 + 8], "little", signed=True) for i, (n, _) in enumerate(items)}


def types():
    with tempfile.TemporaryDirectory() as tmp:
        sdk = values(tmp, "sdk", [ROOT + "/sdk/include"])
        mlibc = values(tmp, "mlibc", [MLIBC + "/include"])
        both = values(tmp, "either", [HERE + "/include", MLIBC + "/include"])
    bad = []
    for n, v in both.items():
        need = "at least %d and %d" % (sdk[n], mlibc[n])
        if n[:7] == "sizeof " and n[7:] in OPAQUE:
            if v < max(sdk[n], mlibc[n]):
                bad.append("%s is %d, not %s" % (n, v, need))
        elif not v == sdk[n] == mlibc[n]:
            bad.append("%s: %d here, %d in the SDK, %d in mlibc" % (n, v, sdk[n], mlibc[n]))
    if bad:
        sys.exit("check.py: a library built for either C library would not fit both:\n  " + "\n  ".join(bad))
    print("either C library: %d types, fields and numbers fit both" % len(both))


def symbols(path, defined):
    out = subprocess.check_output(["nm", "-D", "--defined-only" if defined else "--undefined-only", path], text=True)
    parts = [l.split() for l in out.splitlines()]
    return {p[-1].split("@")[0] for p in parts if defined or p[-2] == "U"}


def imports(libs):
    sdk = {l.strip() for l in open(HERE + "/sdk.syms") if not l.startswith("#")}
    dyn = MLIBC + "/lib/dynamic/"
    mlibc = symbols(dyn + "libc.so", True) | symbols(dyn + "ld-banana.so", True)
    own = set().union(*(symbols(l, True) for l in libs))
    # the same name, another function: strerror_r returns an int in the SDK's library, the text in mlibc
    differ = {"strerror_r", "sigsetjmp", "siglongjmp"}
    ok = True
    for l in libs:
        want = symbols(l, False) - own
        for who, have in (("a program built with the SDK's library does not give", sdk), ("mlibc has not", mlibc)):
            if want - have:
                ok = False
                print("%s: %s: %s" % (l, who, " ".join(sorted(want - have))), file=sys.stderr)
        if want & differ:
            ok = False
            print("%s: not the same function in both: %s" % (l, " ".join(sorted(want & differ))), file=sys.stderr)
        needed = re.findall(r"\(NEEDED\).*\[(.*)\]", subprocess.check_output(["readelf", "-d", l], text=True))
        names = {os.path.basename(x) for x in libs}
        if set(needed) - names:
            ok = False
            print("%s: needs %s" % (l, " ".join(sorted(set(needed) - names))), file=sys.stderr)
    if not ok:
        sys.exit(1)
    print("either C library: the imports of %s are in both" % ", ".join(os.path.basename(l) for l in libs))


if len(sys.argv) == 2 and sys.argv[1] == "types":
    types()
elif len(sys.argv) > 2 and sys.argv[1] == "imports":
    imports(sys.argv[2:])
else:
    sys.exit(__doc__.strip())

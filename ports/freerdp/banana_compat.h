/* ports/freerdp: what Linux headers bring in that the SDK has elsewhere (macros and includes only) */
#include <sys/select.h>
#include <netinet/in.h>
/* (the SDK names IP_PKTINFO but has no struct in_pktinfo: OpenSSL takes the other way) */
#undef IP_PKTINFO
/* (no C11 <threads.h>: __thread instead - WinPR asks for it only for thread_local) */
#define __STDC_NO_THREADS__ 1
/* (names the SDK lacks, used only on paths Banana never takes) */
#include <errno.h>
#include <stdio.h>
#include <netdb.h>
#include <sys/socket.h>
#ifndef EREMOTE
#define EREMOTE 66
#endif
#ifndef ETOOMANYREFS
#define ETOOMANYREFS 109
#endif
#ifndef PF_LOCAL
#define PF_LOCAL AF_LOCAL
#endif
#ifndef L_ctermid
#define L_ctermid 9
static inline char* ctermid(char* s) { static char t[] = "/dev/tty"; if (s) { for (int i = 0; i < 9; i++) s[i] = t[i]; return s; } return t; }
#endif
#ifndef BANANA_MLIBC   /* (mlibc has it) */
static inline struct servent* getservbyport(int port, const char* proto) { (void)port; (void)proto; return 0; }
#endif
/* (Linux modem-line ioctls for WinPR serial ports: no serial ports here, the calls just fail) */
#ifndef TIOCMGET
#define TIOCMGET 0x5415
#define TIOCMBIS 0x5416
#define TIOCMBIC 0x5417
#define TIOCMSET 0x5418
#define TIOCSBRK 0x5427
#define TIOCCBRK 0x5428
#define TIOCM_LE 0x001
#define TIOCM_DTR 0x002
#define TIOCM_RTS 0x004
#define TIOCM_ST 0x008
#define TIOCM_SR 0x010
#define TIOCM_CTS 0x020
#define TIOCM_CAR 0x040
#define TIOCM_RNG 0x080
#define TIOCM_DSR 0x100
#define TIOCM_CD TIOCM_CAR
#define TIOCM_RI TIOCM_RNG
#endif

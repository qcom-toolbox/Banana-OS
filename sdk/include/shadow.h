/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef _SHADOW_H
#define _SHADOW_H
#include <stdio.h>   /* (as glibc: programs take FILE from it) */
#ifdef __cplusplus
extern "C" {
#endif
/* shadow passwords: Banana OS keeps none apart (getspnam: NULL, ENOENT) */
struct spwd {
    char* sp_namp;
    char* sp_pwdp;
    long sp_lstchg, sp_min, sp_max, sp_warn, sp_inact, sp_expire;
    unsigned long sp_flag;
};
struct spwd* getspnam(const char* name);
struct spwd* getspent(void);
void setspent(void);
void endspent(void);
#ifdef __cplusplus
}
#endif
#endif

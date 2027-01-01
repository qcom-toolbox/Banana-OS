/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef _NDBM_H
#define _NDBM_H
#include <bits/size_t.h>
#include <bits/types.h>
#include <abi-bits/mode_t.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef struct { void *dptr; size_t dsize; } datum;
typedef struct __dbm DBM;
#define DBM_INSERT  0
#define DBM_REPLACE 1
int   dbm_clearerr(DBM *__db);
void  dbm_close(DBM *__db);
int   dbm_delete(DBM *__db, datum __key);
int   dbm_error(DBM *__db);
datum dbm_fetch(DBM *__db, datum __key);
datum dbm_firstkey(DBM *__db);
datum dbm_nextkey(DBM *__db);
DBM  *dbm_open(const char *__name, int __flags, mode_t __mode);
int   dbm_store(DBM *__db, datum __key, datum __data, int __how);
#ifdef __cplusplus
}
#endif
#endif

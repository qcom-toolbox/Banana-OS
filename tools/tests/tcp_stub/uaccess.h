#pragma once
/* (kernel/uaccess.h: here the program's memory is the test's own) */
#include "kstring.h"
static inline void user_copy(void* to, const void* from, size_t n) { memcpy(to, from, n); }

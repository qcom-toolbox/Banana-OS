/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef UNIXTOOLS_H
#define UNIXTOOLS_H
int getconf_main(int argc, char** argv);
int gencat_main(int argc, char** argv);
int iconv_main(int argc, char** argv);
int locale_main(int argc, char** argv);
int uuencode_main(int argc, char** argv);
int uudecode_main(int argc, char** argv);
int compress_main(int argc, char** argv);
int uncompress_main(int argc, char** argv);
int time_main(int argc, char** argv);
int asa_main(int argc, char** argv);
int write_main(int argc, char** argv);
int talk_main(int argc, char** argv);
int newgrp_main(int argc, char** argv);
int sg_main(int argc, char** argv);
int localedef_main(int argc, char** argv);
int ctags_main(int argc, char** argv);
int cxref_main(int argc, char** argv);
int confine_main(int argc, char** argv);

/* write.c, for talk: a user's terminal that takes messages, and text on it */
#include <stdio.h>
#include <sys/stat.h>
int  tty_takes(const struct stat* st);
int  tty_of_user(uid_t uid, const char* mine, char* out, size_t cap);
void tty_text(const char* s, size_t n, FILE* to);
void tty_hello(FILE* to, const char* mine);
#endif

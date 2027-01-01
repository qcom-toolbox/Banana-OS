/* SPDX-License-Identifier: GPL-3.0-or-later */
/* "Print..." of any program: a file, or what is in its window written to one,
 * handed to the printing window (../printgui). For programs with the desktop's
 * drawing code and for those built with the SDK alone. */
#ifndef KPORT_TOPRINTER_H
#define KPORT_TOPRINTER_H

/* is there a printing window on this system? (the 32-bit one has none) */
int print_there(void);
/* a new file only this person reads, for what is to be printed: its path, or NULL */
const char* print_temp(void);
/* the window, for that file (a PDF, a picture or a text); title: the document's
 * name; once: the file was made for this, the window removes it. 0, or -1 and why */
int print_start(const char* title, const char* path, int once, char* err, int cap);

#endif

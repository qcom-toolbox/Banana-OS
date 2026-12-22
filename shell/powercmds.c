/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef __x86_64__                                  /* (64-bit: apps/hwtools) */
#include "powercmds.h"
#include "laptop.h"
#include "terminal.h"
#include "kstring.h"
static void show(void (*print)(textbuf_t*)) {
    static char text[8192];textbuf_t tb={ text,0,sizeof(text) };
    text[0]=0;print(&tb);terminal_write(text);
}
void cmd_laptop(const char* args) { (void)args;show(laptop_print); }
void cmd_usbc(const char* args) {
    while(*args==' ') args++;
    if(!strncmp(args,"role ",5)) {
        args+=5;while(*args==' ') args++;
        char n[8];unsigned len=0;
        while(*args && *args!=' ' && len<sizeof(n)-1) n[len++]=*args++;
        n[len]=0;while(*args==' ') args++;
        unsigned port;
        if(!k_parse_u32(n,&port) || (strcmp(args,"source") && strcmp(args,"sink"))) {
            terminal_writeln("Usage: usbc role PORT source|sink");return;
        }
        if(laptop_usbc_role(port,!strcmp(args,"source"))<0) terminal_writeln("usbc: no ready port or a request is already pending");
        else terminal_writeln("usbc: power-role request queued; firmware may reject it. Run usbc to check.");
        return;
    }
    if(*args) { terminal_writeln("Usage: usbc [role PORT source|sink]");return; }
    show(usbc_print);
}
#endif

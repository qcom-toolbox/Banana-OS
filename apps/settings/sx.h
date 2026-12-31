/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef SX_H
#define SX_H
/* Settings in ring 3 (sx.c): settings.c's kernel calls, answered from
 * /proc/sysconf and the sysconf / sysadm commands (kernel/sysconf.c).
 * These are the ones with no kernel name to keep. */
#include <stdint.h>
#include "fb.h"
#include "rtc.h"
#include "../net/net.h"
#include "../net/wifi.h"

int  sx_refresh(void);                   /* 1 if something to show changed */
uint32_t sx_generation(void);
/* a command: 0 if it said "ok"; msg gets its words (without "sysconf: ") */
int  sx_cmd(char* msg, int cap, const char* fmt, ...) __attribute__((format(printf, 3, 4)));
int  sx_secret(char* path, int cap, const char* l1, const char* l2);
/* another `settings PAGE` while the window is open: 1 if there is a new one */
int  sx_request(int* page, char* status, int scap, char* app, int acap);

const uint32_t* sx_thumb(int preset, int* w, int* h);   /* half the gallery's size */
int  sx_text_size(void);
int  sx_smooth_text(void);
int  sx_font_ui(void);
int  sx_font_doc(void);
const fb_info_t* sx_screen(void);
void sx_volume_done(void);
void sx_speed_done(void);
int  sx_net_static(ip4_t ip, ip4_t mask, ip4_t gw, ip4_t dns, char* msg, int cap);
/* the firewall, as /proc/net/firewall shows it (read again after a second) */
typedef struct { int on, ping, nrules, nlog; char rule[64][160]; char log[6][160]; } sx_fw_t;
const sx_fw_t* sx_firewall(void);
int  sx_fw_order(char* msg, int cap, const char* order);
int  sx_radios(void);
wifi_radio_t* sx_radio(int i);
int  sx_wifi_connect(wifi_radio_t* r, const wifi_ap_t* ap, const char* password);
int  sx_read_datetime(rtc_datetime_t* out);
const char* sx_tz_offset(int i);
int  sx_svc(const char* name, int* port, int* running);
void sx_svc_boot(const char* name, int on);
int  sx_passwd_self(const char* current, const char* pw, char* msg, int cap);
int  sx_passwd_user(const char* user, const char* pw, char* msg, int cap);
int  sx_up_found(void);
int  sx_up_busy(void);
int  sx_up_result(void);
const char* sx_up_where(void);
const char* sx_up_build(void);
/* the newest version on the Internet (`update --check`, in a thread) */
typedef struct { int looking, got, build, mb; char date[12], text[300]; } sx_newest_t;      /* got: 1 a newer one, 0 none, -1 why, -2 not asked yet */
const sx_newest_t* sx_newest(void);
void sx_newest_look(void);
/* its download and installation (the service `update`): 1, or 0 none since the last look */
typedef struct { char stage[12], text[300]; int done, total, build, running; } sx_net_up_t;
int  sx_net_up(sx_net_up_t* s);
int  sx_update_daily(void);              /* the desktop looks once a day */
int  sx_copying(int* done, int* all);    /* repod copies the apps to the disk: how far, in MB */
const char* sx_usbc_error(void);

typedef struct {
    char name[32], title[48], version[16], type[8], category[24], author[48], newer[24], description[96];
    uint32_t bytes, files;
    int is_auto;
} sx_app_t;
int  sx_apps(sx_app_t* out, int max, int* busy);
int  sx_app_running(const char* name, int* ids, int max);
#endif

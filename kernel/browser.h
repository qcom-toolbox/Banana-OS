/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef BROWSER_H
#define BROWSER_H

#include "types.h"
#include "../sdk/include/banana_api.h"

/*
 * The web browser's engine (kernel/browser.c). Pages are loaded, laid out
 * and scripted by restricted user processes; the "browser" task brokers
 * their network, cookies and downloads and keeps each tab's picture. The
 * window is an app (apps/browser): its tabs are views BV_BASE.. of the
 * web_* calls, plus web_ctl (BANANA_WEBCTL_* in banana_api.h).
 */

int browser_use_libjs(int enabled); /* select LibJS or the legacy renderer */
int browser_uses_libjs(void);

/* a browser's tabs, for kernel/app.c's web_* calls (owner: the app) */
int  bview_is(int view);
void bview_event(int owner, int view, const banana_event_t* ev);
int  bview_ctl(int owner, int view, int op, const void* in, unsigned int len, void* out, unsigned int cap);
void bview_close(int owner, int view);
void bview_close_owner(int owner);                 /* the app exited */
int  bview_load(int owner, int view, const char* url);
void bview_resize(int owner, int view, int w, int h);
int  bview_poll(int owner, int view);
void bview_draw(int owner, int view, unsigned int* px, int stride, int x, int y, int w, int h);
void bview_scroll(int owner, int view, int dy);
void bview_go(int owner, int view, int delta);
int  bview_info(int owner, int view, char* title, int tcap, char* url, int ucap);
/* a download the engine handed the window (BANANA_WEBCTL_DLREQ): 1 if url is
 * the one view of owner gave it - http_save then sends the tab cookies */
int  bview_dl_allowed(int owner, int view, const char* url);
void bview_cookie_header(const char* url, char* out, int cap);

/* for web views (webview.c): the browser's network, cookies and image decoding */
struct page_env;
struct page_env* browser_env(void);
uint32_t browser_page_mem(void);
void     browser_cookies_save(void);
int      browser_fetch_media(const char* url, char** data, uint32_t* len, char* err, int ecap);
int      browser_fetch_document(const char* url, const char* post, uint32_t post_len,
                                char** data, uint32_t* len, char* final_url, int fcap);

/* the desktop's requests to the open browser window: /proc/browserreq */
uint32_t browser_request(const char* url);         /* its number */
uint32_t browser_request_seq(void);                /* the last one's */
void     browser_req_print(char* buf, uint32_t cap);

/* sets up the script engine's clock (kernel_main) */
void web_init(void);

/* Network broker for restricted workers; scoped credentials and redirects. */
int browser_worker_fetch(const char* principal,int xhr,const char* url,const char* method,
    const char* body,unsigned int length,const char* content_type,char** data,unsigned int* size,
    char* type,int type_cap,char* final,int final_cap,char* error,int error_cap);

#endif

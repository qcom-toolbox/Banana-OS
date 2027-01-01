/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "types.h"
#include "appwin.h"
#include "mouse_capture.h"
#include "../../sdk/include/banana.h"
const banana_api_t* __banana;
static int api_calls;
static int fake_capture(int win,int capture) { api_calls++;return win==3 && capture==1?0:-1; }
static int fake_captured(int win) { api_calls++;return win==3; }
static int failures,checks;static uint32_t escape_sequence;static int escape_held;
static void report(const char* label,int ok,const char* note) {
    checks++;failures+=!ok;printf("%s %s%s%s\n",ok?"ok  ":"FAIL",label,*note?" - ":"",note);
}
uint32_t theme_color(uint32_t c) { return c; }
void* kmalloc(size_t n) { return malloc(n); }
void kfree(void* p) { free(p); }
void* app_mem_alloc(int owner,size_t n) { (void)owner;return malloc(n); }
void app_mem_free(int owner,void* p) { (void)owner;free(p); }
void memset32(void* dst,uint32_t value,size_t n) { uint32_t* p=dst;while(n--)*p++=value; }
size_t kstrlcpy(char* dst,const char* src,size_t size) { size_t n=strlen(src);if(size){size_t c=n<size-1?n:size-1;memcpy(dst,src,c);dst[c]=0;}return n; }
size_t kstrlcpy_utf8(char* dst, const char* src, size_t n) {
    size_t len = kstrlcpy(dst, src, n);
    if (len < n || !n) return len;
    size_t c = n - 1;
    if (((unsigned char)src[c] & 0xC0) == 0x80) {        /* (the first byte left out goes on with a letter) */
        while (c && ((unsigned char)dst[c - 1] & 0xC0) == 0x80) c--;
        if (c) c--;
        dst[c] = '\0';
    }
    return len;
}
const fb_info_t* fb_info(void) { static fb_info_t f={.width=1280,.height=720};return &f; }
uint32_t keyboard_escape_sequence(void) { return escape_sequence; }
int keyboard_held_char(int c) { return c==27 && escape_held; }
int keyboard_char_mods(void) { return 0; }
static uint32_t started,now,last_press;
uint32_t app_started_ms(int id) { (void)id; return started; }
const char* app_name_of(int id) { return id==7?"game":id==9?"startmenu":"other"; }
uint32_t timer_ms(void) { return now; }
void keyboard_capture_raw(int on) { (void)on; }
int keyboard_poll_raw(uint8_t* code,int* down,int* e0) { (void)code;(void)down;(void)e0;return 0; }
static uint32_t screen[1280*720];
uint32_t* fb_target(int* stride,int* w,int* h) { *stride=*w=1280;*h=720;return screen; }
void win_draw_frame(int x,int y,int w,int h,int title_h,int active,int maxed) { (void)x; (void)y; (void)w; (void)h; (void)title_h; (void)active; (void)maxed; }
uint32_t win_title_bg(int active) { (void)active; return 0; }
void win_draw_title(int x,int y,const char* title,int max_w,int active,uint32_t bg) { (void)x; (void)y; (void)title; (void)max_w; (void)active; (void)bg; }
void appwin_icon(const char* app, int x, int y, uint32_t bg) { (void)app; (void)x; (void)y; (void)bg; }
void win_draw_button_row(int right,int y,int h,int has_max,int maxed) { (void)right; (void)y; (void)h; (void)has_max; (void)maxed; }
void gfx_fill_rect(int x,int y,int w,int h,uint32_t rgb) { (void)x; (void)y; (void)w; (void)h; (void)rgb; }
void gfx_draw_grip(int right,int bottom) { (void)right; (void)bottom; }
void gfx_soft_shadow(int x,int y,int w,int h,int r,int spread,int dy,int alpha) { (void)x; (void)y; (void)w; (void)h; (void)r; (void)spread; (void)dy; (void)alpha; }
static void drain(int win,int owner) { banana_event_t ev;while(appwin_event(win,owner,&ev)){} }
uint32_t keyboard_last_press_ms(void) { return last_press; }
static int next_type(int win,int owner,banana_event_t* ev) { return appwin_event(win,owner,ev)?ev->type:0; }
/* what the desktop makes of windows that came, went and changed between two looks */
static void windows(void) {
    int z=appwin_open(3,"New",320,200);
    report("the mouse asked for before the desktop saw the window: asked again later",appwin_capture_mouse(z,3,1)==-2,"");
    appwin_focus(1);report("... then given",appwin_capture_mouse(z,3,1)==0 && appwin_mouse_captured(z,3)==1,"");
    appwin_close(z,3);appwin_focus(0);
    banana_event_t ev;int x,y,w,h,min;char title[64];
    int a=appwin_open_app(7,"One",300,200),b=appwin_open_app(8,"Two",300,200);
    report("no window is on the desktop before it looks",!appwin_is_open() && !appwin_info(a,title,64,&min),"");
    int fresh=appwin_take_new();
    report("two windows opened between two looks: the last is in front",fresh==1 && appwin_front_id()==b && appwin_info(a,title,64,&min) && !strcmp(title,"One"),"");
    report("a program's window is found by its name",appwin_of_app("game")==a && appwin_of_app("nobody")<0,"");
    appwin_focus(1);report("the system knows whose window has the keyboard",appwin_focused_owner()==8,"");
    appwin_activate(a);report("... at once when another one comes to the front",appwin_focused_owner()==7,"");
    appwin_key('q');report("a key goes to that window only",next_type(a,7,&ev)==BANANA_EV_FOCUS || ev.type==BANANA_EV_KEY,"");drain(a,7);
    report("... not to the other",next_type(b,8,&ev)!=BANANA_EV_KEY,"");drain(b,8);
    /* closed and another opened in its place between two looks */
    appwin_close(a,7);int c=appwin_open_app(9,"Three",200,100);
    report("the place of a closed window is used again",c==a,"");
    appwin_key('q');report("... and gets nothing meant for the one before",!appwin_event(c,9,&ev),"");
    appwin_draw(NULL);
    appwin_sync();report("the desktop sees another window there, in front",appwin_front_id()==c && appwin_owner_of(c)==9 && appwin_get_rect(c,&x,&y,&w,&h) && w==200+2*APPWIN_BORDER,"");
    /* a new size: asked, then taken by the app */
    appwin_set_title(c,9,"Renamed");appwin_set_resizable(c,9,100,50);appwin_sync();
    report("a new title is seen",appwin_info(c,title,64,&min) && !strcmp(title,"Renamed"),"");
    char longt[201];for(int i=0;i<200;i+=2){longt[i]=(char)0xC3;longt[i+1]=(char)0xA9;}longt[200]=0;
    appwin_set_title(c,9,longt);appwin_sync();appwin_info(c,title,64,&min);
    report("a title too long is cut between two letters",strlen(title)==62 && !memcmp(title,longt,62),"");
    char sm[48];appwin_info(c,sm,48,&min);
    report("... and again where there is less room",strlen(sm)==46 && !memcmp(sm,longt,46),"");
    win_rect_t r={0,0,640,480};appwin_snap(c,&r,SNAP_HALF);appwin_sync();
    int cw,ch;appwin_size(c,9,&cw,&ch);
    report("the app keeps its size until it has read the event",cw==200 && ch==100 && appwin_get_rect(c,&x,&y,&w,&h) && w==640 && h==480,"");
    appwin_snap(c,&r,SNAP_NONE);appwin_snap(c,&r,SNAP_HALF);
    int resizes=0;while(appwin_event(c,9,&ev))if(ev.type==BANANA_EV_RESIZE){resizes++;cw=ev.x;ch=ev.y;}
    report("one event for several sizes asked: the last",resizes==1 && cw==640-2*APPWIN_BORDER && ch==480-APPWIN_TITLE_H-2*APPWIN_BORDER,"");
    uint32_t* px=appwin_pixels(c,9);px[0]=0x112233;px[(size_t)cw*(size_t)ch-1]=0x445566;appwin_update(c,9);
    appwin_sync();appwin_draw(NULL);appwin_get_rect(c,&x,&y,&w,&h);
    int sx=x+APPWIN_BORDER,sy=y+APPWIN_TITLE_H+APPWIN_BORDER;
    report("its new picture is drawn where it is",w==640 && screen[sy*1280+sx]==0x112233 && screen[(sy+ch-1)*1280+sx+cw-1]==0x445566,"");
    uint32_t s=appwin_signature();appwin_update(c,9);
    report("a new picture alone is a new signature, and a frame of its own",appwin_signature()!=s && appwin_fast_frame(&x,&y,&w,&h) && w==cw && h==ch && !appwin_fast_frame(&x,&y,&w,&h),"");
    /* a program that opens its first window late: behind the one in use */
    started=1000;last_press=9000;now=9100;
    int late=appwin_open_app(12,"Late",200,100);fresh=appwin_take_new();
    report("a late window opens behind the one in use",fresh==-1 && appwin_front_id()==c,"");
    int more=appwin_open_app(12,"Its second",200,100);fresh=appwin_take_new();
    report("the next one of that program opens in front",fresh==1 && appwin_front_id()==more,"");
    started=last_press=0;(void)late;
    /* a popup: hidden, not in the order, shown and done */
    int m=appwin_open_popup(APPWIN_POPUP_START,9,220,400);appwin_sync();
    report("a popup is hidden and on no list",m>=0 && !appwin_info(m,title,64,&min) && appwin_front_id()==more && !appwin_popup_shown(APPWIN_POPUP_START),"");
    report("one of a kind",appwin_open_popup(APPWIN_POPUP_START,9,220,400)<0,"");
    appwin_popup_show(APPWIN_POPUP_START,0,692,300);
    report("shown, no higher than there is room",appwin_popup_shown(APPWIN_POPUP_START) && appwin_event(m,9,&ev) && ev.type==BANANA_EV_RESIZE && ev.y==300 && next_type(m,9,&ev)==BANANA_EV_SHOW,"");
    appwin_sync();report("its place follows",appwin_popup_contains(10,400) && !appwin_popup_contains(10,391),"");
    appwin_popup_done(m,9);report("its app is done with it",appwin_popup_shown(APPWIN_POPUP_START),"");
    appwin_sync();report("... and it goes at the next look",!appwin_popup_shown(APPWIN_POPUP_START),"");
    appwin_popup_show(APPWIN_POPUP_START,0,692,300);appwin_close_owner(9);appwin_sync();
    report("its app gone, so is the popup",!appwin_popup_shown(APPWIN_POPUP_START) && appwin_popup_owner(APPWIN_POPUP_START)<0,"");
    appwin_close_owner(8);appwin_close_owner(12);appwin_sync();appwin_focus(0);
    report("nothing is left",!appwin_is_open() && appwin_focused_owner()<0,"");
}
int main(void) {
    banana_api_t api={0};__banana=&api;bwin_t window={.id=3};
    api.size=__builtin_offsetof(banana_api_t,win_capture_mouse);
    report("SDK capture fails safely on an older system",bwin_capture_mouse(&window,1)<0 && !api_calls,"");
    report("SDK query is safe on an older system",!bwin_mouse_captured(&window) && !api_calls,"");
    api.size=sizeof(api);api.win_capture_mouse=fake_capture;api.win_mouse_captured=fake_captured;
    report("SDK forwards capture through the new call table",!bwin_capture_mouse(&window,1) && api_calls==1,"");
    report("SDK queries the active capture",bwin_mouse_captured(&window)==1 && api_calls==2,"");
    window.id=-1;report("SDK rejects a closed window",bwin_capture_mouse(&window,1)<0 && !bwin_mouse_captured(&window) && api_calls==2,"");
    mouse_capture_tests(report);
    windows();
    int a=appwin_open(7,"Game",320,200);appwin_focus(1);
    report("actual window captures its mouse",a>=0 && !appwin_capture_mouse(a,7,1) && appwin_mouse_captured(a,7)==1,"");
    report("window ownership is checked",appwin_capture_mouse(a,8,0)<0 && appwin_mouse_captured(a,7)==1,"");drain(a,7);
    mouse_state_t m={.dx=4,.dy=2};for(int i=0;i<100;i++)appwin_capture_input(&m,1280,720);
    banana_event_t ev;int found=appwin_event(a,7,&ev);
    report("relative event coalescing keeps every delta",found && ev.type==BANANA_EV_MOUSE_REL && ev.x==400 && ev.y==-200 && !appwin_event(a,7,&ev),"");
    m=(mouse_state_t){.btn_left=1,.btn_right=1,.btn_middle=1,.dz=2};appwin_capture_input(&m,1280,720);
    int downs=0,wheel=0;while(appwin_event(a,7,&ev)){if(ev.type==BANANA_EV_MOUSE_DOWN)downs|=1<<(ev.button-1);if(ev.type==BANANA_EV_WHEEL && ev.y==2)wheel++;}
    report("all three held buttons and wheel reach the game",downs==7 && wheel==1,"");
    appwin_focus(0);int ups=0,lost=0;while(appwin_event(a,7,&ev)){if(ev.type==BANANA_EV_MOUSE_UP)ups|=1<<(ev.button-1);if(ev.type==BANANA_EV_CAPTURE && !ev.x)lost++;}
    report("focus loss releases buttons and capture",ups==7 && lost==1 && !appwin_capture_pending(),"");
    report("background capture is denied",appwin_capture_mouse(a,7,1)<0,"");appwin_focus(1);appwin_capture_mouse(a,7,1);drain(a,7);
    appwin_key(27);appwin_key('[');appwin_key('A');
    report("arrow-key Escape sequence does not release capture",appwin_capture_active(),"");
    escape_sequence++;
    report("physical Escape releases independently of app input",!appwin_capture_active(),"");
    escape_held=1;report("holding Escape prevents immediate recapture",appwin_capture_mouse(a,7,1)<0,"");escape_held=0;
    appwin_capture_mouse(a,7,1);drain(a,7);for(int i=0;i<100;i++)appwin_key('x');escape_sequence++;appwin_capture_active();lost=0;
    while(appwin_event(a,7,&ev))if(ev.type==BANANA_EV_CAPTURE && !ev.x)lost++;
    report("capture loss is delivered even when the queue is full",lost==1,"");
    appwin_capture_mouse(a,7,1);appwin_minimize(a,1);
    report("minimize releases capture",!appwin_capture_pending(),"");appwin_activate(a);
    appwin_capture_mouse(a,7,1);appwin_set_hidden(a,1);
    report("virtual desktop hide releases capture",!appwin_capture_pending(),"");appwin_set_hidden(a,0);
    appwin_capture_mouse(a,7,1);int b=appwin_open(8,"Other app",160,100);appwin_sync();
    report("opening another window releases capture",b>=0 && !appwin_capture_pending(),"");
    appwin_activate(a);appwin_capture_mouse(a,7,1);appwin_activate(b);
    report("switching app windows releases capture",!appwin_capture_pending(),"");
    appwin_activate(a);appwin_capture_mouse(a,7,1);appwin_request_close(a);
    report("close request releases capture",!appwin_capture_pending(),"");
    appwin_capture_mouse(a,7,1);appwin_close_owner(7);
    report("app exit releases capture",!appwin_capture_pending(),"");appwin_close_owner(8);
    /* closing a window twice stops its app - only that one: apps 5 and 69 (5 + 64) each with a window */
    int c=appwin_open(5,"Ladybird",320,200);appwin_open(69,"Ladybird",320,200);appwin_sync();
    appwin_request_close(c);
    report("one close only asks the app",!appwin_kill_requested(5) && !appwin_kill_requested(69),"");
    appwin_request_close(c);
    report("a second close stops that app only (not the app 64 further)",appwin_kill_requested(5) && !appwin_kill_requested(69),"");
    appwin_close_owner(5);
    report("its windows gone, nothing is left to stop",!appwin_kill_requested(5) && !appwin_kill_requested(69),"");
    appwin_close_owner(69);
    printf("Apps' windows: %d checks, %d failed\n",checks,failures);return failures?1:0;
}

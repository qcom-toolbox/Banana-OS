/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Actual prepare()/prog_open()/prog_read(): force reclaim during every allocation,
 * and a big program read in pieces: each byte, a volume that stops, no memory. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
typedef struct { int used,loaded,pins; char* content; uint32_t size; } fs_file_t;
typedef struct { int used,id,seq,pgid,sid,own_code; void* us; void* mem; char name[64]; char exe[128]; } app_proc_t;
#define APP_MAX 2
static app_proc_t g_procs[APP_MAX];
static volatile uint8_t g_claim[APP_MAX];
static int g_seq,checks,fail_at,allocations,io_error,missing,load_calls;
static fs_file_t file;
static char bytes[]="\177ELF-native-program";
#define CHECK(c) do { checks++; if(!(c)){fprintf(stderr,"FAIL %d: %s\n",__LINE__,#c);exit(1);} }while(0)
static void api_init(void) {}
/* (users: who starts it - here no app, and it may run the program unless told otherwise) */
static int no_exec;
static app_proc_t* cur(void) { return NULL; }
static void env_for_session(void) {}
static int fs_access_entry(int is_dir, int idx, unsigned want) { (void)is_dir; (void)idx; (void)want; return !no_exec; }
static void creds_inherit(app_proc_t* p, const app_proc_t* parent) { (void)p; (void)parent; }
static int fs_find_file(const char* p) { CHECK(!strcmp(p,"/bin/probe"));return missing?-1:0; }
static void exe_path(int i,char* b,int n) { CHECK(i==0);snprintf(b,(size_t)n,"/bin/probe"); }
static fs_file_t* fs_get_file(int i) {
    CHECK(i==0);
    file.content=bytes;
    file.loaded=!io_error;
    return &file; /* Mirrors fs_get_file's unloaded entry on a disk I/O error. */
}
static fs_file_t* fs_file_info(int i) { CHECK(i==0);return &file; }
static int fs_hold(int i) {
    if(i!=0 || !file.used)return -1;
    fs_get_file(i);
    if(io_error)return -1;
    file.pins++;
    return 0;
}
static void fs_unhold(int i) { if(i==0){CHECK(file.pins>0);file.pins--;} }
/* a big file on a volume */
static const uint8_t* big;
static int reads_left=-1,longest;
static int fs_hold_on_disk(int i,uint32_t from) {
    CHECK(i==0);
    if(!big || file.size<from)return -1;
    file.pins++;
    return 0;
}
static int fs_read(int i,uint32_t off,void* to,uint32_t n) {
    CHECK(i==0 && big && file.pins>0);
    if(!reads_left)return -1;
    if(reads_left>0)reads_left--;
    if(off>=file.size)return 0;
    if(n>file.size-off)n=file.size-off;
    if((int)n>longest)longest=(int)n;
    memcpy(to,big+off,n);
    return (int)n;
}
static int blocks,refuse_over;
static void* kmalloc(size_t n) {
    CHECK(n<=1u<<20);                          /* (never a block the size of the program) */
    if(refuse_over && n>(size_t)refuse_over)return NULL;
    blocks++;return malloc(n);
}
static void kfree(void* p) { if(p){blocks--;free(p);} }
static int head_ok=1;
static size_t kstrlcpy(char* d,const char* s,size_t n) {
    size_t len=strlen(s);
    if(n){size_t k=len<n-1?len:n-1;memcpy(d,s,k);d[k]=0;}
    return len;
}
static void reclaim(void) {
    if(!file.pins){file.content=NULL;file.loaded=0;}
}
static void* allocation(void) {
    reclaim();
    return ++allocations==fail_at?NULL:malloc(1);
}
static void* uspace_create(void) { return allocation(); }
static void* umem_create(void* us) { CHECK(us!=NULL);return allocation(); }
static int fd_std(app_proc_t* p) { CHECK(p->us && p->mem);reclaim();return ++allocations==fail_at?-1:0; }
static void discard(app_proc_t* p) { free(p->us);free(p->mem);p->us=p->mem=NULL; }
#include "program_pin.inc"
static int prog_head_enough(const uint8_t* f, uint32_t size) { CHECK(f && size==file.size);return head_ok; }
static int load_program(app_proc_t* p,prog_t* s,int argc,char** argv,char** envp,char* err,int cap) {
    const uint8_t* b=s->f;uint32_t n=s->size;
    (void)p;(void)argc;(void)argv;(void)envp;(void)err;(void)cap;
    load_calls++;
    CHECK(file.pins==1 && file.loaded && !s->pieces && b==(uint8_t*)bytes && n==sizeof(bytes));
    CHECK(!memcmp(b,"\177ELF",4));
    reclaim();
    return ++allocations==fail_at?-1:0;
}
#include "program_prepare.inc"
static void in_pieces(void) {
    uint32_t size=5u*1024*1024+123;
    uint8_t* b=malloc(size),*got=malloc(size);CHECK(b && got);
    uint32_t v=12345;
    for(uint32_t i=0;i<size;i++){v=v*1103515245u+12345u;b[i]=(uint8_t)(v>>16);}
    big=b;file=(fs_file_t){.used=1,.size=size};
    prog_t s;
    CHECK(prog_open(&s,0)==0 && s.pieces && s.size==size && file.pins==1 && !file.loaded);
    CHECK(!memcmp(s.f,b,PROG_HEAD));
    CHECK(prog_read(&s,0,got,size)==0 && !memcmp(got,b,size));             /* all of it at once */
    for(int k=0;k<20000;k++) {                                             /* anywhere, any length; then in a row */
        v=v*1103515245u+12345u;uint32_t off=(v>>4)%size;
        v=v*1103515245u+12345u;uint32_t n=(v>>8)%(k%50?5000u:3000000u);
        if(n>size-off)n=size-off;
        memset(got,0,n);
        CHECK(prog_read(&s,off,got,n)==0 && !memcmp(got,b+off,n));
    }
    for(uint32_t off=0;off<size;off+=4096){uint32_t n=size-off<4096?size-off:4096;CHECK(prog_read(&s,off,got,n)==0 && !memcmp(got,b+off,n));}
    prog_close(&s);CHECK(blocks==0 && file.pins==0);
    for(int left=1;left<4;left++) {                                        /* the volume stops answering */
        reads_left=left;CHECK(prog_open(&s,0)==0 && s.pieces);
        int rc=0;
        for(uint32_t off=0;off<size && !rc;off+=4096)rc=prog_read(&s,off,got,size-off<4096?size-off:4096);
        CHECK(rc==-5 && s.bad==-5 && prog_read(&s,size-1,got,1)==-5);
        prog_close(&s);CHECK(blocks==0 && file.pins==0);
    }
    reads_left=-1;
    refuse_over=70000;                                                     /* little memory: smaller pieces */
    CHECK(prog_open(&s,0)==0);
    for(uint32_t off=0;off<size;off+=100000)CHECK(prog_read(&s,off,got,1000<size-off?1000:size-off)==0 && !memcmp(got,b+off,1000<size-off?1000:size-off));
    CHECK(s.cap==65536);
    refuse_over=1000;kfree(s.ahead);s.ahead=NULL;s.have=0;                  /* none */
    CHECK(prog_read(&s,size-10,got,10)==-12);
    prog_close(&s);CHECK(blocks==0 && file.pins==0);
    refuse_over=0;
    head_ok=0;                                                             /* headers further on: read in whole, as a small one */
    CHECK(prog_open(&s,0)==0 && !s.pieces && s.f==(uint8_t*)bytes);
    prog_close(&s);CHECK(blocks==0 && file.pins==0);
    head_ok=1;big=NULL;
    free(b);free(got);
}
int main(void) {
    in_pieces();
    char err[128],*argv[]={"probe",NULL};
    for(int fault=0;fault<=4;fault++) {
        memset(g_procs,0,sizeof(g_procs));
        file=(fs_file_t){.used=1,.size=sizeof(bytes)};
        fail_at=fault;allocations=0;load_calls=0;
        app_proc_t* p=prepare("/bin/probe",1,argv,NULL,err,sizeof(err));
        CHECK((p!=NULL)==(fault==0));CHECK(file.pins==0);
        if(fault==0){                          /* a program the caller may not run: refused, nothing claimed */
            no_exec=1;
            app_proc_t* q=prepare("/bin/probe",1,argv,NULL,err,sizeof(err));
            CHECK(q==NULL && !strcmp(err,"permission denied") && file.pins==0);
            no_exec=0;
        }
        if(p){CHECK(p->used && !strcmp(p->name,"probe"));discard(p);}
        else CHECK(!g_procs[0].us && !g_procs[0].mem);
    }
    /* a slot another app is being prepared in (loading, not used yet) is not given out */
    memset(g_procs,0,sizeof(g_procs));
    file=(fs_file_t){.used=1,.size=sizeof(bytes)};
    fail_at=0;allocations=0;g_claim[0]=1;
    app_proc_t* r=prepare("/bin/probe",1,argv,NULL,err,sizeof(err));
    CHECK(r==&g_procs[1] && r->id==1 && g_claim[0]==1 && !g_claim[1]);
    discard(r);g_claim[0]=0;
    memset(g_procs,0,sizeof(g_procs));
    for(int kind=0;kind<3;kind++) {
        file=(fs_file_t){.used=kind!=1,.size=sizeof(bytes)};
        io_error=kind==0;missing=kind==2;allocations=load_calls=0;fail_at=0;
        CHECK(!prepare("/bin/probe",1,argv,NULL,err,sizeof(err)));
        CHECK(file.pins==0 && allocations==0 && load_calls==0);
    }
    printf("Program loading: %d checks passed\n",checks);
}

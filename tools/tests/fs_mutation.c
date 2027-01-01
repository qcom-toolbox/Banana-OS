/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <stdio.h>
#include <stdlib.h>
#include <ucontext.h>
#include <string.h>
extern char* u32_to_str(uint32_t,char*,int);
#include "../../kernel/smp.h"
#define cpu_id() 0                              /* (the boot core: Linux has a TSS of its own per core) */
#include "../../fs/fs.c"
static int checks,source=-1,force_evict,pressure,evictions,read_fail,write_fail,alloc_fail;
static uint32_t now=1000;
static char pattern[8192],disk_bytes[4*1024*1024];static uint32_t disk_size;
static void* source_cache;
#define CHECK(x) do{checks++;if(!(x)){fprintf(stderr,"FAIL %d: %s\n",__LINE__,#x);exit(1);}}while(0)
static void reclaim_now(void){if(force_evict){force_evict=0;now+=4000;pressure=1;fs_evict(16384,3000);pressure=0;}}
void* kmalloc(size_t n){reclaim_now();if(alloc_fail)return NULL;CHECK(n<8u*1024*1024);return malloc(n?n:1);}
void* kzalloc(size_t n){void* p=kmalloc(n);if(p)memset(p,0,n);return p;}
void* krealloc(void* p,size_t n){reclaim_now();if(alloc_fail)return NULL;CHECK(n<8u*1024*1024);return realloc(p,n?n:1);}
void kfree(void* p){if(p&&p==source_cache)evictions++;free(p);}
uint32_t kheap_largest_free(void){return pressure?0:16u*1024*1024;}
uint32_t timer_ms(void){return now;}
uint32_t rtc_now(void){return 1700000000;}
static uint64_t clock_ns=1700000000ull*1000000000u;
uint64_t rtc_now_utc_ns(void){return clock_ns+=1000;}
uint64_t rtc_now_utc_ns_near(void) { return rtc_now_utc_ns(); }
uint32_t tz_to_local(uint32_t t){return t;}
uint64_t* task_op_time(void){static uint64_t t;return &t;}
static int cwds[2];                             /* (two tasks: the first runs) */
int* task_cwd_slot(void){return &cwds[0];}
int task_in_folder(int d){return cwds[0]==d||cwds[1]==d;}
void task_folder_gone(int d,int up){for(int i=0;i<2;i++)if(cwds[i]==d||cwds[i]==-2-d)cwds[i]=up<0?-1:-2-up;}
const void** task_cred_slot(void){static const void* slot;return &slot;}
/* two tasks taking turns: whoever sleeps lets the other run (the case "race") */
static ucontext_t main_ctx,task_ctx[2];static int running_task,tasks_on,task_done[2],disk_waits,disk_made;
void task_sleep_ms(uint32_t n){
 now+=n;if(!tasks_on||task_done[!running_task])return;
 int me=running_task;running_task=!me;swapcontext(&task_ctx[me],&task_ctx[!me]);
}
int task_current_pid(void){return running_task;}
const char* hostname_get(void){return "test";}
void klog(const char* fmt,...){(void)fmt;}
void terminal_write(const char* s){(void)s;}
void terminal_writeln(const char* s){(void)s;}
void terminal_write_color(const char* s,uint8_t a,uint8_t b){(void)s;(void)a;(void)b;}
void terminal_putchar(char c){(void)c;}
static int disk_read_mock(int idx,uint8_t* p,uint32_t n){CHECK(idx==source&&n==sizeof(pattern));if(read_fail)return -1;memcpy(p,pattern,n);return 0;}
static int clean_mock(int idx,uint32_t gen){(void)gen;return idx==source;}
static int mount_create(void* c,uint32_t p,const char* name,int dir,uint32_t* node){(void)c;(void)p;(void)name;(void)dir;*node=1;disk_made++;for(int i=0;i<disk_waits;i++)task_sleep_ms(1);return 0;}
static int mount_read(void* c,uint32_t n,uint8_t* p,uint32_t len){(void)c;(void)n;if(read_fail)return -1;for(int i=0;i<disk_waits;i++)task_sleep_ms(1);CHECK(len<=disk_size);memcpy(p,disk_bytes,len);return 0;}
static int mount_write(void* c,uint32_t n,const void* p,uint32_t len){(void)c;(void)n;if(write_fail)return -1;reclaim_now();CHECK(len<=sizeof(disk_bytes));memcpy(disk_bytes,p,len);disk_size=len;return 0;}
static int mount_append(void* c,uint32_t n,uint32_t off,const void* p,uint32_t len){(void)c;(void)n;for(int i=0;i<disk_waits;i++)task_sleep_ms(1);reclaim_now();CHECK(off+len<=sizeof(disk_bytes));memcpy(disk_bytes+off,p,len);disk_size=off+len;return 0;}
static int mount_write_at(void* c,uint32_t n,uint32_t off,const void* p,uint32_t len){return mount_append(c,n,off,p,len);}
static int mount_truncate(void* c,uint32_t n,uint32_t size){(void)c;(void)n;reclaim_now();CHECK(size<=sizeof(disk_bytes));if(size>disk_size)memset(disk_bytes+disk_size,0,size-disk_size);disk_size=size;return 0;}
static int mount_remove(void* c,uint32_t n,int dir){(void)c;(void)n;(void)dir;return 0;}
static uint32_t forgot;
static int keep_remove(void* c,uint32_t p,const char* name,uint32_t n,int dir){(void)c;(void)p;(void)name;(void)n;return !dir;}
static int keep_rename(void* c,uint32_t p,const char* name,uint32_t n,int dir,uint32_t np,const char* nn){(void)c;(void)p;(void)name;(void)n;(void)dir;(void)np;(void)nn;return 1;}
static int keep_forget(void* c,uint32_t n){(void)c;forgot=n;return 0;}
static int mount_read_at(void* c,uint32_t n,uint32_t off,void* p,uint32_t len){(void)c;(void)n;CHECK(off+len<=disk_size);memcpy(p,disk_bytes+off,len);return (int)len;}
static fs_mount_ops_t ops={.read=mount_read,.write=mount_write,.append=mount_append,.create=mount_create,.remove=mount_remove};
static void setup(void){
 force_evict=pressure=alloc_fail=read_fail=write_fail=evictions=0;source=-1;source_cache=NULL;
 fs_init();
 for(unsigned i=0;i<sizeof(pattern);i++)pattern[i]=(char)((i*29u+17u)&255u);
 source=fs_create("/home/banana/source");CHECK(source>=0&&fs_write(source,pattern,sizeof(pattern))==0);
 source_cache=F(source).content;fs_set_disk_ops(disk_read_mock,NULL,clean_mock);
 CHECK(fs_mount("/mnt/usb",&ops,NULL,1)>0);
}
static void check_copy(int idx){CHECK(idx>=0&&F(idx).size==sizeof(pattern));CHECK(!memcmp(F(idx).content,pattern,sizeof(pattern)));CHECK(F(idx).content[sizeof(pattern)]==0);}
static int raced[2],raced_there[2];
static void (*race_body)(int me);
static void race_task(int me){
 race_body(me);task_done[me]=1;
 if(task_done[!me]){running_task=0;swapcontext(&task_ctx[me],&main_ctx);}
 running_task=!me;swapcontext(&task_ctx[me],&task_ctx[!me]);
}
static void race(void (*body)(int)){
 static char stacks[2][1<<18];race_body=body;disk_made=0;disk_waits=5;
 static int i;for(i=0;i<2;i++){task_done[i]=0;getcontext(&task_ctx[i]);task_ctx[i].uc_stack.ss_sp=stacks[i];task_ctx[i].uc_stack.ss_size=sizeof(stacks[i]);task_ctx[i].uc_link=NULL;makecontext(&task_ctx[i],(void(*)(void))race_task,1,i);}
 tasks_on=1;running_task=0;swapcontext(&main_ctx,&task_ctx[0]);tasks_on=0;disk_waits=0;
}
static void race_mkdir(int me){raced[me]=fs_mkdir("/mnt/usb/d");}
static void race_mkdir_p(int me){raced[me]=fs_mkdir_p("/mnt/usb/x/y");}
static void race_file(int me){raced[me]=fs_create_new("/mnt/usb/lock",&raced_there[me]);}
static void race_two(int me){raced[me]=fs_create(me?"/mnt/usb/one":"/mnt/usb/two");}
/* one log, two writers: every line of both in it, whole, whatever order they come in */
static int log_file;static char lines_of[2][40];
static void race_log(int me){raced[me]=0;for(int i=0;i<20;i++)raced[me]|=fs_append(log_file,lines_of[me],(uint32_t)(me?40:17));}
static void race_load(int me){if(me)raced[1]=fs_get_file(log_file)?0:-1;else race_log(0);}
static void race_end(int me){uint32_t end=0;raced[me]=0;for(int i=0;i<20;i++){raced[me]|=fs_append_opened(log_file,lines_of[me],(uint32_t)(me?40:17),&end);CHECK(end>=17u*(uint32_t)(i+1));}}
static void log_whole(int a,int b){
 fs_file_t* f=&F(log_file);int n[2]={0,0};CHECK(f->size==(uint32_t)(a*17+b*40)&&disk_size==f->size);
 CHECK(!f->loaded||(f->cap>f->size&&!memcmp(f->content,disk_bytes,f->size)));
 for(uint32_t at=0;at<disk_size;){int w=disk_bytes[at]=='b';uint32_t l=w?40:17;CHECK(at+l<=disk_size&&!memcmp(disk_bytes+at,lines_of[w],l));n[w]++;at+=l;}
 CHECK(n[0]==a&&n[1]==b);for(int k=0;k<WRITING;k++)CHECK(!g_writing[k].task);CHECK(!g_nwriting&&!f->pins);
}
int main(int argc,char** argv){
 CHECK(argc==2);setup();
 if(!strcmp(argv[1],"copy")){
  int target=fs_create("/home/banana/dest");CHECK(target>=0);force_evict=1;
  CHECK(fs_copy("/home/banana/source","/home/banana/dest")==target);check_copy(target);
  CHECK(F(source).pins==0&&evictions==0);
  CHECK(fs_copy("/home/banana/source","/home/banana/source")==source);
  force_evict=1;int created=fs_copy("/home/banana/source","/mnt/usb/new-copy");
  check_copy(created);CHECK(F(source).pins==0&&evictions==0);
  CHECK(disk_size==sizeof(pattern)&&!memcmp(disk_bytes,pattern,sizeof(pattern)));
 }else if(!strcmp(argv[1],"move")){
  force_evict=1;int target=fs_move("/home/banana/source","/mnt/usb/moved");check_copy(target);
  CHECK(fs_find_file("/home/banana/source")<0&&disk_size==sizeof(pattern));
  CHECK(!memcmp(disk_bytes,pattern,sizeof(pattern)));
 }else if(!strcmp(argv[1],"race")){
  /* one name asked for by two tasks while the disk is waited for: made once */
  race(race_mkdir);CHECK(disk_made==1&&(raced[0]>=0)!=(raced[1]>=0));CHECK(fs_find_dir("/mnt/usb/d")>=0);
  race(race_mkdir_p);CHECK(disk_made==2&&raced[0]>=0&&raced[0]==raced[1]);
  race(race_file);CHECK(disk_made==1&&raced[0]>=0&&raced[0]==raced[1]&&raced_there[0]!=raced_there[1]);
  race(race_two);CHECK(disk_made==2&&raced[0]>=0&&raced[1]>=0&&raced[0]!=raced[1]);
  for(int i=0;i<MAKING;i++)CHECK(!g_making[i].task);
  memset(lines_of[0],'a',40);memset(lines_of[1],'b',40);
  for(int at=0;at<2;at++){                        /* (a volume that writes a file whole, one that writes at an offset) */
   ops.write_at=at?mount_write_at:NULL;
   log_file=fs_create(at?"/mnt/usb/log2":"/mnt/usb/log1");CHECK(log_file>=0);disk_size=0;
   race(race_log);CHECK(!raced[0]&&!raced[1]);log_whole(20,20);
   race(race_end);CHECK(!raced[0]&&!raced[1]);log_whole(40,40);
   /* read in while it grows: as long as it is */
   F(log_file).loaded=0;race(race_load);CHECK(!raced[0]&&!raced[1]);log_whole(60,40);
  }
  ops.write_at=NULL;
 }else if(!strcmp(argv[1],"rmdir")){
  /* the folder tasks are in: gone for both, its number may be another's */
  char p[FS_PATH_LEN];int a=fs_mkdir_p("/home/banana/a/b"),up=fs_find_dir("/home/banana/a");CHECK(a>0&&up>0);
  fs_cd("/home/banana/a/b");CHECK(cwds[0]==a);cwds[1]=up;
  CHECK(fs_rmdir("/home/banana/a")==-39&&fs_rmdir("/")==-16&&fs_rmdir("/home/banana")==-16&&fs_rmdir("nowhere")==-2);
  CHECK(fs_rmdir("/home/banana/a/b")==0&&cwds[0]==-2-up&&cwds[1]==up);
  int n=fs_mkdir_p("/home/banana/new");CHECK(n==a);            /* (the entry, used again) */
  fs_cwd_path(p,sizeof(p));CHECK(!p[0]&&!fs_cwd_name()[0]);
  CHECK(fs_create("x")<0&&fs_mkdir("x")<0&&fs_mkdir_p("x/y")<0&&fs_mkdir_p("..")==up&&fs_find_file("x")<0&&fs_find_dir("..")==up&&fs_find_dir("")<0&&fs_find_dir(".")<0);
  CHECK(fs_rename("x","/home/banana/y")==-2&&fs_symlink("t","x")<0&&fs_mkfifo("x",0600)==-2&&fs_rmdir("x")==-2);
  CHECK(fs_create("/home/banana/new/x")>=0&&fs_find_dir("/home/banana/new")==n);
  CHECK(fs_rename("/home/banana/a","/home/banana/c")==0&&cwds[1]==up);     /* (renamed: still in it) */
  fs_delete("/home/banana/c",1);CHECK(cwds[1]==cwds[0]&&cwds[0]<-1&&fs_find_dir("/home/banana/c")<0);
  /* (".." leads out, to the nearest folder there still is) */
  CHECK(fs_find_dir(".")<0&&fs_find_dir("...")<0&&fs_find_dir("..")==fs_find_dir("/home/banana")&&fs_find_dir("../..")==fs_find_dir("/home"));fs_cd("..");CHECK(cwds[0]==fs_find_dir("/home/banana"));
  fs_cd("/home/banana");fs_cwd_path(p,sizeof(p));CHECK(!strcmp(p,"/home/banana"));
  CHECK(fs_check(0,NULL)==0);
 }else if(!strcmp(argv[1],"times")){
  /* two changes in one second: the later one is later; one time for an operation */
  fs_stat_t a,b,d;
  CHECK(fs_write_path("/home/banana/one","1",1)>=0&&fs_write_path("/home/banana/two","2",1)>=0);
  CHECK(fs_stat("/home/banana/one",1,&a)==0&&fs_stat("/home/banana/two",1,&b)==0&&a.mtime==b.mtime&&a.mns<b.mns);
  CHECK(fs_stat("/home/banana",1,&d)==0&&d.mtime==b.mtime&&d.mns&&d.mns<=b.mns&&!*task_op_time());
  int f=fs_find_file("/home/banana/one");CHECK(fs_append(f,"x",1)==0&&fs_stat("/home/banana/one",1,&a)==0&&a.mns>b.mns);
  /* set, kept, copied, the same by every name */
  CHECK(fs_utime("/home/banana/one",1,FS_TIME(11,12),FS_TIME(21,22),0)==0);CHECK(fs_link("/home/banana/one","/home/banana/link")>=0);
  CHECK(fs_stat("/home/banana/link",1,&a)==0&&a.atime==11&&a.ans==12&&a.mtime==21&&a.mns==22);
  CHECK(fs_utime("/home/banana/link",1,~0u,FS_TIME(31,32),0)==0&&fs_stat("/home/banana/one",1,&a)==0&&a.atime==11&&a.ans==12&&a.mtime==31&&a.mns==32);
  CHECK(fs_copy("/home/banana/one","/home/banana/copy")>=0&&fs_stat("/home/banana/copy",1,&a)==0&&a.mtime==31&&a.mns==32);
  fs_file_utime(f,FS_TIME(41,0),~0u,0);CHECK(fs_stat("/home/banana/one",1,&a)==0&&a.atime==41&&a.ans==0&&a.mns==32);
 }else if(!strcmp(argv[1],"deleted")){
  /* open, deleted: the same file to whoever has it, its number nobody else's */
  char b[16],p[FS_PATH_LEN];
  int f=fs_create("/home/banana/t");CHECK(f>=0&&fs_write(f,"old\n",4)==0);fs_opened(f);
  fs_delete("/home/banana/t",0);CHECK(fs_find_file("/home/banana/t")<0&&fs_nlink(f)==0&&fs_check(0,NULL)==0);
  int g=fs_create("/home/banana/t");CHECK(g>=0&&g!=f&&fs_write(g,"new\n",4)==0);
  CHECK(fs_write_opened(f,4,"more",4)==0&&fs_read(f,0,b,16)==8&&!memcmp(b,"old\nmore",8));
  CHECK(fs_read(g,0,b,16)==4&&!memcmp(b,"new\n",4));
  fs_file_path(f,p,sizeof(p));CHECK(!strcmp(p,"/home/banana/t (deleted)"));
  CHECK(fs_file_setattr(f,0600,~0u,~0u)==0&&fs_truncate_opened(f,2)==0&&F(f).size==2);
  fs_opened(f);fs_closed(f);CHECK(F(f).used);fs_closed(f);CHECK(!F(f).used);
  /* the one replaced by a rename; pinned, not open */
  fs_opened(g);int h=fs_create("/home/banana/n");CHECK(h>=0&&fs_write(h,"n",1)==0);
  CHECK(fs_rename("/home/banana/n","/home/banana/t")==0&&fs_find_file("/home/banana/t")==h);
  CHECK(fs_read(g,0,b,16)==4&&!memcmp(b,"new\n",4));fs_pin(g);fs_closed(g);CHECK(F(g).used);fs_unpin(g);CHECK(!F(g).used);
  /* two names: the data goes with the last of name, name and descriptor */
  int l=fs_link("/home/banana/t","/home/banana/l");CHECK(l>=0&&fs_nlink(l)==2);fs_opened(h);
  fs_delete("/home/banana/t",0);CHECK(fs_nlink(h)==1&&fs_nlink(l)==1);
  CHECK(fs_write_opened(h,1,"m",1)==0&&fs_read(l,0,b,16)==2&&!memcmp(b,"nm",2));
  fs_opened(l);fs_delete("/home/banana/l",0);CHECK(fs_nlink(h)==0);
  fs_closed(l);CHECK(!F(l).used&&fs_read(h,0,b,16)==2&&!memcmp(b,"nm",2));fs_closed(h);CHECK(!F(h).used);
  /* a folder with it; a stick's (its data stays in RAM), and the stick gone */
  CHECK(fs_mkdir("/home/banana/d")>=0);f=fs_create("/home/banana/d/x");fs_write(f,"in",2);fs_opened(f);
  fs_delete("/home/banana/d",1);CHECK(fs_find_dir("/home/banana/d")<0&&fs_read(f,0,b,16)==2);
  int again=fs_mkdir("/home/banana/e");CHECK(again>=0);fs_closed(f);CHECK(!F(f).used);
  f=fs_create("/mnt/usb/s");CHECK(f>=0&&fs_write(f,"usb!",4)==0);drop(f);CHECK(!F(f).loaded);fs_opened(f);
  fs_delete("/mnt/usb/s",0);memset(disk_bytes,'?',8);CHECK(fs_find_file("/mnt/usb/s")<0&&!droppable(f));
  CHECK(fs_read(f,0,b,16)==4&&!memcmp(b,"usb!",4)&&fs_write_opened(f,4,"+",1)==0&&disk_bytes[4]=='?');fs_closed(f);CHECK(!F(f).used);
  f=fs_create("/mnt/usb/u");CHECK(f>=0&&fs_write(f,"left",4)==0);fs_opened(f);int m=fs_path_mount("/mnt/usb");
  CHECK(fs_unmount(m)==1&&F(f).used&&fs_read(f,0,b,16)==4&&!memcmp(b,"left",4));fs_closed(f);CHECK(!F(f).used);
  /* a volume that keeps it: forget, once, with the last close (or at once) */
  fs_mount_ops_t keeps=ops;keeps.remove_at=keep_remove;keeps.rename_at=keep_rename;keeps.forget=keep_forget;keeps.read_at=mount_read_at;
  fs_set_system_backend(&keeps,NULL,1);
  f=fs_create("/home/banana/k");CHECK(f>=0&&fs_write(f,"kept",4)==0);F(f).node=77;fs_opened(f);
  fs_delete("/home/banana/k",0);CHECK(forgot==0);drop(f);CHECK(fs_read(f,0,b,16)==4&&!memcmp(b,"kept",4));fs_closed(f);CHECK(forgot==77&&!F(f).used);
  f=fs_create("/home/banana/k");F(f).node=78;fs_delete("/home/banana/k",0);CHECK(forgot==78);
  f=fs_create("/home/banana/k");F(f).node=79;fs_opened(f);g=fs_create("/home/banana/j");F(g).node=80;
  CHECK(fs_rename("/home/banana/j","/home/banana/k")==0&&fs_find_file("/home/banana/k")==g&&F(f).used&&forgot==78);fs_closed(f);CHECK(forgot==79&&!F(f).used);
  CHECK(fs_check(0,NULL)==0);
 }else if(!strcmp(argv[1],"overflow")){
  uint32_t old=F(source).size;char x='x';
  CHECK(fs_append(source,&x,0xffffffffu)<0);CHECK(F(source).size==old);
  CHECK(fs_write_at(source,old,&x,0xffffffffu)<0);CHECK(F(source).size==old);
 }else if(!strcmp(argv[1],"gap")){
  int f=fs_create("/home/banana/gap");CHECK(f>=0);
  CHECK(fs_write_at(f,4096,"abc",3)==0);CHECK(F(f).size==4099);
  for(int i=0;i<4096;i++)CHECK(F(f).content[i]==0);
  CHECK(!memcmp(F(f).content+4096,"abc",3));
  CHECK(fs_write_at(f,1,"Z",1)==0&&F(f).size==4099);
 }else if(!strcmp(argv[1],"alias")){
  fs_set_system_backend(&ops,NULL,1);F(source).node=2;
  memcpy(disk_bytes,pattern,sizeof(pattern));disk_size=sizeof(pattern);
  force_evict=1;CHECK(fs_write(source,F(source).content+3,sizeof(pattern)-3)==0);
  CHECK(F(source).size==sizeof(pattern)-3&&!memcmp(F(source).content,pattern+3,sizeof(pattern)-3));
  CHECK(fs_write(source,pattern,sizeof(pattern))==0);
  force_evict=1;CHECK(fs_append(source,F(source).content,F(source).size)==0);
  CHECK(F(source).size==2*sizeof(pattern)&&F(source).pins==0&&evictions==0);
  CHECK(!memcmp(F(source).content,pattern,sizeof(pattern)));
  CHECK(!memcmp(F(source).content+sizeof(pattern),pattern,sizeof(pattern)));
  char expected[8192];memcpy(expected,pattern,sizeof(expected));memmove(expected+4,expected,32);
  CHECK(fs_write_at(source,4,F(source).content,32)==0);
  CHECK(!memcmp(F(source).content,expected,sizeof(expected)));
  /* Force reserve to relocate an aliased source in the offset-write path. */
  fs_set_system_backend(NULL,NULL,0);
  CHECK(fs_write_at(source,32768,F(source).content+1,32)==0);
  CHECK(F(source).size==32800&&!memcmp(F(source).content+32768,expected+1,32));
  for(int i=16384;i<32768;i++)CHECK(F(source).content[i]==0);
 }else if(!strcmp(argv[1],"links")){
  int link=fs_link("/home/banana/source","/home/banana/hardlink");CHECK(link>=0);
  fs_set_system_backend(&ops,NULL,1);F(source).node=2;links_sync(source);
  memcpy(disk_bytes,pattern,sizeof(pattern));disk_size=sizeof(pattern);
  force_evict=1;CHECK(fs_append(link,F(source).content,sizeof(pattern))==0);
  CHECK(F(source).content==F(link).content&&F(source).size==2*sizeof(pattern));
  CHECK(!memcmp(F(source).content,pattern,sizeof(pattern)));
  CHECK(!memcmp(F(source).content+sizeof(pattern),pattern,sizeof(pattern)));
  CHECK(F(source).pins==0&&F(link).pins==0&&evictions==0);
  source_cache=F(source).content;force_evict=1;
  CHECK(fs_truncate(link,4096)==0);
  CHECK(F(source).size==4096&&F(source).content==F(link).content);
  CHECK(F(source).pins==0&&F(link).pins==0&&evictions==0);
 }else if(!strcmp(argv[1],"offset")){
  fs_mount_ops_t direct=ops;direct.write_at=mount_write_at;direct.truncate=mount_truncate;
  fs_set_system_backend(&direct,NULL,1);F(source).node=2;
  memcpy(disk_bytes,pattern,sizeof(pattern));disk_size=sizeof(pattern);
  force_evict=1;CHECK(fs_write_at(source,2,"XY",2)==0);
  CHECK(F(source).pins==0&&evictions==0&&F(source).loaded);
  CHECK(F(source).content[2]=='X'&&disk_bytes[3]=='Y');
  char expected[32];memcpy(expected,F(source).content+1,sizeof(expected));
  CHECK(fs_write_at(source,32768,F(source).content+1,sizeof(expected))==0);
  CHECK(F(source).size==32800&&disk_size==32800);
  CHECK(!memcmp(F(source).content+32768,expected,sizeof(expected)));
  CHECK(!memcmp(disk_bytes+32768,expected,sizeof(expected)));
  source_cache=F(source).content;evictions=0;
  force_evict=1;CHECK(fs_truncate(source,4096)==0);
  CHECK(F(source).pins==0&&evictions==0&&F(source).loaded&&F(source).size==4096&&disk_size==4096);
 }else if(!strcmp(argv[1],"stream")){
  fs_mount_ops_t streaming=ops;streaming.write_at=mount_write_at;
  fs_set_system_backend(&streaming,NULL,1);F(source).node=2;
  char* big=malloc(APPEND_STREAM_MIN);CHECK(big!=NULL);memset(big,'S',APPEND_STREAM_MIN);
  fs_opened(source);      /* (as a program has it: that holds its entry, not its data) */
  CHECK(fs_write(source,big,APPEND_STREAM_MIN)==0);
  CHECK(fs_write_at(source,APPEND_STREAM_MIN,"tail",4)==0);
  CHECK(!F(source).loaded&&F(source).pins==0&&F(source).size==APPEND_STREAM_MIN+4);
  CHECK(F(source).opens==1&&!cold(F(source).parent_dir,timer_ms(),0,0));fs_closed(source);CHECK(F(source).opens==0);
  CHECK(disk_size==APPEND_STREAM_MIN+4&&!memcmp(disk_bytes+APPEND_STREAM_MIN,"tail",4));
  CHECK(fs_get_file(source)!=NULL&&F(source).loaded);
  force_evict=1;CHECK(fs_append(source,F(source).content,128)==0);
  CHECK(F(source).loaded&&F(source).pins==0&&F(source).size==APPEND_STREAM_MIN+132);
  for(unsigned i=0;i<128;i++)CHECK(F(source).content[APPEND_STREAM_MIN+4+i]=='S');
  CHECK(!memcmp(disk_bytes,F(source).content,F(source).size));
  free(big);
 }else if(!strcmp(argv[1],"write")){
  fs_set_system_backend(&ops,NULL,1);F(source).node=2;
  memcpy(disk_bytes,pattern,sizeof(pattern));disk_size=sizeof(pattern);
  force_evict=1;CHECK(fs_write(source,pattern,sizeof(pattern))==0);CHECK(F(source).pins==0&&evictions==0);check_copy(source);
  force_evict=1;CHECK(fs_write_at(source,2,"YZ",2)==0);CHECK(F(source).pins==0&&evictions==0);CHECK(F(source).content[2]=='Y');
  force_evict=1;CHECK(fs_truncate(source,4096)==0);CHECK(F(source).pins==0&&evictions==0&&F(source).size==4096);
 }else{
  alloc_fail=1;CHECK(fs_copy("/home/banana/source","/home/banana/noalloc")<0);alloc_fail=0;CHECK(F(source).pins==0);
  write_fail=1;CHECK(fs_move("/home/banana/source","/mnt/usb/bad")<0);write_fail=0;CHECK(F(source).used&&F(source).pins==0);
  drop(source);read_fail=1;CHECK(fs_copy("/home/banana/source","/home/banana/readfail")<0);
  CHECK(F(source).pins==0);read_fail=0;
  drop(source);alloc_fail=1;CHECK(fs_append(source,"x",1)<0);CHECK(F(source).pins==0);
  CHECK(fs_write_at(source,1,"x",1)<0);CHECK(F(source).pins==0);
  CHECK(fs_truncate(source,9000)<0);CHECK(F(source).pins==0);alloc_fail=0;
 }
 force_evict=pressure=0;source_cache=NULL;clear_tree();
 printf("Filesystem mutation %s: %d checks passed\n",argv[1],checks);return 0;
}

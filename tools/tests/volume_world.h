/* SPDX-License-Identifier: GPL-3.0-or-later */
/* fs/fs.c and what it, the volumes' filesystems and fs/diskpart.c need of the
 * kernel, for the tests that run them on Linux (volume_fuzz.c, bigdisk.c) */
extern char* u32_to_str(uint32_t, char*, int);
#include "../../kernel/smp.h"
#define cpu_id() 0
#include "../../fs/fs.c"
#include "../../fs/volume.h"
#include "../../kernel/iowait.h"
#include "../../drivers/rtc.h"
#include "rtc_time.inc"                         /* (drivers/rtc.c's dates) */

/* ── the kernel's world, as much as these files need ── */
static uint32_t now = 1000;
static long live, used, fail_alloc = -1;
typedef struct { size_t n, pad; } hdr_t;
void* kmalloc(size_t n) {
    if (fail_alloc >= 0 && fail_alloc-- == 0) return NULL;
    if (n > 128u << 20 || (size_t)used + n > 512u << 20) return NULL;      /* (a small machine's) */
    hdr_t* h = malloc(sizeof(hdr_t) + (n ? n : 1));
    h->n = n; used += (long)n; live++;
    memset(h + 1, 0xA5, n);
    return h + 1;
}
void* kzalloc(size_t n) { void* p = kmalloc(n); if (p) memset(p, 0, n); return p; }
void kfree(void* p) { if (!p) return; hdr_t* h = (hdr_t*)p - 1; used -= (long)h->n; live--; free(h); }
void* krealloc(void* p, size_t n) {
    if (!p) return kmalloc(n);
    void* q = kmalloc(n);
    if (!q) return NULL;
    size_t o = ((hdr_t*)p - 1)->n;
    memcpy(q, p, o < n ? o : n);
    kfree(p);
    return q;
}
uint32_t kheap_largest_free(void) { return 128u << 20; }
uint32_t timer_ms(void) { return now; }
uint32_t rtc_now(void) { return 1795000000; }
uint64_t rtc_now_utc_ns(void) { return 1795000000ull * 1000000000u; }
uint64_t rtc_now_utc_ns_near(void) { return rtc_now_utc_ns(); }
int rtc_read_datetime(rtc_datetime_t* o) { rtc_split_time(rtc_now(), o); return 0; }
uint32_t tz_to_local(uint32_t t) { return t; }
uint32_t tz_to_utc(uint32_t t) { return t; }
uint64_t* task_op_time(void) { static uint64_t t; return &t; }
static int cwd_slot;
int* task_cwd_slot(void) { return &cwd_slot; }
int task_in_folder(int d) { return cwd_slot == d; }
void task_folder_gone(int d, int up) { if (cwd_slot == d || cwd_slot == -2 - d) cwd_slot = up < 0 ? -1 : -2 - up; }
static const void* cred_slot;
const void** task_cred_slot(void) { return &cred_slot; }
int task_current_pid(void) { return 3; }
void task_sleep_ms(uint32_t n) { now += n; }
void task_maybe_yield(void) { }
void io_lock(iowait_t* l) { (void)l; }
void io_unlock(iowait_t* l) { (void)l; }
void klog(const char* fmt, ...) { (void)fmt; }
void terminal_write(const char* s) { (void)s; }
void terminal_writeln(const char* s) { (void)s; }
void terminal_write_color(const char* s, uint8_t a, uint8_t b) { (void)s; (void)a; (void)b; }
void terminal_putchar(char c) { (void)c; }
int cfg_persist(void) { return 0; }
int sysinfo_live_boot(void) { return 1; }
int gui_is_enabled(void) { return 0; }
void gui_request_redraw(void) { }
int settings_get(const char* key, char* out, int cap) { (void)key; (void)out; (void)cap; return 0; }
char* u32_to_str(uint32_t v, char* b, int n) { snprintf(b, (size_t)n, "%u", v); return b; }

/* SPDX-License-Identifier: GPL-3.0-or-later */
/* USB devices that lie: the USB core and its drivers as they are in the kernel (usbcore, usbhid,
 * hidparse, touchscreen, gamepad, xpad, uaudio, uvc, usbhub, usbstorage, adbdev, usbnet and the
 * Ethernet adapters), on a model controller: tools/test_usb_fuzz.py compiles them with this file.
 *   usb_fuzz SEED ROUNDS
 * First each model is a good device and has to work. Then what it says is spoiled: lengths, types,
 * endpoints, another answer the second time it is asked, reports of any bytes, answers that come
 * seconds late or never; several are plugged in at once and pulled out at any moment.
 * The controller holds the drivers to what a real one needs: memory of the length asked for, an
 * endpoint that was opened and is not number 0, a transfer given to it once until it gives it back,
 * and that it still is there when the answer comes (AddressSanitizer, also for the stack). */
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <unistd.h>
#include "../../usb/usbcore.c"
#include "../../usb/uvc.h"
#include "../../usb/adbdev.h"
#include "../../usb/uaudio.h"
#include "audio.h"
#include "audioin.h"
#include "blockdev.h"
#include "iowait.h"
#include "gamepad.h"
#include "usb.h"
#include "net.h"

const char* __asan_default_options(void) { return "detect_stack_use_after_return=1:detect_leaks=0:quarantine_size_mb=32:handle_abort=1"; }

static uint32_t clock_ms = 1000, rng = 1, reads_of_time;
static unsigned long told, keys, moves, frames_in, pictures, sounds, late_ones;
static const char* doing = "start";
static void ticks(void);

static void fail(const char* what) { fprintf(stderr, "FAIL at %lu (%s): %s\n", told, doing, what); abort(); }
uint32_t random_u32(void) { rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return rng; }
static uint32_t R(uint32_t n) { return n ? random_u32() % n : 0; }

/* ── what the kernel gives the drivers ── */
void* kmalloc(size_t n) { return malloc(n ? n : 1); }
void* kzalloc(size_t n) { return calloc(1, n ? n : 1); }
void kfree(void* p) { free(p); }
void klog(const char* f, ...) { char b[600]; va_list a; va_start(a, f); vsnprintf(b, sizeof(b), f, a); va_end(a); }
uint32_t timer_ms(void) { if (!(++reads_of_time & 15)) clock_ms++; return clock_ms; }
int task_current_pid(void) { return 7; }
void task_set_background(void) {}
void task_sleep_ms(uint32_t n) { clock_ms += n ? n : 1; ticks(); }
void timer_sleep_ms(uint32_t n) { task_sleep_ms(n); }
void timer_idle(void) { task_sleep_ms(1); }
int task_create(const char* n, void (*f)(void)) { (void)n; (void)f; return 7; }
int pci_scan(int (*cb)(const pci_dev_t* d, void* ctx), void* ctx) { (void)cb; (void)ctx; return 0; }
int xhci_init_controller(const pci_dev_t* p) { (void)p; return -1; }
int ehci_init_controller(const pci_dev_t* p) { (void)p; return -1; }
int uhci_init_controller(const pci_dev_t* p) { (void)p; return -1; }
int ohci_init_controller(const pci_dev_t* p) { (void)p; return -1; }
void ehci_bios_handoff_early(const pci_dev_t* p) { (void)p; }
static int no_probe(usb_device_t* d) { (void)d; return -1; }
/* (the Wi-Fi sticks have tests of their own: tools/test_mt7601.py ...) */
const usb_driver_t mt7601u_driver = { "mt7601u", no_probe, NULL, NULL, NULL };
const usb_driver_t rtl8188eu_driver = { "rtl8188eu", no_probe, NULL, NULL, NULL };
const usb_driver_t rtl8811cu_driver = { "rtl8811cu", no_probe, NULL, NULL, NULL };

void keyboard_feed_scancode(uint8_t sc) { keys += sc != 0; }
int mouse_source(void) { return 1 + (int)R(6); }
void mouse_source_free(int s) { if (s < 1 || s > 6) fail("a pointer's source that is none"); }
void mouse_inject_src(int s, int dx, int dy, int b) { (void)s; (void)dx; (void)dy; (void)b; moves++; }
void mouse_inject_abs_src(int s, int x, int y, int b) { (void)s; (void)x; (void)y; (void)b; moves++; }
void mouse_inject_wheel(int dz) { (void)dz; moves++; }
int  osk_touch(int x, int y) { return x < 9000 ? (y & 7) + 1 : 0; }        /* (some fingers are on the on-screen keyboard) */
void osk_lift(int f) { (void)f; moves++; }

static uint8_t ring_out[65536], ring_in[65536];
static const audio_card_t* card;
static const audio_in_t* mic;
uint8_t* audio_ring(void) { return ring_out; }
uint32_t audio_ring_bytes(void) { return sizeof(ring_out); }
uint8_t* audio_in_ring(void) { return ring_in; }
uint32_t audio_in_ring_bytes(void) { return sizeof(ring_in); }
void audio_card_plug(const audio_card_t* c, const char* n) { if (!n[0]) fail("a card without a name"); card = c; }
void audio_card_unplug(const audio_card_t* c) { if (card == c) card = NULL; }
void audio_in_plug(const audio_in_t* c, const char* n) { if (!n[0]) fail("a microphone without a name"); mic = c; }
void audio_in_unplug(const audio_in_t* c) { if (mic == c) mic = NULL; }

static blockdev_t disks[8];
blockdev_t* blockdev_register(const char* model, lba_t sectors, uint32_t ss, int (*rd)(blockdev_t*, lba_t, uint32_t, void*),
                              int (*wr)(blockdev_t*, lba_t, uint32_t, const void*), void* priv) {
    (void)strlen(model);
    for (int i = 0; i < 8; i++)
        if (!disks[i].used) {
            blockdev_t b = { .used = 1, .present = 1, .sectors = sectors, .sector_size = ss, .read = rd, .write = wr, .priv = priv };
            disks[i] = b;
            return &disks[i];
        }
    return NULL;
}
void io_lock(iowait_t* w) { if (w->busy) fail("a drive's lock taken twice"); w->busy = 1; }
void io_unlock(iowait_t* w) { w->busy = 0; }
void blockdev_unregister(blockdev_t* b) { b->present = 0; b->used = 0; }
static struct { int used; int (*read)(void*, uint32_t, uint32_t, void*); void* ctx; } cds[4];
int disk_cd_add(const char* model, const char* driver, int (*rd)(void*, uint32_t, uint32_t, void*), void* ctx) {
    (void)strlen(model); (void)strlen(driver);
    for (int i = 0; i < 4; i++) if (!cds[i].used) { cds[i].used = 1; cds[i].read = rd; cds[i].ctx = ctx; return i + 1; }
    return 0;
}
void disk_cd_remove(int cd) { if (cd < 0 || cd > 4) fail("a CD drive that is none"); if (cd) cds[cd - 1].used = 0; }

static netdev_t* nets[16];
void net_register_device(netdev_t* nd) {
    for (int i = 0; i < 16; i++) if (!nets[i]) { nets[i] = nd; nd->present = 1; return; }
    nd->present = 0;
}
void net_unregister_device(netdev_t* nd) {
    nd->present = 0;
    for (int i = 0; i < 16; i++) if (nets[i] == nd) nets[i] = NULL;
}
void net_irq_notify(void) {}
static volatile uint8_t sink;
static void touch(const uint8_t* p, uint32_t n) { uint8_t x = 0; for (uint32_t i = 0; i < n; i++) x ^= p[i]; sink = x; }
void net_rx(netdev_t* nd, const uint8_t* f, uint32_t n) {
    if (!nd->present) fail("a frame from an adapter that is gone");
    if (n > ETH_FRAME_MAX || n < 14) fail("a frame of an impossible length");
    touch(f, n);
    frames_in++;
}

/* ── the models: good devices ── */
typedef struct { uint8_t b[2048]; int n; } blob_t;
typedef struct {
    const char *name, *driver;              /* (driver: who has to take it while it is good; NULL: nobody need) */
    uint16_t vid, pid, bcd;
    uint8_t cls;
    int speed;
    blob_t cfg, rep[2];
} model_t;
static model_t models[24];
static int nmodels;

static void puts_(blob_t* o, const uint8_t* p, int n) { if (o->n + n > (int)sizeof(o->b)) fail("the model is too long"); memcpy(o->b + o->n, p, (size_t)n); o->n += n; }
#define PUT(o, ...) do { static const uint8_t b_[] = { __VA_ARGS__ }; puts_(o, b_, sizeof(b_)); } while (0)

static model_t* model(const char* name, const char* driver, uint16_t vid, uint16_t pid, uint8_t cls, int speed, int ifaces) {
    model_t* m = &models[nmodels++];
    m->name = name; m->driver = driver; m->vid = vid; m->pid = pid; m->cls = cls; m->speed = speed; m->bcd = 0x0100;
    PUT(&m->cfg, 9, 2, 0, 0, 1, 1, 0, 0x80, 50);
    m->cfg.b[4] = (uint8_t)ifaces;
    return m;
}
static void hid(model_t* m, int iface, int sub, int proto, int ep, int mps) {
    int l = m->rep[iface].n;
    uint8_t b[] = { 9, 4, (uint8_t)iface, 0, 1, 3, (uint8_t)sub, (uint8_t)proto, 0, 9, 0x21, 0x11, 1, 0, 1, 0x22, (uint8_t)l, (uint8_t)(l >> 8),
                    7, 5, (uint8_t)ep, 3, (uint8_t)mps, 0, 10 };
    puts_(&m->cfg, b, sizeof(b));
}
static void finish(model_t* m) { m->cfg.b[2] = (uint8_t)m->cfg.n; m->cfg.b[3] = (uint8_t)(m->cfg.n >> 8); }

static void make_models(void) {
    model_t* m = model("keyboard and mouse", "usbhid", 0x046d, 0xc31c, 0, USB_SPEED_LOW, 2);
    PUT(&m->rep[0], 5, 1, 9, 6, 0xA1, 1, 5, 7, 0x19, 0xE0, 0x29, 0xE7, 0x15, 0, 0x25, 1, 0x75, 1, 0x95, 8, 0x81, 2, 0x95, 1, 0x75, 8, 0x81, 1,
        0x95, 6, 0x75, 8, 0x15, 0, 0x25, 0x65, 0x19, 0, 0x29, 0x65, 0x81, 0, 0xC0);
    PUT(&m->rep[1], 5, 1, 9, 2, 0xA1, 1, 9, 1, 0xA1, 0, 5, 9, 0x19, 1, 0x29, 3, 0x15, 0, 0x25, 1, 0x95, 3, 0x75, 1, 0x81, 2, 0x95, 1, 0x75, 5, 0x81, 3,
        5, 1, 9, 0x30, 9, 0x31, 9, 0x38, 0x15, 0x81, 0x25, 0x7F, 0x75, 8, 0x95, 3, 0x81, 6, 0xC0, 0xC0);
    hid(m, 0, 1, 1, 0x81, 8); hid(m, 1, 1, 2, 0x82, 4);

    m = model("tablet", "usbhid", 0x0627, 0x0001, 0, USB_SPEED_FULL, 1);
    PUT(&m->rep[0], 5, 1, 9, 2, 0xA1, 1, 9, 1, 0xA1, 0, 5, 9, 0x19, 1, 0x29, 3, 0x15, 0, 0x25, 1, 0x95, 3, 0x75, 1, 0x81, 2, 0x95, 1, 0x75, 5, 0x81, 1,
        5, 1, 9, 0x30, 9, 0x31, 0x15, 0, 0x26, 0xFF, 0x7F, 0x35, 0, 0x46, 0xFF, 0x7F, 0x75, 16, 0x95, 2, 0x81, 2, 5, 1, 9, 0x38, 0x15, 0x81, 0x25, 0x7F, 0x35, 0, 0x45, 0,
        0x75, 8, 0x95, 1, 0x81, 6, 0xC0, 0xC0);
    hid(m, 0, 0, 0, 0x81, 8);

    m = model("touchscreen", "usbhid", 0x0eef, 0x0001, 0, USB_SPEED_FULL, 1);
    PUT(&m->rep[0], 5, 0x0D, 9, 4, 0xA1, 1, 0x85, 1);
    for (int i = 0; i < 10; i++)
        PUT(&m->rep[0], 5, 0x0D, 9, 0x22, 0xA1, 2, 9, 0x42, 0x15, 0, 0x25, 1, 0x75, 1, 0x95, 1, 0x81, 2, 0x95, 7, 0x81, 3, 9, 0x51, 0x25, 15, 0x75, 8, 0x95, 1, 0x81, 2,
            5, 1, 9, 0x30, 0x26, 0xFF, 0x7F, 0x46, 0x34, 8, 0x55, 14, 0x65, 0x11, 0x75, 16, 0x81, 2, 9, 0x31, 0x81, 2, 0xC0);
    PUT(&m->rep[0], 5, 0x0D, 9, 0x54, 0x25, 10, 0x75, 8, 0x95, 1, 0x81, 2, 0x85, 2, 9, 0x55, 0xB1, 2, 0x85, 3, 9, 0x52, 0xB1, 2, 0xC0);
    hid(m, 0, 0, 0, 0x81, 64);

    m = model("game controller", "usbhid", 0x0079, 0x0006, 0, USB_SPEED_FULL, 1);
    PUT(&m->rep[0], 5, 1, 9, 5, 0xA1, 1, 0x15, 0, 0x26, 0xFF, 0, 0x75, 8, 0x95, 4, 9, 0x30, 9, 0x31, 9, 0x32, 9, 0x35, 0x81, 2, 9, 0x39, 0x25, 7, 0x75, 4, 0x95, 1, 0x81, 2,
        5, 9, 0x19, 1, 0x29, 12, 0x25, 1, 0x75, 1, 0x95, 12, 0x81, 2, 0xC0);
    hid(m, 0, 0, 0, 0x81, 8);

    m = model("Xbox 360 controller", "xpad", 0x045e, 0x028e, 0xFF, USB_SPEED_FULL, 1);
    PUT(&m->cfg, 9, 4, 0, 0, 2, 0xFF, 0x5D, 1, 0, 7, 5, 0x81, 3, 32, 0, 4, 7, 5, 1, 3, 32, 0, 8);
    m = model("Xbox One controller", "xpad", 0x045e, 0x02ea, 0xFF, USB_SPEED_FULL, 1);
    PUT(&m->cfg, 9, 4, 0, 0, 2, 0xFF, 0x47, 0xD0, 0, 7, 5, 0x82, 3, 64, 0, 4, 7, 5, 2, 3, 64, 0, 4);

    for (int mj = 0; mj < 2; mj++) {
        m = model(mj ? "MJPEG webcam" : "webcam with a microphone", "uvc", 0x046d, 0x0825, 0xEF, USB_SPEED_HIGH, 4);
        PUT(&m->cfg, 9, 4, 0, 0, 0, 0x0E, 1, 0, 0, 13, 0x24, 1, 0x10, 1, 13, 0, 0, 0x6C, 0xDC, 2, 1, 1, 9, 4, 1, 0, 0, 0x0E, 2, 0, 0);
        if (!mj)
            PUT(&m->cfg, 27, 0x24, 4, 1, 2, 'Y', 'U', 'Y', '2', 0, 0, 0x10, 0, 0x80, 0, 0, 0xAA, 0, 0x38, 0x9B, 0x71, 16, 1, 0, 0, 0, 0,
                30, 0x24, 5, 1, 0, 160, 0, 120, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0x96, 0, 0, 0x15, 0x16, 5, 0, 1, 0x15, 0x16, 5, 0,
                30, 0x24, 5, 2, 0, 0, 5, 0xC0, 3, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0x60, 9, 0, 0x15, 0x16, 5, 0, 1, 0x15, 0x16, 5, 0);
        else
            PUT(&m->cfg, 11, 0x24, 6, 1, 1, 1, 1, 0, 0, 0, 0,
                30, 0x24, 7, 1, 0, 0x40, 1, 0xF0, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 2, 0, 0x15, 0x16, 5, 0, 1, 0x15, 0x16, 5, 0);
        PUT(&m->cfg, 9, 4, 1, 1, 1, 0x0E, 2, 0, 0, 7, 5, 0x81, 5, 0, 4, 1, 9, 4, 1, 2, 1, 0x0E, 2, 0, 0, 7, 5, 0x81, 5, 0, 0x14, 1,
            9, 4, 2, 0, 0, 1, 1, 0, 0, 8, 0x24, 6, 5, 1, 1, 3, 0, 9, 4, 3, 0, 0, 1, 2, 0, 0, 9, 4, 3, 1, 1, 1, 2, 0, 0,
            11, 0x24, 2, 1, 1, 2, 16, 1, 0x80, 0x3E, 0, 9, 5, 0x84, 5, 64, 0, 4, 0, 0, 7, 0x25, 1, 1, 0, 0, 0);
    }

    m = model("headset", "uaudio", 0x0d8c, 0x0014, 0, USB_SPEED_FULL, 3);
    PUT(&m->cfg, 9, 4, 0, 0, 0, 1, 1, 0, 0, 10, 0x24, 6, 2, 1, 1, 3, 0, 0, 0, 9, 4, 1, 0, 0, 1, 2, 0, 0, 9, 4, 1, 1, 1, 1, 2, 0, 0,
        11, 0x24, 2, 1, 2, 2, 16, 1, 0x80, 0xBB, 0, 9, 5, 1, 9, 200, 0, 1, 0, 0, 7, 0x25, 1, 1, 0, 0, 0,
        9, 4, 2, 0, 0, 1, 2, 0, 0, 9, 4, 2, 1, 1, 1, 2, 0, 0, 14, 0x24, 2, 1, 1, 2, 16, 2, 0x44, 0xAC, 0, 0x80, 0x3E, 0, 9, 5, 0x82, 5, 100, 0, 1, 0, 0, 7, 0x25, 1, 1, 0, 0, 0);

    m = model("USB stick", "usb-storage", 0x0781, 0x5567, 0, USB_SPEED_HIGH, 1);
    PUT(&m->cfg, 9, 4, 0, 0, 2, 8, 6, 0x50, 0, 7, 5, 0x81, 2, 0, 2, 0, 7, 5, 2, 2, 0, 2, 0);
    m = model("card reader", "usb-storage", 0x058f, 0x6366, 0, USB_SPEED_HIGH, 1);
    PUT(&m->cfg, 9, 4, 0, 0, 2, 8, 6, 0x50, 0, 7, 5, 0x81, 2, 0, 2, 0, 7, 5, 2, 2, 0, 2, 0);
    m = model("DVD drive", "usb-storage", 0x0e8d, 0x1887, 0, USB_SPEED_HIGH, 1);
    PUT(&m->cfg, 9, 4, 0, 0, 2, 8, 2, 0x50, 0, 7, 5, 0x81, 2, 0, 2, 0, 7, 5, 2, 2, 0, 2, 0);
    m = model("hub", "usb-hub", 0x05e3, 0x0608, 9, USB_SPEED_HIGH, 1);
    PUT(&m->cfg, 9, 4, 0, 0, 1, 9, 0, 0, 0, 7, 5, 0x81, 3, 1, 0, 12);
    m = model("phone", "adb", 0x18d1, 0x4ee7, 0, USB_SPEED_HIGH, 1);
    PUT(&m->cfg, 9, 4, 0, 0, 2, 0xFF, 0x42, 1, 0, 7, 5, 0x81, 2, 0, 2, 0, 7, 5, 1, 2, 0, 2, 0);
    m = model("phone's bootloader", "adb", 0x18d1, 0x4ee0, 0, USB_SPEED_HIGH, 1);
    PUT(&m->cfg, 9, 4, 0, 0, 2, 0xFF, 0x42, 3, 0, 7, 5, 0x81, 2, 0, 2, 0, 7, 5, 1, 2, 0, 2, 0);

    m = model("ECM adapter", "cdc_ecm", 0x0525, 0xa4a2, 2, USB_SPEED_HIGH, 2);
    PUT(&m->cfg, 9, 4, 0, 0, 1, 2, 6, 0, 0, 5, 0x24, 0, 0x10, 1, 5, 0x24, 6, 0, 1, 13, 0x24, 15, 4, 0, 0, 0, 0, 0xEA, 5, 0, 0, 0, 7, 5, 0x83, 3, 8, 0, 8,
        9, 4, 1, 0, 0, 10, 0, 0, 0, 9, 4, 1, 1, 2, 10, 0, 0, 0, 7, 5, 0x81, 2, 0, 2, 0, 7, 5, 2, 2, 0, 2, 0);
    m = model("NCM adapter", "cdc_ncm", 0x0525, 0xa4a1, 2, USB_SPEED_HIGH, 2);
    PUT(&m->cfg, 9, 4, 0, 0, 1, 2, 13, 0, 0, 5, 0x24, 0, 0x10, 1, 5, 0x24, 6, 0, 1, 13, 0x24, 15, 4, 0, 0, 0, 0, 0xEA, 5, 0, 0, 0, 6, 0x24, 26, 0, 1, 0, 7, 5, 0x83, 3, 16, 0, 8,
        9, 4, 1, 0, 0, 10, 0, 1, 0, 9, 4, 1, 1, 2, 10, 0, 1, 0, 7, 5, 0x81, 2, 0, 2, 0, 7, 5, 2, 2, 0, 2, 0);
    static const uint16_t VENDOR[5][3] = { { 0x0bda, 0x8152, 0x2000 }, { 0x0bda, 0x8153, 0x3000 }, { 0x0bda, 0x8156, 0x3100 }, { 0x0b95, 0x1790, 0x0100 }, { 0x0b95, 0x1790, 0x0200 } };
    for (int i = 0; i < 5; i++) {
        m = model("adapter of its maker's own kind", NULL, VENDOR[i][0], VENDOR[i][1], 0, USB_SPEED_HIGH, 1);
        m->bcd = VENDOR[i][2];
        PUT(&m->cfg, 9, 4, 0, 0, 3, 0xFF, 0xFF, 0, 0, 7, 5, 0x81, 2, 0, 2, 0, 7, 5, 2, 2, 0, 2, 0, 7, 5, 0x83, 3, 8, 0, 8);
    }
    for (int i = 0; i < nmodels; i++) finish(&models[i]);
}

/* ── a device plugged in, and the controller ── */
typedef struct {
    const model_t* m;
    usb_device_t* d;
    int spoil;                              /* 0: good; more: more lies */
    int is_child, depth;
    uint8_t open[32];
    uint8_t probe[48];                      /* webcam */
    int fid, sent;
    uint8_t cdb[16];                        /* stick */
    int phase, dir_in, lun, refused;
    int cards, sense[4];                    /* card reader: which slots have a card (bits), what each last said */
    int blunt;                              /* ... asked why, every slot but the first says there is no such drive (QEMU's) */
    uint32_t dlen, tag;
    uint8_t* regs;                          /* (adapters: what was written is read back) */
    int port_on[16];
} toy_t;

#define NDEV 24
static toy_t* devs[NDEV];
typedef struct { usb_xfer_t* x; toy_t* v; uint32_t due; int never; } pend_t;
static pend_t pend[1024];
static int npend;
static usb_hc_t hc;

static void spoil(uint8_t* b, int* n, int how) {
    if (!how || R(9) >= (uint32_t)how || !*n) return;
    for (int k = 1 + (int)R((uint32_t)how * 2); k > 0; k--) {
        uint8_t* p = &b[R((uint32_t)*n)];
        switch (R(6)) {
        case 0: *p = 0; break;
        case 1: *p = 0xFF; break;
        case 2: *p = (uint8_t)(*p + 1); break;
        case 3: *p = (uint8_t)(*p - 1); break;
        case 4: *p ^= (uint8_t)(1u << R(8)); break;
        default: *p = (uint8_t)R(256);
        }
    }
    if (!R(10)) *n = (int)R((uint32_t)*n + 1);
}

static int text(uint8_t* r, const char* s) {
    int n = 2;
    for (; *s; s++) { r[n++] = (uint8_t)*s; r[n++] = 0; }
    r[0] = (uint8_t)n; r[1] = 3;
    return n;
}

static int answer(toy_t* v, const usb_setup_t* s, uint8_t* r) {
    const model_t* m = v->m;
    int type = s->wValue >> 8, idx = s->wValue & 255;
    if (s->bmRequestType == 0x80 && s->bRequest == USB_REQ_GET_DESCRIPTOR) {
        if (type == USB_DT_DEVICE) {
            usb_device_desc_t dd = { 18, 1, 0x0200, m->cls, 0, 0, (uint8_t)(m->speed == USB_SPEED_LOW ? 8 : 64), m->vid, m->pid, m->bcd, 1, 2, 3, 1 };
            memcpy(r, &dd, 18);
            return 18;
        }
        if (type == USB_DT_CONFIG) {
            memcpy(r, m->cfg.b, (size_t)m->cfg.n);
            int n = m->cfg.n;
            if (v->spoil && !R(12)) {                       /* cut short, and it says so */
                n = 9 + (int)R((uint32_t)n - 8);
                r[2] = (uint8_t)n; r[3] = (uint8_t)(n >> 8);
            }
            if (v->spoil && !R(6) && s->wLength > 9) { r[2] = (uint8_t)R(256); r[3] = (uint8_t)R(256); }      /* now it says it is longer */
            return n;
        }
        if (type == USB_DT_STRING) {
            if (!idx) { r[0] = 4; r[1] = 3; r[2] = 9; r[3] = 4; return 4; }
            return text(r, idx == 1 ? "Banana" : idx == 2 ? m->name : idx == 4 ? "02AABBCCDDEE" : "0123456789ABCDEF");
        }
        return -1;
    }
    if (s->bmRequestType == 0x81 && s->bRequest == USB_REQ_GET_DESCRIPTOR && type == 0x22 && s->wIndex < 2) {
        memcpy(r, m->rep[s->wIndex].b, (size_t)m->rep[s->wIndex].n);
        return m->rep[s->wIndex].n;
    }
    if (s->bmRequestType == 0xA0 && type == 0x29) { static const uint8_t h[9] = { 9, 0x29, 4, 0, 0, 10, 0, 0, 0xFF }; memcpy(r, h, 9); return 9; }
    if (s->bmRequestType == 0xA3 && s->bRequest == USB_REQ_GET_STATUS) {
        int p = s->wIndex & 15, on = v->port_on[p];
        uint32_t st = 1u << 8 | (on ? 1u : 0) | (on > 1 ? 2u | 1u << 20 : 0) | (on == 1 ? 1u << 16 : 0);
        if (v->spoil && !R(8)) st ^= 1u << R(21);
        memcpy(r, &st, 4);
        return 4;
    }
    if (s->bmRequestType == 0xA1 && s->bRequest == 0xFE && !strcmp(m->name, "card reader")) { r[0] = 2; return 1; }
    if (s->bmRequestType == 0xA1 && s->bRequest == 0x81) {  /* webcam: GET_CUR */
        memcpy(r, v->probe, 48);
        r[22] = 0x20; r[23] = 3; r[24] = r[25] = 0;
        return s->wLength;
    }
    if (s->bmRequestType == 0xA1 && s->bRequest == 0x80) {  /* NCM: its parameters */
        static const uint8_t p[28] = { 28, 0, 1, 0, 0, 0x40, 0, 0, 4, 0, 0, 0, 4, 0, 0, 0, 0, 0x40, 0, 0, 4, 0, 0, 0, 4, 0, 0, 0 };
        memcpy(r, p, 28);
        return 28;
    }
    if (v->regs) {                                          /* a register: what was written, now and then anything */
        memcpy(r, v->regs + (s->wValue ^ (s->wIndex & 0xFF) << 4), s->wLength);
        if (R(3)) r[0] = (uint8_t)random_u32();
        if (!R(4)) for (int i = 0; i < s->wLength; i++) r[i] = (uint8_t)random_u32();
        return s->wLength;
    }
    for (int i = 0; i < s->wLength; i++) r[i] = R(3) ? 0 : (uint8_t)random_u32();
    return s->wLength;
}

static int hc_control(usb_device_t* d, const usb_setup_t* s, void* data, uint32_t timeout) {
    static uint8_t r[65536 + 64];
    toy_t* v = (toy_t*)d->hcpriv;
    told++;
    if (!d->present) fail("a request to a device that is gone");
    if (s->wLength && !data) fail("no memory for the answer");
    if (s->wLength > 4096) return -1;                       /* (as the controllers' drivers) */
    if (v->spoil && !R(60)) { clock_ms += timeout; return -1; }
    if (v->spoil && !R(25)) return -1;
    if (!(s->bmRequestType & 0x80)) {
        touch(data, s->wLength);
        if (s->bmRequestType == 0x21 && s->bRequest == 1 && s->wLength <= 48) memcpy(v->probe, data, s->wLength);
        if (v->regs && s->wLength) memcpy(v->regs + (s->wValue ^ (s->wIndex & 0xFF) << 4), data, s->wLength);
        if (s->bmRequestType == 0x23 && s->bRequest == USB_REQ_SET_FEATURE && s->wValue == 4 && v->port_on[s->wIndex & 15]) v->port_on[s->wIndex & 15] = 2;
        return s->wLength;
    }
    int n = answer(v, s, r);
    if (n < 0) return -1;
    spoil(r, &n, v->spoil);
    if (v->spoil && !R(20)) n = s->wLength;
    if (n > s->wLength) n = s->wLength;
    uint8_t* real = malloc(s->wLength ? s->wLength : 1);
    memcpy(real, r, (size_t)n);
    if (s->wLength) ((uint8_t*)data)[0] = ((uint8_t*)data)[s->wLength - 1] = 0;             /* (is there room for all of it?) */
    memcpy(data, real, (size_t)n);
    free(real);
    return n;
}

static int hc_mps(usb_device_t* d, uint16_t mps) {
    (void)d;
    if (mps != 8 && mps != 16 && mps != 32 && mps != 64 && mps != 512) fail("requests in packets of an impossible size");
    return 0;
}

static int epi(uint8_t ep) { return (ep & 15) * 2 + (ep >> 7); }

static int hc_open(usb_device_t* d, const usb_ep_desc_t* ep) {
    toy_t* v = (toy_t*)d->hcpriv;
    if (!(ep->bEndpointAddress & 15)) fail("endpoint 0 opened: it is the controller's own");
    if (!d->present) fail("an endpoint opened of a device that is gone");
    if (v->spoil && !R(30)) return -1;
    v->open[epi(ep->bEndpointAddress)] = 1;
    return 0;
}

/* what an endpoint says */
static uint32_t says(toy_t* v, usb_xfer_t* x, int* status) {
    uint8_t* b = x->buf;
    uint32_t n = x->len;
    const char* drv = v->d->driver ? v->d->driver->name : v->m->driver ? v->m->driver : "";
    *status = USB_XFER_OK;
    if (v->spoil && !R(40)) { *status = R(2) ? USB_XFER_STALL : USB_XFER_ERROR; return 0; }
    if (!n) return 0;
    int reader = !strcmp(v->m->name, "card reader"), slot = v->lun & 3;
    if (!strcmp(drv, "usb-storage") || !strcmp(v->m->name, "USB stick") || reader) {
        if (v->phase == 1 && v->dir_in && v->dlen) {
            v->phase = 2;
            memset(b, 0, n);
            if (n > v->dlen) n = v->dlen;
            uint32_t ss = !strcmp(v->m->name, "DVD drive") ? 2048 : 512;
            if (v->cdb[0] == 0x12 && ss == 2048) { b[0] = 5; b[1] = 0x80; }
            if (v->cdb[0] == 0x12 && reader) { b[0] = slot > 2 ? 0x7F : 0; b[1] = 0x80; }
            if (v->cdb[0] == 0x03 && reader && n >= 14) { int say = v->blunt && slot ? 0x525 : v->sense[slot]; b[2] = (uint8_t)(say >> 8); b[12] = (uint8_t)say; v->sense[slot] = 0; }
            if (v->cdb[0] == 0x12 && n >= 36) memcpy(b + 8, "Banana  Stick           ", 24);
            else if (v->cdb[0] == 0x25 && n >= 8) { b[2] = 0x10; b[6] = 2; }
            else if (v->cdb[0] == 0x28) for (uint32_t i = 0; i < n; i++) b[i] = (uint8_t)(v->cdb[5] + i / ss + (uint32_t)slot * 100);
        } else {
            v->phase = 0;
            if (n > 13) n = 13;
            static const uint8_t ok[4] = { 'U', 'S', 'B', 'S' };
            memset(b, 0, n);
            if (n == 13) { memcpy(b, ok, 4); memcpy(b + 4, &v->tag, 4); b[12] = (uint8_t)v->refused; if (v->spoil && !R(6)) b[12] = (uint8_t)R(3); if (v->spoil && !R(20)) b[4]++; }
        }
    } else if (v->m->cls == 0xEF && x->ep == 0x81) {        /* a picture in packets */
        b[0] = 2; b[1] = (uint8_t)(0x80 | v->fid);
        for (uint32_t i = 2; i < n; i++) b[i] = (uint8_t)(v->sent + (int)i);
        if (!v->sent && n > 4) { b[2] = 0xFF; b[3] = 0xD8; }
        int left = 160 * 120 * 2 - v->sent;
        if ((int)n - 2 >= left) { n = (uint32_t)left + 2; b[1] |= 2; v->fid ^= 1; v->sent = 0; }
        else v->sent += (int)n - 2;
    } else if (!strcmp(v->m->name, "NCM adapter") && x->ep == 0x81 && n >= 256) {
        static const uint8_t h[28] = { 'N', 'C', 'M', 'H', 12, 0, 0, 0, 128, 0, 12, 0, 'N', 'C', 'M', '0', 16, 0, 0, 0, 32, 0, 80, 0, 0, 0, 0, 0 };
        memset(b, 7, 256); memcpy(b, h, 28);
        n = 128;
        if (!v->spoil || R(2)) goto bytes;
    } else if (!strcmp(v->m->name, "NCM adapter") && x->ep == 0x83 && n >= 8) {
        static const uint8_t h[8] = { 0xA1, 0, 1, 0, 0, 0, 0, 0 };
        memcpy(b, h, 8);
        n = 8;
    } else {
        for (uint32_t i = 0; i < n; i++) b[i] = (uint8_t)random_u32();
        if (R(3)) for (uint32_t i = 0; i < n && i < 8; i++) b[i] = (uint8_t)R(i ? 3 : 4);
        if (R(3)) n = 1 + R(n);
    }
    { int k = (int)n; spoil(b, &k, v->spoil); n = (uint32_t)k; }
bytes:
    return n;
}

static void take_command(toy_t* v, const uint8_t* b, uint32_t n) {
    if (n == 31 && !memcmp(b, "USBC", 4)) {
        memcpy(&v->tag, b + 4, 4); memcpy(&v->dlen, b + 8, 4); memcpy(v->cdb, b + 15, 16);
        v->dir_in = b[12] >> 7; v->phase = 1;
        v->lun = b[13] & 15; v->refused = 0;
        if (!strcmp(v->m->name, "card reader") && v->cdb[0] != 0x12 && v->cdb[0] != 0x03) {
            int s = v->lun & 3;
            if (!(v->cards >> s & 1)) { v->sense[s] = 0x23A; v->refused = 1; }
            else if (v->sense[s] == 0x23A) v->sense[s] = 0;
            else if (v->sense[s]) v->refused = 1;
        }
    }
}

static void finish_one(int i) {
    pend_t p = pend[i];
    pend[i] = pend[--npend];
    usb_xfer_t* x = p.x;
    int status = USB_XFER_OK;
    uint32_t n = 0;
    if (x->ep & 0x80) n = says(p.v, x, &status);
    else {
        touch(x->buf, x->len);
        take_command(p.v, x->buf, x->len);
        if (p.v->spoil && !R(40)) status = USB_XFER_STALL; else n = x->len;
    }
    x->actual = n;
    x->status = status;
    told++;
}

static void hc_events(usb_hc_t* h) {
    (void)h;
    for (int i = 0; i < npend; i++)
        if (!pend[i].never && (int32_t)(clock_ms - pend[i].due) >= 0) { finish_one(i); i--; }
}
static void hc_poll(usb_hc_t* h) { hc_events(h); }

static int hc_submit(usb_xfer_t* x) {
    toy_t* v = (toy_t*)x->dev->hcpriv;
    if (!v->open[epi(x->ep)]) fail("a transfer on an endpoint that is not open");
    if (x->len && !x->buf) fail("a transfer without memory");
    if (x->len > 65536) fail("a transfer that is too long");
    for (int i = 0; i < npend; i++) if (pend[i].x == x) fail("a transfer given to the controller twice");
    if (npend == 1024) { x->status = USB_XFER_ERROR; return -1; }
    if (x->len) { x->buf[0] = x->buf[0]; x->buf[x->len - 1] = x->buf[x->len - 1]; }
    pend_t p = { x, v, clock_ms + R(3), 0 };
    if (v->spoil && !R(60)) { p.due = clock_ms + 4000 + R(9000); late_ones++; }
    if (v->spoil && !R(200)) p.never = 1;
    pend[npend++] = p;
    return 0;
}

static toy_t* dev_new(const model_t* m, int lies, int depth) {
    int i = 0;
    while (i < NDEV && devs[i]) i++;
    if (i == NDEV) return NULL;
    toy_t* v = calloc(1, sizeof(toy_t));
    v->m = m; v->spoil = lies; v->depth = depth;
    if (!m->driver) v->regs = calloc(1, 65536 + 4096 + 4096);
    return devs[i] = v;
}
static void dev_free(toy_t* v) {
    for (int i = 0; i < NDEV; i++) if (devs[i] == v) devs[i] = NULL;
    for (int i = 0; i < npend; i++)
        if (pend[i].v == v) { pend[i].x->status = USB_XFER_GONE; pend[i--] = pend[--npend]; }
    free(v->regs);
    free(v);
}

static usb_device_t* hc_attach_child(usb_hc_t* h, usb_device_t* hub, int port, int speed) {
    toy_t* up = (toy_t*)hub->hcpriv;
    const model_t* m = &models[R((uint32_t)nmodels)];
    toy_t* v = dev_new(m, up->spoil, up->depth + 1);
    if (!v) return NULL;
    v->is_child = 1;
    v->d = NULL;
    usb_device_t guess = { 0 };
    v->d = &guess;                                          /* (until it has one: who reads its driver) */
    usb_device_t* d = usb_new_child(h, hub, port, speed, 3, 64, v);
    if (!d) { dev_free(v); return NULL; }
    v->d = d;
    return d;
}
static void hc_detach_child(usb_device_t* d) { dev_free((toy_t*)d->hcpriv); }

static const usb_hc_ops_t ops = { .control = hc_control, .set_ep0_mps = hc_mps, .open_endpoint = hc_open, .submit = hc_submit, .poll = hc_poll,
                                  .attach_child = hc_attach_child, .detach_child = hc_detach_child, .events = hc_events };

/* the timer interrupt */
static int in_tick, cam_open;
static void ticks(void) {
    if (in_tick) return;
    in_tick = 1;
    if (card && card->tick) { card->tick(); sounds++; }
    if (mic && mic->tick) mic->tick();
    uvc_tick();
    hc_events(&hc);
    in_tick = 0;
}

/* ── plugged in, pulled out, used ── */
static unsigned long bound[64], tried[64];

static toy_t* plug(const model_t* m, int lies) {
    static usb_device_t none;
    toy_t* v = dev_new(m, lies, 0);
    if (!v) return NULL;
    doing = m->name;
    v->d = &none;
    for (int p = 1; p <= 4; p++) v->port_on[p] = R(3) != 0;
    usb_device_t* d = usb_new_device(&hc, 1 + (int)R(8), m->speed, 2, m->speed == USB_SPEED_LOW ? 8 : 64, v);
    tried[m - models]++;
    if (!d) { dev_free(v); return NULL; }
    v->d = d;
    if (d->driver) bound[m - models]++;
    return v;
}

static void pull(toy_t* v) {
    usb_device_t* d = v->d;
    d->present = 0;
    for (int i = 0; i < npend; i++)
        if (pend[i].v == v) { pend[i].x->status = USB_XFER_GONE; pend[i--] = pend[--npend]; }
    usb_device_gone(d);
    dev_free(v);
}

static int streams;
static void use(void) {
    uint8_t small[1600];
    switch (R(20)) {
    case 0: if (card) { card->start(); } break;
    case 1: if (card) { card->position(); card->stop(); } break;
    case 2: if (mic && !streams) { if (!mic->start()) streams = 1; } break;
    case 3: if (mic && streams) { mic->position(); mic->stop(); } streams = 0; break;
    case 4: case 5: { int w, h; if (cam_open < 3 && !camera_open(&w, &h)) { if (w < 1 || h < 1) fail("a picture of no size"); cam_open++; } break; }
    case 6: if (cam_open) { camera_close(); cam_open--; } break;
    case 7: case 8: {
        uint32_t cap = camera_frame_bytes(), seq = R(2);
        if (cap > 64u << 20) fail("a picture too big");
        uint8_t* b = malloc(cap ? cap : 1);
        camera_frame_t fi;
        if (camera_frame(b, cap, &fi, R(4) ? &seq : NULL) == 1) { if (fi.bytes > cap) fail("more of a picture than there is room for"); touch(b, fi.bytes); pictures++; }
        free(b);
        break;
    }
    case 9: case 10:
        for (int i = 0; i < 4; i++) if (cds[i].used && R(2)) {
            uint32_t n = 1 + R(40);
            uint8_t* b = malloc(n * 2048);
            cds[i].read(cds[i].ctx, R(1u << 20), n, b);
            free(b);
        }
        for (int i = 0; i < NDEV; i++) if (devs[i] && !strcmp(devs[i]->m->name, "card reader") && R(2)) {
            int s = (int)R(3);
            devs[i]->cards ^= 1 << s;
            devs[i]->sense[s] = 0x628;
            if (!R(4)) devs[i]->blunt ^= 1;
        }
        for (int i = 0; i < 8; i++) if (disks[i].used && R(2)) {
            uint32_t n = 1 + R(140);
            uint8_t* b = malloc(n * 512);
            if (R(3)) disks[i].read(&disks[i], R(2048), n, b);
            else { memset(b, 5, n * 512); disks[i].write(&disks[i], R(2048), n, b); }
            free(b);
        }
        break;
    case 11: case 12:
        for (int i = 0; i < 16; i++) if (nets[i] && R(2)) {
            uint32_t n = 14 + R(1501);
            uint8_t* f = malloc(n);
            memset(f, 9, n);
            if (nets[i]->present) { nets[i]->send(nets[i], f, n); if (nets[i]) nets[i]->link_up(nets[i]); }
            free(f);
            if (nets[i]) nets[i]->poll(nets[i]);
        }
        break;
    case 13: case 14: {
        int h = adbdev_open(R(2) ? ADBDEV_ADB : ADBDEV_FASTBOOT, NULL), c = h < 0 ? -1 : adbdev_claim(h);
        adbdev_info_t all[4];
        adbdev_list(all, 4);
        uint32_t n = R(1600);
        uint8_t* b = calloc(1, n ? n : 1);
        if (adbdev_of(c) >= 0) { if (R(2)) adbdev_write(h, b, n); adbdev_ready(h); adbdev_read(h, b, n, R(3) * 500); }
        if (c >= 0) adbdev_release(c);
        free(b);
        break;
    }
    case 15: {
        int cap = 200 + (int)R(4000);
        char* b = malloc((size_t)cap);
        usb_print(b, cap);
        if ((int)strlen(b) >= cap) fail("lsusb's text has no end");
        textbuf_t t = { b, 0, cap };
        camera_print(&t); adbdev_print(&t);
        free(b);
        for (int i = -1; i <= USB_MAX_DEVICES; i++) { usb_info_t o; if (usb_info(i, &o)) touch((const uint8_t*)o.product, (uint32_t)strlen(o.product)); }
        gamepad_t g;
        gamepad_get((int)R(4), &g);
        break;
    }
    default:
        (void)small;
        clock_ms += R(300);
        usb_poll();
    }
}

static void plug_ports(void) {
    for (int i = 0; i < NDEV; i++) if (devs[i] && devs[i]->m->cls == 9 && !R(4)) {
        int p = 1 + (int)R(4);
        devs[i]->port_on[p] = devs[i]->port_on[p] ? 0 : devs[i]->depth < 3;
    }
}

static void all_out(void) {
    for (int i = 0; i < NDEV; i++) if (devs[i] && !devs[i]->is_child) { pull(devs[i]); i = -1; }
    while (cam_open) { camera_close(); cam_open--; }
    streams = 0;
    for (int i = 0; i < USB_MAX_DEVICES; i++) if (g_devs[i].used) fail("a device that is out still has its place");
    for (int i = 0; i < NDEV; i++) if (devs[i]) fail("a device that is out is still there");
    if (npend) fail("transfers of devices that are out");
    if (card || mic) fail("sound of a device that is out");
    for (int i = 0; i < 8; i++) if (disks[i].used) fail("the drive of a stick that is out");
    for (int i = 0; i < 4; i++) if (cds[i].used) fail("the CD drive is out, and still read");
    for (int i = 0; i < 16; i++) if (nets[i]) fail("the network of an adapter that is out");
}

/* good devices work */
static void good(const model_t* m) {
    unsigned long k = keys, mv = moves, fr = frames_in;
    toy_t* v = plug(m, 0);
    if (!v) fail("a good device is refused");
    if (m->driver && (!v->d->driver || strcmp(v->d->driver->name, m->driver))) { fprintf(stderr, "%s: taken by %s\n", m->name, v->d->driver ? v->d->driver->name : "nobody"); fail("a good device has not its driver"); }
    if (strcmp(v->d->product, m->name)) fail("its name is not read");
    for (int i = 0; i < 400; i++) { clock_ms += 10; usb_poll(); }
    if (!strcmp(m->name, "keyboard and mouse") && (keys == k || moves == mv)) fail("no keys, or no moves");
    if (!strcmp(m->name, "tablet") && moves == mv) fail("no moves");
    if (!strcmp(m->name, "touchscreen") && moves == mv) fail("no touches");
    if (!strcmp(m->name, "card reader")) {
        uint8_t* b = malloc(200 * 512);
        #define WAIT for (int i = 0; i < 500; i++) { clock_ms += 10; usb_poll(); }
        for (v->blunt = 0; v->blunt < 2; v->blunt++) {
        if (disks[0].used) fail("an empty reader has a drive");
        v->cards = 2; v->sense[1] = 0x628;
        WAIT
        if (!disks[0].used || disks[1].used || disks[0].read(&disks[0], 3, 200, b) || b[0] != 103 || b[512] != 104) fail("the card put in the second slot is not read");
        v->cards = 3; v->sense[0] = 0x628;
        WAIT
        if (!disks[1].used || disks[1].read(&disks[1], 3, 200, b) || b[0] != 3) fail("the card put in the first slot too is not read");
        if (disks[0].read(&disks[0], 3, 200, b) || b[0] != 103) fail("the other one is not read any more");
        v->sense[1] = 0x628;                                /* another card, too fast to be seen empty */
        if (!disks[0].read(&disks[0], 3, 200, b)) fail("another card is read as the one that was there");
        WAIT
        if (!disks[0].used || disks[0].read(&disks[0], 3, 200, b) || b[0] != 103) fail("the other card is not read");
        v->cards = 1;
        WAIT
        if (disks[0].used || !disks[1].used) fail("the card that was taken out is still there, or the other one is not");
        v->cards = 0;                                       /* and one that somebody goes on reading */
        for (int i = 0; i < 20 && disks[1].used; i++) { disks[1].read(&disks[1], 0, 1, b); for (int k = 0; k < 30; k++) { clock_ms += 10; usb_poll(); } }
        if (disks[1].used) fail("a card that is read all the time is not seen to go");
        v->cards = 2; v->sense[1] = 0x628;                  /* (the second slot's the same) */
        WAIT
        if (!disks[0].used) fail("the card put in again is not there");
        v->cards = 0;
        for (int i = 0; i < 20 && disks[0].used; i++) { disks[0].read(&disks[0], 0, 1, b); for (int k = 0; k < 30; k++) { clock_ms += 10; usb_poll(); } }
        if (disks[0].used) fail("the second slot's card, read all the time, is not seen to go");
        WAIT
        }
        free(b);
    } else if (!strcmp(m->name, "DVD drive")) {
        uint8_t* b = malloc(200 * 2048);
        if (disks[0].used || !cds[0].used || cds[0].read(cds[0].ctx, 16, 200, b)) fail("the DVD drive is not read");
        if (b[0] != 16 || b[2047] != 16 || b[2048] != 17) fail("the DVD's sectors are wrong");
        free(b);
    } else if (!strcmp(m->driver ? m->driver : "", "usb-storage")) {
        uint8_t* b = malloc(200 * 512);
        if (!disks[0].used || disks[0].sectors != 0x1001 || disks[0].read(&disks[0], 3, 200, b)) fail("the stick is not read");
        /* (the model says the first sector's number + the place in the transfer) */
        if (b[0] != 3 || b[512] != 4) fail("the stick's sectors are wrong");
        if (disks[0].write(&disks[0], 3, 200, b)) fail("the stick is not written");
        free(b);
    }
    if (!strcmp(m->driver ? m->driver : "", "cdc_ncm") || !strcmp(m->driver ? m->driver : "", "cdc_ecm")) {
        for (int i = 0; i < 30; i++) { clock_ms += 5; if (!nets[0]) fail("no network"); nets[0]->poll(nets[0]); }
        if (frames_in == fr) fail("no frames");
        uint8_t f[60] = { 0 };
        if (nets[0]->send(nets[0], f, 60)) fail("a frame is not sent");
    }
    if (!strcmp(m->driver ? m->driver : "", "uaudio")) {
        if (!card || !mic || card->start() || mic->start()) fail("the headset is silent");
        for (int i = 0; i < 300; i++) { clock_ms += 2; ticks(); }
        if (!card->position() || !mic->position()) fail("the headset stands still");
        card->stop(); mic->stop();
    }
    if (!strcmp(m->driver ? m->driver : "", "uvc")) {
        int w = 0, h = 0;
        if (camera_open(&w, &h)) fail("the webcam does not start");
        for (int i = 0; i < 1000; i++) { clock_ms += 2; ticks(); }
        uint32_t cap = camera_frame_bytes(), s1 = 0, s2 = 0;
        uint8_t *a = malloc(cap), *b = malloc(cap);
        camera_frame_t fa, fb;
        if (w == 160) {
            if (camera_frame(a, cap, &fa, &s1) != 1) fail("no picture");
            if (camera_frame(b, cap, &fb, &s2) != 1 || fa.bytes != fb.bytes || memcmp(a, b, fa.bytes)) fail("two readers of one picture get two");
        }
        camera_close();
        if (camera_open(&w, &h)) fail("the webcam does not start again");
        s1 = 0;
        if (camera_frame(a, cap, &fa, &s1) > 0) fail("a picture before the camera sent one");
        camera_close();
        free(a); free(b);
    }
    pull(v);
    all_out();
}

int main(int argc, char** argv) {
    uint32_t seed = argc > 1 ? (uint32_t)atoi(argv[1]) : 1, rounds = argc > 2 ? (uint32_t)atoi(argv[2]) : 2000;
    rng = seed * 2654435761u | 1;
    for (int i = 0; i < 8; i++) random_u32();
    make_models();
    hc.name = "model"; hc.ops = &ops; hc.ports = 8;
    memcpy(hc.desc, "a model", 8);
    usb_register_hc(&hc);
    g_usbd_pid = 7;
    for (int i = 0; i < nmodels; i++) good(&models[i]);
    for (uint32_t r = 0; r < rounds; r++) {
        alarm(20);
        int lies = 1 + (int)R(4), n = 1 + (int)R(3);
        for (int i = 0; i < n; i++) plug(&models[R((uint32_t)nmodels)], lies);
        for (int k = (int)R(120); k > 0; k--) {
            use();
            if (!R(8)) plug_ports();
            if (!R(40)) { int i = (int)R(NDEV); if (devs[i] && !devs[i]->is_child) pull(devs[i]); }
        }
        all_out();
    }
    printf("seed %u: %u rounds, %lu answers, %lu late; %lu keys, %lu moves, %lu frames, %lu pictures, %lu sounds: nothing wrong\n", seed, rounds, told, late_ones, keys, moves,
           frames_in, pictures, sounds);
    printf("  taken:");
    for (int i = 0; i < nmodels; i++) printf(" %s %lu/%lu%s", models[i].driver ? models[i].name : models[i].pid == 0x1790 ? (models[i].bcd == 0x100 ? "AX88179" : "AX88179A") : models[i].pid == 0x8152 ? "RTL8152" : models[i].pid == 0x8153 ? "RTL8153" : "RTL8156", bound[i], tried[i], i + 1 < nmodels ? "," : "\n");
    return 0;
}

/* SPDX-License-Identifier: GPL-3.0-or-later */
/* usb/xhci.c, usb/usbhub.c and usb/usbcore.c as they are in the kernel, on a controller and hubs
 * written from the specifications (xHCI 1.2; USB 2.0 chapter 11; USB 3.2 chapter 10), not from the
 * driver: what QEMU has no model of - high-speed hubs, whose translators carry the slower devices,
 * and SuperSpeed hubs. tools/test_xhci_sim.py compiles it, with rd() and wr() made this file's.
 *
 * The controller holds what it is told against the tree of hubs that is really there: the route,
 * the root port, the speed, the translator's hub and port, that a hub was declared one (and with
 * how many ports) before anything behind it gets an address, and that no address is given to a
 * device whose port was not reset. Devices come and go; no memory may be used up by that. */
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <sys/mman.h>
#define usb_dma_alloc usb_dma_alloc_core              /* (memory: this file's) */
#include "../../usb/usbcore.c"
#undef usb_dma_alloc

int irq_install(int l, void (*f)(void)) { (void)l; (void)f; return 0; }
int msi_install(const pci_dev_t* p, void (*f)(void), const char* n) { (void)p; (void)f; (void)n; return 0; }

/* ── what the kernel gives ── */
static uint32_t clock_ms = 1000;
static int usbd_pid = 7;
static const char* doing = "start";
static char last_log[20][200];
static int nlog, loud;
static void run(void);
static void fail(const char* f, ...) {
    va_list a;
    va_start(a, f);
    fprintf(stderr, "FAIL (%s): ", doing);
    vfprintf(stderr, f, a);
    fprintf(stderr, "\n");
    for (int i = nlog > 20 ? nlog - 20 : 0; i < nlog; i++) fprintf(stderr, "  | %s", last_log[i % 20]);
    exit(1);
}
#define HOLD(x, ...) do { if (!(x)) fail(__VA_ARGS__); } while (0)

/* (everything a controller gets is below 4 GiB) */
static uint8_t* low;
static uint32_t low_at, low_end, heap;
void* kmalloc(size_t n) { heap++; return malloc(n ? n : 1); }
void* kzalloc(size_t n) { heap++; return calloc(1, n ? n : 1); }
void kfree(void* p) { if (p) heap--; free(p); }
void* usb_dma_alloc(uint32_t n) {
    n = (n + 4095) & ~4095u;
    if (low_at + n > low_end) fail("no memory left: it is used up by devices that come and go");
    void* p = low + low_at;
    low_at += n;
    return p;
}
void klog(const char* f, ...) {
    va_list a;
    va_start(a, f);
    vsnprintf(last_log[nlog++ % 20], sizeof(last_log[0]), f, a);
    va_end(a);
    if (loud) fputs(last_log[(nlog - 1) % 20], stdout);
}
void terminal_write(const char* s) { (void)s; }
void terminal_writeln(const char* s) { (void)s; }
uint32_t timer_ms(void) { static uint32_t n; if (!(++n & 31)) clock_ms++; return clock_ms; }
int task_current_pid(void) { return usbd_pid; }
void task_set_background(void) {}
void task_sleep_ms(uint32_t n) { clock_ms += n ? n : 1; run(); }
void timer_sleep_ms(uint32_t n) { task_sleep_ms(n); }
void timer_idle(void) { task_sleep_ms(1); }
int task_create(const char* n, void (*f)(void)) { (void)n; (void)f; return usbd_pid; }
void net_irq_notify(void) {}
uint32_t pci_read32(uint8_t b, uint8_t d, uint8_t f, uint8_t o) { (void)b; (void)d; (void)f; (void)o; return 0; }
void pci_write32(uint8_t b, uint8_t d, uint8_t f, uint8_t o, uint32_t v) { (void)b; (void)d; (void)f; (void)o; (void)v; }
void pci_enable_from(const pci_dev_t* p, const char* who) { (void)p; (void)who; }
int pci_scan(int (*cb)(const pci_dev_t* d, void* ctx), void* ctx) { (void)cb; (void)ctx; return 0; }
int ehci_init_controller(const pci_dev_t* p) { (void)p; return -1; }
int uhci_init_controller(const pci_dev_t* p) { (void)p; return -1; }
int ohci_init_controller(const pci_dev_t* p) { (void)p; return -1; }
void ehci_bios_handoff_early(const pci_dev_t* p) { (void)p; }

/* the only other driver: one that takes a device of class 255 and opens its endpoint */
static int taken, polled;
static int toy_probe(usb_device_t* d) { return d->desc.bDeviceClass == 255 ? 0 : -1; }
static int toy_attach(usb_device_t* d) {
    usb_ep_desc_t ep = { 7, 5, 0x81, 2, d->speed == USB_SPEED_SUPER ? 1024 : d->speed == USB_SPEED_HIGH ? 512 : 64, 0 };
    if (usb_open_endpoint(d, &ep) != 0) fail("an endpoint is not opened (%04x)", d->desc.idProduct);
    taken++;
    return 0;
}
static void toy_poll(usb_device_t* d) { (void)d; polled++; }
static void toy_detach(usb_device_t* d) { (void)d; taken--; }
static int no_probe(usb_device_t* d) { (void)d; return -1; }
#define NONE(n) const usb_driver_t n##_driver = { #n, no_probe, NULL, NULL, NULL }
NONE(r8152); NONE(r8153); NONE(mt7601u); NONE(rtl8188eu); NONE(rtl8811cu); NONE(ax88179); NONE(ax88179a); NONE(cdc_ncm);
NONE(cdc_ecm); NONE(hid); NONE(xpad); NONE(uaudio); NONE(uvc); NONE(usb_storage);
const usb_driver_t adb_driver = { "toy", toy_probe, toy_attach, toy_poll, toy_detach };

/* ── the devices that are really there ── */
#define PORTS 8                                       /* of the controller: 1-4 USB 2, 5-8 USB 3 */
typedef struct dev {
    int speed;                                        /* 1 full, 2 low, 3 high, 4 super (5: 10 Gbit/s) */
    int hub, think, pid;                              /* hub: its ports */
    struct dev *up, *on[16];
    int port;                                         /* where it is plugged in */
    int reset, addressed, configured, depth, slow;    /* slow: needs a warm reset before its link comes up */
    uint32_t st[16], ch[16];                          /* a hub's ports */
    int until[16], kind[16];                          /* a reset that ends then */
} dev_t_;
static dev_t_* root[PORTS + 1];
static uint8_t* regs;
static uint32_t ps[PORTS + 1];
static int version = 0x0110, ctx = 32;

static dev_t_* make(int speed, int hub, int think, int pid) {
    dev_t_* d = calloc(1, sizeof(*d));
    d->speed = speed; d->hub = hub; d->think = think; d->pid = pid; d->depth = -1;
    return d;
}
static void plug(dev_t_* up, int port, dev_t_* d) {
    d->up = up; d->port = port; d->reset = d->addressed = d->configured = 0;
    if (up) {
        up->on[port] = d;
        up->ch[port] |= 1;
        if (up->speed >= 4) { if (d->slow) up->st[port] = (up->st[port] & ~0x1E3u) | 6u << 5; else { up->st[port] = (up->st[port] & ~0x1E3u) | 3; d->reset = 1; } }
        else up->st[port] = (up->st[port] & ~0x602u) | 1 | (d->speed == 2 ? 0x200 : d->speed == 3 ? 0x400 : 0);
    } else {
        root[port] = d;
        ps[port] = (ps[port] & ~(0xFu << 10 | 2)) | 1 | 1u << 17 | (port > 4 ? 2u : 0) | (uint32_t)d->speed << 10;      /* (a USB 3 link is enabled by itself) */
        if (port > 4) d->reset = 1;
    }
}
static void forget(dev_t_* d) { for (int i = 1; i < 16; i++) if (d->on[i]) forget(d->on[i]); free(d); }
static void pull(dev_t_* d) {
    if (d->up) { d->up->on[d->port] = NULL; d->up->st[d->port] &= d->up->speed >= 4 ? ~0x1E3u : ~0x603u; if (d->up->speed >= 4) d->up->st[d->port] |= 5u << 5; d->up->ch[d->port] |= 1; }
    else { root[d->port] = NULL; ps[d->port] = (ps[d->port] & ~(0xFu << 10 | 3)) | 1u << 17; }
    forget(d);
}

/* ── the controller ── */
typedef struct { uint32_t lo, hi, status, control; } T;
typedef struct { dev_t_* d; int on; uint32_t out; uint32_t deq[32]; int cyc[32]; int hub; } slot_t;
static slot_t slots[65];
static uint32_t cmd_at, evt_n;
static int cmd_cyc, evt_cyc = 1, asleep;
static uint32_t* at(uint32_t a) { if (a < (uint32_t)(uintptr_t)low || a >= (uint32_t)(uintptr_t)low + low_end) fail("an address that is not memory: %08x", a); return (uint32_t*)(uintptr_t)a; }

uint32_t rd_sim(volatile uint8_t* b, uint32_t off) {
    uint32_t a = (uint32_t)((uintptr_t)b - (uintptr_t)regs) + off;
    HOLD(a < 65536, "a register that is none");
    if (a >= 0x80 + 0x400 && a < 0x80 + 0x400 + 16 * PORTS && !((a - 0x480) & 15)) { run(); return ps[(a - 0x480) / 16 + 1]; }
    return *(uint32_t*)(regs + a);
}
void wr_sim(volatile uint8_t* b, uint32_t off, uint32_t v) {
    uint32_t a = (uint32_t)((uintptr_t)b - (uintptr_t)regs) + off;
    if (a >= 0x480 && a < 0x480 + 16 * PORTS && !((a - 0x480) & 15)) {
        int p = (int)(a - 0x480) / 16 + 1;
        ps[p] &= ~(v & (0x7Fu << 17));                       /* change bits: written 1, cleared */
        if (v & 2) ps[p] &= ~2u;                             /* PED: written 1 disables the port */
        if (v & 1u << 4 && ps[p] & 1) { ps[p] |= 2 | 1u << 21; if (root[p]) { root[p]->reset = 1; root[p]->addressed = 0; } }
        return;
    }
    if (a == 0x80) {                                         /* USBCMD */
        if (v & 2) { v = 0; memset(slots, 0, sizeof(slots)); }
        *(uint32_t*)(regs + 0x84) = (v & 1) ? 0 : 1;
        asleep = !(v & 1);
    }
    if (a == 0x98 && v) { cmd_at = v & ~63u; cmd_cyc = v & 1; }
    *(uint32_t*)(regs + a) = v;
}

static void event(uint32_t lo, uint32_t status, uint32_t control) {
    uint32_t* erst = at(*(uint32_t*)(regs + 0x1000 + 0x30));
    T* e = (T*)at(erst[0]) + evt_n;
    e->lo = lo; e->hi = 0; e->status = status;
    e->control = control | (uint32_t)evt_cyc;
    if (++evt_n == erst[2]) { evt_n = 0; evt_cyc ^= 1; }
}
/* the next TRB of a ring, past its link; NULL if there is none yet */
static T* next(uint32_t* a, int* cyc) {
    T* t = (T*)at(*a);
    if ((int)(t->control & 1) != *cyc) return NULL;
    if ((t->control >> 10 & 63) == 6) { *a = t->lo & ~15u; if (t->control & 2) *cyc ^= 1; return next(a, cyc); }
    *a += 16;
    return t;
}

/* who is at this root port and route: 6.2.2 and 8.9 of USB 3.2 */
static dev_t_* find(uint32_t port, uint32_t route) {
    HOLD(port >= 1 && port <= PORTS, "root port %u", port);
    dev_t_* d = root[port];
    for (; d && route; route >>= 4) { HOLD(d->hub, "a route through what is no hub"); d = d->on[route & 15]; }
    return d;
}
static int slot_of(dev_t_* d) { for (int i = 1; i <= 64; i++) if (slots[i].on && slots[i].d == d) return i; return 0; }

static uint32_t address(int s, uint32_t in) {
    uint32_t* c = at(in); uint32_t* sc = c + ctx / 4; uint32_t* e0 = c + 2 * ctx / 4;
    HOLD(c[1] == 3 && !c[0], "Address Device: which contexts (%x %x)", c[0], c[1]);
    dev_t_* d = find(sc[1] >> 16 & 255, sc[0] & 0xFFFFF);
    HOLD(d, "Address Device: nothing is at root port %u, route %05x", sc[1] >> 16 & 255, sc[0] & 0xFFFFF);
    HOLD(d->reset, "Address Device: %04x was not reset", d->pid);
    HOLD((sc[0] >> 20 & 15) == (uint32_t)d->speed || (d->up && d->speed > 4 && (sc[0] >> 20 & 15) == 4), "%04x: speed %u", d->pid, sc[0] >> 20 & 15);
    HOLD(!(sc[0] >> 26 & 1) && sc[0] >> 27 == 1, "%04x: the slot context's first word %08x", d->pid, sc[0]);
    /* every hub above is known as one, with that port */
    for (dev_t_* u = d; u->up; u = u->up) {
        int h = slot_of(u->up);
        HOLD(h && u->up->configured, "%04x is behind %04x, which has no slot, or is not set up", d->pid, u->up->pid);
        uint32_t* o = at(slots[h].out);
        HOLD(o[0] >> 26 & 1, "%04x is behind %04x, which was not declared a hub", d->pid, u->up->pid);
        HOLD(o[1] >> 24 == (uint32_t)u->up->hub, "the hub %04x has %d ports, not %u", u->up->pid, u->up->hub, o[1] >> 24);
        HOLD(!(o[0] >> 25 & 1), "the hub %04x: several translators, which nobody asked it for", u->up->pid);
        HOLD((o[2] >> 16 & 3) == (u->up->speed == 3 ? (uint32_t)u->up->think : 0), "the hub %04x: its think time is %u", u->up->pid, o[2] >> 16 & 3);
    }
    /* the nearest high-speed hub translates for low and full speed */
    uint32_t tt = 0;
    if (d->speed < 3)
        for (dev_t_* u = d; u->up; u = u->up)
            if (u->up->speed == 3) { tt = (uint32_t)slot_of(u->up) | (uint32_t)u->port << 8; break; }
    HOLD((sc[2] & 0xFFFF) == tt, "%04x: the translator %04x, not %04x", d->pid, sc[2] & 0xFFFF, tt);
    HOLD((e0[1] >> 3 & 7) == 4 && e0[1] >> 16 == (d->speed >= 4 ? 512u : d->speed == 3 ? 64u : 8u), "%04x: its control endpoint %08x", d->pid, e0[1]);
    HOLD(!d->addressed, "%04x gets a second address", d->pid);
    d->addressed = 1;
    slots[s].d = d;
    slots[s].out = (uint32_t)((uint64_t*)at(*(uint32_t*)(regs + 0xB0)))[s];
    uint32_t* o = at(slots[s].out);
    for (int i = 0; i < ctx / 4; i++) HOLD(!o[i], "slot %d: its output context was not cleared", s);
    memcpy(o, sc, (size_t)ctx); memcpy(o + ctx / 4, e0, (size_t)ctx);
    o[3] = (uint32_t)s | 2u << 27;
    slots[s].deq[1] = e0[2] & ~15u; slots[s].cyc[1] = e0[2] & 1;
    return 1;
}

static uint32_t configure(int s, uint32_t in) {
    uint32_t* c = at(in); uint32_t* sc = c + ctx / 4; uint32_t* o = at(slots[s].out);
    HOLD(slots[s].d, "Configure Endpoint: slot %d has no address", s);
    HOLD(c[1] & 1, "Configure Endpoint: without the slot context");
    HOLD((sc[0] ^ o[0]) % (1u << 24) == 0 && (sc[1] & 0xFF0000) == (o[1] & 0xFF0000) && (sc[2] & 0xFFFF) == (o[2] & 0xFFFF), "slot %d: its route, port or translator changed", s);
    uint32_t last = 1;
    for (uint32_t i = 2; i < 32; i++) {
        uint32_t* e = c + (i + 1) * (uint32_t)ctx / 4;
        if (!(c[1] >> i & 1)) { if (slots[s].deq[i]) last = i; continue; }
        HOLD(e[2] & ~15u, "endpoint %u: no ring", i);
        slots[s].deq[i] = e[2] & ~15u; slots[s].cyc[i] = e[2] & 1;
        memcpy(o + i * (uint32_t)ctx / 4, e, (size_t)ctx);
        last = i;
    }
    HOLD(sc[0] >> 27 >= last, "slot %d: %u context entries, and endpoint %u is there", s, sc[0] >> 27, last);
    o[0] = sc[0]; o[1] = sc[1]; o[2] = sc[2];
    return 1;
}

static void commands(void) {
    for (T* t; cmd_at && (t = next(&cmd_at, &cmd_cyc)); ) {
        uint32_t type = t->control >> 10 & 63, code = 1;
        int s = (int)(t->control >> 24);
        if (type == 9) { for (s = 1; s <= 64 && slots[s].on; s++) ; if (s > 64) { s = 0; code = 9; } else { memset(&slots[s], 0, sizeof(slots[s])); slots[s].on = 1; } }
        else {
            HOLD(s >= 1 && s <= 64 && slots[s].on, "command %u on slot %d, which is not enabled", type, s);
            if (type == 10) memset(&slots[s], 0, sizeof(slots[s]));
            else if (type == 11) code = address(s, t->lo);
            else if (type == 12) code = configure(s, t->lo);
            else if (type == 13) { uint32_t* c = at(t->lo); HOLD(c[1] == 2 || (version <= 0x95 && c[1] == 1), "Evaluate Context: %x", c[1]); if (c[1] == 1) configure(s, t->lo); else memcpy(at(slots[s].out) + ctx / 4, c + 2 * ctx / 4, (size_t)ctx); }
            else if (type == 14 || type == 16) { uint32_t i = t->control >> 16 & 31; if (type == 16) { slots[s].deq[i] = t->lo & ~15u; slots[s].cyc[i] = t->lo & 1; } }
            else fail("command %u", type);
        }
        event((uint32_t)(uintptr_t)t, code << 24, 33u << 10 | (uint32_t)s << 24);
    }
}

/* ── the devices' answers: bytes, or -1 to refuse ── */
static int hub_answer(dev_t_* d, const uint8_t* s, uint8_t* out) {
    int req = s[1], val = s[2] | s[3] << 8, port = s[4], len = s[6] | s[7] << 8, super = d->speed >= 4;
    if (s[0] == 0xA0 && req == 6) {
        HOLD(val == (super ? 0x2A00 : 0x2900), "the hub %04x is asked for descriptor %04x", d->pid, val);
        uint8_t h[12] = { (uint8_t)(super ? 12 : 9), (uint8_t)(super ? 0x2A : 0x29), (uint8_t)d->hub, (uint8_t)(super ? 0 : d->think << 5), 0, 50, 0 };
        int n = h[0] < len ? h[0] : len;
        memcpy(out, h, (size_t)n);
        return n;
    }
    if (s[0] == 0x20 && req == 12) {
        int depth = 0;
        for (dev_t_* u = d->up; u; u = u->up) depth++;
        HOLD(super && d->configured && val == depth, "the hub %04x is told the depth %d; it is %d", d->pid, val, depth);
        d->depth = val;
        return 0;
    }
    HOLD(port >= 1 && port <= d->hub, "the hub %04x: port %d of %d", d->pid, port, d->hub);
    HOLD(!super || d->depth >= 0, "the SuperSpeed hub %04x was not told its depth", d->pid);
    if (s[0] == 0xA3 && req == 0) {
        if (d->until[port] && (int)clock_ms >= d->until[port]) {
            dev_t_* c = d->on[port];
            int warm = d->kind[port] == 28;
            d->until[port] = 0;
            d->st[port] &= ~0x10u;
            d->ch[port] |= warm ? 0x20 | 0x10 : 0x10;
            if (c && (!c->slow || warm)) { c->slow = 0; c->reset = 1; c->addressed = c->configured = 0; d->st[port] = (d->st[port] & (super ? ~0x1E0u : ~0u)) | 3; if (warm) d->ch[port] |= 0x40; }
        }
        out[0] = (uint8_t)d->st[port]; out[1] = (uint8_t)(d->st[port] >> 8); out[2] = (uint8_t)d->ch[port]; out[3] = (uint8_t)(d->ch[port] >> 8);
        return 4;
    }
    HOLD(s[0] == 0x23 && (req == 1 || req == 3), "the hub %04x: request %02x %02x", d->pid, s[0], req);
    if (req == 3) {
        if (val == 8) { d->st[port] |= super ? 0x200 : 0x100; return 0; }
        HOLD(val == 4 || (super && val == 28), "the hub %04x: feature %d set", d->pid, val);
        HOLD(d->st[port] & (super ? 0x200 : 0x100), "the hub %04x: port %d reset without power", d->pid, port);
        d->st[port] |= 0x10;
        d->kind[port] = val;
        d->until[port] = (int)clock_ms + (val == 28 ? 110 : 15);
        return 0;
    }
    int bit = val == 16 ? 0 : val == 17 ? 1 : val == 18 ? 2 : val == 19 ? 3 : val == 20 ? 4 : val == 29 ? 5 : val == 25 ? 6 : val == 26 ? 7 : -1;
    HOLD(bit >= 0 && (super ? bit != 1 && bit != 2 : bit < 5), "the hub %04x: feature %d cleared, which it does not have", d->pid, val);
    d->ch[port] &= ~(1u << bit);
    return 0;
}

static int answer(dev_t_* d, const uint8_t* s, uint8_t* out) {
    int len = s[6] | s[7] << 8, n = -1;
    uint8_t b[32] = { 0 };
    if (d->hub && (s[0] & 0x60) == 0x20) return hub_answer(d, s, out);
    if (s[0] == 0x80 && s[1] == 6 && s[3] == 1) {
        uint8_t dd[18] = { 18, 1, 0, (uint8_t)(d->speed >= 4 ? 3 : 2), (uint8_t)(d->hub ? 9 : 255), 0, (uint8_t)(d->hub && d->speed == 3), (uint8_t)(d->speed >= 4 ? 9 : d->speed == 2 ? 8 : 64),
                           0x34, 0x12, (uint8_t)d->pid, (uint8_t)(d->pid >> 8), 0, 1, 0, 0, 0, 1 };
        memcpy(b, dd, n = 18);
    } else if (s[0] == 0x80 && s[1] == 6 && s[3] == 2) {
        uint8_t cd[25] = { 9, 2, 25, 0, 1, 1, 0, 0x80, 50, 9, 4, 0, 0, 1, (uint8_t)(d->hub ? 9 : 255), 0, 0, 0, 7, 5, 0x81, (uint8_t)(d->hub ? 3 : 2), 64, 0, 12 };
        memcpy(b, cd, n = 25);
    } else if (s[0] == 0 && s[1] == 9) { d->configured = 1; return 0; }
    else if (s[0] == 2 && s[1] == 1) return 0;
    if (n < 0) return -1;
    if (n > len) n = len;
    memcpy(out, b, (size_t)n);
    return n;
}

static void control(int s) {
    slot_t* x = &slots[s];
    dev_t_* d = x->d;
    while (d && x->deq[1]) {
        uint32_t a = x->deq[1];
        int cyc = x->cyc[1];
        T *t = next(&x->deq[1], &x->cyc[1]), *data = NULL, *st;
        if (!t) return;
        HOLD((t->control >> 10 & 63) == 2 && t->control & 0x40, "slot %d: a control transfer that begins with %08x", s, t->control);
        uint8_t set[8];
        memcpy(set, &t->lo, 8);
        int len = set[6] | set[7] << 8, in = set[0] >> 7;
        HOLD((t->control >> 16 & 3) == (!len ? 0u : in ? 3u : 2u), "slot %d: the transfer type of its setup", s);
        if (len && !(data = next(&x->deq[1], &x->cyc[1]))) { x->deq[1] = a; x->cyc[1] = cyc; return; }
        if (!(st = next(&x->deq[1], &x->cyc[1]))) { x->deq[1] = a; x->cyc[1] = cyc; return; }
        HOLD((st->control >> 10 & 63) == 4, "slot %d: no status stage", s);
        /* (pulled out in the meantime: it does not answer) */
        if (find(at(x->out)[1] >> 16 & 255, at(x->out)[0] & 0xFFFFF) != d) { event((uint32_t)(uintptr_t)t, 4u << 24, 32u << 10 | 1u << 16 | (uint32_t)s << 24); return; }
        HOLD(d->addressed, "a request to %04x, which was reset since it had an address", d->pid);
        int n = answer(d, set, data ? (uint8_t*)at(data->lo) : NULL);
        if (n < 0) { event((uint32_t)(uintptr_t)(data ? data : st), 6u << 24, 32u << 10 | 1u << 16 | (uint32_t)s << 24); return; }
        if (data && n < len) event((uint32_t)(uintptr_t)data, 13u << 24 | (uint32_t)(len - n), 32u << 10 | 1u << 16 | (uint32_t)s << 24);
        event((uint32_t)(uintptr_t)st, 1u << 24, 32u << 10 | 1u << 16 | (uint32_t)s << 24);
    }
}
static void run(void) {
    static int in;
    if (in || asleep || !regs) return;
    in = 1;
    commands();
    for (int s = 1; s <= 64; s++) if (slots[s].on) control(s);
    in = 0;
}

int xhci_init_controller(const pci_dev_t* pd);
uintptr_t pci_bar(const pci_dev_t* p, int i, int* io) { (void)p; (void)i; *io = 0; return (uintptr_t)regs; }

static void settle(int ms) { for (uint32_t end = clock_ms + (uint32_t)ms; (int32_t)(clock_ms - end) < 0; ) { usb_poll(); task_sleep_ms(5); } }
static int there(const dev_t_* d, int pid) {
    if (!d) return 0;
    int n = d->pid == pid && d->addressed && d->configured;
    for (int i = 1; i < 16; i++) n += there(d->on[i], pid);
    return n;
}
static void works(int pid) { int n = 0; for (int i = 1; i <= PORTS; i++) n += there(root[i], pid); if (n != 1) fail("the device %04x does not work", pid); }

int main(int argc, char** argv) {
    version = argc > 1 ? (int)strtol(argv[1], NULL, 16) : 0x110;
    ctx = argc > 2 ? atoi(argv[2]) : 32;
    loud = argc > 3;
    low_end = 24u << 20;
    low = mmap((void*)0x40000000, low_end, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    uint8_t* r = mmap((void*)0x50000000, 65536, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (low == MAP_FAILED || r == MAP_FAILED) { perror("mmap"); return 1; }
    low_at = 4096;
    *(uint32_t*)(r + 0x00) = 0x80 | (uint32_t)version << 16;
    *(uint32_t*)(r + 0x04) = 64 | 1 << 8 | PORTS << 24;
    *(uint32_t*)(r + 0x08) = 2u << 27;                       /* (two scratchpad buffers) */
    *(uint32_t*)(r + 0x10) = ctx == 64 ? 4 : 0;
    *(uint32_t*)(r + 0x14) = 0x2000;
    *(uint32_t*)(r + 0x18) = 0x1000;
    for (int i = 1; i <= PORTS; i++) ps[i] = 1u << 9;
    regs = r;
    pci_dev_t pd = { 0 };
    pd.vendor = 0x1b36;

    /* a desk: a high-speed hub with a mouse (low speed), a full-speed device, a stick, and behind it
     * another hub of each kind; a USB 3 dock, whose SuperSpeed half has a hub behind it */
    dev_t_ *h1 = make(3, 4, 2, 0x100), *h2 = make(3, 7, 1, 0x200), *h3 = make(1, 4, 0, 0x300), *s1 = make(4, 4, 0, 0x500), *s2 = make(4, 2, 0, 0x600);
    doing = "what is plugged in at the start";
    plug(NULL, 1, h1);
    plug(h1, 1, make(2, 0, 0, 0x101)); plug(h1, 2, make(1, 0, 0, 0x102)); plug(h1, 3, h2);
    plug(h2, 1, make(3, 0, 0, 0x201)); plug(h2, 7, make(2, 0, 0, 0x207)); plug(h2, 3, h3);
    plug(h3, 4, make(1, 0, 0, 0x304));
    plug(NULL, 2, make(1, 0, 0, 0x002));
    plug(NULL, 5, s1);
    plug(s1, 1, make(4, 0, 0, 0x501)); plug(s1, 3, s2);
    dev_t_* slow = make(4, 0, 0, 0x602);
    slow->slow = 1;                                          /* (its link only comes up after a warm reset) */
    plug(s2, 2, slow);
    plug(NULL, 6, make(5, 0, 0, 0x006));                     /* 10 Gbit/s */

    HOLD(xhci_init_controller(&pd) == 0, "the controller does not start");
    g_usbd_pid = usbd_pid;                                   /* (this is the usbd task) */
    usb_rescan();
    settle(6000);
    for (const int* p = (const int[]){ 0x002, 0x101, 0x102, 0x201, 0x207, 0x304, 0x501, 0x602, 0x006, 0 }; *p; p++) works(*p);
    HOLD(taken == 9 && polled, "%d of 9 devices have their driver", taken);
    printf("nine devices behind five hubs (xHCI %x.%02x, contexts of %d bytes): each has its place\n", version >> 8, version & 255, ctx);

    /* more than five hubs in a row: refused, and nothing breaks */
    doing = "six hubs in a row";
    dev_t_* u = NULL; dev_t_* first = NULL;
    for (int i = 0; i < 6; i++) { dev_t_* n = make(3, 4, 0, 0x700 + i); plug(u, u ? 2 : 3, n); if (!first) first = n; u = n; }
    plug(u, 1, make(1, 0, 0, 0x7FF));
    settle(6000);
    HOLD(!there(root[3], 0x7FF), "a device behind six hubs");
    pull(first);
    settle(1000);

    doing = "devices come and go";
    uint32_t used = 0, had = 0;
    for (int i = 0; i < 150; i++) {
        if (i == 20) { used = low_at; had = heap; }
        dev_t_* d = make(1 + i % 3, 0, 0, 0x180);
        if (i % 10 == 9) { pull(h2); settle(300); h2 = make(3, 7, 1, 0x200); plug(h1, 3, h2); plug(h2, 1, make(3, 0, 0, 0x201)); plug(h2, 7, make(2, 0, 0, 0x207)); }
        plug(h1, 4, d);
        settle(i % 10 == 9 ? 2500 : 700);
        works(0x180);
        if (i % 10 == 9) { works(0x207); works(0x201); }
        pull(d);
        settle(300);
    }
    HOLD(low_at - used < 200000, "150 devices came and went, and %u KB of memory with them", (low_at - used) / 1024);
    HOLD(heap <= had + 8, "150 devices came and went, and %u pieces of memory are left behind", heap - had);
    HOLD(taken == 8, "%d of 8 devices have their driver at the end", taken);
    printf("150 devices came and went: %u KB more in use\n", (low_at - used) / 1024);
    return 0;
}

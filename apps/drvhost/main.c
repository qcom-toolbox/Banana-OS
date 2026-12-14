/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The driver host: a Driver Kit driver module (driver-sdk/) in ring 3.
 *
 * The kernel starts one per installed driver (drivers/drvhost.c) with the
 * driver file and its name. The host has the kernel load the driver's
 * image into its own memory, gives it the Driver Kit's table - each entry
 * a call of the host's that asks the kernel (drv_call: banana_drvhost.h)
 * - and runs its banana_driver_main. Then it serves the kernel's calls
 * into the driver (a display's set_mode, a network card's send...) with
 * its worker threads, and runs the driver's interrupt handlers and tasks
 * on threads of their own. Drivers built for the ring-0 table run here
 * unchanged: the table and its rules are the same. */
#include <banana.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "banana_driver.h"
#include <banana_drvhost.h>

#define DC(op, a, b, c, d, e) __banana->drv_call((op), (long)(a), (long)(b), (long)(c), (long)(d), (long)(e))

/* ── the Driver Kit's table ──────────────────────────────────────── */
static void h_vlog(const char* fmt, __builtin_va_list ap) {
    char buf[240];
    vsnprintf(buf, sizeof(buf), fmt, ap);
    DC(DH_LOG, buf, 0, 0, 0, 0);
}
static void h_log(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    h_vlog(fmt, ap);
    va_end(ap);
}
static int h_pci_get(int index, bdrv_pci_t* out) { return (int)DC(DH_PCI_GET, index, out, 0, 0, 0); }
static uint32_t h_pci_read(const bdrv_pci_t* d, int off, int width) { return (uint32_t)DC(DH_PCI_READ, d, off, width, 0, 0); }
static void h_pci_write(const bdrv_pci_t* d, int off, int width, uint32_t v) { DC(DH_PCI_WRITE, d, off, width, v, 0); }
static uint64_t h_pci_bar(const bdrv_pci_t* d, int bar, int* is_io) {
    int io = 0;
    uint64_t r = (uint64_t)DC(DH_PCI_BAR, d, bar, &io, 0, 0);
    if (is_io) *is_io = io;
    return r;
}
static void h_pci_enable(const bdrv_pci_t* d) { DC(DH_PCI_ENABLE, d, 0, 0, 0, 0); }
static uint32_t h_port_in(uint16_t port, int width) { return (uint32_t)DC(DH_PORT_IN, port, width, 0, 0, 0); }
static void h_port_out(uint16_t port, int width, uint32_t v) { DC(DH_PORT_OUT, port, width, v, 0, 0); }
static void* h_mmio_map(uint64_t phys, uint64_t size) { return (void*)DC(DH_MMIO_MAP, phys, size, 0, 0, 0); }
static void* h_alloc(unsigned long size) { return calloc(1, size ? size : 1); }
static void h_free(void* p) { free(p); }
static void* h_alloc_dma(unsigned long size, unsigned long align, uint64_t* phys) {
    uint64_t pa = 0;
    void* p = (void*)DC(DH_DMA_ALLOC, size, align, &pa, 0, 0);
    if (p && phys) *phys = pa;
    return p;
}
static uint32_t h_ticks(void) { return __banana->ticks_ms(); }
static void h_delay_us(uint32_t us) {
    unsigned long long t0 = 0, t = 0;
    if (__banana->uptime_ns(&t0) != 0) { __banana->sleep_ms(us / 1000 + 1); return; }
    do __banana->uptime_ns(&t); while (t - t0 < (unsigned long long)us * 1000ull);
}
static void h_sleep_ms(uint32_t ms) { __banana->sleep_ms(ms); }

/* interrupts: a thread per line runs the driver's handlers of it */
#define LINES 4
#define PER_LINE 4
static struct { int line; struct { void (*fn)(void*); void* ctx; } h[PER_LINE]; int n; pthread_t t; } g_lines[LINES];
static int g_nlines;
static pthread_mutex_t g_irq_lock = PTHREAD_MUTEX_INITIALIZER;
static void* irq_thread(void* arg) {
    int k = (int)(long)arg;
    for (;;) {
        long r = DC(DH_IRQ_WAIT, g_lines[k].line, 0, 0, 0, 0);
        if (r < 0) break;
        if (r == 0) continue;
        pthread_mutex_lock(&g_irq_lock);
        int n = g_lines[k].n;
        pthread_mutex_unlock(&g_irq_lock);
        for (int i = 0; i < n; i++) g_lines[k].h[i].fn(g_lines[k].h[i].ctx);
        DC(DH_IRQ_DONE, g_lines[k].line, 0, 0, 0, 0);
    }
    return NULL;
}
static int h_irq_install(int line, void (*fn)(void*), void* ctx) {
    if (!fn) return -1;
    pthread_mutex_lock(&g_irq_lock);
    int k = -1;
    for (int i = 0; i < g_nlines; i++) if (g_lines[i].line == line) k = i;
    if (k < 0) {
        if (g_nlines == LINES || DC(DH_IRQ_INSTALL, line, 0, 0, 0, 0) != 0) { pthread_mutex_unlock(&g_irq_lock); return -1; }
        k = g_nlines++;
        g_lines[k].line = line;
        g_lines[k].n = 0;
    }
    if (g_lines[k].n == PER_LINE) { pthread_mutex_unlock(&g_irq_lock); return -1; }
    g_lines[k].h[g_lines[k].n].fn = fn;
    g_lines[k].h[g_lines[k].n].ctx = ctx;
    int first = g_lines[k].n++ == 0;
    pthread_mutex_unlock(&g_irq_lock);
    if (first && pthread_create(&g_lines[k].t, NULL, irq_thread, (void*)(long)k) != 0) return -1;
    return 0;
}

/* the driver's tasks: threads */
typedef struct { void (*fn)(void*); void* arg; } task_t;
static void* task_thread(void* p) {
    task_t t = *(task_t*)p;
    free(p);
    t.fn(t.arg);
    for (;;) __banana->sleep_ms(1000);          /* (as in the kernel: a task that returns just stays) */
    return NULL;
}
static int h_task_create(const char* name, void (*fn)(void*), void* arg) {
    (void)name;
    if (!fn) return -1;
    task_t* t = malloc(sizeof(*t));
    if (!t) return -1;
    t->fn = fn; t->arg = arg;
    pthread_t th;
    if (pthread_create(&th, NULL, task_thread, t) != 0) { free(t); return -1; }
    pthread_detach(th);
    return 0;
}

/* PCI drivers: the host offers the driver the functions that match (the
 * kernel decides which it may have), the probe runs here */
static int matches(const bdrv_pci_id_t* id, const bdrv_pci_t* d) {
    return (id->vendor == 0xFFFF || id->vendor == d->vendor) && (id->device == 0xFFFF || id->device == d->device) &&
           (id->class_code == 0xFF || id->class_code == d->class_code) && (id->subclass == 0xFF || id->subclass == d->subclass);
}
static int h_register_pci_driver(const bdrv_pci_driver_t* drv) {
    if (!drv || !drv->probe || !drv->ids || drv->nids <= 0) return -1;
    if (DC(DH_PCI_IDS, drv->ids, drv->nids, 0, 0, 0) != 0) return -1;
    int bound = 0;
    bdrv_pci_t d;
    for (int i = 0; h_pci_get(i, &d) == 0; i++) {
        int want = 0;
        for (int k = 0; k < drv->nids; k++) if (matches(&drv->ids[k], &d)) want = 1;
        if (!want || DC(DH_PCI_OFFER, &d, 0, 0, 0, 0) != 0) continue;
        int r = drv->probe(&d);
        DC(DH_PCI_PROBED, &d, r, drv->name, 0, 0);
        if (r == 0) bound++;
    }
    return bound;
}
static int h_register_display(bdrv_display_t* d, const bdrv_pci_t* dev) { return (int)DC(DH_REG_DISPLAY, d, dev, 0, 0, 0); }

/* ── the extensions (banana_driver_ext.h): each a kernel call ──────── */
static long ext(int op, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5, uint64_t a6) {
    uint64_t a[8] = { a0, a1, a2, a3, a4, a5, a6, 0 };
    return DC(DH_EXT, op, a, 0, 0, 0);
}
#define P(x) ((uint64_t)(uintptr_t)(x))
static bdrv_handle_t x_net_add(const bdrv_net_device_t* d) { return (bdrv_handle_t)ext(DHX_NET_ADD, P(d), 0, 0, 0, 0, 0, 0); }
static void x_net_remove(bdrv_handle_t h) { ext(DHX_NET_REMOVE, h, 0, 0, 0, 0, 0, 0); }
static int x_net_rx(bdrv_handle_t h, const void* f, uint32_t n) { return (int)ext(DHX_NET_RX, h, P(f), n, 0, 0, 0, 0); }
static bdrv_handle_t x_wifi_add(const bdrv_wifi_radio_t* d) { return (bdrv_handle_t)ext(DHX_WIFI_ADD, P(d), 0, 0, 0, 0, 0, 0); }
static void x_wifi_remove(bdrv_handle_t h) { ext(DHX_WIFI_REMOVE, h, 0, 0, 0, 0, 0, 0); }
static int x_wifi_rx(bdrv_handle_t h, const uint8_t* f, uint32_t n, int rssi) { return (int)ext(DHX_WIFI_RX, h, P(f), n, (uint64_t)(int64_t)rssi, 0, 0, 0); }
static int x_usb_add(const bdrv_usb_driver_t* d) { return (int)ext(DHX_USB_ADD, P(d), 0, 0, 0, 0, 0, 0); }
static int x_usb_info(bdrv_handle_t h, bdrv_usb_info_t* o) { return (int)ext(DHX_USB_INFO, h, P(o), 0, 0, 0, 0, 0); }
static int x_usb_config(bdrv_handle_t h, unsigned c, void* o, unsigned n) { return (int)ext(DHX_USB_CONFIG, h, c, P(o), n, 0, 0, 0); }
static int x_usb_control(bdrv_handle_t h, uint8_t rt, uint8_t rq, uint16_t v, uint16_t ix, void* d, uint16_t n) {
    return (int)ext(DHX_USB_CONTROL, h, rt, rq, v, ix, P(d), n);
}
static int x_usb_endpoint(bdrv_handle_t h, const bdrv_usb_endpoint_t* e) { return (int)ext(DHX_USB_ENDPOINT, h, P(e), 0, 0, 0, 0, 0); }
static void* x_usb_dma(uint32_t n) { return (void*)ext(DHX_USB_DMA, n, 0, 0, 0, 0, 0, 0); }
static bdrv_handle_t x_xfer_create(bdrv_handle_t d, uint8_t ep, void* b, uint32_t n) { return (bdrv_handle_t)ext(DHX_XFER_CREATE, d, ep, P(b), n, 0, 0, 0); }
static int x_xfer_submit(bdrv_handle_t h) { return (int)ext(DHX_XFER_SUBMIT, h, 0, 0, 0, 0, 0, 0); }
static int x_xfer_status(bdrv_handle_t h, uint32_t* a) { return (int)ext(DHX_XFER_STATUS, h, P(a), 0, 0, 0, 0, 0); }
static int x_xfer_release(bdrv_handle_t h) { return (int)ext(DHX_XFER_RELEASE, h, 0, 0, 0, 0, 0, 0); }
static int x_power_snapshot(bdrv_power_sample_t* s) { return (int)ext(DHX_POWER_SNAPSHOT, P(s), 0, 0, 0, 0, 0, 0); }
static bdrv_handle_t x_power_add(const bdrv_power_provider_t* p) { return (bdrv_handle_t)ext(DHX_POWER_ADD, P(p), 0, 0, 0, 0, 0, 0); }
static void x_power_remove(bdrv_handle_t h) { ext(DHX_POWER_REMOVE, h, 0, 0, 0, 0, 0, 0); }
static int x_brightness(int p) { return (int)ext(DHX_BRIGHTNESS, (uint64_t)(int64_t)p, 0, 0, 0, 0, 0, 0); }
static int x_power_role(unsigned port, int source) { return (int)ext(DHX_POWER_ROLE, port, (uint64_t)(int64_t)source, 0, 0, 0, 0, 0); }
static int x_usbc_status(unsigned port, bdrv_usbc_status_t* s) { return (int)ext(DHX_USBC_STATUS, port, P(s), 0, 0, 0, 0, 0); }
static int x_fw_read(const char* path, uint32_t off, void* out, uint32_t n) { return (int)ext(DHX_FW_READ, P(path), off, P(out), n, 0, 0, 0); }

static const bdrv_net_api_t g_net = { 1, sizeof(g_net), x_net_add, x_net_remove, x_net_rx };
static const bdrv_wifi_api_t g_wifi = { 1, sizeof(g_wifi), x_wifi_add, x_wifi_remove, x_wifi_rx };
static const bdrv_usb_api_t g_usb = { 1, sizeof(g_usb), x_usb_add, x_usb_info, x_usb_config, x_usb_control, x_usb_endpoint,
                                      x_usb_dma, x_xfer_create, x_xfer_submit, x_xfer_status, x_xfer_release };
static const bdrv_power_api_t g_power = { 1, sizeof(g_power), x_power_snapshot, x_power_add, x_power_remove, x_brightness,
                                          x_power_role, x_usbc_status };
static const bdrv_firmware_api_t g_fw = { 1, sizeof(g_fw), x_fw_read };
static const void* h_extension(uint32_t id, uint32_t version, uint32_t size) {
    const bdrv_ext_header_t* out = NULL;
    switch (id) {
    case BDRV_EXT_NET: out = (const void*)&g_net; break;
    case BDRV_EXT_WIFI: out = (const void*)&g_wifi; break;
    case BDRV_EXT_USB: out = (const void*)&g_usb; break;
    case BDRV_EXT_POWER: out = (const void*)&g_power; break;
    case BDRV_EXT_FIRMWARE: out = (const void*)&g_fw; break;
    }
    return out && version <= out->version && size <= out->size ? out : NULL;
}

/* ── the kernel's calls into the driver ──────────────────────────── */
typedef int (*call6_t)(long, long, long, long, long, long);
static void* worker(void* arg) {
    int w = (int)(long)arg;
    for (;;) {
        dh_call_t c;
        long r = DC(DH_CALL_WAIT, w, &c, 0, 0, 0);
        if (r < 0) break;
        if (r == 0) continue;
        int res = ((call6_t)(uintptr_t)c.fn)((long)c.a[0], (long)c.a[1], (long)c.a[2], (long)c.a[3], (long)c.a[4], (long)c.a[5]);
        DC(DH_CALL_DONE, c.id, res, 0, 0, 0);
    }
    return NULL;
}

static banana_driver_api_t g_api;

int main(int argc, char** argv) {
    if (argc < 3 || !BANANA_HAS(__banana, drv_call)) return 2;
    const char* path = argv[1];
    g_api.magic = BANANA_DRV_MAGIC;
    g_api.version = BANANA_DRV_VERSION;
    g_api.size = sizeof(g_api);
    g_api.arch = "x86_64";
    g_api.os_version = "0.6";
    g_api.log = h_log;
    g_api.vlog = h_vlog;
    g_api.pci_get = h_pci_get;
    g_api.pci_read = h_pci_read;
    g_api.pci_write = h_pci_write;
    g_api.pci_bar = h_pci_bar;
    g_api.pci_enable = h_pci_enable;
    g_api.port_in = h_port_in;
    g_api.port_out = h_port_out;
    g_api.mmio_map = h_mmio_map;
    g_api.alloc = h_alloc;
    g_api.free = h_free;
    g_api.alloc_dma = h_alloc_dma;
    g_api.ticks_ms = h_ticks;
    g_api.delay_us = h_delay_us;
    g_api.sleep_ms = h_sleep_ms;
    g_api.irq_install = h_irq_install;
    g_api.task_create = h_task_create;
    g_api.register_pci_driver = h_register_pci_driver;
    g_api.register_display = h_register_display;
    g_api.extension = h_extension;

    if (!DC(DH_SHARED, 0, 0, 0, 0, 0)) { DC(DH_STATUS, -1, 0, 0, 0, 0); return 1; }
    pthread_t w[DH_WORKERS];
    for (int i = 0; i < DH_WORKERS; i++)
        if (pthread_create(&w[i], NULL, worker, (void*)(long)i) != 0) { DC(DH_STATUS, -1, 0, 0, 0, 0); return 1; }
    uintptr_t entry = 0;
    if (DC(DH_LOAD, path, &entry, 0, 0, 0) != 0 || !entry) { DC(DH_STATUS, -1, 0, 0, 0, 0); return 1; }
    int status = ((int (*)(const banana_driver_api_t*))entry)(&g_api);
    DC(DH_STATUS, status, 0, 0, 0, 0);
    /* (its callbacks stay: the workers serve them until the system stops) */
    for (int i = 0; i < DH_WORKERS; i++) pthread_join(w[i], NULL);
    return 0;
}

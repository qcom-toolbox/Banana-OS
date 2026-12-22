/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "devcmd.h"
#include "../drivers/devices.h"
#include "../drivers/pci.h"
#include "../drivers/msi.h"
#include "../kernel/smp.h"
#include "../gui/terminal.h"
#include "../kernel/kstring.h"
#include "../kernel/kheap.h"
#include "../gui/gui.h"
#include "../fs/blockdev.h"
#include "../gpu/gpu.h"
#include "../kernel/timer.h"
#include "../gpu/gpu_i915.h"
#include "../usb/usbcore.h"

/*
 * devmgr                 every device, by type (! = no driver)
 * devmgr -c              ... by connection (each under its bridge, controller or hub)
 * devmgr show N|TEXT     one device's properties (its number in the list, or part of its name)
 * devmgr problems        the devices without a driver
 * devmgr rescan          look for USB devices plugged in or out, then list
 * devmgr gui             the Device Manager window (devmgmt.msc too)
 * lspci [-v] [-n]        the PCI functions, as Linux's lspci (32-bit; 64-bit: pciutils')
 */

static void say(const char* s) { terminal_writeln(s); }

#ifndef __x86_64__                                  /* (64-bit: apps/disktools) */
static device_t* scan(int* n) {
    device_t* d = (device_t*)kmalloc(sizeof(device_t) * DEV_MAX);
    if (!d) { say("devmgr: out of memory"); *n = 0; return NULL; }
    *n = devices_scan(d, DEV_MAX);
    return d;
}

static void line_of(const device_t* d, int idx, int indent, char* out, int cap) {
    char pad[24];
    if (indent > (int)sizeof(pad) - 1) indent = (int)sizeof(pad) - 1;
    for (int i = 0; i < indent; i++) pad[i] = ' ';
    pad[indent] = 0;
    ksnprintf(out, (size_t)cap, "%s%c %3d  %-44s %s", pad, d->status == DS_NODRIVER ? '!' : ' ', idx,
              d->name, d->driver[0] ? d->driver : d->status == DS_BUILTIN ? "(none needed)" : "(no driver)");
}

/* q in s, any case */
static int has_text(const char* s, const char* q) {
    int n = (int)strlen(q);
    for (; *s; s++) if (!strncasecmp(s, q, (size_t)n)) return 1;
    return 0;
}

static void by_type(device_t* d, int n, int problems_only) {
    char b[160];
    for (int c = 0; c < DC_COUNT; c++) {
        int any = 0;
        for (int i = 0; i < n; i++) {
            if (d[i].cat != c || (problems_only && d[i].status != DS_NODRIVER)) continue;
            if (!any) { terminal_write_color(device_category_name(c), VGA_COLOR_YELLOW, VGA_COLOR_BLACK); terminal_writeln(""); any = 1; }
            line_of(&d[i], i, 2, b, sizeof(b));
            if (d[i].status == DS_NODRIVER) { terminal_write_color(b, VGA_COLOR_LIGHT_RED, VGA_COLOR_BLACK); terminal_writeln(""); }
            else say(b);
        }
    }
    if (problems_only) {
        int k = 0;
        for (int i = 0; i < n; i++) if (d[i].status == DS_NODRIVER) k++;
        if (!k) say("Every device has a driver (or needs none).");
    }
}

static void conn_tree(device_t* d, int n, int parent, int depth) {
    char b[160];
    for (int i = 0; i < n; i++) {
        if (d[i].parent != parent || d[i].cat == DC_COMPUTER) continue;
        line_of(&d[i], i, 2 + depth * 2, b, sizeof(b));
        say(b);
        if (depth < 8) conn_tree(d, n, i, depth + 1);
    }
}

static void show(const device_t* d, int idx) {
    char b[160];
    ksnprintf(b, sizeof(b), "%d: %s", idx, d->name);
    terminal_write_color(b, VGA_COLOR_YELLOW, VGA_COLOR_BLACK);
    terminal_writeln("");
    ksnprintf(b, sizeof(b), "  Device type:   %s", device_category_name(d->cat)); say(b);
    if (d->maker[0]) { ksnprintf(b, sizeof(b), "  Manufacturer:  %s", d->maker); say(b); }
    if (d->loc[0]) { ksnprintf(b, sizeof(b), "  Location:      %s", d->loc); say(b); }
    ksnprintf(b, sizeof(b), "  Status:        %s", device_status_text(d)); say(b);
    ksnprintf(b, sizeof(b), "  Driver:        %s", d->driver[0] ? d->driver : d->status == DS_BUILTIN ? "(none needed)" : "(none)"); say(b);
    if (d->hwid[0]) { ksnprintf(b, sizeof(b), "  Hardware ID:   %s", d->hwid); say(b); }
    if (d->key[0]) { ksnprintf(b, sizeof(b), "  Drive:         %s (lsblk, mount, eject)", d->key); say(b); }
    for (int r = 0; r < d->nres; r++) { ksnprintf(b, sizeof(b), "  %s", d->res[r]); say(b); }
}
#endif

#ifndef __x86_64__   /* (64-bit: pciutils' lspci, in ring 3 - ports/pciutils) */
static int lspci_cb(const pci_dev_t* p, void* ctx) {
    int flags = *(int*)ctx;
    char name[64], b[200];
    pci_device_name(p, name, sizeof(name));
    const char* v = pci_vendor_name(p->vendor);
    const char* drv = pci_driver_of(p->bus, p->dev, p->fn);
    if (flags & 2)
        ksnprintf(b, sizeof(b), "%02x:%02x.%x %02x%02x: %04x:%04x", p->bus, p->dev, p->fn, p->class_code, p->subclass, p->vendor, p->device);
    else
        ksnprintf(b, sizeof(b), "%02x:%02x.%x %s: %s %s [%04x:%04x]", p->bus, p->dev, p->fn,
                  pci_class_name(p->class_code, p->subclass, p->prog_if), v ? v : "", name, p->vendor, p->device);
    say(b);
    if (flags & 1) {
        if (p->irq_line && p->irq_line != 0xFF) { ksnprintf(b, sizeof(b), "\tInterrupt: IRQ %d", p->irq_line); say(b); }
        for (int i = 0; i < 6; i++) {
            uint32_t raw = pci_read32(p->bus, p->dev, p->fn, (uint8_t)(0x10 + i * 4));
            if (!raw) continue;
            if (raw & 1) ksnprintf(b, sizeof(b), "\tRegion %d: I/O ports at %04x", i, raw & ~3u);
            else ksnprintf(b, sizeof(b), "\tRegion %d: Memory at %08x", i, raw & ~15u);
            say(b);
            if (!(raw & 1) && ((raw >> 1) & 3) == 2) i++;
        }
        ksnprintf(b, sizeof(b), "\tKernel driver in use: %s", drv ? drv : "(none)");
        say(b);
    }
    return 0;
}
#endif

#ifndef __x86_64__                                  /* (64-bit: apps/hwtools) */
static int g_tests_ok, g_tests_n;
static void report_test(const char* name, int ok, const char* detail) {
    char line[320];
    ksnprintf(line, sizeof(line), "  %s  %s%s%s", ok ? "ok  " : "FAIL", name, detail && detail[0] ? ": " : "", detail ? detail : "");
    say(line);
    g_tests_n++;
    g_tests_ok += ok != 0;
}

static int num_arg(const char* s, int* v) {
    int n = 0;
    if (!s || !*s) return 0;
    for (; *s; s++) { if (*s < '0' || *s > '9' || n > 100000) return 0; n = n * 10 + (*s - '0'); }
    *v = n;
    return 1;
}

/* irqaffinity [IRQ|all CPU]: which core takes each device interrupt */
static void irqaffinity_cmd(int argc, char** argv) {
    char b[160];
    int n = msi_count();
    if (argc == 3 && !strcmp(argv[1], "bh")) {
        msi_bh_enable(!strcmp(argv[2], "on"));
        say(msi_bh_enabled() ? "irqaffinity: bottom halves on the interrupt's core (network receive)" :
                               "irqaffinity: bottom halves off - their tasks on core 0 do the work");
        return;
    }
    if (argc == 3) {
        int cpu, irq = -1, all = !strcmp(argv[1], "all"), done = 0;
        if ((!all && !num_arg(argv[1], &irq)) || !num_arg(argv[2], &cpu)) { say("usage: irqaffinity [IRQ|all CPU]"); return; }
        if (cpu >= cpu_count()) { ksnprintf(b, sizeof b, "irqaffinity: no core %d (0-%d)", cpu, cpu_count() - 1); say(b); return; }
        if (!all && irq < MSI_IRQ_BASE) {
            say(irq_set_affinity(irq, cpu) == 0 ? "irqaffinity: lines 0-15 go to core 0" :
                "irqaffinity: lines 0-15 come through the 8259: core 0 only");
            return;
        }
        for (int s = 0; s < n; s++) {
            if (!all && MSI_IRQ_BASE + s != irq) continue;
            if (irq_set_affinity(MSI_IRQ_BASE + s, cpu) == 0) done++;
        }
        if (!done) { say(all ? "irqaffinity: no MSI interrupts" : "irqaffinity: no such interrupt"); return; }
    }
    if (argc != 1 && argc != 3) { say("usage: irqaffinity [IRQ|all CPU]"); return; }
    if (!n) say("irqaffinity: no MSI interrupts (the 8259's lines 0-15 go to core 0)");
    for (int s = 0; s < n; s++) {
        uint8_t bu, de, fu;
        const char* nm = msi_info(MSI_IRQ_BASE + s, &bu, &de, &fu);
        ksnprintf(b, sizeof b, "irq %d: %s (%02x:%02x.%x), %s, core %d", MSI_IRQ_BASE + s, nm ? nm : "?", bu, de, fu, msi_is_msix(MSI_IRQ_BASE + s) ? "MSI-X" : "MSI",
                  irq_get_affinity(MSI_IRQ_BASE + s));
        say(b);
    }
}

#endif
int devcmd_dispatch(int argc, char** argv) {
    if (argc < 1) return 0;
#ifndef __x86_64__                                  /* (64-bit: apps/hwtools) */
    if (!strcmp(argv[0], "irqaffinity")) { irqaffinity_cmd(argc, argv); return 1; }
#endif
#ifndef __x86_64__
    if (!strcmp(argv[0], "lspci")) {
        int flags = 0;
        for (int i = 1; i < argc; i++) {
            if (!strcmp(argv[i], "-v") || !strcmp(argv[i], "-vv")) flags |= 1;
            else if (!strcmp(argv[i], "-n") || !strcmp(argv[i], "-nn")) flags |= 2;
        }
        pci_scan(lspci_cb, &flags);
        return 1;
    }
#endif
    if (!strcmp(argv[0], "devmgmt.msc") || !strcmp(argv[0], "devmgmt")) {
        if (!gui_open_devmgr()) say("devmgr: the Device Manager window is part of the desktop (startx); here: devmgr");
        return 1;
    }
#ifndef __x86_64__                                  /* (64-bit: apps/hwtools) */
    if (!strcmp(argv[0], "gpu3d")) {
        const char* sub = argc > 1 ? argv[1] : "";
        char buf[400];
        if (!strcmp(sub, "test")) {
            say("gpu3d: testing the render engine (if the screen freezes, the GPU hung: note what was printed last)");
            g_tests_ok = g_tests_n = 0;
            i915_tests(report_test);
            ksnprintf(buf, sizeof(buf), "gpu3d: %d of %d passed", g_tests_ok, g_tests_n);
            say(buf);
            return 1;
        }
        if (!strcmp(sub, "on") || !strcmp(sub, "off")) {
            gem_set_enabled(sub[1] == 'n');
            say(sub[1] == 'n' ? "gpu3d: on - new OpenGL apps may use the GPU (Intel, or a Radeon HD 5450 - 7450); glinfo reports the actual renderer"
                              : "gpu3d: off - OpenGL apps started from now on draw on the processor");
            if (sub[1] == 'n' && !i915_present()) { terminal_write("gpu3d: but "); say(i915_why()); }
            return 1;
        }
        if (sub[0] && strcmp(sub, "status")) { say("usage: gpu3d [status | on | off | test]   (Intel graphics, 1st - 10th generation Core)"); return 1; }
        say(gem_enabled() ? "gpu3d: on (GPU acceleration allowed; glinfo reports the actual renderer)" : "gpu3d: off (OpenGL apps draw on the processor; gpu3d on to use the GPU again)");
        if (!i915_present()) { terminal_write("gpu3d: "); say(i915_why()); return 1; }
        i915_info(buf, sizeof(buf));
        say(buf);
        gem_stats(buf, sizeof(buf));
        say(buf);
        return 1;
    }
    if (!strcmp(argv[0], "gpu")) {
        const char* w = argc > 2 ? argv[2] : "";
        if (argc >= 3 && !strcmp(argv[1], "radeon") && !strcmp(argv[2], "dump")) {
            char msg[160];
            char dir[FS_PATH_LEN];
            kstrlcpy(dir, argc > 3 ? argv[3] : fs_home_join("/radeon-report"), sizeof(dir));
            gpu_radeon_dump(dir, msg, sizeof(msg));
            terminal_write("gpu radeon dump: ");
            say(msg);
            return 1;
        }
        if (argc >= 3 && !strcmp(argv[1], "radeon") && !strcmp(argv[2], "3d")) {
            char msg[200];
            int r = gpu_radeon_3d(msg, sizeof(msg));
            terminal_write(r == 0 ? "gpu radeon 3d: " : "gpu radeon 3d: not started: ");
            say(msg);
            return 1;
        }
        if (argc >= 3 && !strcmp(argv[1], "radeon") && !strcmp(argv[2], "power")) {
            /* Polaris power management (stage 2b): only when asked for by name - the fan and the
             * temperature limits go to the SMC's firmware, and only a restart gives them back */
            if (argc < 4 || (strcmp(argv[3], "on") && argc < 5)) {
                say("usage: gpu radeon power on | limit WATTS|default | fan-target C|default | level auto|low|high   "
                    "(RX 470 / 480 / 570 / 580: on loads the card's SMC firmware and starts its power management - the "
                    "clocks move with the load, the SMC runs the fan; UNTESTED on a real card: watch the fan and the "
                    "temperature in lsgpu, and restart to undo)");
                return 1;
            }
            char msg[240];
            int r = gpu_radeon_power(argv[3], argc > 4 ? argv[4] : NULL, msg, sizeof(msg));
            terminal_write(r == 0 ? "gpu radeon power: " : "gpu radeon power: not started: ");
            say(msg);
            return 1;
        }
        if (argc >= 2 && !strcmp(argv[1], "load")) {
            /* the 3D engine's load over a second (as Task Manager shows it) and the video memory apps hold */
            if (gpu_load() < 0) { say("gpu load: not measured with this driver (the Radeon HD 5000-7000 3D driver measures it)"); return 1; }
            timer_sleep_ms(1000);
            char b[120];
            ksnprintf(b, sizeof(b), "gpu load: 3D engine %d%% busy over the last second, %u MB of video memory used by apps",
                      gpu_load(), (unsigned)(gpu_vram_used() >> 20));
            say(b);
            return 1;
        }
        if (argc < 2 || strcmp(argv[1], "experimental")) { say("usage: gpu experimental [on | off] | gpu load | gpu radeon dump [folder] | gpu radeon 3d | gpu radeon power on|limit|fan-target|level   (lsgpu: the graphics card)"); return 1; }
        if (!strcmp(w, "on")) {
            gpu_set_experimental(1);
            say("gpu: experimental drivers on (AMD Radeon HD 5000-7000: resolutions, hardware cursor, vsync; RX 400/500: cursor and vsync)");
            if (gpu_radeon_try() == 0) say("gpu: the Radeon driver runs now");
            else { terminal_write("gpu: not used here: "); say(gpu_radeon_status()); }
        } else if (!strcmp(w, "off")) {
            gpu_set_experimental(0);
            say("gpu: experimental drivers off from the next start");
        } else {
            terminal_write(gpu_experimental() ? "gpu: experimental drivers on - " : "gpu: experimental drivers off - ");
            say(gpu_radeon_status());
        }
        return 1;
    }
#endif
#ifdef __x86_64__
    return 0;                                           /* (devmgr: apps/disktools) */
#else
    if (strcmp(argv[0], "devmgr") && strcmp(argv[0], "lsdev")) return 0;
    const char* sub = argc > 1 ? argv[1] : "";
    if (!strcmp(sub, "gui")) {
        if (!gui_open_devmgr()) say("devmgr: the Device Manager window is part of the desktop (startx)");
        return 1;
    }
    if (!strcmp(sub, "rescan")) { usb_rescan(); sub = ""; }
    if (!strcmp(sub, "eject")) {                   /* (Device Manager's Eject: every volume of the drive) */
        blockdev_t* bd = argc > 2 ? blockdev_find(argv[2]) : NULL;
        if (!bd) { say("usage: devmgr eject DRIVE   (usb0, sd0... - lsblk)"); return 1; }
        blockdev_eject_all(bd);
        terminal_write(bd->name);
        say(": safe to remove");
        return 1;
    }
    int n;
    device_t* d = scan(&n);
    if (!d) return 1;
    if (!sub[0] || !strcmp(sub, "-t")) by_type(d, n, 0);
    else if (!strcmp(sub, "-c")) {
        say(d[0].name);
        conn_tree(d, n, -1, 0);
    } else if (!strcmp(sub, "problems")) by_type(d, n, 1);
    else if (!strcmp(sub, "show") && argc > 2) {
        const char* q = argv[2];
        int idx = -1;
        uint32_t v;
        int k = k_parse_u32(q, &v);
        if (k > 0 && !q[k]) idx = (int)v;
        else
            for (int i = 0; i < n && idx < 0; i++) if (has_text(d[i].name, q) || !strcasecmp(d[i].driver, q)) idx = i;
        if (idx < 0 || idx >= n) say("devmgr: no such device (devmgr lists them with their numbers)");
        else show(&d[idx], idx);
    } else say("usage: devmgr [-c | show N|NAME | problems | rescan | eject DRIVE | gui]   lspci [-v] [-n]");
    kfree(d);
    return 1;
#endif
}

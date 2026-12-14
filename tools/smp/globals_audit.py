#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""tools/smp/globals_audit.py - the kernel's writable global state, from the
64-bit objects (nm: .data and .bss symbols, file-scope and function statics),
each with its declaration and a first classification of who owns it:

  cpu      CPU-local: one per processor (arrays of SMP_MAX_CPUS, the current
           task, per-core counters)
  task     process / thread-local: indexed by task, app or thread
  object   object-local: one device, window, socket... (driver state is per
           device even where the code keeps one)
  sync     a lock or a sequence word
  stats    counters and statistics (per-CPU candidates)
  boot     set up once at boot or by a setting, read after (read-mostly)
  shared   subsystem-shared mutable state: needs a lock / a partition
The class is a heuristic from the declaration; docs/SMP.md reviews the
subsystems that matter. Out: a CSV (file, subsystem, symbol, bytes, class,
declaration) on stdout, a summary on stderr.
    python3 tools/smp/globals_audit.py > docs/smp-globals.csv
"""
import csv, os, re, subprocess, sys, collections

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
DIRS = ['kernel', 'drivers', 'gpu', 'fs', 'gui', 'net', 'usb', 'shell', 'web', 'crypto', 'media']

SUB = [  # (regex on the path, subsystem) - first match
    (r'(?:kernel|drivers|gpu|fs|gui|web)/(task|smp|tlb|latency|prof)\b', 'sched'),
    (r'(?:kernel|drivers|gpu|fs|gui|web)/(idt|timer|apic|ioapic|irq|isr|hpet|acpi|aml_host|s3|sleep)', 'irq-time'),
    (r'(?:kernel|drivers|gpu|fs|gui|web)/(kheap|paging|umem|uvm|uspace|hmem|zswap|swap|mem)', 'mm'),
    (r'(?:kernel|drivers|gpu|fs|gui|web)/(fs|ext4|fat|exfat|iso9660|kfile|kpipe|vfs|procfs|fsdisk|disk|blockdev|diskpart|espfat|ramfs|ntfs)', 'fs'),
    (r'(?:kernel|drivers|gpu|fs|gui|web)/(ahci|nvme|ata|virtio_blk|usbstor|sdhci)', 'storage-drv'),
    (r'(?:kernel|drivers|gpu|fs|gui|web)/(gpu_|polaris_|radeon|amdgpu|gfx\.c|fb\.|gpu\.|gem)', 'gpu'),
    (r'(?:kernel|drivers|gpu|fs|gui|web)/(gui|appwin|winframe|explorer|startmenu|taskbar|theme|login|desktop|notepad|settings|taskmgr|browser|terminal|splash|fileicons|clipboard|nettray|wallpaper|font|text)', 'desktop'),
    (r'(?:kernel|drivers|gpu|fs|gui|web)/(app|elf|pkg|dl|sig|posix|webview)', 'apps'),
    (r'(?:kernel|drivers|gpu|fs|gui|web)/(hda|audio|ac97|sb16|uvc)', 'audio-video'),
    (r'(?:kernel|drivers|gpu|fs|gui|web)/(keyboard|mouse|ps2|serial|tty)', 'input-console'),
    (r'net/(net|ip|ipv6|tcp|udp|arp|dhcp|dns|icmp|sock|tls|http|ntp|loop)', 'net-stack'),
    (r'net/', 'net-drv'),
    (r'usb/', 'usb'),
    (r'shell/', 'shell'),
    (r'web/', 'web'),
    (r'crypto/', 'crypto'),
    (r'media/', 'media'),
    (r'kernel/', 'kernel-misc'),
]

def subsystem(path):
    for rx, s in SUB:
        if re.search(rx, path):
            return s
    return 'other'

def nm_syms(obj):
    out = subprocess.run(['nm', '-S', obj], capture_output=True, text=True).stdout
    for line in out.splitlines():
        parts = line.split()
        if len(parts) == 4 and parts[2] in 'bBdD':
            yield parts[3], int(parts[1], 16), parts[2]

def decl_of(src_text, name):
    base = name.split('.')[0]                       # (function statics: name.1234)
    m = re.search(r'^[^\n(]*\b' + re.escape(base) + r'\b[^\n;]*[;=]', src_text, re.M)
    return (m.group(0).strip()[:160] if m else ''), base

def classify(path, sub, name, decl, size):
    n = name.lower()
    d = decl
    if re.search(r'SMP_MAX_CPUS|MAX_CPUS|NR_CPUS|\[\s*CPUS', d) or n in ('g_current', 'g_prev', 'g_idle'):
        return 'cpu'
    if re.search(r'\b(lock|mutex|seq|spin)\w*\b', n) or re.search(r'_lock\b|lock$', n):
        return 'sync'
    if re.search(r'TASK_MAX|APP_MAX|APP_THREADS|MAX_PROCS|NPROC|PID', d):
        return 'task'
    if re.search(r'(count|stat|total|_n$|hits|miss|bytes|errors|drops|resets|calls|ticks|_ms$|_us$|busy|pct)', n):
        return 'stats'
    if re.search(r'(inited|_init$|_ok$|_ready$|_present$|_enabled$|_on$|have_|has_|_found|_base$|_mmio|_io$|_bar|_irq$|_vec$|cfg|config|_mask$|_period|_per_)', n):
        return 'boot' if sub not in ('net-drv', 'usb', 'gpu', 'storage-drv', 'audio-video') else 'object'
    if sub in ('net-drv', 'usb', 'gpu', 'storage-drv', 'audio-video'):
        return 'object'
    return 'shared'

def main():
    rows = []
    for d in DIRS:
        for f in sorted(os.listdir(os.path.join(ROOT, d))):
            if not f.endswith('.o64'):
                continue
            obj = os.path.join(ROOT, d, f)
            src = obj[:-4] + '.c'
            text = open(src, errors='replace').read() if os.path.exists(src) else ''
            rel = os.path.relpath(src, ROOT)
            sub = subsystem(rel)
            for name, size, sect in nm_syms(obj):
                if name.startswith('__') or name.startswith('.'):
                    continue
                decl, base = decl_of(text, name)
                if re.match(r'^\s*(static\s+)?const\b', decl) and 'volatile' not in decl:
                    continue                          # (const data the compiler put in .data)
                cls = classify(rel, sub, base, decl, size)
                rows.append((rel, sub, name, size, cls, decl))
    w = csv.writer(sys.stdout)
    w.writerow(['file', 'subsystem', 'symbol', 'bytes', 'class', 'declaration'])
    for r in rows:
        w.writerow(r)
    by = collections.Counter(r[4] for r in rows)
    bs = collections.defaultdict(collections.Counter)
    for r in rows:
        bs[r[1]][r[4]] += 1
    print('%d writable globals in %d files' % (len(rows), len({r[0] for r in rows})), file=sys.stderr)
    print('by class: ' + ', '.join('%s %d' % kv for kv in by.most_common()), file=sys.stderr)
    for s in sorted(bs, key=lambda s: -sum(bs[s].values())):
        print('  %-14s %4d  %s' % (s, sum(bs[s].values()), ', '.join('%s %d' % kv for kv in bs[s].most_common())), file=sys.stderr)

if __name__ == '__main__':
    main()

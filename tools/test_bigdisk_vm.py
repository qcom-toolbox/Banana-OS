#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Drives of 3 TiB (files with holes) on every kind of controller, in QEMU -
IDE, SATA and SCSI with sectors of 512 bytes, NVMe, SCSI, virtio and USB with
4096: a GPT, a partition that ends past 2 TiB and one after it, files copied
on that one and read back after it was unmounted. Then Linux looks: sfdisk at
the table, fsck.exfat at both partitions (needs fdisk, exfatprogs)."""
import argparse, json, os, re, shutil, subprocess, sys
from pathlib import Path

root = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser(description=__doc__)
ap.add_argument('--iso', default='Banana_OS.iso')
ap.add_argument('--smp', default='2')
ap.add_argument('--cpu', default='max,avx2=off')
ap.add_argument('--only', default='', help='ide,sata,scsi,nvme4k,scsi4k,virtio4k,usb4k')
a = ap.parse_args()
os.environ['PATH'] += ':/usr/sbin:/sbin'
out = root / 'build/logs/bigdisk'
shutil.rmtree(out, ignore_errors=True); out.mkdir(parents=True)
SIZE, LOW = 3 << 40, 2200000
BIG = 'logical_block_size=4096,physical_block_size=4096'
DRIVES = {'ide': (512, ['ide-hd,bus=ide.0,unit=0']), 'sata': (512, ['ahci,id=ah', 'ide-hd,bus=ah.0']),
          'scsi': (512, ['virtio-scsi-pci,id=vs', 'scsi-hd,bus=vs.0,scsi-id=1']), 'scsi4k': (4096, [f'scsi-hd,bus=vs.0,scsi-id=2,{BIG}']),
          'nvme4k': (4096, [f'nvme,serial=four,{BIG}']), 'virtio4k': (4096, [f'virtio-blk-pci,{BIG}']), 'usb4k': (4096, ['qemu-xhci', f'usb-storage,{BIG}'])}
names = [n for n in DRIVES if not a.only or n in a.only.split(',')]
qemu = ['-accel', 'tcg,thread=multi', '-cpu', a.cpu, '-smp', a.smp, '-m', '1G', '-vga', 'std', '-cdrom', a.iso, '-boot', 'd']
if 'scsi4k' in names and 'scsi' not in names: qemu += ['-device', 'virtio-scsi-pci,id=vs']
for k, n in enumerate(names):                      # (each a few sectors longer than the one before: that tells them apart)
    img = out / f'{n}.img'
    with open(img, 'wb') as f: f.truncate(SIZE + k * (1 << 20))
    devs = DRIVES[n][1]
    for d in devs[:-1]: qemu += ['-device', d]
    qemu += ['-drive', f'if=none,id={n},format=raw,discard=unmap,detect-zeroes=unmap,file={img}', '-device', f'{devs[-1]},drive={n}']

one = ('one() { d=$(grep "^disk $2 " /proc/diskscan | cut -f2); [ -n "$d" ] || { echo "$1: no drive"; return; }; '
       f'diskmgr init $d gpt -y && diskmgr create $d {LOW}M exfat LOW -y && diskmgr create $d all exfat HIGH -y; umount $d; '
       'mount ${d}p2 /mnt/big; mkdir -p /mnt/big/a/b; for i in 1 2 3 4 5 6 7 8 9; do head -c ${i}00${i}1 /dev/urandom > /mnt/big/a/b/$i; done; head -c 5000001 /dev/urandom > /mnt/big/a/big; '
       's=$(cat /mnt/big/a/b/* /mnt/big/a/big | sha256sum); umount /mnt/big; mount ${d}p2 /mnt/big; [ "$s" = "$(cat /mnt/big/a/b/* /mnt/big/a/big | sha256sum)" ] && echo "$1: the same"; '
       'ln -s x /mnt/big/link 2>&1 | grep -q "not permitted" && echo "$1: no links there"; umount /mnt/big; diskmgr show $d; }')
cmds = ['lsblk', one] + [f'one {n} {(SIZE + names.index(n) * (1 << 20)) // 512}' for n in names] + ['lsblk', 'dmesg | grep -i "error\\|refused\\|not supported" | tail -n 5']
log = out / 'serial.log'
args = [sys.executable, 'tools/serialtest.py', '--log', str(log), '--boot-timeout', '900', '--timeout', '300']
for c in cmds: args += ['--cmd', c]
subprocess.run(args + ['--'] + qemu, cwd=root, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
text = re.sub(r'\x1b\[[0-9;?]*[A-Za-z]', '', log.read_text(errors='replace')).replace('\r', '') if log.exists() else ''

fails = []
def check(name, ok, note=''):
    print(('PASS ' if ok else 'FAIL ') + name + (f' ({note})' if note and not ok else ''), flush=True)
    if not ok: fails.append(name)
def run(*c):
    r = subprocess.run([*map(str, c)], capture_output=True, text=True, env=dict(os.environ, LC_ALL='C.UTF-8'))
    return r.returncode, (r.stdout + r.stderr).strip()
def piece(img, at, size):
    """a partition as a file of its own: only what is in it"""
    dst = out / 'piece.img'
    with open(img, 'rb') as f, open(dst, 'wb') as g:
        g.truncate(size); o = at
        while o < at + size:
            try: o = os.lseek(f.fileno(), o, os.SEEK_DATA)
            except OSError: break
            e = min(os.lseek(f.fileno(), o, os.SEEK_HOLE), at + size)
            while o < e:
                b = os.pread(f.fileno(), min(1 << 20, e - o), o)
                if b.count(0) != len(b): os.pwrite(g.fileno(), b, o - at)
                o += len(b)
    return dst
for n in names:
    native = DRIVES[n][0]; img = out / f'{n}.img'
    check(f'{n}: files past 2 TiB written and read back', re.search(rf'^{n}: the same$', text, re.M) is not None)
    check(f'{n}: a symbolic link is refused as not permitted', f'\n{n}: no links there\n' in text)
    r = run('sfdisk', '--sector-size', native, '--verify', img); j = run('sfdisk', '--sector-size', native, '--json', img)
    try: parts = json.loads(j[1][j[1].index('{'):])['partitiontable']['partitions']
    except (ValueError, KeyError): parts = []
    check(f'{n}: its table', 'No errors detected' in r[1] and len(parts) == 2 and parts[1]['start'] * native > 2 << 40, (r[1] + j[1])[-300:])
    for p in parts:
        q = piece(img, p['start'] * native, p['size'] * native); f = run('fsck.exfat', '-n', q); q.unlink()
        check(f'{n}: fsck.exfat, partition at {p["start"] * native >> 20} MB', f[0] == 0, f[1][-300:])
    img.unlink()
print('bigdisk: ' + (f'{len(fails)} FAILED: ' + '; '.join(fails) if fails else 'all passed'))
sys.exit(bool(fails))

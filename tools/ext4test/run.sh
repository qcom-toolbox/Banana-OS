#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# fs/ext4.c built for Linux (stub/: the kernel's helpers as libc) and
# checked against Linux's own e2fsprogs: a filesystem made and used, then
# e2fsck -fn on it; and power cuts at various transaction stages, EIO injection,
# and ENOSPC handling.
# Needs gcc and e2fsprogs (e2fsck, dumpe2fs). Usage: sh run.sh [MB]
set -e
cd "$(dirname "$0")"
T=$(mktemp -d "${TMPDIR:-/var/tmp}/ext4test.XXXXXX")      # (images of gigabytes: on the disk, /tmp is often memory)
trap 'rm -rf "$T"' EXIT HUP INT TERM
cp ../../fs/ext4.c ../../fs/ext4.h ../../fs/ext4move.c ../../fs/ext4move.h stub/*.h "$T"/
gcc -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -fno-pie -no-pie -Wall -Wno-unused -I "$T" -o "$T/host" host.c "$T/ext4.c"
gcc -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -fno-pie -no-pie -Wall -Wno-unused -I "$T" -o "$T/crash" crash.c "$T/ext4.c"
E2FSCK=$(command -v e2fsck || echo /sbin/e2fsck)

echo "== made, used, mounted again (${1:-300} MB)"
"$T/host" "$T/fs.img" "${1:-300}"
"$E2FSCK" -fn "$T/fs.img"
# (a date after 2038 as Linux writes it: 32 bits of seconds, then 123456789 ns << 2 | 1)
"$(command -v debugfs || echo /sbin/debugfs)" -R "stat /home/banana/dated" "$T/fs.img" 2>/dev/null | tee "$T/dated.log" | grep "time:"
grep -q "mtime: 0x9502f900:1d6f3455" "$T/dated.log"

echo "== a download: 8 KiB writes at a file's end, another file growing beside it (issue 59)"
gcc -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -fno-pie -no-pie -Wall -Wno-unused -I "$T" -o "$T/append" append.c "$T/ext4.c"
"$T/append" "$T/ap.img" 300
"$E2FSCK" -fn "$T/ap.img"

echo "== files deleted while they are open: kept, given back at the last close, or by the mount after a power cut"
gcc -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -fno-pie -no-pie -Wall -Wno-unused -I "$T" -o "$T/orphan" orphan.c "$T/ext4.c"
"$T/orphan" "$T/orph.img" end
"$E2FSCK" -fn "$T/orph.img"
"$T/orphan" "$T/orph.img" cut
rc=0
"$E2FSCK" -p "$T/orph.img" >"$T/orph.log" 2>&1 || rc=$?       # (Linux's own reading of the list)
cat "$T/orph.log"
test "$rc" -le 1
test "$(grep -c "Clearing orphaned inode" "$T/orph.log")" = 4
"$E2FSCK" -fn "$T/orph.img"

echo "== a cut after the commit block (stage 4): replayed by the mount"
"$T/crash" "$T/c.img" 0 4
"$T/crash" "$T/c.img" 1 4
"$E2FSCK" -fn "$T/c.img"

echo "== the same, replayed by e2fsck"
"$T/crash" "$T/c.img" 0 4
rc=0
"$E2FSCK" -fy "$T/c.img" >"$T/replay.log" 2>&1 || rc=$?
cat "$T/replay.log"
test "$rc" -le 1
"$E2FSCK" -fn "$T/c.img"
"$T/crash" "$T/c.img" 1 4

echo "== a cut before descriptor (stage 1): as if it never began"
"$T/crash" "$T/c.img" 0 1
"$T/crash" "$T/c.img" 1 1
"$E2FSCK" -fn "$T/c.img"

echo "== a cut before the commit block (stage 3): uncommitted transaction dropped"
"$T/crash" "$T/c.img" 0 3
"$T/crash" "$T/c.img" 1 3
"$E2FSCK" -fn "$T/c.img"

echo "== I/O error injection: device read, write, and flush errors"
"$T/crash" "$T/io.img" 3
"$E2FSCK" -fn "$T/io.img"

echo "== ENOSPC condition: fill disk, verify anchor intact, free space, verify write succeeds"
"$T/crash" "$T/spc.img" 2
"$E2FSCK" -fn "$T/spc.img"

echo "== an installed disk after many updates: packages replaced, small files churned, remounts"
gcc -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -fno-pie -no-pie -Wall -Wno-unused -I "$T" -o "$T/aging" aging.c "$T/ext4.c"
echo "== a file's blocks marked free in the bitmap: found and marked used (ext4_scrub)"
gcc -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -fno-pie -no-pie -Wall -Wno-unused -I "$T" -o "$T/scrub" scrub.c "$T/ext4.c"
"$T/scrub" "$T/scrub.img" 64
"$E2FSCK" -fn "$T/scrub.img"
for seed in 1 2; do
    "$T/aging" "$T/age.img" 160 200 "$seed"
    "$E2FSCK" -fn "$T/age.img"
done

echo "== the filesystem's start moved 128 MiB further in (ext4move: a boot area that grows)"
gcc -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -fno-pie -no-pie -Wall -Wno-unused -I "$T" -o "$T/move" move.c "$T/ext4.c" "$T/ext4move.c"
"$T/move" "$T/mv.img" 600 32768
"$E2FSCK" -fn "$T/mv.img.old"
"$E2FSCK" -fn "$T/mv.img.new"
echo "== power cuts during the move: the old filesystem whole (its journal replayed), the move done again"
for n in 0 1 2 3 4 5 6 7 8 9 10 12 20 50 200 700 1500 2300 2800; do
    "$T/move" "$T/cut.img" 600 32768 cut "$n" >"$T/cut.log" 2>&1 || { cat "$T/cut.log"; exit 1; }
    "$E2FSCK" -E journal_only -y "$T/cut.img.cut" >/dev/null 2>&1 || true
    "$E2FSCK" -fn "$T/cut.img.cut" >"$T/cut.fsck" 2>&1 || { echo "cut $n:"; cat "$T/cut.fsck"; exit 1; }
    "$E2FSCK" -fn "$T/cut.img.new" >"$T/cut.fsck" 2>&1 || { echo "cut $n (moved again):"; cat "$T/cut.fsck"; exit 1; }
done
echo "   19 cuts: all clean"

rm -rf "$T"
echo "ext4test: all passed"

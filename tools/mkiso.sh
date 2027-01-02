#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# mkiso.sh OUT.iso KERNELS - one Banana OS image (BIOS and UEFI,
# CD and USB stick / disk) with the kernels named in KERNELS ("32", "64" or
# "32 64": /boot/kernel.bin, /boot/kernel64.bin - the boot menu starts one
# that is there), and the licences and notices in /LICENSES. Run by the
# Makefile, after the kernels and the
# loaders are built. LADYBIRD_DIR (environment; 64-bit images only): the
# Ladybird browser's folder (bin/, share/ - ports/ladybird/stage.sh) as an
# app of the image's, /system/apps/ladybird (tools/mk_treeapp.py: its
# manifest is ports/ladybird/manifest), stored as it is (not compressed:
# its programs start as fast as from a disk).
# SYSAPPS_DIR (environment; 64-bit images need it): the apps that come with
# the system, installed (tools/mk_sysapps.py), as the image's /system.
set -eu
out=$1
kernels=$2
root=build/iso-$(basename "$out" .iso)
rm -rf "$root"
mkdir -p "$root/boot" "$root/LICENSES"

files=""
for k in $kernels; do
    case $k in
        32) cp kernel.bin "$root/boot/"; files="$files boot/kernel.bin" ;;
        64) cp kernel64.bin "$root/boot/"; files="$files boot/kernel64.bin" ;;
        *) echo "mkiso: unknown kernel $k (32 or 64)" >&2; exit 2 ;;
    esac
done
[ -n "$files" ] || { echo "mkiso: no kernel" >&2; exit 2; }
cp loader/bios.bin "$root/boot/"

# the EFI system partition: both UEFI loaders, the same kernels, the medium
# line, Banana OS's certificate and (when signed) its keys
printf 'set banana_medium=live-cd\nset banana_video=auto        \n' > "$root/medium.cfg"
ksize=0
for f in $files; do ksize=$((ksize + $(stat -c %s "$root/$f"))); done
kb=$(( (ksize + 2 * $(stat -c %s loader/BOOTX64.EFI)) / 1024 + 2048 ))
dd if=/dev/zero of="$root/efi.img" bs=1024 count=$kb status=none
python3 tools/format_efi.py "$root/efi.img"
mmd -i "$root/efi.img" ::/EFI ::/EFI/BOOT ::/EFI/BananaOS ::/boot
mcopy -i "$root/efi.img" loader/BOOTX64.EFI ::/EFI/BOOT/BOOTX64.EFI
mcopy -i "$root/efi.img" loader/BOOTIA32.EFI ::/EFI/BOOT/BOOTIA32.EFI
mcopy -i "$root/efi.img" "$root/medium.cfg" loader/keys/BananaOS.cer ::/EFI/BananaOS/
if [ -f loader/keys/PK.auth ]; then
    mcopy -i "$root/efi.img" loader/keys/PK.auth loader/keys/KEK.auth loader/keys/db.auth ::/EFI/BananaOS/
fi
for f in $files; do mcopy -i "$root/efi.img" "$root/$f" ::/boot/; done
rm "$root/medium.cfg"

# what the image is under: Banana OS's licence, the SDK's, the notices of
# every component, and (CI) where the source code of each one is
cp LICENSE "$root/LICENSES/COPYING"
cp LICENSES/* COPYRIGHT THIRD-PARTY-NOTICES "$root/LICENSES/"
b=${BANANA_BUILD:-dev}
{
    echo "Banana OS build $b - where the source code of everything on this image is"
    echo
    if [ "$b" = dev ]; then
        echo "This image was built from a working copy of https://github.com/qcom-toolbox/Banana-OS;"
        echo "its ports/<name>/build.sh scripts fetch each program's upstream source."
    else
        echo "Banana_OS-sources.tar, next to this image in the release:"
        echo "  https://github.com/qcom-toolbox/Banana-OS/releases/tag/build-$b"
        echo "has the upstream source archives of every program on it (as the build"
        echo "scripts fetched them, with their SHA-256 in its SOURCES.txt) and the"
        echo "Banana OS repository at commit ${BANANA_COMMIT:-} (its scripts, patches and"
        echo "Banana OS itself)."
    fi
    echo
    echo "The licences are in this folder; THIRD-PARTY-NOTICES says which applies to what."
} > "$root/LICENSES/SOURCES.txt"

printf '%s %s\n' "${BANANA_BUILD:-dev}" "${BANANA_COMMIT:-unknown}" > "$root/BUILD.TXT"
# (not bios.bin: xorriso writes its boot info table into it)
python3 tools/iso_sums.py "$root" $files efi.img
# (those of the apps: filled in below, in the finished image)
case " $kernels " in *" 64 "*) printf '%2048s' '' > "$root/SYSTEM.SUM" ;; esac
sys=""
lb=""
case " $kernels " in
    *" 64 "*) # the apps, installed (tools/mk_sysapps.py): the kernel mounts this
              # folder at /system, and they run from there
              # (zisofs: compressed in 128 KB blocks, read a block at a time)
              sys=${SYSAPPS_DIR:?mkiso: a 64-bit image needs SYSAPPS_DIR}
              [ -f "$sys/trees" ] || { echo "mkiso: no $sys/trees" >&2; exit 2; }
              lb=${LADYBIRD_DIR:-}
              if [ -n "$lb" ]; then
                  [ -x "$lb/bin/ladybird" ] || { echo "mkiso: no $lb/bin/ladybird" >&2; exit 2; }
                  tree=build/treeapp-$(basename "$out" .iso)
                  rm -rf "$tree"
                  python3 tools/mk_treeapp.py "$lb" ports/ladybird/manifest "${CRC32C_SUM:-build/crc32c_sum}" "$tree" "$sys"
              fi ;;
esac
# (-graft-points: those folders taken where they are, not copied first)
set -- "$root"
if [ -n "$sys" ]; then set -- "$@" "/system=$sys"; fi
if [ -n "$lb" ]; then
    set -- "$@" "/system/apps/ladybird=$lb"
    for f in manifest .files .builtin; do set -- "$@" "/system/apps/ladybird/$f=$tree/$f"; done
    for f in trees links index; do set -- "$@" "/system/$f=$tree/lists/$f"; done
fi
if [ -n "$sys" ]; then
    set -- "$@" -- -zisofs level=9:block_size=128k -set_filter_r --zisofs /system/apps /system/unpack /system/extras --
    if [ -n "$lb" ]; then set -- "$@" -set_filter_r --remove-all-filters /system/apps/ladybird --; fi
fi
xorriso -as mkisofs -quiet -o "$out" -R -J -joliet-long -V BANANA_OS \
    -b boot/bios.bin -no-emul-boot -boot-load-size 4 -boot-info-table \
    -eltorito-alt-boot -e efi.img -no-emul-boot -graft-points "$@"
python3 tools/mkimage.py "$out" loader/mbr.bin
if [ -n "$sys" ]; then python3 tools/iso_sums.py --system "$out"; fi

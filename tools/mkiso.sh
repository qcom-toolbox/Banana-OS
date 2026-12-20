#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# mkiso.sh OUT.iso KERNELS [EXTRAS_DIR] - one Banana OS image (BIOS and UEFI,
# CD and USB stick / disk) with the kernels named in KERNELS ("32", "64" or
# "32 64": /boot/kernel.bin, /boot/kernel64.bin - the boot menu starts one
# that is there), the licences and notices in /LICENSES, and the packages of
# EXTRAS_DIR in /EXTRAS (the all-in-one image: installed from there,
# kernel/builtin_apps.c). Run by the Makefile, after the kernels and the
# loaders are built. LADYBIRD_DIR (environment; 64-bit images only): the
# Ladybird browser's folder (bin/, share/ - ports/ladybird/stage.sh) as an
# app of the image's, /system/apps/ladybird (tools/mk_treeapp.py: its
# manifest is ports/ladybird/manifest), stored as it is (not compressed:
# its programs start as fast as from a disk).
# SYSAPPS_DIR (environment; 64-bit images only): the built-in apps,
# installed (tools/mk_sysapps.py), as the image's /system.
set -eu
out=$1
kernels=$2
extras=${3:-}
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

if [ -n "$extras" ]; then
    mkdir -p "$root/EXTRAS"
    for f in "$extras"/*; do
        [ -f "$f" ] || continue
        b=$(basename "$f" | tr 'a-z' 'A-Z')
        cp "$f" "$root/EXTRAS/$b"
        files="$files EXTRAS/$b"
    done
fi

printf '%s %s\n' "${BANANA_BUILD:-dev}" "${BANANA_COMMIT:-unknown}" > "$root/BUILD.TXT"
# (not bios.bin: xorriso writes its boot info table into it)
python3 tools/iso_sums.py "$root" $files efi.img
graft=""
graft2=""
gmf=""
gfl=""
gbi=""
gtr=""
case " $kernels " in
    *" 64 "*) if [ -n "${LADYBIRD_DIR:-}" ]; then
                  [ -x "$LADYBIRD_DIR/bin/ladybird" ] || { echo "mkiso: no $LADYBIRD_DIR/bin/ladybird" >&2; exit 2; }
                  tree=build/treeapps-$(basename "$out" .iso)
                  rm -rf "$tree"
                  python3 tools/mk_treeapp.py ladybird "$LADYBIRD_DIR" ports/ladybird/manifest "${CRC32C_SUM:-build/crc32c_sum}" "$tree/ladybird"
                  graft="/system/apps/ladybird=$LADYBIRD_DIR"
                  gmf="/system/apps/ladybird/manifest=$tree/ladybird/manifest"
                  gfl="/system/apps/ladybird/.files=$tree/ladybird/.files"
                  gbi="/system/apps/ladybird/.builtin=$tree/ladybird/.builtin"
                  gtr="/system/trees=$tree/trees"
              fi
              # the built-in apps, installed (tools/mk_sysapps.py): the live
              # system mounts them from there instead of unpacking them into RAM
              # (zisofs: compressed in 128 KB blocks, read a block at a time)
              if [ -n "${SYSAPPS_DIR:-}" ]; then
                  [ -d "$SYSAPPS_DIR/apps" ] || { echo "mkiso: no $SYSAPPS_DIR/apps" >&2; exit 2; }
                  graft2="/system=$SYSAPPS_DIR"
              fi ;;
esac
# (-graft-points: Ladybird's folder taken where it is, not copied first)
xorriso -as mkisofs -quiet -o "$out" -R -J -joliet-long -V BANANA_OS \
    -b boot/bios.bin -no-emul-boot -boot-load-size 4 -boot-info-table \
    -eltorito-alt-boot -e efi.img -no-emul-boot -graft-points "$root" ${graft2:+"$graft2"} ${graft:+"$graft"} \
    ${gmf:+"$gmf"} ${gfl:+"$gfl"} ${gbi:+"$gbi"} ${gtr:+"$gtr"} \
    ${graft2:+-- -zisofs level=9:block_size=128k -set_filter_r --zisofs /system/apps /system/unpack --} \
    ${graft:+-- -set_filter_r --remove-all-filters /system/apps/ladybird --}
python3 tools/mkimage.py "$out" loader/mbr.bin

#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# pciutils 3.15.0 (GPL-2.0-or-later) for Banana OS: /bin/lspci - the
# kernel's own command on the 64-bit system before. It reads the PCI devices
# the Linux way, /proc/bus/pci (kernel/procfs.c: the list and each function's
# configuration space, read-only), and their names from pci.ids
# (/apps/pciutils/pci.ids, the one in pciutils' release). Only that way is
# built: sysfs, the I/O ports, /dev/mem and ECAM are Linux's or ring 0's.
# setpci is not: /proc/bus/pci cannot be written. Built into the 64-bit system.
#     ports/pciutils/build.sh <output.bpk>
[ -n "$1" ] || { echo "usage: $0 <output.bpk>"; exit 1; }
OUT=$(realpath -m "$1")
. "$(dirname "$0")/../port.sh"
port_fetch pciutils 3.15.0 c02940f430841ecf158d5d9a50007afc4d5353c8678a2455003ca0b2c4e9f5ff \
    https://mirrors.edge.kernel.org/pub/software/utils/pciutils/pciutils-3.15.0.tar.xz \
    https://www.kernel.org/pub/software/utils/pciutils/pciutils-3.15.0.tar.xz
CC=$SDK/tools/banana-cc

# built from scratch when the compiler, the SDK's headers or this script change
SUM=$( (echo 1; cat "$CC" "$0"; find "$SDK/include" -name '*.h' | LC_ALL=C sort | xargs cat) | sha256sum | cut -d" " -f1)
if [ "$(cat "$B/.built" 2>/dev/null)" != "$SUM" ]; then
    rm -rf "$B"
    mkdir -p "$B"
    cp -a "$SRC/." "$B/"
    cd "$B"
    # (lib/configure's choice for Linux, less what is not /proc/bus/pci:
    #  written here, so make does not run it)
    cat > lib/config.h <<'H'
#define PCI_CONFIG_H
#define PCI_ARCH_X86_64
#define PCI_OS_LINUX
#define PCI_HAVE_PM_LINUX_PROC
#define PCI_PATH_PROC_BUS_PCI "/proc/bus/pci"
#define PCI_HAVE_64BIT_ADDRESS
#define PCI_HAVE_PM_DUMP
#define PCI_IDS "pci.ids"
#define PCI_PATH_IDS_DIR "/apps/pciutils"
#define PCILIB_VERSION "3.15.0"
#define PCILIB_DATE_AMIGAOS "05.04.2026"
H
    cat > lib/config.mk <<'M'
WITH_LIBS=
LIBEXT=so
EXEEXT=
LSPCIDIR=$(BINDIR)
PCILIB=$(LIBNAME).a
LDLIBS=$(WITH_LIBS)
LIB_LDLIBS=
PCILIBPC=$(LIBNAME).pc
PCIIMPLIB=$(PCILIB)
PCI_CONFIG_H=1
PCI_ARCH_X86_64=1
PCI_OS_LINUX=1
PCI_HAVE_PM_LINUX_PROC=1
PCI_HAVE_64BIT_ADDRESS=1
PCI_HAVE_PM_DUMP=1
PCI_IDS=pci.ids
PCI_PATH_IDS_DIR=/apps/pciutils
PCILIB_VERSION=3.15.0
M
    make lspci CC="$CC" AR=ar RANLIB=ranlib HOST=x86_64-linux PREFIX=/usr IDSDIR=/apps/pciutils \
        ZLIB=no DNS=no SHARED=no LIBKMOD=no HWDB=no OPT=-O2 > make.log 2>&1 \
        || { grep -E "error:|Error [0-9]|undefined" make.log | head -30; exit 1; }
    echo "$SUM" > .built
fi
cd "$B"
port_package "$OUT" name=pciutils title=pciutils version=$PORT_VER type=console \
    "description=pciutils' lspci: the PCI devices, from /proc/bus/pci (in /bin)" \
    "author=Martin Mares and the pciutils developers" "category=System" bin=lspci \
    -- lspci pci.ids

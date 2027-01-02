# SPDX-License-Identifier: GPL-3.0-or-later
# Banana OS 0.6 Makefile
# Requires: nasm, gcc-multilib, ld, objcopy, python3, xorriso, mtools
#
# Builds two kernels from the same sources - kernel.bin (i386, 32-bit) and
# kernel64.bin (x86_64, long mode) - and one ISO that boots on BIOS and
# UEFI machines, from a CD, a USB stick or a hard disk, with Banana OS's own
# boot loader (loader/: Banana Boot); its menu starts the 64-bit kernel
# when the CPU can.

CC      = gcc
# (for the few programs that run during the build)
HOSTCC ?= gcc
export HOSTCC
.DEFAULT_GOAL := all
WARN    = -Wall -Wextra
INCS    = -I kernel -I drivers -I gpu -I fs -I gui -I shell -I net -I crypto -I usb -I web -I media
COMMON  = -ffreestanding -fno-stack-protector -fno-pic -nostdlib -nostdinc \
          -fno-asynchronous-unwind-tables $(WARN) -O2 \
          -mno-sse -mno-sse2 -mno-mmx -mno-3dnow $(INCS)

# 32-bit
CFLAGS  = -m32 -mstackrealign $(COMMON) -MMD -MP
LDFLAGS = -m elf_i386 -nostdlib -T boot/linker.ld
# 64-bit: no red zone (interrupts run on the same stack), small code model
# (everything below 2 GiB), no SSE (so interrupt handlers need not save it)
# x86-64-v1 baseline (any 64-bit x86): newer features only through CPUID
# checks at run time (kernel/fpu.c XSAVE/AVX with OSXSAVE+XGETBV, RDRAND, PCID).
# A function with an array or a variable whose address goes round checks at its
# end that nothing was written past it (kernel/stackguard.c)
CFLAGS64  = -m64 -march=x86-64 -mtune=generic -mcmodel=small -mno-red-zone -fno-pie $(COMMON) -MMD -MP \
            -fstack-protector-strong -mstack-protector-guard=global $(THUNKS64)
# its indirect jumps and calls go through kernel/spec64.asm (kernel/spec.h: Spectre v2)
THUNKS64  = -mindirect-branch=thunk-extern -mindirect-branch-register -fcf-protection=none
LDFLAGS64 = -m elf_x86_64 -nostdlib -z max-page-size=0x1000 -T boot/linker64.ld
AS      = nasm

# 64-bit division/modulo helpers (__udivdi3 & co.) used by the crypto and
# image-decoding code on 32-bit x86.
LIBGCC   := $(shell $(CC) -m32 -print-libgcc-file-name)
LIBGCC64 := $(shell $(CC) -m64 -print-libgcc-file-name)

WEBP_SRCS = $(wildcard third_party/libwebp/src/dec/*.c third_party/libwebp/src/dsp/*.c third_party/libwebp/src/utils/*.c)

C_SRCS   = $(wildcard kernel/*.c) $(wildcard drivers/*.c) $(wildcard gpu/*.c) $(wildcard fs/*.c) $(wildcard gui/*.c) $(wildcard shell/*.c) $(wildcard net/*.c) \
           $(wildcard crypto/*.c) $(wildcard usb/*.c) $(wildcard web/*.c) $(wildcard media/*.c) \
           third_party/stb/stb_image_impl.c $(wildcard third_party/igc/*.c) $(wildcard third_party/rge/*.c) $(wildcard third_party/uacpi/source/*.c) \
           third_party/radeon/atom.c third_party/radeon/evergreen_gfx.c third_party/radeon/r600_gfx.c third_party/radeon/ni_gfx.c third_party/radeon/evergreen_golden.c third_party/radeon/radeon_cs_check.c third_party/radeon/evergreen_wm.c third_party/amdgpu/dce_v11_0_wm.c
ASM_SRCS   = boot/boot.asm kernel/isr.asm kernel/task_switch.asm kernel/appcall.asm kernel/exbin.asm kernel/frameworkbin.asm gui/fontzbin.asm kernel/appbin.asm kernel/s3_resume.asm build/licences.asm
ASM_SRCS64 = boot/boot64.asm kernel/isr64.asm kernel/task_switch64.asm kernel/appcall64.asm kernel/spec64.asm kernel/kpti64.asm kernel/exbin.asm gui/fontzbin.asm gui/landscapebin.asm kernel/appbin.asm kernel/smp_tramp.asm kernel/s3_resume.asm build/licences.asm
gui/landscapebin.o gui/landscapebin.o64: $(wildcard assets/wallpapers/landscapes/*.jpg)

kernel/frameworkbin.o: $(wildcard web/fixtures/* web/fixtures/astro/* web/fixtures/astro/_astro/*) $(wildcard web/test/cases/mutation_observer*.html)

# the licences built into the kernel (kernel/licences.c: /usr/share/licenses/banana-os)
LICENCE_FILES = LICENSE COPYRIGHT THIRD-PARTY-NOTICES $(sort $(wildcard LICENSES/*.txt))
build/licences.asm build/licences.h &: $(LICENCE_FILES) tools/mklicences.py
	mkdir -p build
	python3 tools/mklicences.py build/licences.asm build/licences.h $(LICENCE_FILES)
kernel/licences.o kernel/licences.o64: build/licences.h

# the boot object must come first: it carries the Multiboot2 header
OBJS     = $(ASM_SRCS:.asm=.o) $(C_SRCS:.c=.o)
# (64-bit: HTTP, TLS and their ciphers are apps/fetchd's and apps/repod's)
# (and pages, their styles and scripts are apps/webworker's, what tabs and web views
# are apps/webhost's; the desktop is apps/desktop)
NOT64    = $(addprefix net/,http.c tls.c tls12.c x509.c roots.c ntlm.c credssp.c) $(addprefix crypto/,x25519.c p256.c pkverify.c rsa.c selftest.c) \
           $(addprefix web/,arena.c html.c css.c layout.c page.c render.c svg.c script.c script_es.c script_lib.c script_bigint.c \
             script_typed.c jsdom.c canvas.c webgl.c regex.c framework_fixtures.c framework_test.c site_test.c image_decode.c \
             browser.c webview.c media.c remote_page.c web_policy.c) \
           $(addprefix gui/,gui.c appwin.c toast.c nettray.c calpanel.c emojipick.c startmenu.c popuphost.c ctxmenu.c \
             filechooser.c fileicons.c kbnav.c progicons.c vecicon.c textbuf.c winframe.c) \
           kernel/builtin_apps.c kernel/examples.c
# (the apps are files of its image, /system: tools/mk_sysapps.py)
OBJS64   = $(patsubst %.asm,%.o64,$(filter-out kernel/appbin.asm kernel/exbin.asm,$(ASM_SRCS64))) $(patsubst %.c,%.o64,$(filter-out $(NOT64),$(C_SRCS)))
DEPS     = $(C_SRCS:.c=.d) $(C_SRCS:.c=.o64.d)

# QEMU: an Intel e1000 NIC on user-mode (NAT) networking - Banana OS gets
# 10.0.2.15 by DHCP and real Internet access through the host.
# qemu-system-x86_64 runs both kernels (pick 32-bit in the boot menu).
QEMU      = qemu-system-x86_64
QEMU_BASE = -cdrom Banana_OS.iso -m 256 -serial stdio
QEMU_NET  = -nic user,model=e1000
# UEFI firmware for `make run-uefi` (Debian/Ubuntu package: ovmf)
OVMF     ?= $(firstword $(wildcard /usr/share/ovmf/OVMF.fd /usr/share/OVMF/OVMF.fd /usr/share/qemu/OVMF.fd))

.PHONY: all clean run run-uefi run-32 run-rtl8139 run-headless run-tap

all: Banana_OS.iso

%.o: %.c
	$(CC) $(CFLAGS) -c $< -o $@

%.o: %.asm
	$(AS) -f elf32 $< -o $@

%.o64: %.c
	$(CC) $(CFLAGS64) -MF $@.d -c $< -o $@

kernel/isr64.o64 kernel/appcall64.o64: kernel/ret64.inc
%.o64: %.asm
	$(AS) -f elf64 $< -o $@

# Portable AML interpreter, using native kernel callbacks and freestanding types.
UACPI_FLAGS = -I third_party/uacpi/include -I third_party/uacpi/platform \
              -DUACPI_OVERRIDE_TYPES -DUACPI_USE_BUILTIN_STRING \
              -DUACPI_DEFAULT_LOOP_TIMEOUT_SECONDS=2 -DUACPI_DEFAULT_MAX_CALL_STACK_DEPTH=64
$(patsubst %.c,%.o,$(wildcard third_party/uacpi/source/*.c)) drivers/aml_host.o drivers/laptop.o: CFLAGS += $(UACPI_FLAGS)
$(patsubst %.c,%.o64,$(wildcard third_party/uacpi/source/*.c)) drivers/aml_host.o64 drivers/laptop.o64: CFLAGS64 += $(UACPI_FLAGS)

# the libc routines themselves must never be "optimized" into calls to
# themselves (GCC turns copy/fill loops into memcpy/memset calls)
kernel/kstring.o: CFLAGS += -fno-builtin -fno-tree-loop-distribute-patterns
kernel/kstring.o64: CFLAGS64 += -fno-builtin -fno-tree-loop-distribute-patterns

# Decoder-only libwebp: scalar C, no host libc, SIMD or OS threads.
WEBP_FLAGS = -I third_party/libwebp -I third_party/libwebp/libc -DHAVE_CONFIG_H -DNDEBUG
$(WEBP_SRCS:.c=.o): CFLAGS += $(WEBP_FLAGS)
$(WEBP_SRCS:.c=.o64): CFLAGS64 += $(WEBP_FLAGS)
kernel/image.o: CFLAGS += $(WEBP_FLAGS)
kernel/image.o64: CFLAGS64 += $(WEBP_FLAGS)

# vendored image decoder: only the shim headers in third_party/stb/libc
STB_FLAGS = -I third_party/stb/libc -Wno-unused-function -Wno-sign-compare \
            -Wno-unused-parameter -Wno-implicit-fallthrough -Wno-type-limits
third_party/stb/stb_image_impl.o: CFLAGS += $(STB_FLAGS)
third_party/stb/stb_image_impl.o64: CFLAGS64 += $(STB_FLAGS)
# vendored AtomBIOS interpreter (Linux's radeon atom.c, MIT): its own warnings left as upstream has them
RADEON_ATOM_FLAGS = -Wno-unused-parameter -Wno-sign-compare
$(patsubst %.c,%.o,$(wildcard third_party/radeon/*.c)): CFLAGS += $(RADEON_ATOM_FLAGS)
$(patsubst %.c,%.o64,$(wildcard third_party/radeon/*.c)): CFLAGS64 += $(RADEON_ATOM_FLAGS)

kernel.bin: $(OBJS)
	ld $(LDFLAGS) -o $@ $^ $(LIBGCC)

# two passes: the second links in the kernel's symbol table (prof: function
# names), after all the code - which mkksyms.py --same checks did not move
# the system call numbers did not move (abi/syscalls.list, docs/ABI.md)
build/abi-check.stamp: sdk/include/banana_api.h abi/syscalls.list tools/gen_syscalls.py
	mkdir -p build
	GEN_SYSCALLS_TMP=build python3 tools/gen_syscalls.py --check --stamp $@

kernel64.bin: $(OBJS64) tools/mkksyms.py build/abi-check.stamp
	ld $(LDFLAGS64) -o $@.pass1 $(OBJS64) $(LIBGCC64)
	mkdir -p build
	python3 tools/mkksyms.py $@.pass1 build/ksyms64.bin
	printf '.section .ksyms,"a"\n.globl g_ksyms\n.balign 4\ng_ksyms:\n.incbin "build/ksyms64.bin"\n' > build/ksyms64.S
	as --64 -o build/ksyms64.o build/ksyms64.S
	ld $(LDFLAGS64) -o $@ $(OBJS64) build/ksyms64.o $(LIBGCC64)
	python3 tools/mkksyms.py --same $@.pass1 $@
	rm -f $@.pass1

# grub-mkrescue adds a UEFI boot image when the x86_64-efi GRUB modules
# are installed (grub-efi-amd64-bin) - the ISO then boots BIOS and UEFI
# ── Banana Boot (loader/): the boot loader ──────────────────────────────
# the MBR (USB sticks, hard disks)
loader/mbr.bin: loader/mbr.asm
	$(AS) -f bin $< -o $@

# the BIOS loader: 16-bit entries + 32-bit C, one flat file loaded at 0x8000
LOADER_CFLAGS32 = -m32 -march=i686 -Os -ffreestanding -fno-pic -fno-pie -fno-stack-protector \
                  -fno-asynchronous-unwind-tables -mgeneral-regs-only -fno-delete-null-pointer-checks \
                  --param=min-pagesize=0 $(WARN)
loader/bios.bin: loader/bios.asm loader/bios.c loader/common.h loader/boot_ui.h loader/boot_font.h loader/bios.ld
	$(AS) -f elf32 loader/bios.asm -o loader/bios_asm.o
	$(CC) $(LOADER_CFLAGS32) -c loader/bios.c -o loader/bios_c.o
	ld -m elf_i386 -T loader/bios.ld -o $@ loader/bios_asm.o loader/bios_c.o

# the UEFI loaders: position-independent C turned into PE programs - for
# 64-bit (BOOTX64.EFI) and 32-bit (BOOTIA32.EFI) firmware. They must have no
# relocations (they run wherever the firmware puts them), must not hold the
# "set banana_medium" line (`install` patches that, and the Secure Boot
# signature covers every byte: it is in EFI/BananaOS/medium.cfg), and they
# hold the SHA-256 of both kernels (under Secure Boot they start no other).
LOADER_CFLAGS_EFI = -O2 -ffreestanding -fpie -fno-stack-protector -fno-stack-check -fshort-wchar \
                    -mgeneral-regs-only -fno-asynchronous-unwind-tables -fvisibility=hidden $(WARN)
EFI_DEPS = loader/efi.c loader/efi.h loader/common.h loader/boot_ui.h loader/boot_font.h loader/sha256.h loader/kernel_hashes.h

loader/kernel_hashes.h: kernel.bin kernel64.bin
	{ echo "/* made by the Makefile: the kernels this loader starts under Secure Boot */"; \
	  echo "static const u8 KERNEL32_SHA256[32] = { $$(sha256sum kernel.bin | cut -c1-64 | sed 's/../0x&,/g') };"; \
	  echo "static const u8 KERNEL64_SHA256[32] = { $$(sha256sum kernel64.bin | cut -c1-64 | sed 's/../0x&,/g') };"; } > $@

# Secure Boot: signed with Banana OS's key when it is here (CI: a secret);
# without it the loaders are built unsigned and boot with Secure Boot off
SB_KEY  ?= $(HOME)/.banana-secureboot/banana-sb.key
SB_CERT  = loader/keys/banana-sb.crt
define efi_finish
	python3 tools/efi_relocs.py $(1)
	objcopy -j .text -j .reloc -j .got -j .data -j .dynamic -j .rela -j .rel -j .dynsym -O $(2) --subsystem=10 $(1) $@.unsigned
	@if grep -q "set banana_medium" $@.unsigned; then echo "$@ holds the medium line: install would break its signature"; exit 1; fi
	@if [ -f "$(SB_KEY)" ]; then sbsign --key "$(SB_KEY)" --cert $(SB_CERT) --output $@ $@.unsigned; \
	 else cp $@.unsigned $@; echo "note: no Secure Boot key at $(SB_KEY) - $@ is not signed"; fi
endef

loader/BOOTX64.EFI: $(EFI_DEPS) loader/tramp.S loader/efi.lds
	$(CC) -m64 -mno-red-zone $(LOADER_CFLAGS_EFI) -c loader/efi.c -o loader/efi64.o
	$(CC) -m64 -c loader/tramp.S -o loader/tramp64.o
	ld -m elf_x86_64 -nostdlib -pie --no-dynamic-linker -z nocombreloc -T loader/efi.lds -o loader/bootx64.so loader/efi64.o loader/tramp64.o
	$(call efi_finish,loader/bootx64.so,efi-app-x86_64)

loader/BOOTIA32.EFI: $(EFI_DEPS) loader/tramp32.S loader/efi32.lds
	$(CC) -m32 -malign-double $(LOADER_CFLAGS_EFI) -c loader/efi.c -o loader/efi32.o
	$(CC) -m32 -c loader/tramp32.S -o loader/tramp32.o
	ld -m elf_i386 -nostdlib -pie --no-dynamic-linker -z nocombreloc -T loader/efi32.lds -o loader/bootia32.so loader/efi32.o loader/tramp32.o
	$(call efi_finish,loader/bootia32.so,efi-app-ia32)

# Banana OS's keys as signed UEFI variables (efitools), for the menu's
# "Enroll" in Secure Boot's setup mode: db and KEK appended to, then PK
SB_OWNER = 9a5f3e1c-62b4-4d2a-b6f1-ba5a5a0b0057
loader/keys/PK.auth: $(SB_CERT)
	@if [ -f "$(SB_KEY)" ]; then \
	    cert-to-efi-sig-list -g $(SB_OWNER) $(SB_CERT) loader/keys/banana.esl && \
	    sign-efi-sig-list -a -k "$(SB_KEY)" -c $(SB_CERT) db  loader/keys/banana.esl loader/keys/db.auth && \
	    sign-efi-sig-list -a -k "$(SB_KEY)" -c $(SB_CERT) KEK loader/keys/banana.esl loader/keys/KEK.auth && \
	    sign-efi-sig-list    -k "$(SB_KEY)" -c $(SB_CERT) PK  loader/keys/banana.esl $@; \
	 else rm -f $@; touch loader/keys/.nokey; fi

# the images (tools/mkiso.sh): the boot loaders, the kernels named, their EFI
# system partition, the licences, and the all-in-one's extra packages.
# Banana_OS.iso has the kernels of ISO_KERNELS (both by default - make, make
# run; the release's is "64"), Banana_OS-32.iso the 32-bit one alone.
ISO_KERNELS ?= 32 64
# the all-in-one's packages on the image (FULL=1, below: JAVA_BPK)
FULL ?=
JAVA_PKG :=
ifeq ($(FULL),1)
ifeq ($(strip $(JAVA_BPK)),)
$(error FULL=1 needs JAVA_BPK=.../java.bpk)
endif
JAVA_PKG := build/java/java.bpk
build/java/java.bpk: $(JAVA_BPK)
	rm -rf $(@D) && mkdir -p $(@D)
	python3 sdk/tools/bpkg check "$<"
	cp "$<" $@
endif
ISO_DEPS = loader/mbr.bin loader/bios.bin loader/BOOTX64.EFI loader/BOOTIA32.EFI loader/keys/PK.auth loader/keys/BananaOS.cer \
           tools/mkiso.sh tools/format_efi.py tools/mkimage.py tools/iso_sums.py build/build_info.h \
           LICENSE COPYRIGHT THIRD-PARTY-NOTICES $(wildcard LICENSES/*)
.PHONY: iso-kernels-input
iso-kernels-input:
build/iso-kernels.txt: iso-kernels-input
	mkdir -p build
	echo '$(ISO_KERNELS) $(FULL)' > $@.tmp
	cmp -s $@.tmp $@ && rm $@.tmp || mv $@.tmp $@
# Ladybird, the browser (LADYBIRD_DIR: its staged folder - bin/ and share/,
# ports/ladybird/stage.sh; the CI's ladybird job makes it): an app of the
# image (/system/apps/ladybird, tools/mkiso.sh). Without it, the image has
# the kernel's browser alone.
LADYBIRD_DIR ?=
.PHONY: ladybird-input
ladybird-input:
build/ladybird-dir.txt: ladybird-input
	mkdir -p build
	{ echo '$(LADYBIRD_DIR)'; $(if $(strip $(LADYBIRD_DIR)),ls -lR --time-style=+%s '$(LADYBIRD_DIR)';) true; } > $@.tmp
	cmp -s $@.tmp $@ && rm $@.tmp || mv $@.tmp $@
Banana_OS.iso: kernel.bin kernel64.bin $(ISO_DEPS) build/iso-kernels.txt build/ladybird-dir.txt build/sysapps64.stamp tools/mk_treeapp.py ports/ladybird/manifest
	SYSAPPS_DIR=build/sysapps64 LADYBIRD_DIR='$(LADYBIRD_DIR)' BANANA_BUILD='$(BANANA_BUILD)' BANANA_COMMIT='$(BANANA_COMMIT)' sh tools/mkiso.sh $@ '$(ISO_KERNELS)'

Banana_OS-32.iso: kernel.bin kernel64.bin $(ISO_DEPS)
	BANANA_BUILD='$(BANANA_BUILD)' BANANA_COMMIT='$(BANANA_COMMIT)' sh tools/mkiso.sh $@ 32

run: Banana_OS.iso
	$(QEMU) $(QEMU_BASE) $(QEMU_NET)

# the same ISO on UEFI firmware (OVMF)
run-uefi: Banana_OS.iso
	@test -n "$(OVMF)" || { echo "OVMF not found: apt install ovmf (or make run-uefi OVMF=/path/OVMF.fd)"; exit 1; }
	$(QEMU) -bios $(OVMF) $(QEMU_BASE) $(QEMU_NET)

# a 32-bit-only CPU: the boot menu falls back to the 32-bit kernel
run-32: Banana_OS.iso
	qemu-system-i386 $(QEMU_BASE) $(QEMU_NET)

# same, with the Realtek RTL8139 NIC instead of the e1000
run-rtl8139: Banana_OS.iso
	$(QEMU) $(QEMU_BASE) -nic user,model=rtl8139

# no window: the shell runs on this terminal through the serial console
run-headless: Banana_OS.iso
	$(QEMU) $(QEMU_BASE) $(QEMU_NET) -display none

# bridged networking on the host's LAN (needs a tap device + root, see README)
run-tap: Banana_OS.iso
	sudo $(QEMU) $(QEMU_BASE) -netdev tap,id=n0,ifname=tap0,script=no,downscript=no \
	    -device e1000,netdev=n0

clean:
	for e in $(EXAMPLES); do $(MAKE) -s -C sdk/examples/$$e clean; done
	rm -f $(EXAMPLE_BPKZ)
	rm -rf build/fonts
	for a in $(APPS) $(APPS64) terminal webworker webmedia webgl drvhost; do $(MAKE) -s -C apps/$$a clean; done
	for d in $(DRIVER_EXAMPLES); do $(MAKE) -s -C driver-sdk/examples/$$d clean; done
	rm -f banana-sdk.tar.gz
	rm -f $(OBJS) $(OBJS64) $(DEPS) kernel.bin kernel64.bin Banana_OS.iso Banana_OS-32.iso build/builtin-meta-*.bin build/libjsworker-x86_64.bpk.z
	rm -rf isoroot build/iso-* build/java build/treeapp-* build/sysapps64 build/sysapps64.stamp build/crc32c_sum
	rm -f loader/*.o loader/*.so loader/*.bin loader/*.EFI loader/*.unsigned loader/kernel_hashes.h \
	      loader/keys/*.esl loader/keys/*.auth loader/keys/.nokey


# ── SDK: example apps (packages in /usr/share/extras) and the tarball ──
EXAMPLES     = gl3test glinfo gles2 hello languages guess paint clock tones mandel threads webview gears cltest systest posixtest mousetest shelltest
EXAMPLE_BPKS = $(foreach e,$(EXAMPLES),sdk/examples/$(e)/$(e).bpk)
EXAMPLE_BPKZ = $(EXAMPLE_BPKS:.bpk=.bpk.z)
# mlibc, once it is there (sdk/banana.mk, apps/app.mk and ports/port.sh build
# it when it is not). The examples' 64-bit programs use the image's
# /lib/libc.so (DYNAMIC=1); ports/mlibc/build.sh builds them with their own
MLIBC_LIBS = $(wildcard ports/mlibc/build/sysroot/lib/libc.a ports/mlibc/build/sysroot/lib/libbanana.a)
SDK_DEPS     = $(wildcard sdk/lib/*.c sdk/lib/*.h sdk/lib/*.py sdk/include/*.h sdk/include/*/*.h) sdk/banana.mk sdk/tools/bpkg sdk/tools/mkexports

define EXAMPLE_RULE
sdk/examples/$(1)/$(1).bpk: $$(wildcard sdk/examples/$(1)/*.c sdk/examples/$(1)/*.h sdk/examples/$(1)/*.sh sdk/examples/$(1)/tests/*) sdk/examples/$(1)/Makefile $$(SDK_DEPS) sdk/graphics.mk $$(MLIBC_LIBS)
	$$(MAKE) -s -C sdk/examples/$(1) DYNAMIC=1
# (in the 32-bit kernel, compressed; the 64-bit image has the packages)
sdk/examples/$(1)/$(1).bpk.z: sdk/examples/$(1)/$(1).bpk
	python3 -c "import sys, zlib; open(sys.argv[2], 'wb').write(zlib.compress(open(sys.argv[1], 'rb').read(), 9))" $$< $$@
endef
$(foreach e,$(EXAMPLES),$(eval $(call EXAMPLE_RULE,$(e))))

kernel/exbin.o: $(EXAMPLE_BPKZ)

# ── the apps that come with Banana OS (apps/), for both systems: on the 64-bit
# one's image installed (SYSAPPS64), in the 32-bit kernel compressed and
# installed at boot (kernel/builtin_apps.c). FFmpeg, for some of them, is
# built once by ports/ffmpeg/build.sh (the first build takes a while).
APPS     = mediaplayer music amethyst photos camera code store taskmgr notepad devmgr diskmgr files settings browser launcher installer startmenu nettray calpanel emojipick sheets writer
APP_DEPS = $(SDK_DEPS) ports/ffmpeg/build.sh
APP_MLIBC  = apps/app.mk sdk/graphics.mk $(MLIBC_LIBS)
# the sources an app takes from elsewhere, as its Makefile names them (../diskmgr/dpcmd.c)
APP_SHARED = $(wildcard $(patsubst ../%,apps/%,$(filter ../%.c,$(file < apps/$(1)/Makefile))))
define APP_RULE
# (&: one recipe makes both - two at once raced in its folder. The 32-bit one
# with the SDK's library; the 64-bit one with mlibc, where the app's Makefile
# includes apps/app.mk)
apps/$(1)/$(1)-i686.bpk.z apps/$(1)/$(1)-x86_64.bpk.z &: $$(wildcard apps/$(1)/*.c) $$(call APP_SHARED,$(1)) apps/$(1)/Makefile $$(APP_DEPS) $$(APP_MLIBC)
	$$(MAKE) -C apps/$(1) $(1)-i686.bpk.z
	$$(MAKE) -C apps/$(1) $(1)-x86_64.bpk.z
endef
$(foreach a,$(APPS),$(eval $(call APP_RULE,$(a))))
# (the desktop's own drawing code and languages, compiled into it: apps/kport)
apps/taskmgr/taskmgr-i686.bpk.z apps/taskmgr/taskmgr-x86_64.bpk.z: apps/kport/kport.c apps/kport/kport.h apps/taskmgr/taskmgr.h \
    gui/gfx.c gui/gfx.h gui/kbnav.c gui/ctxmenu.c gui/i18n.c gui/font8x8.c $(wildcard gui/lang_*.c)
apps/diskmgr/diskmgr-i686.bpk.z apps/diskmgr/diskmgr-x86_64.bpk.z: apps/kport/kport.c apps/kport/kport.h apps/diskmgr/diskmgr.h     apps/diskmgr/dpcmd.c fs/diskpart.h gui/gfx.c gui/gfx.h gui/kbnav.c gui/ctxmenu.c gui/i18n.c     gui/font8x8.c $(wildcard gui/lang_*.c)
apps/settings/settings-i686.bpk.z apps/settings/settings-x86_64.bpk.z: apps/kport/kport.c apps/kport/kport.h apps/kport/kfs.c apps/settings/sx.h apps/settings/stapp.h gui/filechooser.c gui/nameorder.h gui/fileicons.c gui/vecicon.c gui/vecicon.h gui/gfx.c gui/gfx.h gui/kbnav.c gui/ctxmenu.c gui/i18n.c gui/font8x8.c $(wildcard gui/lang_*.c)
apps/browser/browser-i686.bpk.z apps/browser/browser-x86_64.bpk.z: apps/kport/kport.c apps/kport/kport.h apps/kport/kfs.c apps/browser/bhist.h gui/filechooser.c gui/nameorder.h gui/fileicons.c gui/vecicon.c gui/vecicon.h gui/gfx.c gui/gfx.h gui/kbnav.c gui/ctxmenu.c gui/i18n.c gui/font8x8.c kernel/utf8.h sdk/include/banana_api.h $(wildcard gui/lang_*.c)
apps/launcher/launcher-i686.bpk.z apps/launcher/launcher-x86_64.bpk.z: apps/kport/kport.c apps/kport/kport.h apps/launcher/catalog.c apps/launcher/catalog.h gui/gfx.c gui/gfx.h gui/kbnav.c gui/ctxmenu.c gui/i18n.c gui/font8x8.c sdk/include/banana_api.h sdk/include/banana_components.h $(wildcard gui/lang_*.c)
apps/startmenu/startmenu-i686.bpk.z apps/startmenu/startmenu-x86_64.bpk.z: apps/kport/kport.c apps/kport/kport.h apps/kport/kfs.c apps/startmenu/menu.h apps/launcher/catalog.c apps/launcher/catalog.h gui/progicons.c gui/progicons.h gui/fileicons.c gui/vecicon.c gui/vecicon.h gui/gfx.c gui/gfx.h gui/kbnav.c gui/ctxmenu.c gui/i18n.c gui/font8x8.c sdk/include/banana_api.h sdk/include/banana_components.h $(wildcard gui/lang_*.c)
apps/nettray/nettray-i686.bpk.z apps/nettray/nettray-x86_64.bpk.z: apps/kport/kport.c apps/kport/kport.h apps/nettray/netshim.h gui/nettray.c gui/nettray.h gui/gfx.c gui/gfx.h gui/kbnav.c gui/i18n.c gui/font8x8.c net/net.h net/wifi.h net/netdev.h sdk/include/banana_api.h sdk/include/banana_components.h $(wildcard gui/lang_*.c)
apps/calpanel/calpanel-i686.bpk.z apps/calpanel/calpanel-x86_64.bpk.z: apps/kport/kport.c apps/kport/kport.h apps/kport/popupapp.h gui/calpanel.c gui/calpanel.h gui/gfx.c gui/gfx.h gui/kbnav.c gui/i18n.c gui/font8x8.c sdk/include/banana_api.h $(wildcard gui/lang_*.c)
apps/emojipick/emojipick-i686.bpk.z apps/emojipick/emojipick-x86_64.bpk.z: apps/kport/kport.c apps/kport/kport.h apps/kport/popupapp.h gui/emojipick.h gui/gfx.c gui/gfx.h gui/kbnav.c gui/i18n.c gui/font8x8.c sdk/include/banana_api.h $(wildcard gui/lang_*.c)
apps/installer/installer-i686.bpk.z apps/installer/installer-x86_64.bpk.z: apps/kport/kport.c apps/kport/kport.h gui/gfx.c gui/gfx.h gui/kbnav.c gui/kbnav.h gui/i18n.c gui/font8x8.c kernel/utf8.h sdk/include/banana_api.h $(wildcard gui/lang_*.c)
apps/files/files-i686.bpk.z apps/files/files-x86_64.bpk.z: apps/kport/kport.c apps/kport/kport.h apps/files/explorer.h apps/files/fsx.c apps/files/fsx.h apps/files/words.c gui/nameorder.h gui/fileicons.c gui/vecicon.c gui/vecicon.h gui/gfx.c gui/gfx.h gui/kbnav.c gui/ctxmenu.c gui/i18n.c gui/font8x8.c $(wildcard gui/lang_*.c)
apps/devmgr/devmgr-i686.bpk.z apps/devmgr/devmgr-x86_64.bpk.z: apps/kport/kport.c apps/kport/kport.h apps/devmgr/devmgr.h \
    apps/devmgr/devdata.c drivers/devices.h gui/vecicon.c gui/vecicon.h gui/gfx.c gui/gfx.h gui/kbnav.c gui/ctxmenu.c gui/i18n.c \
    gui/font8x8.c $(wildcard gui/lang_*.c)
apps/notepad/notepad-i686.bpk.z apps/notepad/notepad-x86_64.bpk.z: apps/kport/kport.c apps/kport/kport.h apps/kport/kfs.c apps/notepad/notepad.h     gui/textbuf.c gui/filechooser.c gui/nameorder.h gui/fileicons.c gui/vecicon.c gui/vecicon.h gui/gfx.c gui/gfx.h gui/kbnav.c gui/ctxmenu.c gui/i18n.c     gui/font8x8.c $(wildcard gui/lang_*.c)
OFFICE   = $(wildcard apps/office/*.c apps/office/*.h) gui/ttf.c gui/ttf.h apps/repod/inflate.c kernel/deflate.c apps/kport/kport.c apps/kport/kport.h apps/kport/kfs.c \
    gui/filechooser.c gui/nameorder.h gui/fileicons.c gui/vecicon.c gui/vecicon.h gui/gfx.c gui/gfx.h gui/kbnav.c gui/ctxmenu.c gui/i18n.c gui/font8x8.c $(wildcard gui/lang_*.c)
apps/sheets/sheets-i686.bpk.z apps/sheets/sheets-x86_64.bpk.z: $(wildcard apps/sheets/*.h) apps/sheets/icon.png $(OFFICE)
apps/writer/writer-i686.bpk.z apps/writer/writer-x86_64.bpk.z: $(wildcard apps/writer/*.h) apps/writer/icon.png $(wildcard third_party/stb/*.h) $(OFFICE)
kernel/appbin.o: $(foreach a,$(APPS),apps/$(a)/$(a)-i686.bpk.z) build/builtin-meta-i686.bin

# Unix software (ports/<name>/build.sh, with ports/port.sh), 64-bit only (it
# forks): GNU bash (/bin/bash, /bin/sh), coreutils... - built with the SDK's
# cross compiler, on the image as the other apps (SYSAPPS64), their
# commands in /bin (bin= in their manifests).
PORTS64    = bash coreutils grep sed findutils diffutils gawk ncurses less zsh nano vim vi neofetch openssl openssh apache2 freerdp htop infozip tar gzip patch util-linux pciutils iputils tzdata xz bzip2 zstd make bc tree file psmisc jq rsync tmux ed pax curl wget
# optional ones: built in the same way, but installed only when asked for
# (`apt install neovim`, the App Store: the builtin: source)
OPTPORTS64 = neovim git m4 lua python mupdf cssc cflow $(TOOLPORTS64)
# what compiles programs, and Banana OS itself, on Banana OS (docs/SELFHOST.md)
TOOLPORTS64 = binutils libc-dev gcc nasm ninja meson mtools xorriso perl cmake bison flex pkgconf autoconf automake libtool
# TOOLCHAIN_DIR: a folder with those, built before (CI: toolchain.yml)
TOOLCHAIN_DIR ?=
.PHONY: print-toolports
print-toolports:
	@echo $(TOOLPORTS64)
# The all-in-one image (FULL=1): every port installed (the optional ones
# too), the Mesa runtime (MESA_BPK) and Java (JAVA_BPK: java.bpk, the java
# job's), as the others.
ifeq ($(FULL),1)
# (:= - expanded now: OPTPORTS64 is emptied just below)
PORTS64 := $(PORTS64) $(OPTPORTS64)
OPTPORTS64 :=
ifeq ($(strip $(MESA_BPK)),)
$(error FULL=1 needs MESA_BPK=.../mesa-x86_64.bpk)
endif
endif
# Optional Intel Mesa ISO: the same OS plus the user-space GL runtime.
# Empty for the standard ISO; pass the audited runtime BPK for the Mesa ISO.
MESA_BPK ?=
ifneq ($(strip $(MESA_BPK)),)
PORTS64 += mesa
endif
# mlibc's dynamic linker and shared C library (ports/mlibc/build.sh, made
# there as mlibc-x86_64.bpk): installed with the system, /lib/ld-banana.so
# and /lib/libc.so (docs/ABI.md, step 3), which the system's own programs
# need (apps/app.mk). It takes meson and GCC 14; MLIBC_BPK: one built before.
ifeq ($(strip $(MLIBC_BPK)),)
override MLIBC_BPK := ports/mlibc/build/mlibc-x86_64.bpk
endif
PORTS64 += mlibc
PORT_BPKZ  = $(foreach p,$(PORTS64) $(OPTPORTS64),ports/$(p)/build/$(p)-x86_64.bpk.z)
# SYSTEM_PORTS=1 (Banana OS making itself: docs/SELFHOST.md): the ports and the
# LibJS renderer are packed again from the running system's own
# (tools/repack_app.py), not built from their sources
SYSTEM_PORTS ?=
SYSTEM_ROOT ?= /
REPACK = python3 tools/repack_app.py --root $(SYSTEM_ROOT)
CROSS_DEPS = sdk/tools/banana-cc sdk/tools/banana-configure sdk/tools/banana-config.site ports/port.sh
# (a port built with mlibc - PORT_LIBC=mlibc in its build.sh - is made again
#  when mlibc's library is: ports/port.sh builds mlibc first if needed)
define PORT_RULE
ports/$(1)/build/$(1)-x86_64.bpk: $$(filter-out %/src %/build,$$(wildcard ports/$(1)/*)) $$(SDK_DEPS) $$(CROSS_DEPS) $$(if $$(shell grep -l PORT_LIBC=mlibc ports/$(1)/build.sh 2>/dev/null),$$(MLIBC_LIBS) ports/mlibc/tools/banana-mlibc-cc)
	$(if $(and $(TOOLCHAIN_DIR),$(filter $(1),$(TOOLPORTS64))),install -D -m 644 $(TOOLCHAIN_DIR)/$(1)-x86_64.bpk,$(if $(filter 1,$(SYSTEM_PORTS)),$(REPACK) $(1),ports/$(1)/build.sh)) $$@
ports/$(1)/build/$(1)-x86_64.bpk.z: ports/$(1)/build/$(1)-x86_64.bpk
	python3 -c "import sys, zlib; open(sys.argv[2], 'wb').write(zlib.compress(open(sys.argv[1], 'rb').read(), 9))" $$< $$@
endef
$(foreach p,$(filter-out mesa mlibc,$(PORTS64)) $(OPTPORTS64),$(eval $(call PORT_RULE,$(p))))
ports/mlibc/build/mlibc-x86_64.bpk:
	mkdir -p $(@D)
	flock $(@D)/.port-lock apps/need-mlibc.sh $@
.PHONY: mlibc-prebuilt-input
mlibc-prebuilt-input:
ports/mlibc/build/mlibc-x86_64.bpk.z: $(MLIBC_BPK) mlibc-prebuilt-input
	mkdir -p $(@D)
	python3 sdk/tools/bpkg check "$(MLIBC_BPK)"
	python3 -c "import sys,zlib; from pathlib import Path; out=Path(sys.argv[2]); tmp=out.with_suffix('.tmp'); tmp.write_bytes(zlib.compress(Path(sys.argv[1]).read_bytes(),9)); tmp.replace(out)" "$(MLIBC_BPK)" $@
ifneq ($(strip $(MESA_BPK)),)
.PHONY: mesa-prebuilt-input
mesa-prebuilt-input:
ports/mesa/build/mesa-x86_64.bpk.z: $(MESA_BPK) mesa-prebuilt-input
	mkdir -p $(@D)
	python3 sdk/tools/bpkg check "$(MESA_BPK)"
	python3 -c "import sys,zlib; from pathlib import Path; out=Path(sys.argv[2]); tmp=out.with_suffix('.tmp'); tmp.write_bytes(zlib.compress(Path(sys.argv[1]).read_bytes(),9)); tmp.replace(out)" "$(MESA_BPK)" $@
endif
# The Bash binary/script fault-injection test runs before packaging the port.
ports/bash/build/bash-x86_64.bpk: tools/test_bash_exec.py tools/tests/bash_exec.c
# (less, zsh, nano, vim, htop, psmisc, tmux and python are linked with ncurses' library)
ports/less/build/less-x86_64.bpk ports/zsh/build/zsh-x86_64.bpk ports/nano/build/nano-x86_64.bpk ports/vim/build/vim-x86_64.bpk ports/htop/build/htop-x86_64.bpk ports/psmisc/build/psmisc-x86_64.bpk ports/tmux/build/tmux-x86_64.bpk ports/python/build/python-x86_64.bpk: ports/ncurses/build/ncurses-x86_64.bpk
# (openssh, curl, wget and cmake are linked with openssl's shared libraries)
ports/openssh/build/openssh-x86_64.bpk ports/curl/build/curl-x86_64.bpk ports/wget/build/wget-x86_64.bpk: ports/openssl/build/openssl-x86_64.bpk
ifeq ($(TOOLCHAIN_DIR)$(filter 1,$(SYSTEM_PORTS)),)
ports/cmake/build/cmake-x86_64.bpk: ports/openssl/build/openssl-x86_64.bpk
endif
# Banana OS's own Unix programs (apps/<name>, apps/app.mk), 64-bit, built
# in the same way: ps & co. (apps/procps)
APPS64      = procps kcmd init help nettools hwinfo hwtest netconf usertools timeconf srvtools disktools soundtools pkgtools unixtools print printgui cron desktools power hwtools doas setup phonetools dhcpc repod fetchd webhost desktop
APPS64_BPKZ = $(foreach a,$(APPS64),apps/$(a)/$(a)-x86_64.bpk.z)
define APP64_RULE
apps/$(1)/$(1)-x86_64.bpk.z: $$(filter-out %.bpk %.bpk.z %/build,$$(wildcard apps/$(1)/*)) $$(call APP_SHARED,$(1)) $$(SDK_DEPS) $$(APP_MLIBC)
	$$(MAKE) -s -C apps/$(1) $(1)-x86_64.bpk.z
endef
$(foreach a,$(APPS64),$(eval $(call APP64_RULE,$(a))))
apps/dhcpc/dhcpc-x86_64.bpk.z: net/dhcp.c net/net.h net/netdev.h
apps/fetchd/fetchd-x86_64.bpk.z: $(wildcard apps/kport/k*.c) kernel/spinlock.h $(addprefix net/,http.c http.h url.c dns.c fetchdev.h tls.c tls.h tls12.c tls12.h x509.c x509.h roots.c ntlm.c ntlm.h tcp.h net.h) \
    $(wildcard crypto/*.c) $(wildcard crypto/*.h)
apps/webhost/webhost-x86_64.bpk.z: $(wildcard apps/kport/k*.c) $(wildcard web/*.h) $(addprefix web/,browser.c webview.c media.c remote_page.c web_policy.c browser_test.c) \
    $(addprefix kernel/,webdev.h spinlock.h task.h image.c image.h) $(addprefix net/,url.c http.h fetchdev.h fetchcall.h)
apps/repod/repod-x86_64.bpk.z: $(wildcard apps/kport/k*.c) $(addprefix kernel/,repo.c repo.h repodev.h bpk.c bpk.h pkg.h spinlock.h) \
    $(addprefix net/,http.c http.h url.c tls.c tls.h tls12.c tls12.h x509.c x509.h roots.c tcp.h net.h) $(wildcard crypto/*.c) $(wildcard crypto/*.h)
apps/desktop/desktop-x86_64.bpk.z: $(wildcard gui/*.c) $(wildcard gui/*.h) $(wildcard apps/kport/k*) $(wildcard apps/files/fsx.*) \
    $(wildcard apps/nettray/netshim.*) $(addprefix kernel/,screendev.h winsrv.h pkg.h deflate.c)
# Re-enter kcmd when its help-derived command list changes.
apps/kcmd/kcmd-x86_64.bpk.z apps/help/help-x86_64.bpk.z: shell/help_pages.h
apps/init/init-x86_64.bpk.z: apps/terminal/termcap.h
# the build's number (CI: the run number, as the release tag build-N; else
# "dev") and commit, for `build`, uname -a, Settings and the ISO's BUILD.TXT
BANANA_BUILD  ?= $(or $(GITHUB_RUN_NUMBER),dev)
BANANA_COMMIT := $(shell git rev-parse --short=7 HEAD 2>/dev/null || echo unknown)
.PHONY: build-info-input
build-info-input:
build/build_info.h: build-info-input
	mkdir -p build
	printf '#define BANANA_BUILD "%s"\n#define BANANA_COMMIT "%s"\n' '$(BANANA_BUILD)' '$(BANANA_COMMIT)' > $@.tmp
	cmp -s $@.tmp $@ && rm $@.tmp || mv $@.tmp $@
kernel/buildinfo.o kernel/buildinfo.o64: build/build_info.h

# the Terminal app (apps/terminal): bash in windows and tabs, 64-bit only too
WEBWORKER_BPKZ = apps/webworker/webworker-x86_64.bpk.z
$(WEBWORKER_BPKZ): $(wildcard web/fixtures/* web/fixtures/astro/* web/fixtures/astro/_astro/* web/test/cases/mutation_observer*.html) $(wildcard apps/webworker/*.c apps/webworker/*.h) apps/webworker/Makefile $(wildcard web/*.c web/*.h) kernel/image.c kernel/image.h gui/font.c gui/font.h gui/fontbin.asm gui/font8x8.c gui/ttf.c gui/ttf.h kernel/types.h $(wildcard fonts/*.ttf third_party/libwebp/src/*/*.c third_party/libwebp/src/*/*.h) web/test/image_stb_host.c $(SDK_DEPS) $(APP_MLIBC)
	$(MAKE) -C apps/webworker webworker-x86_64.bpk.z
# web page <audio> / <video>: FFmpeg in a restricted process of its own per
# stream (apps/webmedia, web/media.c), 64-bit only like the renderers
WEBMEDIA_BPKZ = apps/webmedia/webmedia-x86_64.bpk.z
$(WEBMEDIA_BPKZ): $(wildcard apps/webmedia/*.c apps/webmedia/*.h) apps/webmedia/Makefile ports/ffmpeg/build.sh $(SDK_DEPS) $(APP_MLIBC)
	$(MAKE) -C apps/webmedia webmedia-x86_64.bpk.z
# WebGL: a page's context played by the browser's GPU worker (apps/webgl, Mesa)
WEBGL_BPKZ = apps/webgl/webgl-x86_64.bpk.z
$(WEBGL_BPKZ): $(wildcard apps/webgl/*.c) apps/webgl/Makefile web/webgl_ops.h $(SDK_DEPS) $(APP_MLIBC)
	$(MAKE) -C apps/webgl webgl-x86_64.bpk.z
# a Driver Kit driver runs in ring 3 in a process of its own: the driver host
DRVHOST_BPKZ = apps/drvhost/drvhost-x86_64.bpk.z
$(DRVHOST_BPKZ): $(wildcard apps/drvhost/*.c) apps/drvhost/Makefile driver-sdk/banana_driver.h driver-sdk/banana_driver_ext.h $(SDK_DEPS) $(APP_MLIBC)
	$(MAKE) -C apps/drvhost drvhost-x86_64.bpk.z
# LibJS stays a user-space renderer; only its compressed install package is
# embedded. CI supplies the audited BPK from the same commit's Debian SDK job.
# Local builds compile it with the pinned Debian 13/GCC 14 toolchain.
LIBJS_WORKER_BPK ?=
LIBJS_WORKER_BPKZ = build/libjsworker-x86_64.bpk.z
ifeq ($(strip $(LIBJS_WORKER_BPK)),)
LIBJS_WORKER_DEPS = $(wildcard ports/libjs/*.py ports/libjs/*.sh ports/libjs/*.c ports/libjs/*.cpp ports/libjs/*.h ports/libjs/*.json ports/libjs/*.cmake ports/libjs/*.mk ports/libjs/rust/Cargo.* ports/libjs/rust/src/*.rs) ports/libjs/CMakeLists.txt ports/libjs/third-party/CMakeLists.txt apps/libjsworker/Makefile $(wildcard apps/libjsworker/*.c apps/libjsworker/*.h apps/webworker/*.c apps/webworker/*.h web/*.c web/*.h kernel/*.h drivers/*.h gpu/*.h fs/*.h gui/*.h fonts/*.ttf third_party/libwebp/src/*/*.c third_party/libwebp/src/*/*.h) kernel/image.c gui/font.c gui/fontbin.asm gui/font8x8.c gui/ttf.c web/test/image_stb_host.c $(SDK_DEPS) $(APP_MLIBC)
else
LIBJS_WORKER_DEPS = $(LIBJS_WORKER_BPK) libjs-prebuilt-input
.PHONY: libjs-prebuilt-input
libjs-prebuilt-input:
endif
$(LIBJS_WORKER_BPKZ): $(LIBJS_WORKER_DEPS) Makefile
	mkdir -p build
	$(if $(strip $(LIBJS_WORKER_BPK)),python3 sdk/tools/bpkg check "$(LIBJS_WORKER_BPK)",$(if $(filter 1,$(SYSTEM_PORTS)),$(REPACK) libjsworker apps/libjsworker/libjsworker-x86_64.bpk,bash ports/libjs/build.sh target))
	python3 -c "import sys, zlib; from pathlib import Path; out=Path(sys.argv[2]); tmp=out.with_suffix('.tmp'); tmp.write_bytes(zlib.compress(Path(sys.argv[1]).read_bytes(), 9)); tmp.replace(out)" "$(if $(strip $(LIBJS_WORKER_BPK)),$(LIBJS_WORKER_BPK),apps/libjsworker/libjsworker-x86_64.bpk)" $@
TERMINAL_BPKZ = apps/terminal/terminal-x86_64.bpk.z
$(TERMINAL_BPKZ): $(wildcard apps/terminal/*.c apps/terminal/*.h) apps/terminal/Makefile apps/terminal/icon.png $(SDK_DEPS) $(APP_MLIBC)
	$(MAKE) -C apps/terminal terminal-x86_64.bpk.z

# the App Store's facts about those packages and the examples (size, SHA-256,
# manifest): made here, so the boot does not unpack and hash them all again
build/builtin-meta-i686.bin: tools/mkbuiltinmeta.py $(foreach a,$(APPS),apps/$(a)/$(a)-i686.bpk.z) $(EXAMPLE_BPKZ)
	mkdir -p build
	python3 tools/mkbuiltinmeta.py $@ $(foreach a,$(APPS),$(a).bpk=apps/$(a)/$(a)-i686.bpk.z) \
	    $(foreach e,$(EXAMPLES),$(e).bpk=sdk/examples/$(e)/$(e).bpk.z)

# the apps that come with the 64-bit system, installed, and the examples: its
# image's /system (tools/mk_sysapps.py). The order: the last one with a link
# of some name has it
SYSAPPS64 = $(foreach a,$(APPS),apps/$(a)/$(a)-x86_64.bpk.z) $(WEBWORKER_BPKZ) $(LIBJS_WORKER_BPKZ) \
            $(WEBMEDIA_BPKZ) $(WEBGL_BPKZ) $(DRVHOST_BPKZ) $(TERMINAL_BPKZ) $(PORT_BPKZ) $(APPS64_BPKZ) $(JAVA_PKG)
# (the examples /usr/share/extras has: not every one of the SDK's)
comma := ,
EXTRAS64  = $(filter-out sdk/examples/glinfo/% sdk/examples/gles2/% sdk/examples/languages/%,$(EXAMPLE_BPKS))
build/crc32c_sum: tools/crc32c_sum.c
	mkdir -p build
	$(HOSTCC) -O2 -o $@ $<
# The packages too big for the CD (Java, Go, Rust, C#: ports/openjdk, go, rust,
# mono): files of the release the image is in. REMOTE_DIR: a folder with them
# (NAME-x86_64.bpk or NAME.bpk); REMOTE_URL: where they will be. The image lists
# them with their SHA-256, and `apt install go` downloads and checks the file.
# (SYSTEM_PORTS=1: the ones the running system lists)
REMOTE_DIR ?=
REMOTE_URL ?=
ifneq ($(strip $(REMOTE_DIR)),)
ifeq ($(strip $(REMOTE_URL)),)
$(error REMOTE_DIR needs REMOTE_URL=https://.../releases/download/TAG)
endif
endif
REMOTE_BPKS = $(if $(strip $(REMOTE_DIR)),$(filter-out $(if $(JAVA_PKG),%/java.bpk),$(sort $(wildcard $(REMOTE_DIR)/*.bpk))))
build/sysapps64.stamp: tools/mk_sysapps.py build/crc32c_sum build/iso-kernels.txt $(SYSAPPS64) $(EXTRAS64) $(REMOTE_BPKS)
	python3 tools/mk_sysapps.py build/sysapps64 build/crc32c_sum --one-owner $(if $(strip $(OPTPORTS64)),--opt $(subst $() ,$(comma),$(strip $(OPTPORTS64)))) \
	    $(foreach e,$(EXTRAS64),--extra $(e)) $(foreach r,$(REMOTE_BPKS),--remote $(REMOTE_URL)/$(notdir $(r)) $(r)) \
	    $(if $(filter 1,$(SYSTEM_PORTS)),--remote-as /system) -- $(SYSAPPS64)
	touch $@

# the Driver Kit's examples (driver-sdk/examples): packages, not in the kernel
DRIVER_EXAMPLES = edu bochsfb sdk-probe usb-serial-demo
.PHONY: driver-examples
driver-examples:
	for d in $(DRIVER_EXAMPLES); do $(MAKE) -C driver-sdk/examples/$$d; done
# the kernels' fonts, compressed (gui/fontzbin.asm; font.c inflates them)
FONTS_Z = $(patsubst fonts/%.ttf,build/fonts/%.ttf.z,$(wildcard fonts/*.ttf))
build/fonts/%.ttf.z: fonts/%.ttf tools/fontz.py
	mkdir -p build/fonts
	python3 tools/fontz.py $< $@ $(@:.z=.cov)
gui/fontzbin.o gui/fontzbin.o64: $(FONTS_Z)

.PHONY: examples sdk driver-sdk
examples: $(EXAMPLE_BPKS)

# banana-sdk.tar.gz: everything needed to build apps on another Linux machine
sdk: $(EXAMPLE_BPKS)
	sh tools/mksdk.sh banana-sdk.tar.gz
	@echo "banana-sdk.tar.gz: unpack it anywhere, then see banana-sdk/README.md"
-include $(DEPS)

# Standalone hardware kit; intentionally independent from app builds.
driver-sdk:
	python3 tools/export_driver_sdk.py

# Embedded driver notices and firmware are inputs for both architectures.
net/r8125.o net/r8125.o64: third_party/rge/NOTICES

drivers/aml_host.o drivers/aml_host.o64: third_party/uacpi/LICENSE

net/igc.o net/igc.o64: third_party/igc/NOTICES
gpu/radeon_atom.o gpu/radeon_atom.o64: third_party/radeon/NOTICES
gpu/radeon_gfx.o gpu/radeon_gfx.o64: $(wildcard firmware/amd/*.bin) firmware/amd/LICENSE.radeon
gpu/polaris_gfx.o gpu/polaris_gfx.o64 gpu/polaris_smc.o gpu/polaris_smc.o64: $(wildcard firmware/amd/polaris10_*.bin) firmware/amd/LICENSE.amdgpu

net/mt7601u.o net/mt7601u.o64: firmware/mediatek/mt7601u.bin firmware/mediatek/NOTICES

net/rtl8188eu.o net/rtl8188eu.o64: firmware/realtek/rtl8188eufw.bin firmware/realtek/NOTICES

net/ar9280.o net/ar9280.o64: third_party/athn/NOTICES
net/ax88179a.o net/ax88179a.o64: third_party/asix/NOTICES
net/aqc107.o net/aqc107.o64: third_party/aq/NOTICES

net/rtl8811cu.o net/rtl8811cu.o64: firmware/realtek/rtw8821c_fw.bin third_party/rtw88/NOTICES

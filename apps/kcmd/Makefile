# SPDX-License-Identifier: GPL-3.0-or-later
APP         = kcmd
TITLE       = Banana OS commands
VERSION     = 1.0
TYPE        = console
DESCRIPTION = The system's own commands as programs in /bin: the kernel's own tests (selftest...)
AUTHOR      = Banana OS
CATEGORY    = System
SRCS        = main.c

# every command of the system's help (shell/help_pages.h), less those bash, GNU
# coreutils and the other ports give, and Banana OS's own programs (procps,
# curl, wget, rdp, htop: top, Info-ZIP: zip, unzip, coreutils: df, hostname, util-linux: cal, dmesg, renice, lscpu, nano: edit, pciutils: lspci, iputils: ping, ping6, help: man, apropos, nettools: netstat, arp, route, nslookup, host, hwtest, hwinfo: lsusb, lsblk, sensors, boottime, sysinfo, proc_info, ram_info, gpu_info, hw_info, lsgpu, lsaudio, lscam, lsinput, disks, sched, build, netconf: ifconfig, dhcp, ipv6, toggle6, firewall, usertools: passwd, adduser, deluser, usermod, lsusers, timeconf: timezone, ntp, srvtools: sshd, httpd, rdpd, autologin,
# disktools: diskmgr, mkfs, mount, umount, fsck, swap, drop_caches, devmgr,
# soundtools: play, beep, volume, mic, webcam, pkgtools: pkg, apt,
# desktools: settings, files, theme, startx, store, code, clip, chsh..., power:
# shutdown, reboot, halt, hwtools: laptop, drivers, gpu, prof..., doas: doas,
# su, setup: install, update, repair, checkmedium, phonetools: adb, fastboot, fetchd: cryptotest) - theirs are the ones in /bin
NOT_THESE   = ls cd pwd mkdir rm touch cp mv find chmod chown chgrp ln readlink stat cat grep wc head tail \
              echo uname whoami date sleep nice time clear history type alias unalias export unset \
              env exit run which kill nano vim vi nvim neofetch curl wget free uptime rdp top htop zip unzip df hostname cal dmesg renice edit lscpu sync lspci ping ping6 \
              help man apropos netstat arp route nslookup host lsusb lsblk sensors boottime hwtest \
              sysinfo proc_info ram_info gpu_info hw_info lsgpu lsaudio lscam lsinput disks sched build \
              ifconfig dhcp ipv6 toggle6 firewall passwd adduser useradd deluser userdel usermod lsusers timezone ntp sshd httpd rdpd autologin \
              diskmgr diskpart mkfs.fat mkfs.vfat mkfs.exfat mount umount eject fsck e2fsck swap drop_caches devmgr lsdev \
              play beep volume mic webcam pkg apt apt-get \
              deskctl taskctl guikeys sysconf sysadm fileop notify apps settings files browser notepad installer \
              taskmgr diskmgmt.msc devmgmt.msc theme language wallpaper resolution brightness keyboardctl loadctl \
              elevation homecompat clip screenshot chsh startx stopx start stop store code mediaplayer music amethyst sheets writer \
              lp lpstat cancel printers crontab at atq atrm batch mail write talk mesg newgrp sg ctags cxref confine iconv uuencode uudecode \
              shutdown poweroff reboot halt wifi doas su \
              laptop usbc gamepad irqaffinity drivers driver gpu gpu3d gpubench usb usbctl vmtools latency prof \
              install update repair checkmedium sysinstall adb fastboot cryptotest \
              tar gzip
COMMANDS   := $(sort $(filter-out $(NOT_THESE),$(shell awk '/^static const page_t PAGES\[\] = \{/{f=1;next} f&&/^};/{f=0} f' \
              ../../shell/help_pages.h | sed -n 's/^    { "\([^"]*\)", "[a-z]*".*/\1/p')))
comma      := ,
empty      :=
space      := $(empty) $(empty)
BIN         = kcmd,$(subst $(space),$(comma),$(strip $(COMMANDS)))

# (the kernel's own tests, /lib or not)
STATIC      = 1

include ../app.mk

# The command aliases are generated from the system help catalog.
$(BUILD)/mlibc/manifest: ../../shell/help_pages.h

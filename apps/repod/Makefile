# SPDX-License-Identifier: GPL-3.0-or-later
APP         = repod
TITLE       = Package repositories
VERSION     = 1.0
TYPE        = console
DESCRIPTION = Installs and removes apps, and reads the package repositories, for pkg, apt and the App Store: a service of init's (service repod)
AUTHOR      = Banana OS
CATEGORY    = System
# (the repositories, HTTP and TLS: the sources the 32-bit kernel has in it)
K           = ../../kernel
N           = ../../net
C           = ../../crypto
SRCS        = main.c get.c inst.c image.c files.c inflate.c $(K)/crc32c.c $(K)/deflate.c ../kport/klib.c ../kport/kfs.c ../kport/knet.c $(K)/repo.c $(K)/bpk.c \
              $(N)/http.c $(N)/url.c $(N)/tls.c $(N)/tls12.c $(N)/x509.c $(N)/roots.c \
              $(C)/sha256.c $(C)/x25519.c $(C)/p256.c $(C)/pkverify.c $(C)/aead.c $(C)/rsa.c $(C)/ed25519.c $(C)/chacha20.c $(C)/sha512.c
CFLAGS      = -DBANANA_USER_WORKER -I. -I$(N) -I$(K) -I../../drivers -I../../gpu -I../../fs -I../../gui -I$(C)

include ../app.mk

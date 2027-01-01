# SPDX-License-Identifier: GPL-3.0-or-later
APP         = fetchd
TITLE       = Web requests
VERSION     = 1.0
TYPE        = console
DESCRIPTION = HTTP and TLS for the apps' web requests and the browser's tabs: a service of init's (service fetchd); cryptotest
AUTHOR      = Banana OS
CATEGORY    = System
# (HTTP, TLS and their ciphers: the sources the 32-bit kernel has in it)
N           = ../../net
C           = ../../crypto
SRCS        = main.c names.c $(N)/dns.c ../kport/klib.c ../kport/knet.c $(N)/http.c $(N)/url.c $(N)/tls.c $(N)/tls12.c $(N)/x509.c $(N)/roots.c $(N)/ntlm.c \
              $(addprefix $(C)/,sha256.c x25519.c p256.c pkverify.c aead.c rsa.c ed25519.c chacha20.c sha512.c md5.c selftest.c)
CFLAGS      = -DBANANA_USER_WORKER -I. -I$(N) -I../../kernel -I../../drivers -I../../gpu -I../../fs -I../../gui -I$(C)
BIN         = cryptotest

include ../app.mk

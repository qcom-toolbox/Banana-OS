# SPDX-License-Identifier: GPL-3.0-or-later
APP         = rdp
TITLE       = Remote Desktop
VERSION     = 1.0
TYPE        = console
CATEGORY    = Network
DESCRIPTION = rdp: a window onto another Remote Desktop server (RDP over TLS 1.2, NLA), in ring 3
AUTHOR      = Banana OS
K           = ../../kernel
N           = ../../net
C           = ../../crypto
# the kernel's client, TLS 1.2, CredSSP / NTLM and their crypto, compiled
# as they are (BANANA_USER_WORKER); shim.c gives them the window, the keys,
# TCP and DNS from the app API (sock.c)
SRCS        = main.c shim.c sock.c $(K)/rdpclient.c $(K)/rdpclient_rle.c \
              $(N)/tls12.c $(N)/credssp.c $(N)/ntlm.c \
              $(C)/sha256.c $(C)/aead.c $(C)/x25519.c $(C)/p256.c $(C)/md5.c $(C)/rsa.c $(C)/chacha20.c
CFLAGS      = -DBANANA_USER_WORKER -I. -I$(K) -I$(N) -I$(C) -Wno-unused-function
BIN         = rdp

include ../../sdk/banana.mk

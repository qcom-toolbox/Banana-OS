# SPDX-License-Identifier: BSD-2-Clause
APP         = java
TITLE       = Java
VERSION     = 17
TYPE        = console
DESCRIPTION = Java (OpenJDK 17): java, javac, jar and jshell, with OpenGL 3.3 and LWJGL in /usr/java
AUTHOR      = Banana OS (OpenJDK: GPL 2 with the Classpath Exception)
CATEGORY    = Developer Tools
BIN         = java,javac,jar,javap,javadoc,jshell,jdb,jarsigner,keytool,jdeps
SRCS        = java.c
CFLAGS      = -I../include

# with mlibc (`make java-x86_64.bpk`): linked against /lib/libc.so, where the
# JVM's libraries and those that programs load (LWJGL, Mesa, JNA) find the
# whole C library
include ../../../apps/app.mk

#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Lua 5.4.8 for Banana OS: /bin/lua and /bin/luac.
#     ports/lua/build.sh <output.bpk>
[ -n "$1" ] || { echo "usage: $0 <output.bpk>"; exit 1; }
OUT=$(realpath -m "$1")
PORT_LIBC=mlibc   # (built with mlibc - docs/LIBC.md)
. "$(dirname "$0")/../port.sh"
port_fetch lua 5.4.8 4f18ddae154e793e46eeab727c59ef1c0c0c2b744e7b94219710d76f530629ae \
    https://www.lua.org/ftp/lua-5.4.8.tar.gz
mkdir -p "$B"
cp -u "$SRC"/src/* "$B/"
cd "$B"
# (its own modules' place: /usr/local, as elsewhere)
port_make CC="$PORT_CC -std=gnu99" MYCFLAGS="-DLUA_USE_POSIX" AR="ar rcu" RANLIB=ranlib MYLIBS= all
sed -n '/^\* Copyright/,/^\*\*\*\*/p' "$SRC/src/lua.h" | sed 's/^\* \{0,1\}//' > COPYRIGHT
port_package "$OUT" name=lua title=Lua version=$PORT_VER type=console \
    "description=The Lua language (/bin/lua, /bin/luac)" \
    "author=Lua.org, PUC-Rio" "category=Developer Tools" bin=lua,luac -- lua luac COPYRIGHT

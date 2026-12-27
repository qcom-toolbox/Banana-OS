#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# run.sh [--wait] FILE [ARGUMENT...] - compiles (when its language needs it)
# and runs a program, by what its name ends with: what F5 does in Banana Code,
# in a terminal. A compiler that is not installed yet: offers to install it.
# --wait: a key to press at the end, before the window closes.
wait=
[ "$1" = --wait ] && { wait=1; shift; }
[ -n "$1" ] || { echo "usage: run.sh FILE [ARGUMENT...]" >&2; exit 2; }
[ -f "$1" ] || { echo "$1: no such file" >&2; exit 2; }
dir=$(cd "$(dirname "$1")" && pwd) || exit 2
base=${1##*/}
file=$dir/$base
stem=${base%.*}
shift
[ -n "$wait" ] && printf '\e]0;%s\a' "$base"       # (the window's title)
# where the compiled programs go: a folder for each source file
out=${XDG_CACHE_HOME:-$HOME/.cache}/banana-code/$(printf %s "$file" | cksum | cut -d' ' -f1)

finish() {
    if [ -n "$wait" ]; then
        printf '\n\e[2m[%s ended with code %s - press Enter to close]\e[0m' "$base" "$1"
        read -r _
    fi
    exit "$1"
}
say() { printf '\e[2m%s\e[0m\n' "$*"; }
# need COMMAND PACKAGE LANGUAGE
need() {
    command -v "$1" > /dev/null && return
    printf '%s is not installed yet. Install it now (apt install %s)? [Y/n] ' "$3" "$2"
    read -r a || a=n
    case $a in [nN]*) finish 127 ;; esac
    apt install "$2" || finish 1
    hash -r
    command -v "$1" > /dev/null || { echo "$1 is still missing" >&2; finish 127; }
}
# the folder, here or above, with the file $1: $top
above() {
    top=$dir
    while [ ! -f "$top/$1" ]; do
        [ "$top" = / ] || [ -z "$top" ] && return 1
        top=${top%/*}
        top=${top:-/}
    done
}

case $base in
*.py)
    need python3 python Python
    cd "$dir" && python3 "$file" "$@" ;;
*.sh|*.bash)
    cd "$dir" && bash "$file" "$@" ;;
*.c)
    need gcc gcc "The C compiler (GCC)"
    mkdir -p "$out"; say "gcc $base"
    gcc -Wall -O2 -g -o "$out/$stem" "$file" -lm || finish $?
    cd "$dir" && "$out/$stem" "$@" ;;
*.cpp|*.cc|*.cxx|*.C)
    need g++ gcc "The C++ compiler (GCC)"
    mkdir -p "$out"; say "g++ $base"
    g++ -Wall -O2 -g -o "$out/$stem" "$file" || finish $?
    cd "$dir" && "$out/$stem" "$@" ;;
*.java)
    need javac java "Java"
    # its package, if it says one: its class's whole name, and where the sources start
    pkg=$(sed -n 's/^[[:space:]]*package[[:space:]][[:space:]]*\([A-Za-z0-9_.]*\)[[:space:]]*;.*/\1/p' "$file" | head -n 1)
    src=$dir
    if [ -n "$pkg" ]; then
        p=/$(printf %s "$pkg" | tr . /)
        case $dir in *"$p") src=${dir%"$p"} ;; esac
    fi
    mkdir -p "$out"; say "javac $base"
    javac -encoding UTF-8 -sourcepath "$src" -d "$out" "$file" || finish $?
    cd "$dir" && java -cp "$out:$src" "${pkg:+$pkg.}$stem" "$@" ;;
*.go)
    need go go Go
    if above go.mod; then cd "$dir" && say "go run ." && go run . "$@"
    else cd "$dir" && say "go run $base" && go run "$file" "$@"; fi ;;
*.rs)
    if above Cargo.toml; then
        need cargo rust Rust
        cd "$dir" && cargo run -- "$@"
    else
        need rustc rust Rust
        mkdir -p "$out"; say "rustc $base"
        rustc -g --out-dir "$out" "$file" || finish $?
        cd "$dir" && "$out/$stem" "$@"
    fi ;;
*.cs)
    need mcs mono "C# (Mono)"
    mkdir -p "$out"; say "mcs $base"
    mcs -nologo -debug -out:"$out/$stem.exe" "$file" || finish $?
    cd "$dir" && mono --debug "$out/$stem.exe" "$@" ;;
*.lua)
    need lua lua Lua
    cd "$dir" && lua "$file" "$@" ;;
*.pl)
    need perl perl Perl
    cd "$dir" && perl "$file" "$@" ;;
*)
    if [ "$(head -c 2 "$file")" = "#!" ]; then
        read -r line < "$file"
        cd "$dir" && ${line#??} "$file" "$@"
    else
        echo "$base: not a program this can run (.py .java .c .cpp .go .rs .cs .sh .lua .pl)" >&2
        finish 2
    fi ;;
esac
finish $?

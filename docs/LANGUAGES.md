# Programming on Banana OS

Write a program, compile it and run it, on the 64-bit system itself. Back to the [README](../README.md).

| Language | Install | Commands | What it is |
|---|---|---|---|
| Python | `apt install python` | `python3`, `pip` | Python 3.13 with its whole standard library, SQLite and SSL |
| C, C++ | `apt install gcc` | `gcc`, `g++` | GCC 14.3 ([more](SELFHOST.md)) |
| Java | `apt install java` | `java`, `javac`, `jar`, `jshell`, `javadoc`... | OpenJDK 17, with LWJGL and OpenGL |
| Go | `apt install go` | `go`, `gofmt` | Go 1.27 |
| Rust | `apt install rust` | `cargo`, `rustc`, `rustfmt`, `cargo clippy` | Rust 1.101 (`gcc` comes with it: it links the programs) |
| C# | `apt install mono` | `mcs`, `csc`, `mono`, `csharp` | Mono 6.14: C# and the .NET Framework's libraries |
| Bash | there already | `bash` | Bash 5 |
| Lua, Perl | `apt install lua`, `apt install perl` | `lua`, `perl` | Lua 5.4, Perl 5.42 |

Nothing has to be remembered: a command that is not there says which package has it.

```
$ python3
python3: not installed - apt install python
```

Python, GCC, Lua and Perl are on the image: they install without a network. Java, Go, Rust and C# are too
big for it: `apt` downloads them from the release the image belongs to, and checks them against the
SHA-256 that the image has. Newer versions of them come from the
[official repository](APPS.md#packages-apt-and-the-app-store) (`apt update`, `apt upgrade`).

## In Banana Code

*New App* asks for a language and makes a small program in it, in `~/Projects`. **F5** saves and runs the file
that is open, by what its name ends with - `.py`, `.java`, `.go`, `.rs`, `.cs`, `.c`, `.cpp`, `.sh`, `.lua`,
`.pl` - in a terminal, where it can be typed to. When its language is not installed yet, it offers to install it.

- A folder with a `Cargo.toml` runs with `cargo run`, one with a `go.mod` with `go run .`.
- `.java` runs without a project; a file of a `package` is compiled with the others of its folder.
- The same from a terminal: `bash /apps/code/run.sh FILE [ARGUMENT...]`.

A project with a `banana.json` is an app for the desktop, in C: F5 packs it, installs it and starts it
([the guide](USER-GUIDE.md#banana-code), [the SDK](../sdk/README.md)).

## In a terminal

```sh
python3 hello.py
javac Hello.java && java Hello          # or, without compiling first: java Hello.java
go run hello.go                         # go build makes a program: ./hello
cargo new hello && cd hello && cargo run
mcs Hello.cs && mono Hello.exe          # csharp is a prompt to try things in
gcc -o hello hello.c && ./hello
```

## What to know

- **Go**: the system's name is `banana` (`GOOS=banana`), and files for Linux (`_linux.go`, `//go:build linux`)
  are used, as on Android. Programs use the system's C library, `/lib/libc.so`. From another computer:
  `GOOS=banana GOARCH=amd64 go build` with a Go made by `ports/go/build.sh`.
- **Rust**: the target is `x86_64-banana-linux-musl`. To crates, the system is Linux with the musl C library
  (`cfg(target_os = "linux")`), which most of them know. Crates come from crates.io, as anywhere.
- **C#**: Mono is the .NET Framework's side of .NET: C# 7 with `mcs`, 9 with `csc`, no `dotnet` command, no
  Windows Forms, no HTTPS yet (`WebClient` and `HttpClient` do HTTP).
- **Java**: no windows of Java's own (AWT and Swing draw into images only); LWJGL and OpenGL programs have them.
- The commands that `pip install` and `go install` add for you (`~/.local/bin`, `~/go/bin`) are found by the shell.
- **Python**: `pip install` works for packages written in Python; those with their own C code have no
  ready-made files for Banana OS. `platform.system()` is `Banana OS`; `sys.platform` is `linux`, for the
  packages that ask it what they can use.

## How they are made

| Port | |
|---|---|
| [`ports/go`](../ports/go) | Go's sources with `go.patch`: a system of its own to the tools and the library, which calls the C library |
| [`ports/rust`](../ports/rust) | Rust's sources with `rust.patch`: a target of rustc's own. LLVM and the C code are compiled with [`ports/gcc`](../ports/gcc)'s cross compiler |
| [`ports/mono`](../ports/mono) | Mono's runtime compiled with mlibc; the class libraries and compilers are .NET programs, the same everywhere |
| [`ports/openjdk`](../ports/openjdk) | OpenJDK's virtual machine and libraries, compiled with mlibc |

`.github/workflows/languages.yml` builds Go, Rust and C#, and `build-iso.yml` puts them in the release and in the
images' list (the Makefile's `REMOTE_DIR` and `REMOTE_URL`). Then `tools/test_languages_vm.py` starts the image, installs each
language as above, runs Banana Code's template for it, and a longer program: files, threads, another program,
a server and a client, errors.

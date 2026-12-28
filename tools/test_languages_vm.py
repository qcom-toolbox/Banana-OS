#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Programs written, compiled and run inside Banana OS, in each language Banana
Code offers: Python, Java, Go, Rust, C#, C, C++ and Bash. For each, its package
is installed, Banana Code's template (apps/code/templates) is run the way F5
runs it (apps/code/run.sh), and then a longer program: files, threads, another
program started, a server and a client on 127.0.0.1, errors.

  tools/test_languages_vm.py [--iso Banana_OS.iso] [--bpk X.bpk ...] [--only python,go,...] [--mem 3072]

--bpk: these packages instead of the image's own (NAME.bpk, NAME-x86_64.bpk).
Java, Go, Rust and C# are not on the image: a language whose package is
neither on it nor given is said to be left out - unless --only names it."""
import argparse, http.server, os, re, socket, subprocess, sys, tempfile, threading, time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
LANGS = ['bash', 'python', 'c', 'cpp', 'java', 'go', 'rust', 'csharp']
ap = argparse.ArgumentParser()
ap.add_argument('--iso', default='Banana_OS.iso')
ap.add_argument('--bpk', action='append', default=[])
ap.add_argument('--mem', default='3072')
ap.add_argument('--only')
a = ap.parse_args()
OUT = ROOT / 'build/logs/languages'
OUT.mkdir(parents=True, exist_ok=True)
KVM = os.access('/dev/kvm', os.R_OK | os.W_OK)
T = 1 if KVM else 8
RES = []
TMP = Path(tempfile.mkdtemp(prefix='lang-'))        # (sockets: a short path)
WWW = TMP / 'www'
PKG = {'python': 'python', 'c': 'gcc', 'cpp': 'gcc', 'java': 'java', 'go': 'go', 'rust': 'rust', 'csharp': 'mono'}
FILE = {'bash': 'main.sh', 'python': 'main.py', 'c': 'main.c', 'cpp': 'main.cpp', 'java': 'Main.java', 'go': 'main.go', 'rust': 'src/main.rs', 'csharp': 'Program.cs'}
SAYS = {'bash': 'Bash', 'python': 'Python', 'c': 'C', 'cpp': 'C++', 'java': 'Java', 'go': 'Go', 'rust': 'Rust', 'csharp': 'C#'}

# file name, the program, what it prints (every line), its exit code
MORE = {}
MORE['bash'] = ('t.sh', r'''
declare -A n=([one]=1 [two]=2)
for k in one two; do echo "$k ${n[$k]}"; done | sort > f.txt
cat f.txt; [[ abc =~ ^a(.)c$ ]] && echo "${BASH_REMATCH[1]}"; exit 3
''', 'one 1\ntwo 2\nb', 3)
MORE['python'] = ('t.py', r'''
import http.server, json, platform, sqlite3, subprocess, sys, threading, urllib.request
from pathlib import Path
Path("f.json").write_text(json.dumps({"a": [1, 2]}))
print(sum(json.loads(Path("f.json").read_text())["a"]))
out = []
ts = [threading.Thread(target=out.append, args=(i,)) for i in range(4)]
[t.start() for t in ts]; [t.join() for t in ts]
print(sorted(out))
print(subprocess.run(["echo", "child"], capture_output=True, text=True).stdout.strip())
class H(http.server.BaseHTTPRequestHandler):
    def do_GET(s): s.send_response(200); s.end_headers(); s.wfile.write(b"served " + s.path.encode())
    def log_message(s, *a): pass
srv = http.server.HTTPServer(("127.0.0.1", 0), H)
threading.Thread(target=srv.serve_forever, daemon=True).start()
print(urllib.request.urlopen(f"http://127.0.0.1:{srv.server_port}/x").read().decode())
db = sqlite3.connect("t.db"); db.execute("create table if not exists t(x)"); db.execute("insert into t values(7)")
print(db.execute("select x*6 from t").fetchone()[0], platform.system())
sys.exit(3)
''', '3\n[0, 1, 2, 3]\nchild\nserved /x\n42 Banana OS', 3)
MORE['c'] = ('t.c', r'''
#include <math.h>
#include <pthread.h>
#include <stdio.h>
static void* go(void* p) { *(double*)p = sqrt(*(double*)p); return NULL; }
int main(void) { double x = 16; pthread_t t; pthread_create(&t, NULL, go, &x); pthread_join(t, NULL); printf("%.1f\n", x); return 3; }
''', '4.0', 3)
MORE['cpp'] = ('t.cpp', r'''
#include <future>
#include <iostream>
#include <map>
#include <stdexcept>
int main() {
    std::map<std::string, int> m{{"b", 2}, {"a", 1}};
    for (auto& [k, v] : m) std::cout << k << v << '\n';
    auto f = std::async(std::launch::async, []() -> int { throw std::runtime_error("from a thread"); });
    try { f.get(); } catch (const std::exception& e) { std::cout << e.what() << std::endl; return 3; }
}
''', 'a1\nb2\nfrom a thread', 3)
MORE['java'] = ('T.java', r'''
import com.sun.net.httpserver.HttpServer;
import java.net.*;
import java.net.http.*;
import java.nio.file.*;
import java.util.*;
import java.util.concurrent.*;
import java.util.stream.*;
public class T {
    record Point(int x, int y) {}
    public static void main(String[] a) throws Exception {
        Files.writeString(Path.of("f.txt"), "one\ntwo\n");
        System.out.println(Files.lines(Path.of("f.txt")).map(String::toUpperCase).collect(Collectors.joining(",")));
        var pool = Executors.newFixedThreadPool(4);
        var fs = IntStream.range(0, 4).mapToObj(i -> pool.submit(() -> i * i)).toList();
        int s = 0;
        for (var f : fs) s += f.get();
        pool.shutdown();
        System.out.println(s + " " + new Point(1, 2));
        var p = new ProcessBuilder("echo", "child").start();
        System.out.println(new String(p.getInputStream().readAllBytes()).trim() + " " + p.waitFor());
        var srv = HttpServer.create(new InetSocketAddress("127.0.0.1", 0), 0);
        srv.createContext("/", x -> { byte[] b = ("served " + x.getRequestURI()).getBytes(); x.sendResponseHeaders(200, b.length); x.getResponseBody().write(b); x.close(); });
        srv.start();
        var r = HttpClient.newHttpClient().send(HttpRequest.newBuilder(URI.create("http://127.0.0.1:" + srv.getAddress().getPort() + "/x")).build(), HttpResponse.BodyHandlers.ofString());
        System.out.println(r.body());
        srv.stop(0);
        try { Object o = List.of(1).get(3); } catch (IndexOutOfBoundsException e) { System.out.println("caught"); }
        System.out.println(System.getProperty("os.name"));
        System.exit(3);
    }
}
''', 'ONE,TWO\n14 Point[x=1, y=2]\nchild 0\nserved /x\ncaught\nBanana OS', 3)
MORE['go'] = ('t.go', r'''
package main

import (
	"crypto/sha256"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net"
	"net/http"
	"os"
	"os/exec"
	"runtime"
	"sync"
	"time"
)

type P struct{ X, Y int }

func main() {
	b, _ := json.Marshal(P{1, 2})
	if err := os.WriteFile("f.json", b, 0o644); err != nil {
		panic(err)
	}
	b, _ = os.ReadFile("f.json")
	fmt.Println(string(b))
	var wg sync.WaitGroup
	var mu sync.Mutex
	n := 0
	for i := range 1000 {
		wg.Add(1)
		go func() { defer wg.Done(); time.Sleep(time.Millisecond); mu.Lock(); n += i; mu.Unlock() }()
	}
	wg.Wait()
	fmt.Println(n)
	o, err := exec.Command("echo", "child").Output()
	fmt.Print(string(o))
	l, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		panic(err)
	}
	go http.Serve(l, http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) { fmt.Fprint(w, "served ", r.URL.Path) }))
	r, err := http.Get("http://" + l.Addr().String() + "/x")
	if err != nil {
		panic(err)
	}
	b, _ = io.ReadAll(r.Body)
	fmt.Println(string(b))
	runtime.GC()
	_, err = os.Open("/none")
	fmt.Println(errors.Is(err, os.ErrNotExist), runtime.GOOS)
	fmt.Printf("%x\n", sha256.Sum256([]byte("abc")))
	defer func() { fmt.Println("recovered:", recover()); os.Exit(3) }()
	var q *P
	fmt.Println(q.X)
}
''', '{"X":1,"Y":2}\n499500\nchild\nserved /x\ntrue banana\nba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad\n'
     'recovered: runtime error: invalid memory address or nil pointer dereference', 3)
MORE['rust'] = ('t.rs', r'''
use std::collections::BTreeMap;
use std::io::{Read, Write};
use std::net::{TcpListener, TcpStream};
use std::process::Command;
use std::sync::mpsc;
use std::{fs, panic, thread};
#[derive(Debug, Clone, PartialEq)]
enum Shape { Dot, Box { w: u32, h: u32 } }
fn main() {
    fs::write("f.txt", "one two two").unwrap();
    let mut m = BTreeMap::new();
    for w in fs::read_to_string("f.txt").unwrap().split(' ') { *m.entry(w.to_string()).or_insert(0) += 1; }
    println!("{m:?} {:?}", [Shape::Dot, Shape::Box { w: 1, h: 2 }]);
    let (tx, rx) = mpsc::channel();
    for i in 0..4u64 { let tx = tx.clone(); thread::spawn(move || tx.send((1..=1000 * i).sum::<u64>()).unwrap()); }
    drop(tx);
    println!("{}", rx.iter().sum::<u64>());
    print!("{}", String::from_utf8_lossy(&Command::new("echo").arg("child").output().unwrap().stdout));
    let l = TcpListener::bind("127.0.0.1:0").unwrap();
    let at = l.local_addr().unwrap();
    let t = thread::spawn(move || { let (mut s, _) = l.accept().unwrap(); s.write_all(b"served").unwrap(); });
    let mut s = String::new();
    TcpStream::connect(at).unwrap().read_to_string(&mut s).unwrap();
    t.join().unwrap();
    println!("{s}");
    panic::set_hook(Box::new(|_| {}));
    let e = panic::catch_unwind(|| { let v: Vec<i32> = vec![]; v[std::env::args().count()] }).is_err();
    println!("{e} {}", std::env::consts::OS);
    std::process::exit(3);
}
''', '{"one": 1, "two": 2} [Dot, Box { w: 1, h: 2 }]\n7003000\nchild\nserved\ntrue linux', 3)
MORE['csharp'] = ('T.cs', r'''
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Net;
using System.Text;
using System.Threading;
using System.Threading.Tasks;
class T {
    static async Task<int> Square(int x) { await Task.Delay(5); return x * x; }
    static int Main() {
        File.WriteAllText("f.txt", "one\ntwo\n");
        Console.WriteLine(string.Join(",", File.ReadAllLines("f.txt").Select(l => l.ToUpper())));
        Console.WriteLine(Task.WhenAll(Enumerable.Range(0, 4).Select(Square)).Result.Sum());
        var p = Process.Start(new ProcessStartInfo("echo", "child") { RedirectStandardOutput = true, UseShellExecute = false });
        Console.Write(p.StandardOutput.ReadToEnd()); p.WaitForExit();
        var srv = new HttpListener(); srv.Prefixes.Add("http://127.0.0.1:18089/"); srv.Start();
        new Thread(() => { var c = srv.GetContext(); var b = Encoding.UTF8.GetBytes("served " + c.Request.Url.AbsolutePath); c.Response.OutputStream.Write(b, 0, b.Length); c.Response.Close(); }) { IsBackground = true }.Start();
        Console.WriteLine(new WebClient().DownloadString("http://127.0.0.1:18089/x"));
        var d = new Dictionary<string, int> { ["a"] = 1 };
        try { Console.WriteLine(d["b"]); } catch (KeyNotFoundException) { Console.WriteLine("caught"); }
        string s = null;
        try { Console.WriteLine(s.Length); } catch (NullReferenceException) { Console.WriteLine("null"); }
        GC.Collect();
        Console.WriteLine($"{Math.Sqrt(2):F4} {new DateTime(2026, 12, 27):yyyy-MM-dd} {Environment.OSVersion.Platform}");
        return 3;
    }
}
''', 'ONE,TWO\n14\nchild\nserved /x\ncaught\nnull\n1.4142 2026-12-27 Unix', 3)

# what else its tools do: commands, and what they must show
# (served to the machine, for TOOLS)
FILES = {'c.go': r'''
package main

/*
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <string.h>
#include <errno.h>
#cgo LDFLAGS: -lm

static int twice(int x) { return 2 * x; }
static int fails(void) { errno = ENOENT; return -1; }
extern void goSide(int);
static void callsGo(int n) { for (int i = 0; i < n; i++) goSide(i); }
*/
import "C"

import (
	"fmt"
	"net"
	"os/user"
	"sync"
	"unsafe"
)

var sum int

//export goSide
func goSide(i C.int) { sum += int(i) }

func main() {
	s := C.CString("hello from C")
	defer C.free(unsafe.Pointer(s))
	fmt.Println(C.twice(21), C.GoString(s), C.strlen(s), float64(C.sqrt(2)) > 1.41)
	C.callsGo(5)
	fmt.Println(sum)
	_, err := C.fails()
	fmt.Println(err)
	var wg sync.WaitGroup
	var mu sync.Mutex
	n := 0
	for i := 0; i < 50; i++ {
		wg.Add(1)
		go func() { defer wg.Done(); v := int(C.twice(C.int(i))); mu.Lock(); n += v; mu.Unlock() }()
	}
	wg.Wait()
	fmt.Println(n)
	u, err := user.Current()
	fmt.Println(u != nil && u.Uid != "", err)
	a, err := net.LookupHost("localhost")
	fmt.Println(a, err)
}
''', 'lock.go': r'''
package main

import (
	"fmt"
	"os"
	"os/exec"
	"runtime"
)

// (the first LockOSThread of a program starts a thread from a goroutine's own small stack)
//
//go:noinline
func hold(n int, start, stop chan bool) (ok bool) {
	var a [40]int
	for i := range a {
		a[i] = n*1000 + i
	}
	start <- true
	<-stop
	for i := range a {
		if a[i] != n*1000+i {
			return false
		}
	}
	return true
}

func main() {
	if len(os.Args) > 1 {
		const N = 200
		start, stop, end := make(chan bool), make(chan bool), make(chan bool)
		for n := 0; n < N; n++ {
			go func() {
				if n == N/2 {
					start <- true
					runtime.LockOSThread()
					end <- true
				} else {
					end <- hold(n, start, stop)
				}
			}()
		}
		for n := 0; n < N; n++ {
			<-start
		}
		for n := 0; n < 100; n++ {
			runtime.Gosched()
		}
		close(stop)
		for n := 0; n < N; n++ {
			if !<-end {
				os.Exit(1)
			}
		}
		return
	}
	bad := 0
	for i := 0; i < 20; i++ {
		if exec.Command(os.Args[0], "one").Run() != nil {
			bad++
		}
	}
	fmt.Println(bad, "of 20 failed")
}
'''}
TOOLS = {
    'java': [('jar', 'cd ~/lang && mkdir -p cl && javac -d cl T.java && jar cfe t.jar T -C cl . && java -jar t.jar | head -1', r'^ONE,TWO$', 120),
             ('jshell', 'printf "int x = 40\\nx + 2\\n/exit\\n" | jshell -s - 2>&1; printf "System.out.println(6 * 7)\\n/exit\\n" > ~/lang/j.jsh; jshell ~/lang/j.jsh', r'^42$', 150),
             ('jdb', 'cd ~/lang && javac -g -d cl T.java && printf "stop in T.main\\nrun\\nlist\\nquit\\n" | (while read -r l; do sleep 4; echo "$l"; done) | jdb -classpath cl T 2>&1', r'Breakpoint hit: "thread=main", T\.main\(\)', 90)],
    'go': [('a module with a test, vet and gofmt', 'mkdir -p ~/lang/gm/twice && cd ~/lang/gm && printf "module gm\\n\\ngo 1.27\\n" > go.mod && printf "package twice\\n\\nfunc Twice(x int) int { return 2 * x }\\n" > twice/t.go '
            '&& printf "package twice\\n\\nimport \\"testing\\"\\n\\nfunc TestTwice(t *testing.T) {\\n\\tif Twice(21) != 42 {\\n\\t\\tt.Fatal()\\n\\t}\\n}\\n" > twice/t_test.go '
            '&& printf "package main\\n\\nimport \\"gm/twice\\"\\n\\nfunc main() { println(twice.Twice(4)) }\\n" > main.go && go vet ./... && go test ./... && go build -o gm . && ./gm 2>&1 && gofmt -l . | wc -l',
            r'(?s)ok\s+gm/twice.*^8\n0$', 240),
           ('C in a Go program (cgo), and names', 'command -v gcc > /dev/null || apt install -y gcc > /dev/null; cd ~/lang && curl -s -O $H/c.go && go run c.go',
            r'(?s)^42 hello from C 12 true\n10\nno such file or directory\n2450\ntrue <nil>\n\[127\.0\.0\.1 ::1\] <nil>$', 300),
           ('goroutines keep their stacks while a thread starts', 'cd ~/lang && curl -s -O $H/lock.go && go build -o lock lock.go && ./lock', r'^0 of 20 failed$', 200)],
    'rust': [('cargo new, build, test, fmt and clippy', 'cd ~/lang && rm -rf rm && cargo new --lib rm 2>&1 | tail -1 && cd rm && cargo test 2>&1 | grep "test result" | head -1 && cargo fmt --check && cargo clippy 2>&1 | tail -1',
              r'(?s)test result: ok\. 1 passed.*Finished', 300),
             ('a crate with a procedural macro', 'cd ~/lang && mkdir -p pm/m/src pm/src && cd pm && printf "[package]\\nname = \\"pm\\"\\nversion = \\"0.1.0\\"\\nedition = \\"2021\\"\\n[dependencies]\\nm = { path = \\"m\\" }\\n" > Cargo.toml '
              '&& printf "[package]\\nname = \\"m\\"\\nversion = \\"0.1.0\\"\\nedition = \\"2021\\"\\n[lib]\\nproc-macro = true\\n" > m/Cargo.toml '
              '&& printf "#[proc_macro]\\npub fn answer(_: proc_macro::TokenStream) -> proc_macro::TokenStream { \\"42\\".parse().unwrap() }\\n" > m/src/lib.rs '
              '&& printf "fn main() { println!(\\"{}\\", m::answer!()); }\\n" > src/main.rs && cargo run --release 2>&1 | tail -1', r'^42$', 200)],
    'csharp': [('a library', 'cd ~/lang && printf "public static class L { public static int Twice(int x) => 2 * x; }\\n" > L.cs && printf "class U { static void Main() => System.Console.WriteLine(L.Twice(21)); }\\n" > U.cs '
                '&& mcs -target:library L.cs && mcs -r:L.dll U.cs && mono U.exe', r'^42$', 60),
               ('the prompt (csharp)', 'echo "6 * 7;" | csharp 2>&1', r'42', 60)],
}


class Web(http.server.SimpleHTTPRequestHandler):
    def __init__(self, *x, **k): super().__init__(*x, directory=str(WWW), **k)
    def log_message(self, *_): pass


class Machine:
    def __init__(self):
        self.buf, self.count = b'', 0
        ser = TMP / 'ser'
        self.q = subprocess.Popen(['qemu-system-x86_64', '-m', a.mem, '-smp', '2', '-display', 'none', '-no-reboot', '-cdrom', a.iso, '-boot', 'd', '-nic', 'user,model=virtio-net-pci',
                                   '-vga', 'std', '-monitor', f'unix:{TMP / "mon"},server=on,wait=off', '-chardev', f'socket,id=ser,path={ser},server=on,wait=off', '-serial', 'chardev:ser']
                                  + (['-enable-kvm', '-cpu', 'host'] if KVM else ['-cpu', 'max,avx2=off']), stdout=subprocess.DEVNULL, stderr=(OUT / 'qemu.log').open('wb'))
        self.s = socket.socket(socket.AF_UNIX)
        for _ in range(200):
            try: self.s.connect(str(ser)); break
            except OSError: time.sleep(0.05)
        self.s.settimeout(0.1)

    def monitor(self, line, secs=0.15):
        with socket.socket(socket.AF_UNIX) as c:
            c.connect(str(TMP / 'mon'))
            c.sendall(line.encode() + b'\n')
            time.sleep(secs)

    def keys(self, *names):
        for n in names: self.monitor('sendkey ' + {' ': 'spc', '\n': 'ret', '-': 'minus'}.get(n, n))

    def shot(self, name):
        self.monitor(f'screendump {OUT / name}.ppm', 1)

    def until(self, test, secs=30):
        return 'yes-it-is' in self.cmd(f'for i in $(seq {int(secs * T) * 2}); do if {test}; then echo yes-it"-is"; break; fi; sleep 0.5; done', secs + 10)[0]

    def text(self, at): return re.sub(r'\x1b\[[0-9;?]*[A-Za-z]', '', self.buf[at:].decode(errors='replace')).replace('\r', '')

    def wait(self, rx, secs, at):
        end = time.monotonic() + secs * T
        while time.monotonic() < end:
            try: self.buf += self.s.recv(65536)
            except socket.timeout: pass
            m = re.search(rx, self.text(at))
            if m or self.q.poll() is not None: return m
        return None

    def cmd(self, line, secs=20):
        """what it printed, and its exit code (None: it did not end)"""
        self.count += 1
        at = len(self.buf)
        self.s.sendall(f'{line}; echo rc-$? E{self.count}_$((40+2))\r'.encode())
        self.wait(r'E%d_42' % self.count, secs, at)
        t = self.text(at)
        t = t[t.rfind('$((40+2))') + 9:]
        # (the kernel's own lines, on a slow host: in the middle of one)
        t = re.sub(r'(sched: .{1,40} ran \d+ ms without letting others in|upage: \d+ KiB given back .*)\n', '', t)
        m = re.search(r'rc-(\d+) E%d_42' % self.count, t)
        return (t[:m.start()] if m else t).strip('\n'), int(m[1]) if m else None


def check(what, ok, out=''):
    RES.append(bool(ok))
    print(('PASS ' if ok else 'FAIL ') + what, flush=True)
    if not ok and out: print('       ' + str(out).strip()[-2500:].replace('\n', '\n       '), flush=True)


langs = a.only.split(',') if a.only else LANGS
given = {re.sub(r'(-x86_64)?\.bpk$', '', Path(f).name): Path(f).resolve() for f in a.bpk}
m = None
try:
    WWW.mkdir()
    for n, f in given.items(): os.symlink(f, WWW / f'{n}.bpk')
    for f, t in FILES.items(): (WWW / f).write_text(t.lstrip('\n'))
    for l in langs: (WWW / MORE[l][0]).write_text(MORE[l][1].lstrip('\n'))
    srv = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Web)
    srv.daemon_threads = True
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    H = f'http://10.0.2.2:{srv.server_address[1]}'
    m = Machine()
    check('starts', m.wait(r'banana@[\w-]+:[^\n]*\$ ', 120, 0), m.text(0))
    m.cmd('cd; for i in $(seq 100); do ifconfig | grep -q "inet 10.0.2.15" && break; sleep 0.1; done; mkdir -p ~/lang')
    m.cmd(f'export H={H}; set +H')          # (+H: a ! is only a !)

    def install(n):
        t0 = time.monotonic()
        out, rc = m.cmd(f'curl -s -o /tmp/{n}.bpk {H}/{n}.bpk && pkg install /tmp/{n}.bpk; rm -f /tmp/{n}.bpk' if n in given else f'apt install -y {n}', 300)
        check(f'{n} installs ({time.monotonic() - t0:.0f} s)', re.search(rf'^\W*{n}\b', m.cmd('pkg list')[0], re.M), out)
    for n in [n for n in given if n not in PKG.values()]: install(n)        # (a C library, Banana Code)
    done = set()
    for l in langs:
        n, s = PKG.get(l), SAYS[l]
        if n and n not in done:
            if n not in given and not a.only and not re.search(rf'^Filename: {n}\.bpk', m.cmd(f'grep -A 12 "^Package: {n}$" /system/index')[0], re.M):
                print(f'left out: {s} (its package is not on the image, and not given)', flush=True)
                continue
            if l == 'python':                  # (not there yet: the prompt says how to get it)
                out, rc = m.cmd('python3')
                check('the prompt says how to get Python', 'apt install python' in out, out)
            install(n)
            if n == 'rust' and n in given: m.cmd('command -v gcc > /dev/null || apt install -y gcc', 300)     # (apt brings it with the package)
            done.add(n)
        t0 = time.monotonic()
        out, rc = m.cmd(f'cd ~/lang && rm -rf p-{l} && cp -r --no-preserve=mode /apps/code/templates/{l} p-{l} && find p-{l} -type f -exec sed -i s/@NAME@/hello/ {{}} + && echo Ada | bash /apps/code/run.sh p-{l}/{FILE[l]}', 240)
        check(f'{s}: the template ({time.monotonic() - t0:.0f} s)', f'Hello from {s}!' in out and 'Nice to meet you, Ada.' in out and rc == 0, f'{out}\n(code {rc})')
        name, _, want, code = MORE[l]
        t0 = time.monotonic()
        out, rc = m.cmd(f'cd ~/lang && curl -s -O {H}/{name} && bash /apps/code/run.sh {name}', 240)
        got = '\n'.join(x for x in out.split('\n') if not re.match(rf'(gcc|g\+\+|javac|go run|rustc|mcs) {re.escape(name)}$|exit status 3$', x))
        check(f'{s}: files, threads, programs, network, errors ({time.monotonic() - t0:.0f} s)', got.strip() == want and rc in (code, 1 if l == 'go' else code), f'{out}\n(code {rc})')
        for what, line, rx, secs in TOOLS.get(l, []):
            t0 = time.monotonic()
            out, rc = m.cmd(line, secs)
            check(f'{s}: {what} ({time.monotonic() - t0:.0f} s)', re.search(rx, out.strip(), re.M), f'{out}\n(code {rc})')
    # the desktop: New App makes a program, F5 runs it in a terminal, which is typed to
    if 'python' in langs:
        m.cmd('cd; rm -rf ~/Projects/ada; startx')
        m.until('pgrep -x desktop > /dev/null')
        time.sleep(3 * T)
        m.cmd('code')
        check('Banana Code opens', m.until('grep -q "^win .*Banana Code" /proc/sysload'), m.cmd('grep "^win\\|^app" /proc/sysload')[0])
        time.sleep(2 * T)
        m.keys('f1', *'new program', '\n')
        time.sleep(T)
        m.keys(*'ada', '\n')
        time.sleep(T)
        m.shot('code-kinds')
        m.keys('\n')                       # (the first: Python)
        check('... New App makes a Python program', m.until('grep -q "ada - press F5" ~/Projects/ada/main.py'), m.cmd('find ~/Projects')[0])
        time.sleep(T)
        m.shot('code-new')
        m.keys('f5')
        check('... F5 runs it in a terminal', m.until('pgrep -x python3 > /dev/null'), m.cmd('ps')[0])
        time.sleep(3 * T)
        m.keys(*'ada', '\n')
        ended = m.until('! pgrep -x python3 > /dev/null')
        time.sleep(T)
        m.shot('code-ran')
        m.keys('\n')
        check('... it can be typed to, and the window closes with Enter', ended and m.until("! pgrep -f '[r]un.sh' > /dev/null"), m.cmd('ps')[0])
        # Files opens a program in Banana Code
        m.cmd('pkill -x code; mkdir -p ~/open; echo "print(1)" > ~/open/zed.py; files ~/open')
        m.until('grep -q "^win .*open" /proc/sysload')
        time.sleep(3 * T)
        m.keys('z', '\n')
        ok = m.until("pgrep -f '[c]ode .*zed.py' > /dev/null")
        time.sleep(T)
        m.shot('files-py')
        check('... Files opens a .py there', ok, m.cmd('ps; grep "^win\\|^app" /proc/sysload')[0])
    out, _ = m.cmd('dmesg | grep -ci "crashed\\|panic"')
    check('no crash', re.search(r'^0$', out, re.M), m.cmd('dmesg | grep -i "crashed\\|panic" | tail')[0])
finally:
    if m:
        (OUT / 'serial.log').write_bytes(m.buf)
        m.q.kill()
    subprocess.run(['rm', '-rf', str(TMP)])
print(f'{sum(RES)} of {len(RES)} checks passed')
sys.exit(0 if RES and all(RES) else 1)

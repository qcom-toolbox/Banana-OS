#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Git and Neovim (ports/git, ports/neovim), the optional packages: a
repository made, cloned and pushed to over HTTP and HTTPS (this script's
server: git http-backend); Neovim's editor, Lua, tree-sitter, timers,
sockets, threads, processes and terminals (libuv).

  tools/test_devports_vm.py [--iso Banana_OS.iso] [--git X.bpk] [--nvim X.bpk]

--git, --nvim: these packages instead of the image's own."""
import argparse, http.server, os, re, socket, ssl, subprocess, sys, tempfile, threading, time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser()
ap.add_argument('--iso', default='Banana_OS.iso')
ap.add_argument('--git')
ap.add_argument('--nvim')
a = ap.parse_args()
OUT = ROOT / 'build/logs/devports'
OUT.mkdir(parents=True, exist_ok=True)
KVM = os.access('/dev/kvm', os.R_OK | os.W_OK)
T = 1 if KVM else 4
RES = []
TMP = Path(tempfile.mkdtemp(prefix='dev-'))        # (sockets: a short path)

GIT_SH = r'''
export HOME=/tmp/gh GIT_TERMINAL_PROMPT=0
rm -rf /tmp/gh /tmp/gt; mkdir -p /tmp/gh /tmp/gt; cd /tmp/gt
git config --global user.name Test; git config --global user.email test@example.invalid
git config --global init.defaultBranch main
t() { local n=$1; shift; if "$@" > /tmp/gt/out 2>&1; then echo "ok $n"; else echo "BAD $n (rc $?)"; tail -5 /tmp/gt/out; fi; }
is() { if [ "$2" = "$3" ]; then echo "ok $1"; else echo "BAD $1: '$2', not '$3'"; fi; }
t init git init -q one
cd one
for i in $(seq 40); do echo "line $i"; done > a.txt; mkdir d; echo sub > d/b.txt; ln -s a.txt l
t add git add .
t commit git commit -qm first
sed -i 's/line 20/line twenty/' a.txt
is diff "$(git diff --stat | tail -1)" ' 1 file changed, 1 insertion(+), 1 deletion(-)'
t commit-a git commit -qam second
is log "$(git log --format=%s | tr '\n' ' ')" 'second first '
t branch git checkout -qb side HEAD~1
sed -i 's/line 35/line thirty-five/' a.txt; git commit -qam third
t merge git merge -q -m merged main
is merged "$(grep -c 'twenty\|thirty-five' a.txt)" 2
t gc git gc -q
t fsck git fsck --full
is grep "$(git grep -c line)" 'a.txt:40'
is blame "$(git blame -s a.txt | wc -l | tr -d ' ')" 40
is stash "$(echo x >> a.txt; git stash -q; git status --porcelain; git stash pop -q; git status --porcelain)" ' M a.txt'
git checkout -q a.txt
is status "$(git status --porcelain)" ''
cd ..
t clone-local git clone -q one two
is clone-local-log "$(git -C two log --format=%s side | head -1)" merged
t clone-http git clone -q $H/repo.git three
is clone-http-files "$(ls three | tr '\n' ' ')" 'big.bin hello.txt '
is clone-http-big "$(sha256sum three/big.bin | cut -d' ' -f1)" $BIG
cd three; echo pushed > new.txt; git add new.txt; git commit -qm pushed
t push-http git push -q origin HEAD:main
cd ..
export GIT_SSL_CAINFO=/tmp/ca.pem
t clone-https git clone -q $S/repo.git four
is clone-https-file "$(cat four/new.txt)" pushed
unset GIT_SSL_CAINFO
if git clone -q $S/repo.git five > /dev/null 2>&1; then echo BAD an unknown certificate was accepted; else echo ok unknown certificate; fi
echo git-end
'''

NVIM_LUA = r'''
local function t(name, f)
  local ok, r = pcall(f)
  print((ok and r) and "ok " .. name or ("BAD " .. name .. ": " .. tostring(r)))
end
local uv = vim.uv
t("version", function() return vim.fn.has("nvim-0.12") == 1 end)
t("runtime", function() return vim.fn.filereadable(vim.env.VIMRUNTIME .. "/doc/tags") == 1 end)
t("tree-sitter", function()
  local p = vim.treesitter.get_string_parser("int main(void) { return 0; }", "c")
  return p:parse()[1]:root():type() == "translation_unit"
end)
t("timer", function()
  local n, tm = 0, uv.new_timer()
  tm:start(5, 5, function() n = n + 1 end)
  local ok = vim.wait(20000, function() return n >= 10 end)
  tm:close()
  return ok
end)
t("process", function()
  local r = vim.system({ "sh", "-c", "read a; echo got-$a; echo err >&2; exit 3" }, { text = true, stdin = "in\n" }):wait()
  return r.code == 3 and r.stdout == "got-in\n" and r.stderr == "err\n"
end)
t("shell", function() return vim.fn.system("echo a | tr a b") == "b\n" end)
t("terminal", function()
  local o = ""
  local j = vim.fn.jobstart({ "sh", "-c", "tty; stty size" }, { pty = true, width = 70, height = 20,
    on_stdout = function(_, d) o = o .. table.concat(d, "\n") end })
  vim.fn.jobwait({ j }, 30000)
  vim.wait(5000, function() return o:find("20 70") ~= nil end)
  return (o:find("/dev/pts/") and o:find("20 70")) and true or error(o)
end)
t("tcp", function()
  local srv, got = uv.new_tcp(), nil
  srv:bind("127.0.0.1", 0)
  srv:listen(4, function()
    local c = uv.new_tcp()
    srv:accept(c)
    c:read_start(function(_, d) if d then c:write(d:upper(), function() c:close() end) end end)
  end)
  local c = uv.new_tcp()
  c:connect("127.0.0.1", srv:getsockname().port, function(e)
    assert(not e, e)
    c:read_start(function(_, d) if d then got = d end end)
    c:write("over tcp")
  end)
  vim.wait(20000, function() return got ~= nil end)
  c:close() srv:close()
  return got == "OVER TCP" or error(tostring(got))
end)
t("pipe", function()
  local fds, got = assert(uv.pipe({ nonblock = true }, { nonblock = true })), nil
  local r, w = uv.new_pipe(), uv.new_pipe()
  assert(r:open(fds.read)) assert(w:open(fds.write))
  r:read_start(function(_, d) if d then got = d end end)
  w:write("hello")
  vim.wait(20000, function() return got ~= nil end)
  r:close() w:close()
  return got == "hello" or error(tostring(got))
end)
t("named socket", function()
  local path, got = "/tmp/nv.sock", nil
  os.remove(path)
  local srv = uv.new_pipe()
  assert(srv:bind(path))
  srv:listen(4, function() local c = uv.new_pipe() srv:accept(c) c:write("hello") end)
  local c = uv.new_pipe()
  c:connect(path, function() c:read_start(function(_, d) if d then got = d end end) end)
  vim.wait(20000, function() return got ~= nil end)
  c:close() srv:close()
  return got == "hello" or error(tostring(got))
end)
t("a server's socket", function()
  local s = vim.fn.serverstart("/tmp/nv-server.sock")
  local r, done = "", false                       -- (system() would keep the editor from answering)
  vim.fn.jobstart({ vim.v.progpath, "--server", s, "--remote-expr", "6*7" }, { stdout_buffered = true,
    on_stdout = function(_, d) r = table.concat(d, "") end, on_exit = function() done = true end })
  vim.wait(20000, function() return done end)
  return vim.trim(r) == "42" or error(r)
end)
t("threads", function()
  local sum, left = 0, 6
  local w = uv.new_work(function(n) local s = 0 for i = 1, n do s = s + i end return s end,
    function(s) sum = sum + s left = left - 1 end)
  for _ = 1, 6 do w:queue(1000) end
  vim.wait(30000, function() return left == 0 end)
  return sum == 6 * 500500 or error(tostring(sum))
end)
t("files", function()
  local n = 0
  for _ in vim.fs.dir(vim.env.VIMRUNTIME .. "/lua/vim", { depth = 1 }) do n = n + 1 end
  return n > 20 and uv.fs_stat("/bin/nvim") ~= nil
end)
t("libuv's rest", function() return uv.cwd() and uv.os_gethostname() ~= "" and uv.hrtime() > 0 and #uv.cpu_info() >= 1 and uv.get_total_memory() > 2 ^ 28 end)
t("remote", function()
  local ch = vim.fn.jobstart({ vim.v.progpath, "--embed", "--headless", "-u", "NONE", "-i", "NONE" }, { rpc = true })
  local r = vim.rpcrequest(ch, "nvim_eval", "6*7")
  vim.fn.jobstop(ch)
  return r == 42
end)
t("regexp and undo", function()
  vim.api.nvim_buf_set_lines(0, 0, -1, false, { "one two", "three" })
  vim.cmd("let &undolevels = &undolevels")        -- (what follows is undone by itself)
  vim.cmd([[%s/\v<(\w)(\w*)>/\u\1\2/g]])
  local a = vim.api.nvim_buf_get_lines(0, 0, -1, false)
  vim.cmd("undo")
  local b = vim.api.nvim_buf_get_lines(0, 0, -1, false)
  return a[1] == "One Two" and a[2] == "Three" and b[1] == "one two"
end)
t("unicode", function() return vim.fn.strdisplaywidth("é漢") == 3 and vim.fn.toupper("é") == "É" and vim.iconv("\233", "latin1", "utf-8") == "é" end)
print("nvim-end")
'''


# ── the server: files, and a repository through git http-backend ──

REPO = TMP / 'srv/repo.git'
WWW = TMP / 'www'

class Web(http.server.BaseHTTPRequestHandler):
    protocol_version = 'HTTP/1.1'
    def log_message(self, *_): pass

    def body(self):
        if self.headers.get('Transfer-Encoding', '').lower() != 'chunked':
            return self.rfile.read(int(self.headers.get('Content-Length') or 0))
        out = b''
        while n := int(self.rfile.readline().split(b';')[0], 16):
            out += self.rfile.read(n)
            self.rfile.readline()
        self.rfile.readline()
        return out

    def answer(self, code, data, headers=()):
        self.send_response(code)
        for k, v in headers: self.send_header(k, v)
        self.send_header('Content-Length', str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def do_GET(self):
        path, _, query = self.path.partition('?')
        body = self.body()
        if not path.startswith('/repo.git/'):
            f = WWW / Path(path).name
            return self.answer(200, f.read_bytes()) if f.is_file() else self.answer(404, b'')
        env = {**os.environ, 'GIT_PROJECT_ROOT': str(REPO.parent), 'GIT_HTTP_EXPORT_ALL': '1', 'PATH_INFO': path, 'QUERY_STRING': query,
               'REQUEST_METHOD': self.command, 'CONTENT_TYPE': self.headers.get('Content-Type', ''), 'CONTENT_LENGTH': str(len(body)),
               'HTTP_CONTENT_ENCODING': self.headers.get('Content-Encoding', ''), 'GIT_PROTOCOL': self.headers.get('Git-Protocol', ''),
               'REMOTE_USER': 'test', 'REMOTE_ADDR': '127.0.0.1'}
        r = subprocess.run(['git', 'http-backend'], input=body, env=env, capture_output=True).stdout
        head, _, data = r.partition(b'\r\n\r\n')
        hs = [tuple(l.split(': ', 1)) for l in head.decode().split('\r\n') if ': ' in l]
        code = next((int(v.split()[0]) for k, v in hs if k == 'Status'), 200)
        self.answer(code, data, [(k, v) for k, v in hs if k not in ('Status', 'Content-Length')])

    do_POST = do_GET


def serve(tls=False):
    s = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Web)
    s.daemon_threads = True
    if tls:
        subprocess.run(['openssl', 'req', '-x509', '-newkey', 'rsa:2048', '-nodes', '-days', '2', '-subj', '/CN=10.0.2.2', '-addext', 'subjectAltName=IP:10.0.2.2',
                        '-keyout', TMP / 'k.pem', '-out', WWW / 'ca.pem'], check=True, capture_output=True)
        c = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        c.load_cert_chain(WWW / 'ca.pem', TMP / 'k.pem')
        s.socket = c.wrap_socket(s.socket, server_side=True)
    threading.Thread(target=s.serve_forever, daemon=True).start()
    return s.server_address[1]


def make_repo():
    import hashlib
    work = TMP / 'work'
    g = lambda *x, cwd=work: subprocess.run(['git', '-c', 'user.name=t', '-c', 'user.email=t@example.invalid', *map(str, x)], cwd=cwd, check=True, capture_output=True)
    work.mkdir(); REPO.parent.mkdir()
    g('init', '-q', '-b', 'main')
    big = os.urandom(3 << 20)
    (work / 'big.bin').write_bytes(big); (work / 'hello.txt').write_text('hello\n')
    g('add', '.'); g('commit', '-qm', 'the first')
    g('clone', '-q', '--bare', work, REPO)
    g('config', 'http.receivepack', 'true', cwd=REPO)
    return hashlib.sha256(big).hexdigest()


# ── the machine ──

class Machine:
    def __init__(self):
        self.buf, self.count, self.asked = b'', 0, 0
        ser = TMP / 'ser'
        self.q = subprocess.Popen(['qemu-system-x86_64', '-m', '1024', '-smp', '2', '-display', 'none', '-no-reboot', '-cdrom', a.iso, '-boot', 'd', '-nic', 'user,model=e1000',
                                   '-monitor', 'none', '-chardev', f'socket,id=ser,path={ser},server=on,wait=off', '-serial', 'chardev:ser']
                                  + (['-enable-kvm', '-cpu', 'host'] if KVM else ['-cpu', 'max,avx2=off']), stdout=subprocess.DEVNULL, stderr=(OUT / 'qemu.log').open('wb'))
        self.s = socket.socket(socket.AF_UNIX)
        for _ in range(200):
            try: self.s.connect(str(ser)); break
            except OSError: time.sleep(0.05)
        self.s.settimeout(0.1)

    def text(self, at): return re.sub(r'\x1b\[[0-9;?]*[A-Za-z]', '', self.buf[at:].decode(errors='replace')).replace('\r', '')

    def wait(self, rx, secs, at):
        end = time.monotonic() + secs * T
        while time.monotonic() < end:
            try: self.buf += self.s.recv(65536)
            except socket.timeout: pass
            # as a terminal does: "are you there" is answered (Neovim waits 100 ms for it, then complains)
            while self.buf.count(b'\x1b[5n') > self.asked:
                self.asked += 1
                self.send('\x1b[0n')
            m = re.search(rx, self.text(at))
            if m or self.q.poll() is not None: return m
        return None

    def send(self, s): self.s.sendall(s.encode())

    def cmd(self, line, secs=20):
        self.count += 1
        at = len(self.buf)
        self.send(f'{line}; echo rc-$? E{self.count}_$((40+2))\r')
        self.wait(r'E%d_42' % self.count, secs, at)
        t = self.text(at)
        return t[t.rfind('$((40+2))') + 9:]


def check(what, ok, out=''):
    RES.append(bool(ok))
    print(('PASS ' if ok else 'FAIL ') + what, flush=True)
    if not ok and out: print('       ' + str(out).strip()[-1500:].replace('\n', '\n       '), flush=True)

def lines(name, out, end, least):
    """a script's "ok ..." and "BAD ..." lines, each a check"""
    ok = re.findall(r'^ok (.*)$', out, re.M)
    for l in ok: check(f'{name}: {l}', True)
    for l in re.findall(r'^BAD .*(?:\n(?!ok |BAD ).*)*', out, re.M): check(f'{name}: {l}', False)
    check(f'{name}: all of it ran', end in out and len(ok) >= least, out)


m = None
try:
    WWW.mkdir()
    big = make_repo()
    H, S = f'http://10.0.2.2:{serve()}', f'https://10.0.2.2:{serve(tls=True)}'
    (WWW / 'git.sh').write_text(f'H={H} S={S} BIG={big}\n{GIT_SH}')
    (WWW / 'nvim.lua').write_text(NVIM_LUA)
    for n, f in (('git.bpk', a.git), ('neovim.bpk', a.nvim)):
        if f: (WWW / n).write_bytes(Path(f).read_bytes())
    m = Machine()
    check('starts', m.wait(r'banana@[\w-]+:[^\n]*\$ ', 120, 0), m.text(0))
    m.cmd('cd; for i in $(seq 100); do ifconfig | grep -q "inet 10.0.2.15" && break; sleep 0.1; done')
    m.cmd(f'for f in git.sh nvim.lua ca.pem; do curl -s -o /tmp/$f {H}/$f; done')
    for n, f in (('git', a.git), ('neovim', a.nvim)):
        out = m.cmd(f'curl -s -o /tmp/{n}.bpk {H}/{n}.bpk && pkg install /tmp/{n}.bpk; rm -f /tmp/{n}.bpk' if f else f'apt install {n}', 120)
        check(f'{n} installs', n in m.cmd('pkg list'), out)
    lines('git', m.cmd('bash /tmp/git.sh', 300), 'git-end', 24)
    check('git: the push arrived', 'pushed' in subprocess.run(['git', 'log', '--format=%s', 'main'], cwd=REPO, capture_output=True, text=True).stdout)
    lines('nvim', m.cmd('nvim -u NONE -i NONE -l /tmp/nvim.lua 2>&1', 200), 'nvim-end', 16)

    # the editor itself, at a terminal
    at = len(m.buf)
    m.send('nvim -u NONE -i NONE /tmp/typed.txt\r')
    check('nvim: opens at the terminal', m.wait(r'0,0-1', 30, at), m.text(at))
    # (its status line is there: it reads keys now; each step is waited for on the screen)
    m.send('ihello from nvim'); m.wait(r'1,17', 10, at)
    m.send('\x1b'); m.wait(r'1,16', 10, at); at = len(m.buf)
    m.send('yyp0iand \x1b'); m.wait(r'2,4', 10, at); at = len(m.buf)
    m.send(':wq\r'); m.wait(r'\$ $', 10, at)
    out = m.cmd('cat /tmp/typed.txt')
    check('nvim: types and saves', 'hello from nvim\nand hello from nvim\n' in out, out)
    # the editors as a person uses them, Neovim's :terminal too (CI's boot test runs it on a whole system)
    m.cmd('pkg install /usr/share/extras/shelltest.bpk', 60)
    out = m.cmd('shelltest -e', 240)
    check('shelltest -e', 'shelltest: all passed (0 failed)' in out, out)
    out = m.cmd('dmesg | grep -ci "crashed\\|panic"')
    check('no crash', re.search(r'^0$', out, re.M), m.cmd('dmesg | grep -i "crashed\\|panic" | tail'))
finally:
    if m:
        (OUT / 'serial.log').write_bytes(m.buf)
        m.q.kill()
    subprocess.run(['rm', '-rf', str(TMP)])
print(f'{sum(RES)} of {len(RES)} checks passed')
sys.exit(0 if RES and all(RES) else 1)

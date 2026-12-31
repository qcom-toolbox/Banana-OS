#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""test_ladybird_forms_vm.py - what a web page asks the person at the computer, in
Ladybird's window (ports/ladybird/ui/PagePopup.cpp), in QEMU: files to send (issue
62), alert, confirm and prompt, a <select>'s list, a colour. A server on this
machine has the page, and gets the files: they must arrive as they are.

    tools/test_ladybird_forms_vm.py --iso Banana_OS.iso [--ladybird FOLDER]

--ladybird: a staged Ladybird (stage.sh's folder) to use instead of the image's.
The page does each thing at a key, and says in its title what came of it."""
import argparse, email.parser, email.policy, functools, hashlib, http.server, json, os, re, shutil, socket, socketserver, subprocess, sys, tempfile, threading, time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
PAGE = '''<!DOCTYPE html>
<html><head><title>Forms</title></head>
<body style="font-family: sans-serif; margin: 20px; background: #fff8d0">
<h1>Forms</h1>
<input type="file" id="one"> <input type="file" id="many" multiple accept=".txt,image/*">
<p><select id="s"><option>Apple</option><option disabled>Lemon</option><optgroup label="More"><option>Banana</option><option>Cherry</option></optgroup></select>
<input type="color" id="c" value="#ff0000"></p>
<script>
const $ = id => document.getElementById(id), say = t => { document.title = t; };
let n = 0;
async function send(input) {
    const f = new FormData();
    f.append("word", "caf\\u00e9");
    for (const x of input.files) f.append("files", x);
    const r = await fetch("/upload", { method: "POST", body: f });
    say("sent " + await r.text());
}
for (const id of ["one", "many"]) {
    $(id).addEventListener("change", () => { say("chosen " + [...$(id).files].map(f => f.name + ":" + f.size).join(",")); send($(id)); });
    $(id).addEventListener("cancel", () => say("cancelled " + id));
}
$("s").addEventListener("change", () => say("selected " + $("s").value));
$("c").addEventListener("input", () => say("color " + $("c").value));
document.addEventListener("keydown", e => {
    if (e.key === "a") { alert("One line.\\nAnd another."); say("alerted " + ++n); }
    if (e.key === "c") say("confirm " + confirm("Go on?") + " " + ++n);
    if (e.key === "p") say("prompt " + prompt("Your name?", "nobody") + " " + ++n);
    if (e.key === "f") $("one").showPicker();
    if (e.key === "m") $("many").showPicker();
    if (e.key === "s") $("s").showPicker();
    if (e.key === "o") $("c").showPicker();
});
say("Forms ready");
</script></body></html>
'''


class Web(http.server.BaseHTTPRequestHandler):
    protocol_version = 'HTTP/1.1'
    got, folder = [], None

    def log_message(self, *a): pass

    def reply(self, body, kind='text/html; charset=utf-8'):
        self.send_response(200)
        self.send_header('Content-Type', kind)
        self.send_header('Content-Length', str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        f = Web.folder / self.path.lstrip('/')
        if self.path == '/forms.html': self.reply(PAGE.encode())
        elif Web.folder in f.resolve().parents and f.is_file(): self.reply(f.read_bytes(), 'application/octet-stream')
        else: self.send_error(404)

    def do_POST(self):
        data = self.rfile.read(int(self.headers['Content-Length']))
        m = email.parser.BytesParser(policy=email.policy.HTTP).parsebytes(b'Content-Type: ' + self.headers['Content-Type'].encode() + b'\r\n\r\n' + data)
        parts = [(p.get_param('name', header='content-disposition'), p.get_filename(), p.get_payload(decode=True)) for p in m.iter_parts()]
        Web.got.append(parts)
        files = [p for p in parts if p[0] == 'files']
        self.reply(f'{len(files)} files {sum(len(p[2]) for p in files)} bytes'.encode(), 'text/plain')


class Server(socketserver.ThreadingMixIn, socketserver.TCPServer):
    daemon_threads = True


class Machine:
    def __init__(self, iso, out):
        self.buf, self.n, self.out = b'', 0, out
        self.tmp = Path(tempfile.mkdtemp(prefix='forms-'))
        kvm = os.access('/dev/kvm', os.R_OK | os.W_OK)
        self.T = 1 if kvm else 4
        self.q = subprocess.Popen(['qemu-system-x86_64', '-m', '3G', '-smp', '2', '-display', 'none', '-vga', 'std', '-cdrom', iso, '-boot', 'd', '-nic', 'user,model=e1000',
                                   '-chardev', f'socket,id=ser,path={self.tmp}/ser,server=on,wait=off', '-serial', 'chardev:ser', '-qmp', f'unix:{self.tmp}/qmp,server=on,wait=off']
                                  + (['-enable-kvm', '-cpu', 'host'] if kvm else ['-accel', 'tcg,thread=multi', '-cpu', 'Nehalem']), stderr=(out / 'qemu.log').open('wb'))
        self.s, self.m = self.connect('ser'), self.connect('qmp')
        self.s.settimeout(0.1)
        self.mf = self.m.makefile('rw')
        self.mf.readline()
        self.qmp('qmp_capabilities')

    def connect(self, name):
        s = socket.socket(socket.AF_UNIX)
        for _ in range(200):
            try: s.connect(f'{self.tmp}/{name}'); return s
            except OSError: time.sleep(0.05)
        raise SystemExit('QEMU did not start')

    def qmp(self, what, **more):
        self.mf.write(json.dumps({'execute': what, 'arguments': more}) + '\n')
        self.mf.flush()
        while 'event' in (r := json.loads(self.mf.readline())): pass
        return r

    def shot(self, name):
        self.qmp('screendump', filename=str(self.out / f'{name}.png'), format='png')

    def key(self, *names):
        for n in names:
            self.qmp('send-key', keys=[{'type': 'qcode', 'data': k} for k in n.split('-')])
            time.sleep(0.25)

    def text(self, at): return re.sub(r'\x1b\[[0-9;?]*[A-Za-z]', '', self.buf[at:].decode(errors='replace')).replace('\r', '')

    def wait(self, rx, secs, at):
        end = time.monotonic() + secs * self.T
        while time.monotonic() < end and self.q.poll() is None:
            try: self.buf += self.s.recv(65536)
            except socket.timeout: pass
            if m := re.search(rx, self.text(at)): return m
        return None

    def cmd(self, line, secs=30):
        self.n += 1
        at = len(self.buf)
        self.s.sendall(f'{line}; echo rc-$? E{self.n}_$((40+2))\r'.encode())
        self.wait(r'E%d_42' % self.n, secs, at)
        t = self.text(at)
        return t[t.rfind('$((40+2))') + 9:]

    def title(self, want, secs=20):
        """the browser window's title, once it has want in it"""
        out = self.cmd(f'for i in $(seq {secs * self.T * 2}); do grep -q "^win .*{want}.* - Ladybird" /proc/sysload && break; sleep 0.5; done; grep "^win .* - Ladybird" /proc/sysload', secs + 10)
        return want in out, out


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--iso', default=str(ROOT / 'Banana_OS.iso'))
    ap.add_argument('--ladybird')
    ap.add_argument('--out', default=str(ROOT / 'build/logs/ladybird-forms'))
    a = ap.parse_args()
    out = Path(a.out)
    shutil.rmtree(out, ignore_errors=True)
    out.mkdir(parents=True)
    Web.folder = out.resolve() / 'serve'
    Web.folder.mkdir()
    if a.ladybird: subprocess.run(['tar', 'cf', str(Web.folder / 'lb.tar'), '-C', a.ladybird, '.'], check=True)
    httpd = Server(('127.0.0.1', 0), Web)
    threading.Thread(target=httpd.serve_forever, daemon=True).start()
    url = f'http://10.0.2.2:{httpd.server_address[1]}'
    res = []

    def check(what, ok, more=''):
        res.append(bool(ok))
        print(('PASS ' if ok else 'FAIL ') + what, flush=True)
        if not ok and more: print('       ' + str(more).strip()[-900:].replace('\n', '\n       '), flush=True)

    m = Machine(a.iso, out)
    try:
        check('Banana OS starts', m.wait(r'banana@[\w-]+:[^\n]*\$ ', 180, 0), m.text(0)[-600:])
        m.cmd('cd; for i in $(seq 100); do ifconfig | grep -q "inet 10.0.2.15" && break; sleep 0.1; done')
        lb = 'ladybird'
        if a.ladybird:
            m.cmd(f'mkdir -p /tmp/lb && cd /tmp/lb && curl -s -o ../lb.tar {url}/lb.tar && tar xf ../lb.tar && rm ../lb.tar; cd', 300)
            lb = '/tmp/lb/bin/ladybird'
        # what is sent: 300000 bytes that are not text, two short texts, one that is not wanted by the second picker
        m.cmd('mkdir -p ~/up/sub; head -c 300000 /dev/urandom > ~/up/data.bin; echo one > ~/up/a.txt; printf two > "$HOME/up/b two.txt"; echo x > ~/up/sub/deep.txt; startx; sleep 15', 60)
        sums = dict(reversed(l.split(None, 1)) for l in m.cmd('cd ~/up && sha256sum *.*; cd').splitlines() if re.match(r'[0-9a-f]{64} ', l))
        m.cmd(f'cd ~/up; ({lb} {url}/forms.html > /tmp/forms.log 2>&1 &); cd')
        ok, t = m.title('Forms ready', 240)
        check('the page is open', ok, t + m.cmd('tail -5 /tmp/forms.log; dmesg | tail -5'))
        time.sleep(3 * m.T)

        def step(what, keys, want, shot=None, secs=20):
            for k in keys:
                if isinstance(k, (int, float)): time.sleep(k * m.T)
                elif k == 'SHOT': m.shot(shot or re.sub(r'\W+', '-', what)[:40])
                else: m.key(k)
            ok, t = m.title(want, secs)
            check(what, ok, t)
            return ok

        step('alert: OK', ['a', 1.5, 'SHOT', 'ret'], 'alerted 1', 'alert')
        step('confirm: Enter is yes', ['c', 1.5, 'SHOT', 'ret'], 'confirm true 2', 'confirm')
        step('confirm: Esc is no', ['c', 1.5, 'esc'], 'confirm false 3')
        step('prompt: the text typed', ['p', 1.5, *'ada', 'SHOT', 'ret'], 'prompt ada 4', 'prompt')
        step('prompt: Esc is null', ['p', 1.5, 'esc'], 'prompt null 5')
        step('a list: the option chosen (the disabled one and the title left out)', ['s', 1.5, 'SHOT', 'down', 'ret'], 'selected Banana', 'select')
        step('a list: by its first letter', ['s', 1.5, *'c', 0.5, 'ret'], 'selected Cherry')
        step('a colour typed', ['o', 1.5, 'SHOT', 'ctrl-a', 'shift-3', *'00ff80', 0.5, 'ret'], 'color #00ff80', 'color')

        # one file, in a folder two steps away from where the window opens (the home folder)
        step('a file: found and sent', ['f', 2, *'up', 0.5, 'ret', 1, 'SHOT', *'data', 0.5, 'ret'], 'sent 1 files 300000 bytes', 'file', 40)
        got = Web.got[-1] if Web.got else []
        check('... as it is, byte for byte', [(p[1], hashlib.sha256(p[2]).hexdigest()) for p in got if p[0] == 'files'] == [('data.bin', sums.get('data.bin'))], [(p[0], p[1], len(p[2])) for p in got])
        check('... with the other field of the form', [p[2].decode() for p in got if p[0] == 'word'] == ['caf\u00e9'], got[:1])
        # several, of the kinds the page wants: all of what is shown (the folder is remembered)
        step('several files: Ctrl+A', ['m', 2, 'ctrl-a', 0.5, 'SHOT', 'ret'], 'sent 2 files 7 bytes', 'files', 40)
        got = Web.got[-1] if Web.got else []
        check('... the two texts, not the one of another kind', sorted((p[1], hashlib.sha256(p[2]).hexdigest()) for p in got if p[0] == 'files') == sorted((n, sums.get(n)) for n in ('a.txt', 'b two.txt')), [(p[1], len(p[2])) for p in got])
        step('no file: Esc tells the page', ['f', 2, 'esc'], 'cancelled one')
        check('the browser goes on', m.title('cancelled one', 2)[0] and not re.search(r'crashed|page fault', m.cmd('dmesg | tail -40')), m.cmd('tail -5 /tmp/forms.log; dmesg | tail -10'))
    finally:
        m.q.kill()
        (out / 'serial.log').write_bytes(m.buf)
        shutil.rmtree(m.tmp, ignore_errors=True)
        shutil.rmtree(Web.folder, ignore_errors=True)
    print(f'{sum(res)}/{len(res)} passed')
    sys.exit(0 if all(res) else 1)


main()

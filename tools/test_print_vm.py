#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Printing from Banana OS (apps/print, apps/printgui) on the live CD in QEMU, on a printer written for the tests
(ipp_printer.py) that runs on this computer:
  - lp, lpstat, cancel and printers find it, and print a text and a picture on it;
  - the printing window: a document, its copies and pages, until it is printed; the printers' window;
  - Ctrl+P in Notepad, Writer and Sheets, and what of the document is on the paper;
  - a printer that takes no PDF, only pictures of the pages (the mupdf package).

    python3 tools/test_print_vm.py --iso Banana_OS.iso      # the screens are left in build/logs/print"""
import argparse, os, re, socket, struct, subprocess, sys, tempfile, time
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parent))
import pdfcheck
from ipp_printer import Found, Printer, attr, raster

ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
ap.add_argument('--iso', default='Banana_OS.iso')
ap.add_argument('--qemu', default='qemu-system-x86_64')
a = ap.parse_args()
out = Path(__file__).resolve().parents[1] / 'build/logs/print'
out.mkdir(parents=True, exist_ok=True)
tmp = tempfile.mkdtemp(prefix='print-vm-', dir=os.environ.get('XDG_RUNTIME_DIR') or None)
ser, mon = os.path.join(tmp, 's'), os.path.join(tmp, 'm')
P = Printer('10.0.2.2')                                  # (QEMU's network: this computer, for the guest)
F = Found(P.port, '10.0.2.2')
URI = f'ipp://10.0.2.2:{P.port}/ipp/print'
q = subprocess.Popen([a.qemu, '-accel', 'kvm' if os.access('/dev/kvm', os.W_OK) else 'tcg', '-cpu', 'Nehalem', '-m', '1G', '-smp', '2',
                      '-display', 'none', '-vga', 'std', '-nic', 'user,model=e1000', '-cdrom', a.iso, '-boot', 'd', '-no-reboot',
                      '-serial', f'unix:{ser},server=on,wait=off', '-monitor', f'unix:{mon},server=on,wait=off'])
raw, res = '', []


def clean(t):
    t = re.sub(r'\x1b\[[0-9;?]*[A-Za-z]', '', t).replace('\r', '')
    return re.sub(r'sched: .{1,40} ran \d+ ms without letting others in\n', '', t)


def wait(rx, sec, at):
    global raw
    end = time.monotonic() + sec
    while time.monotonic() < end:
        try: raw += s.recv(65536).decode(errors='replace')
        except TimeoutError: pass
        if re.search(rx, clean(raw[at:]), re.M): return True
    return False


def check(what, ok, more=''):
    print(('  ok    ' if ok else '  FAIL  ') + what, flush=True)
    if not ok and more: print(str(more)[-1500:], flush=True)
    res.append(bool(ok))


def run(command, sec=60):
    at = len(raw)
    s.sendall(f'{command}; echo "end"-$?\r'.encode())
    wait(r'^.*end-\d+$', sec, at)
    wait(r'\$ $', 5, len(raw) - 40 if len(raw) - at > 40 else at)
    return clean(raw[at:]).split('\n', 1)[-1]


def until(command, sec=60):
    return 'yes-it-is' in run(f'for i in $(seq {sec * 2}); do if {command}; then echo yes-it"-is"; break; fi; sleep 0.5; done', sec * 3 + 20)


def shot(name):
    f = out / f'{name}.ppm'
    f.unlink(missing_ok=True)
    m = socket.socket(socket.AF_UNIX)
    m.connect(mon)
    m.sendall(f'screendump {f}\n'.encode())
    time.sleep(1.5)
    m.close()


def keys(text, rest=1.0):
    run(f"guikeys '{text}'")
    time.sleep(rest)


def window(title, sec=60): return until(f'grep -q "^win .*{title}" /proc/sysload', sec)
def gone(title): return until(f'! grep -q "^win .*{title}" /proc/sysload', 30)


def arrived(n, sec=90):
    """that many jobs by now; the last one's"""
    end = time.monotonic() + sec
    while time.monotonic() < end and not (len(P.jobs) >= n and P.jobs[n - 1]['docs']): time.sleep(0.3)
    return P.jobs[n - 1] if len(P.jobs) >= n else None


def printed(n):
    """its printer says that one is on paper"""
    if len(P.jobs) >= n: P.jobs[n - 1]['state'] = 9


def pages(job):
    """the text of each page of what was sent, without its spaces (on paper they are gaps)"""
    if not job or not job['docs'] or job['docs'][0][0] != 'application/pdf': return []
    f = out / 'last.pdf'
    f.write_bytes(job['docs'][0][1])
    return [re.sub(r'\s+', '', p[2]) for p in pdfcheck.read(f)[0]]


def number(job, name):
    v = job and job['options'].get(name)
    return int.from_bytes(v[0][1][-4:], 'big') if v else None


try:
    for _ in range(100):
        s = socket.socket(socket.AF_UNIX)
        try: s.connect(ser); break
        except OSError: time.sleep(0.1)
    s.settimeout(0.3)
    if not wait(r'banana@.*\$ ?$', 300, 0): sys.exit('no prompt:\n' + clean(raw)[-2000:])
    time.sleep(1)
    until('grep -q nameserver /proc/net/pnp', 40)

    # the commands
    t = run(f'printers find 10.0.2.2:{F.s.getsockname()[1]}')
    check('printers find: its name, its address, its model and where it is', URI in t and 'Banana 9000, Fond du couloir' in t, t)
    t = run(f'printers add bureau {URI}; printf "Bonjour\\n\\303\\251t\\303\\251\\n" | lp -t Essai -n 2')
    j = arrived(1, 5)
    check('lp: a text, twice', 'request id is bureau-1' in t and j and j['name'] == 'Essai' and j['user'] == 'banana' and number(j, 'copies') == 2 and pages(j) == ['Bonjourété'], f'{t}\n{j and (j["name"], j["options"], pages(j))}')
    t = run('lpstat; cancel bureau-1; lpstat; lpstat -p')
    check('lpstat shows it, cancel stops it', re.search(r'^bureau-1 +banana.*Essai', t, re.M) and P.jobs and P.jobs[0]['state'] == 7 and 'bureau is idle' in t, t)
    t = run('lp /apps/writer/icon.png')
    j = arrived(2, 5)
    check('lp: a picture, as a PDF', 'bureau-2' in t and j and b'/Image' in j['docs'][0][1] and len(pages(j)) == 1, t)
    printed(2)

    # a document in the printing window
    run(f'export PRINTERS_ASK=10.0.2.2:{F.s.getsockname()[1]}; for i in $(seq 1 130); do echo "ligne $i"; done > ~/liste.txt')
    run('startx')
    check('the desktop', until('dmesg | grep -q "desktop\x27s first frame"'))
    time.sleep(4)
    run('printgui ~/liste.txt')
    check('the printing window opens', window('Print'))
    n = len(P.asked)
    end = time.monotonic() + 30
    while time.monotonic() < end and not any(x[0] == 'Get-Printer-Attributes' for x in P.asked[n - 1:]): time.sleep(0.3)
    time.sleep(6)
    shot('document')
    keys('\\n')
    j = arrived(3)
    check('Enter prints it on the usual printer: three pages', j and j['name'] == 'liste.txt' and len(pages(j)) == 3 and pages(j)[0].startswith('ligne1ligne2') and pages(j)[2].endswith('ligne130'), j and (j['name'], pages(j)))
    time.sleep(2)
    shot('sent')
    printed(3)
    time.sleep(6)
    shot('printed')
    keys('\\n')
    check('printed: Enter closes it', gone('Print'))

    # from the programs
    run('echo "du bloc-notes" > ~/n.txt; notepad ~/n.txt')
    window('n.txt')
    time.sleep(4)
    keys('\\x10')
    check('Ctrl+P in Notepad', window('Print'))
    time.sleep(6)
    keys('\\n')
    j = arrived(4)
    check('what Notepad shows is on the paper', j and j['name'] == 'n.txt' and pages(j) == ['dubloc-notes'], j and (j['name'], pages(j)))
    printed(4)
    time.sleep(6)
    keys('\\n')
    gone('Print')
    run('echo "une lettre" > ~/l.txt; writer ~/l.txt')
    window('l.txt')
    time.sleep(5)
    keys('\\x10')
    check('Ctrl+P in Writer', window('Print'))
    time.sleep(6)
    shot('writer')
    keys('\\n')
    j = arrived(5)
    check('its page is on the paper', j and j['name'] == 'l.txt' and pages(j) == ['unelettre'], j and (j['name'], pages(j)))
    printed(5)
    time.sleep(6)
    keys('\\n')
    gone('Print')
    run('printf "a,b\\n12,34\\n" > ~/t.csv; sheets ~/t.csv')
    window('t.csv')
    time.sleep(5)
    keys('\\x10')
    check('Ctrl+P in Sheets', window('Print'))
    time.sleep(6)
    keys('\\n')
    j = arrived(6)
    check('its table is on the paper', j and j['name'] == 't.csv' and pages(j) == ['ab1234'], j and (j['name'], pages(j)))
    time.sleep(2)
    keys('\\e')
    check('nothing of it is left in /tmp', gone('Print') and 'print-' not in run('ls /tmp'), run('ls /tmp'))

    # the printers
    run('printgui')
    check("the printers' window", window('Printers'))
    time.sleep(8)
    shot('printers')
    run('printers; killall printgui notepad writer sheets')
    # one that takes pictures of the pages only
    P.formats = ['image/pwg-raster']
    P.extra = b'\x32' + struct.pack('>H', 40) + b'pwg-raster-document-resolution-supported' + b'\0\x09' + struct.pack('>iib', 300, 300, 3) + attr(0x44, 'pwg-raster-document-type-supported', 'sgray_8')
    t = run('doas apt install -y mupdf 2>&1 | tail -3; lp ~/n.txt', 180)
    j = arrived(7, 5)
    g = raster(j['docs'][0][1]) if j and j['docs'][0][0] == 'image/pwg-raster' else []
    dark = [i for i, v in enumerate(g[0]['px']) if v < 128] if g else []
    check('no PDF, pictures of the pages: one sheet of A4, its line at the top', len(g) == 1 and (g[0]['W'], g[0]['H']) == (2480, 3507) and 200 < len(dark) < 20000 and max(dark) // 2480 < 500, f'{t}\n{j and j["docs"][0][0]} {len(g)} {len(dark)}')
    check('the printer was never sent anything wrong', not P.wrong, P.wrong)
    t = run('dmesg | grep -c "killed\\|fault"')
    check('nothing has crashed', re.search(r'^0$', t, re.M), run('dmesg | tail -20'))
finally:
    q.kill()
    for f in (ser, mon):
        try: os.unlink(f)
        except OSError: pass
    try: os.rmdir(tmp)
    except OSError: pass
    (out / 'serial.log').write_text(clean(raw))
print(f'print: {sum(res)} of {len(res)} ok')
sys.exit(0 if res and all(res) else 1)

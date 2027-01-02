# lv.py NAME ISO KERNEL BOOTS TRIES [CMD]: CI's boot test up to its last command, a snapshot there, then that command again and again from it -> lv-NAME.txt
import bisect, collections, os, re, socket, subprocess, sys, time
name_, iso, kern, boots, tries = sys.argv[1], sys.argv[2], sys.argv[3], int(sys.argv[4]), int(sys.argv[5])
last = sys.argv[6] if len(sys.argv) > 6 else 'shelltest -e'
H = os.path.expanduser('~'); D = f'{H}/work/i55/lv-{name_}'; os.makedirs(D, exist_ok=True)
out = open(f'{H}/work/sccs/lv-{name_}.txt', 'w', buffering=1)
nm = subprocess.run(['nm', '-n', kern], capture_output=True, text=True).stdout.splitlines()
sy = [(int(l.split()[0], 16), l.split()[2]) for l in nm if len(l.split()) == 3 and l.split()[1] in 'tT']; ad = [a for a, _ in sy]
def sym(a):
    i = bisect.bisect_right(ad, a) - 1
    return f'{sy[i][1]}+{a - sy[i][0]:#x}' if i >= 0 and a < ad[-1] + 65536 else f'{a:#x}'
vs = {}
for l in nm:
    w = l.split()
    if len(w) == 3 and w[2] in ("g_tlb_req", "g_tlb_done", "g_tlb_gone", "g_call_req", "g_call_done", "g_call_busy", "smp_cur_cr3", "smp_old_cr3", "g_chan_lock", "g_bounce_lock", "g_on", "g_in", "g_done", "g_next", "g_n", "g_busy", "g_still", "g_po_busy", "g_po_rest", "g_reclaiming", "g_zlock", "g_ms", "g_used", "g_total"):
        k = w[2] if w[2] not in vs else w[2] + "@" + w[0][-6:]
        vs[k] = (int(w[0], 16), "4gx" if "cr3" in w[2] or w[2] in ("g_tlb_gone", "g_used", "g_total") else "4wx")
body = open(f'{H}/work/uw/tools/ci-boot.sh').read()
cmds = [c.split(' ## ')[0] for c in re.findall(r"--cmd '([^']*)'", body[body.index('python3 tools/serialtest.py'):])][:-1]
skip = ('NOTICES', 'laptop', 'usbc', 'wifi', 'selftest ram', 'selftest boot')
cmds = [c for c in cmds if not any(s in c for s in skip)]
HOG = {'same': '''head -c %s /dev/zero | tr "\\0" "q" | tail -c %s | wc -c; free -m''', 'random': '''head -c %s /dev/urandom | tail -c %s | wc -c; free -m'''}
if os.environ.get('HOG'):
    kind, much = os.environ['HOG'].split(':')
    i = next(i for i, c in enumerate(cmds) if 'browser isolation' in c)
    cmds.insert(i + 1, HOG[kind] % (much, much))
class Vm:
    def __init__(s):
        subprocess.run(['qemu-img', 'create', '-q', '-f', 'qcow2', f'{D}/snap.qcow2', '1G'], check=True)
        for f in ('ser', 'mon'):
            if os.path.exists(f'{D}/{f}'): os.unlink(f'{D}/{f}')
        s.p = subprocess.Popen(['qemu-system-x86_64', '-accel', 'tcg', '-cpu', 'Nehalem', '-cdrom', iso, '-boot', 'd', '-m', os.environ.get('MEM', '512M'), '-smp', '4', '-nic', 'none', '-display', 'none',
                                '-chardev', f'socket,id=s,path={D}/ser,server=on,wait=off,logfile={D}/serial.log', '-serial', 'chardev:s', '-monitor', f'unix:{D}/mon,server,nowait', '-drive', f'file={D}/snap.qcow2,if=none,format=qcow2,id=sn'])
        time.sleep(1); s.ser = socket.socket(socket.AF_UNIX); s.ser.connect(f'{D}/ser'); s.ser.settimeout(.5); s.raw = s.buf = ''
        s.m = socket.socket(socket.AF_UNIX); s.m.connect(f'{D}/mon'); s.m.settimeout(60); s.rd()
    def rd(s):
        b = b''
        while not b.endswith(b'(qemu) '): b += s.m.recv(65536)
        return b.decode(errors='replace')
    def mon(s, c): s.m.sendall(c.encode() + b'\n'); return s.rd()
    def pump(s):
        try: b = s.ser.recv(65536).decode(errors='replace')
        except socket.timeout: return 0
        s.raw += b; s.buf = re.sub(r'\x1b\[[0-9;?]*[A-Za-z]|\r', '', s.raw); return len(b)
    def run(s, c, ms, quiet=None):
        s.raw = s.buf = ''; s.ser.sendall(c.encode() + b'; echo "en"d=$?\n'); t = q = time.time()
        while True:
            if s.pump(): q = time.time()
            m = re.search(r'end=(\d+)', s.buf)
            if m: return int(m[1])
            if time.time() - t > ms or (quiet and time.time() - q > quiet): return None
    def stack(s, c, r):
        m = re.search(rf"CPU#{c}\s(.*?)(?=CPU#|\Z)", r, re.S)[1]
        sp, ip = int(re.search(r"RSP=(\w+)", m)[1], 16), int(re.search(r"RIP=(\w+)", m)[1], 16)
        if not ad[0] <= ip < ad[-1] + 65536: return f"in a program ({ip:#x})"
        s.mon(f"cpu {c}")
        w = [int(x, 16) for x in re.findall(r"0x([0-9a-f]{16})", s.mon(f"x/256gx {sp:#x}"))]
        return " ".join(sym(x) for x in w if ad[0] <= x < ad[-1])[:1800]
    def look(s, rounds=24, pause=.25):
        c = [collections.Counter() for _ in range(4)]
        for i in range(rounds):
            r0 = s.mon("info registers -a")
            for m in re.finditer(r"CPU#(\d+)\s(.*?)(?=CPU#|\Z)", r0, re.S):
                r = m[2]; ip = int(re.search(r"RIP=(\w+)", r)[1], 16)
                c[int(m[1])][f"""{sym(ip)} cpl{re.search(r"CPL=(.)", r)[1]} if{int(re.search(r"RFL=(.{8})", r)[1], 16) >> 9 & 1} hlt{re.search(r"HLT=(.)", r)[1]} cr3 {re.search(r"CR3=(\w+)", r)[1]}"""] += 1
            if i % (rounds // 3) == 0:
                for k in range(4): out.write(f"   stack {k}: {s.stack(k, r0)}\n")
                s.mon("cpu 0")
                for v, a in vs.items(): out.write(f"   {v}: " + " ".join(re.findall(r"0x([0-9a-f]+)", s.mon(f"x/{a[1]} {a[0]:#x}").split("\n", 1)[1]))[:300] + "\n")
            time.sleep(pause)
        for i, x in enumerate(c): out.write(f"   cpu {i}: {dict(x.most_common(10))}\n")
        lap = s.mon("info lapic 1") + s.mon("info lapic 2") + s.mon("info lapic 3") + s.mon("info lapic 0")
        out.write("   " + "\n   ".join(l for l in lap.splitlines() if re.search(r"ISR|IRR|APR|PPR|SPIV|LVTT|ICR|Timer|state", l)) + "\n")
n = 0
for b in range(boots):
    v = Vm(); t0 = time.time()
    while '$ ' not in v.buf and time.time() - t0 < 400: v.pump()
    time.sleep(1); ok = True
    for c in cmds:
        if v.run(c, 400) is None: out.write(f'boot {b}: no end to: {c}\n{v.buf[-400:]}\n'); v.look(); ok = False; break
    if ok:
        low = re.findall(r'zswap: memory low[^\r\n]*', open(f'{D}/serial.log', errors='replace').read()); out.write(f'boot {b}: {time.time() - t0:.0f} s to the snapshot; {len(low)} x {low[-1:]}\n'); r = v.mon('savevm a')
        if 'rror' in r: out.write(r + '\n')
        for k in range(tries):
            if k: v.mon('loadvm a')
            time.sleep(.05 * (k % 7)); t = time.time(); r = v.run(last, 170, 30); n += 1
            run = re.findall(r'ran (\d+) ms without', v.buf)
            out.write(f'boot {b} try {k}: {"end " + str(r) if r is not None else "STALL"} {time.time() - t:.0f} s {"longest " + str(max(map(int, run))) if run else ""}\n')
            if r is None or any(int(x) > 8000 for x in run):
                out.write(v.buf[-600:] + '\n'); v.look()
                if r is None: time.sleep(25); out.write("   and 25 s later\n"); v.pump(); out.write(v.buf[-300:] + "\n"); v.look(); v.mon('quit'); out.write('over\n'); sys.exit()
    try: v.mon('quit')
    except Exception: pass
    v.p.wait()
out.write('over\n')

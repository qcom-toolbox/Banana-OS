#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""A network printer for the tests, written from RFC 8010/8011 (IPP) and RFC 6762/6763 (how it is found):
tools/test_print.py (on this computer) and tools/test_print_vm.py (from Banana OS in QEMU) print on it.
It keeps what it is sent, and notes in `wrong` what a real one could refuse."""
import random, socket, struct, threading, time

# ── a printer ──
OPS = {2: 'Print-Job', 5: 'Create-Job', 6: 'Send-Document', 8: 'Cancel-Job', 9: 'Get-Job-Attributes', 10: 'Get-Jobs', 11: 'Get-Printer-Attributes'}
def parse(d):
    """a request: (version, operation, id, {group: {name: [(tag, value)]}}, order of the names, the document)"""
    ver, op, rid = struct.unpack('>HHI', d[:8])
    at, groups, order, group, name = 8, {}, [], None, None
    while True:
        tag = d[at]; at += 1
        if tag == 3: break
        if tag < 16: group = tag; assert tag not in groups, 'a group twice'; groups[tag] = {}; continue
        n, = struct.unpack('>H', d[at:at + 2]); at += 2
        if n: name = d[at:at + n].decode(); order.append(name); assert name not in groups[group], f'{name} twice'
        at += n
        v, = struct.unpack('>H', d[at:at + 2]); at += 2
        assert at + v <= len(d), 'a value past the end'
        groups[group].setdefault(name, []).append((tag, d[at:at + v])); at += v
    return ver, op, rid, groups, order, d[at:]
def attr(tag, name, *values):
    b = b''
    for i, v in enumerate(values):
        v = struct.pack('>i', v) if tag in (0x21, 0x23) else bytes([v]) if tag == 0x22 else v if isinstance(v, bytes) else v.encode()
        n = b'' if i else name.encode()
        b += struct.pack('>BH', tag, len(n)) + n + struct.pack('>H', len(v)) + v
    return b
def answer(rid, status, groups=b'', ver=0x0200):
    return struct.pack('>HHI', ver, status, rid) + b'\1' + attr(0x47, 'attributes-charset', 'utf-8') + attr(0x48, 'attributes-natural-language', 'en') + groups + b'\3'

class Printer:
    def __init__(self, host='127.0.0.1'):          # (the name it is asked by)
        self.host = host
        self.formats, self.mode, self.jobs, self.asked, self.busy = ['application/pdf', 'image/jpeg', 'application/octet-stream'], '', [], [], 0
        self.extra, self.several, self.wrong = b'', False, []
        self.s = socket.create_server(('127.0.0.1', 0))
        self.port = self.s.getsockname()[1]
        threading.Thread(target=self.run, daemon=True).start()
    def run(self):
        while True:
            c, _ = self.s.accept()
            c.settimeout(20)
            try: self.serve(c)
            except (OSError, ValueError, AssertionError, IndexError, struct.error) as e: self.wrong.append(repr(e))
            c.close()
    def serve(self, c):
        d = b''
        while b'\r\n\r\n' not in d:
            k = c.recv(65536)
            if not k: raise ValueError('no request')
            d += k
        head, d = d.split(b'\r\n\r\n', 1)
        lines = head.decode().split('\r\n')
        h = {l.split(':', 1)[0].lower(): l.split(':', 1)[1].strip() for l in lines[1:]}
        assert lines[0] == 'POST /ipp/print HTTP/1.1' and h['content-type'] == 'application/ipp' and h['host'] == f'{self.host}:{self.port}', head
        if self.mode == '401': return c.sendall(b'HTTP/1.1 401 Unauthorized\r\nContent-Length: 0\r\n\r\n')
        if self.mode == '404': return c.sendall(b'HTTP/1.1 404 Not Found\r\nContent-Length: 3\r\n\r\nno\n')
        if self.mode == 'silent': return
        if self.mode == 'ssh': return c.sendall(b'SSH-2.0-OpenSSH_9\r\n')
        want = int(h['content-length'])
        while len(d) < want:
            k = c.recv(65536)
            if not k: raise ValueError('cut short')
            d += k
        assert len(d) == want
        a = self.mode if isinstance(self.mode, bytes) else self.reply(d)
        if self.mode == 'chunked':
            b = b'HTTP/1.1 100 Continue\r\n\r\nHTTP/1.1 200 OK\r\nContent-Type: application/ipp\r\nTransfer-Encoding: chunked\r\n\r\n'
            while a: n = random.randint(1, 40); b += b'%x;x=y\r\n' % len(a[:n]) + a[:n] + b'\r\n'; a = a[n:]
            b += b'0\r\n\r\n'
            for i in range(0, len(b), 97): c.sendall(b[i:i + 97]); time.sleep(0.001)
        elif self.mode == 'cut': c.sendall(b'HTTP/1.1 200 OK\r\nContent-Length: %d\r\n\r\n' % len(a) + a[:len(a) // 2])
        elif self.mode == 'to the end': c.sendall(b'HTTP/1.0 200 OK\r\n\r\n' + a)
        else: c.sendall(b'HTTP/1.1 200 OK\r\nContent-Type: application/ipp\r\nContent-Length: %d\r\n\r\n' % len(a) + a)
    def reply(self, d):
        ver, op, rid, g, order, doc = parse(d)
        o = {k: v[0][1].decode() for k, v in g[1].items() if v[0][0] >= 0x41}
        assert order[:3] == ['attributes-charset', 'attributes-natural-language', 'printer-uri'] and o['attributes-charset'] == 'utf-8', order
        assert 'job-id' not in order or order[3] == 'job-id', order
        assert o['printer-uri'] == f'ipp://{self.host}:{self.port}/ipp/print', o
        self.asked.append((OPS[op], ver))
        if self.mode == '1.1' and ver != 0x0101: return answer(rid, 0x0503, ver=0x0101)
        number = lambda n: struct.unpack('>i', g[1][n][0][1])[0]
        if op == 11:
            return answer(rid, 0, b'\4' + attr(0x42, 'printer-info', 'Essai') + attr(0x41, 'printer-make-and-model', 'Banana\x1b[31m 9000') + attr(0x41, 'printer-location', 'Fond du couloir')
                          + attr(0x23, 'printer-state', 3) + attr(0x22, 'printer-is-accepting-jobs', 1) + attr(0x21, 'queued-job-count', 0) + attr(0x49, 'document-format-supported', *self.formats)
                          + attr(0x44, 'media-default', 'iso_a4_210x297mm') + attr(0x44, 'media-ready', 'na_letter_8.5x11in', 'iso_a4_210x297mm') + attr(0x44, 'sides-supported', 'one-sided', 'two-sided-long-edge')
                          + b'\x34\0\x09media-col\0\0' + b'\x4a\0\0\0\x0amedia-size' + b'\x34\0\0\0\0' + b'\x4a\0\0\0\x0bx-dimension' + b'\x21\0\0\0\4\0\0\x52\x08' + b'\x37\0\0\0\0' + b'\x37\0\0\0\0'
                          + attr(0x44, 'print-color-mode-supported', 'monochrome') + attr(0x33, 'copies-supported', struct.pack('>ii', 1, 99)) + attr(0x22, 'multiple-document-jobs-supported', self.several)
                          + attr(0x23, 'operations-supported', 2, *([5, 6] if self.several else []), 8, 9, 10, 11) + self.extra)
        if self.busy and op in (2, 5): self.busy -= 1; return answer(rid, 0x0507)
        if op in (2, 5):
            self.jobs.append({'name': o['job-name'], 'user': o['requesting-user-name'], 'options': {k: v for k, v in g.get(2, {}).items()}, 'docs': [], 'state': 3})
            if op == 2: self.jobs[-1]['docs'].append((o['document-format'], doc))
        if op == 6:
            j = self.jobs[number('job-id') - 1]
            j['docs'].append((o['document-format'], doc)); j['last'] = g[1]['last-document'][0][1]
        if op in (2, 5, 6): return answer(rid, 0, b'\2' + attr(0x21, 'job-id', len(self.jobs)) + attr(0x23, 'job-state', 3))
        if op == 10:
            b, done = b'', o['which-jobs'] == 'completed'
            for i, j in reversed(list(enumerate(self.jobs))):
                if (j['state'] >= 7) == done: b += b'\2' + attr(0x21, 'job-id', i + 1) + attr(0x23, 'job-state', j['state']) + attr(0x21, 'job-k-octets', 7) + attr(0x42, 'job-originating-user-name', j['user']) + attr(0x42, 'job-name', j['name'])
            return answer(rid, 0, b)
        n = number('job-id')
        if not 1 <= n <= len(self.jobs): return answer(rid, 0x0406)
        if op == 8 and self.jobs[n - 1]['state'] >= 7: return answer(rid, 0x0404)
        if op == 8: self.jobs[n - 1]['state'] = 7; return answer(rid, 0)
        return answer(rid, 0, b'\2' + attr(0x23, 'job-state', self.jobs[n - 1]['state']))

# ── pictures of pages ──
def raster(d):
    """PWG Raster (PWG 5102.4) or Apple's URF: its pages, each {W, H, n, dpi, duplex, tumble, back, paper, quality, px}"""
    pages, pwg = [], d[:4] == b'RaS2'
    assert pwg or d[:8] == b'UNIRAST\0', d[:12]
    at = 4 if pwg else 12
    while at < len(d):
        if pwg:
            h = d[at:at + 1796]; at += 1796
            v = lambda o: struct.unpack('>I', h[o:o + 4])[0]
            assert len(h) == 1796 and h[:64].rstrip(b'\0') == b'PwgRaster' and v(276) == v(280) and v(384) == 8 and v(388) == 8 * v(420) and v(392) == v(372) * v(420) and v(396) == 0 and v(400) == {1: 18, 3: 19}[v(420)], h[:500]
            g = {'W': v(372), 'H': v(376), 'n': v(420), 'dpi': v(276), 'duplex': v(272), 'tumble': v(368), 'back': (struct.unpack('>i', h[456:460])[0], struct.unpack('>i', h[460:464])[0]), 'paper': h[1732:1796].rstrip(b'\0').decode(), 'quality': v(484)}
            assert (v(352), v(356)) == (g['W'] * 72 // g['dpi'], g['H'] * 72 // g['dpi'])
        else:
            h = d[at:at + 32]; at += 32
            assert len(h) == 32 and (h[0], h[1]) in ((8, 0), (24, 1)) and h[2] in (1, 2, 3), h
            W, H, dpi = struct.unpack('>III', h[12:24])
            g = {'W': W, 'H': H, 'n': h[0] // 8, 'dpi': dpi, 'duplex': h[2] > 1, 'tumble': h[2] == 2, 'quality': h[3]}
        px, n = bytearray(), g['n']
        while len(px) < g['W'] * g['H'] * n:
            again, line = d[at] + 1, bytearray(); at += 1
            while len(line) < g['W'] * n:
                c = d[at]; at += 1
                assert c != 128
                if c < 128: line += d[at:at + n] * (c + 1); at += n
                else: line += d[at:at + n * (257 - c)]; at += n * (257 - c)
            assert len(line) == g['W'] * n, 'a line too long'
            px += line * again
        assert len(px) == g['W'] * g['H'] * n, 'a page too long'
        g['px'] = bytes(px); pages.append(g)
    assert pwg or struct.unpack('>I', d[8:12])[0] == len(pages), 'the number of pages'
    return pages

# ── how it says it is there ──
def label(*ls): return b''.join(bytes([len(l)]) + l for l in ls)
def record(name, kind, data): return name + struct.pack('>HHIH', kind, 0x8001, 120, len(data)) + data
class Found:
    """answers questions for _ipp._tcp.local; `whole`: with everything, else the rest only when asked for"""
    def __init__(self, port, host='127.0.0.1'):
        self.host = host
        self.port, self.whole, self.garbage, self.asked = port, True, None, []
        self.s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.s.bind(('127.0.0.1', 0))
        threading.Thread(target=self.run, daemon=True).start()
    def run(self):
        service, me, host = label(b'_ipp', b'_tcp', b'local') + b'\0', label('Bureau n.° 2 (été)'.encode()), label(b'imprimante', b'local') + b'\0'
        while True:
            d, who = self.s.recvfrom(2000)
            assert d[2] == 0 and d[4:12] == b'\0\1\0\0\0\0\0\0' and struct.unpack('>HH', d[-4:]) in ((12, 0x8001), (33, 0x8001), (16, 0x8001), (1, 0x8001)), d
            kind, name = struct.unpack('>H', d[-4:-2])[0], d[12:-4]
            self.asked.append((kind, name))
            if self.garbage: self.garbage(who); continue
            full = me + b'\xc0\x0c'                      # (its name ends as the first record's: at byte 12)
            rr = {12: record(service, 12, full)}
            inst = me + service
            rr[33] = record(inst, 33, struct.pack('>HHH', 0, 0, self.port) + host)
            rr[16] = record(inst, 16, b'\x09txtvers=1' + b'\x0crp=ipp/print' + label('ty=Banana 9000'.encode(), b'note=Fond du couloir'))
            rr[1] = record(host, 1, socket.inet_aton(self.host))
            if self.whole and kind == 12: b = struct.pack('>HHHHHH', 0, 0x8400, 0, 1, 0, 3) + rr[12] + rr[33] + rr[16] + rr[1]
            elif kind == 12 and name == service: b = struct.pack('>HHHHHH', 0, 0x8400, 0, 1, 0, 0) + rr[12]
            elif kind in (33, 16) and name == inst or kind == 1 and name == host: b = struct.pack('>HHHHHH', 0, 0x8400, 0, 1, 0, 0) + rr[kind]
            else: continue
            self.s.sendto(b, who)


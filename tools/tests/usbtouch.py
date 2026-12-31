# SPDX-License-Identifier: GPL-3.0-or-later
"""A USB touchscreen for QEMU's usb-redir device (rtl8152emu.py has the
protocol): ten fingers, and like some real ones it says nothing until it was
asked for the reports Windows asks for and told to report every finger."""
import socket, struct, threading
import rtl8152emu as U
import touchdesc as T

FINGERS = 10
DESC = T.descriptor(FINGERS)


class Touch(U.Redir):
    def __init__(self, sock):
        super().__init__(sock)
        self.asked, self.mode, self.scan, self.int_id, self.ready = set(), 0, 0, 0, False

    def announce(self):
        one = lambda v: bytes([v]) + bytes(31)
        self.send(U.T_IFINFO, struct.pack('<I', 1) + one(0) + one(3) + one(0) + one(0))
        typ, itv, mps = bytearray([255] * 32), bytearray(32), [0] * 32
        typ[0] = typ[16] = 0; mps[0] = mps[16] = 64
        typ[17], itv[17], mps[17] = 3, 8, 64
        self.send(U.T_EPINFO, bytes(typ) + bytes(itv) + bytes(32) + struct.pack('<32H', *mps))

    def connect(self):
        self.announce()
        self.send(U.T_CONNECT, struct.pack('<BBBBHHH', 1, 0, 0, 0, 0x0EEF, 0xC000, 0x0100))

    def control(self, id_, h, data):
        ep, req, rtype, _st, val, idx, ln = struct.unpack('<BBBBHHH', h)
        reply, status = b'', 0
        hid = struct.pack('<BBHBBBH', 9, 0x21, 0x0110, 0, 1, 0x22, len(DESC))
        if rtype & 0x60 == 0 and req == 6:
            kind = val >> 8
            if kind == 1: reply = struct.pack('<BBHBBBBHHHBBBB', 18, 1, 0x0200, 0, 0, 0, 64, 0x0EEF, 0xC000, 0x0100, 1, 2, 0, 1)
            elif kind == 2:
                body = struct.pack('<BBBBBBBBB', 9, 4, 0, 0, 1, 3, 0, 0, 0) + hid + struct.pack('<BBBBHB', 7, 5, 0x81, 3, 64, 8)
                reply = struct.pack('<BBHBBBBB', 9, 2, 9 + len(body), 1, 1, 0, 0x80, 50) + body
            elif kind == 3 and not val & 0xFF: reply = bytes([4, 3, 9, 4])
            elif kind == 3:
                s = ('Test' if val & 0xFF == 1 else 'Touchscreen').encode('utf-16-le')
                reply = bytes([2 + len(s), 3]) + s
            elif kind == 0x21: reply = hid
            elif kind == 0x22: reply = DESC
            else: status = 4
            reply = reply[:ln]
        elif rtype == 0xA1 and req == 1:                          # GET_REPORT
            self.asked.add(val)
            size = {0x0300 | T.MOST: 2, 0x0300 | T.CERT: 257, 0x0300 | T.CONFIG: 2}.get(val, 0)
            reply = (bytes([val & 0xFF, FINGERS]) + bytes(size))[:min(size, ln)]
            if not size: status = 4
        elif rtype == 0x21 and req == 9 and val == 0x0300 | T.CONFIG and len(data) == 2: self.mode = data[1]
        elif rtype == 0x21 and req in (10, 11): pass                # SET_IDLE, SET_PROTOCOL
        elif rtype & 0x60 == 0 and req == 0: reply = b'\0\0'[:ln]
        elif rtype & 0x60 == 0 and req in (1, 3): pass
        else: status = 4
        self.send(U.T_CONTROL, struct.pack('<BBBBHHH', ep, req, rtype, status, val, idx, len(reply) if rtype & 0x80 else ln),
                  reply if rtype & 0x80 else b'', id_)

    def packet(self, t, id_, body):
        super().packet(t, id_, body)
        if t == U.T_START_INT: self.ready = True

    def report(self, touches, count=None):
        """fingers (id, down, x, y), x and y from 0 to 1"""
        if not (self.ready and self.mode == 2 and {0x0300 | T.MOST, 0x0300 | T.CERT} <= self.asked): return False
        r = T.report(FINGERS, [(i, d, round(x * T.XMAX), round(y * T.YMAX)) for i, d, x, y in touches], count, self.scan)
        self.scan += 100
        self.int_id += 1
        self.send(U.T_INTERRUPT, struct.pack('<BBH', 0x81, 0, len(r)), r, self.int_id)
        return True


class Server:
    """waits for QEMU on .port; then .dev is the touchscreen it has"""
    def __init__(self):
        self.srv = socket.socket(); self.srv.bind(('127.0.0.1', 0)); self.srv.listen(1)
        self.port, self.dev = self.srv.getsockname()[1], None
        U.log = lambda *a: None
        threading.Thread(target=self.run, daemon=True).start()

    def run(self):
        c, _ = self.srv.accept()
        d = Touch(c); d.hello(); self.dev = d
        try:
            while x := c.recv(65536): d.feed(x)
        except OSError: pass

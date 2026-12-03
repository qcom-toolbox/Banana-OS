#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The other end of `systest fetch`: a TCP server on the host (QEMU's guest
reaches it at 10.0.2.2). A connection's first line is "GET n": n bytes
(i * 7) & 255 are sent; or "PUT n": n bytes are read and checked, then
"OK n" (or "BAD at i") is sent back.

  tools/tcp_pattern_server.py [PORT]      (default 8765)
"""
import socket
import sys
import threading

PAT = bytes((i * 7) & 255 for i in range(256 * 64))   # repeats every 256 bytes

def serve(c):
    with c:
        f = c.makefile('rb')
        line = f.readline().decode(errors='replace').split()
        if len(line) != 2 or not line[1].isdigit():
            return
        n = int(line[1])
        if line[0] == 'GET':
            off = 0
            while off < n:
                k = min(len(PAT), n - off)
                c.sendall(PAT[off % 256:off % 256 + k] if off % 256 + k <= len(PAT) else PAT[:k])
                off += k
        elif line[0] == 'PUT':
            got = 0
            bad = -1
            while got < n:
                d = f.read(min(65536, n - got))
                if not d:
                    break
                if bad < 0:
                    for i, x in enumerate(d):
                        if x != ((got + i) * 7) & 255:
                            bad = got + i
                            break
                got += len(d)
            c.sendall((f"OK {got}\n" if bad < 0 and got == n else f"BAD at {bad if bad >= 0 else got}\n").encode())

def main():
    port = int(sys.argv[1]) if len(sys.argv) > 1 else 8765
    s = socket.socket()
    s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    s.bind(('127.0.0.1', port))
    s.listen(8)
    while True:
        c, _ = s.accept()
        threading.Thread(target=serve, args=(c,), daemon=True).start()

if __name__ == '__main__':
    main()

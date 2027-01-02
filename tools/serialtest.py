#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Boots Banana OS in QEMU without a window and types commands at its
serial console (COM1 is a console of the shell), one after the other,
each once the shell's prompt is back. Everything the system writes is
kept in a log; a command whose output says the kernel panicked or the app
crashed counts as failed.

usage: serialtest.py [--qemu BIN] [--log FILE] [--timeout S] -- <qemu args...>
       (the commands: --cmd "..." repeated, --cmds-file FILE, or the default
       app tests). "cmd ##? text" waits for an interactive confirmation before
       sending the next command. In a commands file: one command a line; "cmd ## text"
       also fails unless text is in its output; "#wait N" waits N seconds;
       other lines starting with # are comments.
"""
import argparse, re, socket, subprocess, sys, time

DEFAULT_CMDS = [
    "selftest ## 0 failed",                 # (shell/selftest.c: what the OS checks itself)
    "pkg install /usr/share/extras/threads.bpk",
    "threads 4 200000",
    "pkg install /usr/share/extras/cltest.bpk",
    "cltest",
    "free",
]

BAD = re.compile(r"PANIC|crashed|was stopped|segmentation fault|stack overflow|general protection", re.I)
ANSI = re.compile(r"\x1b\[[0-9;?]*[A-Za-z]")

# a line of the kernel's that says only how long something ran: it comes at any
# time, also in the middle of a line a command is printing
SLOW = re.compile(r"sched: [^\n]*? \(task \d+\) ran \d+ ms without letting others in\r?\n")

def command_failure(output, expected_worker_fault=False):
    output = SLOW.sub("", ANSI.sub("", output))
    # Only the dedicated isolation command intentionally faults address 1.
    # Require its successful containment checks before accepting exactly one
    # matching worker diagnostic; kernel and unrelated app faults still fail.
    if expected_worker_fault and re.search(r"selftest: \d+ passed, 0 failed", output) and re.search(
            r"ok\s+worker CPU fault stays isolated", output):
        output = re.sub(
            r"app crashed: web-worker: segmentation fault \(bad memory access\) at address 0x0*1 \(ip [^\n]+\)",
            "", output, count=1)
    # selftest ring3 stops systest on purpose twice (the kernel's memory read,
    # then handed to a call): accepted once each, only when both checks passed
    if re.search(r"selftest: \d+ passed, 0 failed", output) and re.search(
            r"ok\s+reading the kernel's memory stops it", output) and re.search(
            r"ok\s+handing the kernel's memory to a call stops it", output):
        for rx in (r"(app crashed: )?systest: segmentation fault \(bad memory access\) at address 0x0*100000 \(ip [^\n]+\)",
                   r"(app crashed: )?systest: it passed memory that is not its own to the system \(system call \d+\) - it was stopped"):
            output = re.sub(rx, "", output, count=2)
    # selftest memory's no-execute checks stop systest on purpose twice (code
    # on its stack, then in a data mapping): each message shows twice (the
    # kernel's line and the shell's), accepted only when both checks passed
    nx_refused = [r"ok\s+code put on an app's stack stops it", r"ok\s+code put in an app's data mapping stops it",
                  r"ok\s+code put in malloc'd memory stops it", r"ok\s+code put in the system's malloc memory stops it"]
    passed = [rx for rx in nx_refused if re.search(rx, output)]
    if re.search(r"selftest: \d+ passed, 0 failed", output) and passed:
        # (the kernel's line can land inside the shell's colour code: "pp crashed:")
        output = re.sub(r"(\w* ?crashed: )?systest: ran data as code \(no-execute: not a code page\) at address [^\n]+",
                        "", output, count=2 * len(passed))
    # and its two writes, into systest's code and into a constant of its
    passed = [rx for rx in (r"ok\s+an app that writes its own code is stopped", r"ok\s+an app that writes its constants is stopped") if re.search(rx, output)]
    if re.search(r"selftest: \d+ passed, 0 failed", output) and passed:
        output = re.sub(r"(\w* ?crashed: )?systest: segmentation fault \(bad memory access\) at address 0x[0-9a-f]+ \(ip [^\n]+, error 7\)",
                        "", output, count=2 * len(passed))
    # ipctest lets a child die of SIGBUS: once, when it says all passed
    if re.search(r"ipctest: \d+ passed, 0 failed", output):
        output = re.sub(r"app crashed: ipctest: bus error \(past the end of a file it has mapped\) at address [^\n]+", "", output, count=1)
    # `same shut` lets children write where nothing may be written, run data and
    # smash their stack: five end, when what it printed was right
    if re.search(r"^(same-shut|shut-dyn-ok)$", output, re.M):
        output = re.sub(r"app crashed: same(-dyn)?: (ended by signal 6|segmentation fault \(bad memory access\) at address [^\n]+"
                        r"|ran data as code \(no-execute: not a code page\) at address [^\n]+)", "", output, count=5)
    # Successful signal tests name the fault they intentionally recovered
    # from. Actual crash messages and failing checks must still fail the run.
    diagnostics = "\n".join(l for l in output.splitlines() if not re.match(r"\s*ok\s", l))
    bad = BAD.search(diagnostics)
    if bad:
        return bad.group(0)
    failed = re.search(r"^\s*FAIL\s+.*|^selftest: \d+ passed, [1-9]\d* failed.*", diagnostics, re.M)
    return failed.group(0).strip() if failed else ""

def expected_output_present(output, expected):
    # A numeric expectation must not match the end of a different number:
    # "0% packet loss" is not satisfied by "100% packet loss".
    if expected[:1].isdigit():
        return re.search(r"(?<![0-9])" + re.escape(expected), output) is not None
    return expected in output

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--qemu", default="qemu-system-x86_64")
    ap.add_argument("--log", default="serial-apps.log")
    ap.add_argument("--timeout", type=float, default=180, help="seconds per command")
    ap.add_argument("--boot-timeout", type=float, default=180)
    ap.add_argument("--cmd", action="append", help="a command to type (repeatable)")
    ap.add_argument("--cmds-file", help="commands, one a line (see above)")
    ap.add_argument("--window", action="store_true", help="show QEMU's window (to watch or debug); the commands still go over serial")
    ap.add_argument("--keep", action="store_true", help="leave QEMU running after the commands, until its window is closed")
    ap.add_argument("qemu_args", nargs=argparse.REMAINDER)
    a = ap.parse_args()
    qargs = [x for x in a.qemu_args if x != "--"]
    cmds = a.cmd or DEFAULT_CMDS
    if a.cmds_file:
        cmds = [l.rstrip("\n") for l in open(a.cmds_file, encoding="utf-8")
                if l.strip() and (not l.startswith("#") or l.startswith("#wait"))]

    def free_port():
        with socket.socket() as s:
            s.bind(("127.0.0.1", 0))
            return s.getsockname()[1]
    port, mon_port = free_port(), free_port()
    display = [] if a.window else ["-display", "none"]
    proc = subprocess.Popen([a.qemu, *qargs, *display, "-no-reboot",
                             "-chardev", f"socket,id=s0,host=127.0.0.1,port={port},server=on,wait=on",
                             "-serial", "chardev:s0",
                             # (a monitor of its own, for processors() below)
                             "-chardev", f"socket,id=qmst,host=127.0.0.1,port={mon_port},server=on,wait=off",
                             "-mon", "chardev=qmst,mode=readline"])
    sock = None
    for _ in range(100):
        try:
            sock = socket.create_connection(("127.0.0.1", port), timeout=1)
            break
        except OSError:
            if proc.poll() is not None:
                print("QEMU did not start")
                return 2
            time.sleep(0.1)
    if not sock:
        print("could not connect to QEMU's serial port")
        proc.kill()
        return 2
    sock.settimeout(0.1)
    log = open(a.log, "w", encoding="utf-8", errors="replace")
    text = ""                                   # everything, ANSI colours taken out
    held = ""                                   # an escape sequence whose end has not come yet

    def pump():
        nonlocal text, held
        try:
            data = sock.recv(65536)
        except socket.timeout:
            return False
        if not data:
            raise EOFError
        t = data.decode("latin-1")
        log.write(t)
        log.flush()
        t = held + t
        cut = re.search(r"\x1b(\[[0-9;?]*)?$", t)
        held = t[cut.start():] if cut else ""
        text += ANSI.sub("", t[:len(t) - len(held)]).replace("\r", "")
        return True

    def wait_text(since, expected, timeout):
        # A confirmation does not return to the shell until the next answer.
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            if expected in text[since:]: return True
            if proc.poll() is not None: return False
            pump()
        return expected in text[since:]

    def wait_prompt(since, timeout):
        """the shell's prompt ("...$ " at the end, nothing more coming): True"""
        end = time.monotonic() + timeout
        quiet = None
        while time.monotonic() < end:
            got = pump()
            if got:
                quiet = None
                continue
            # Async daemon messages can arrive immediately after the prompt.
            # A line editor also echoes prompts while typing: accept only an
            # empty prompt or one followed by a daemon's "name:" prefix.
            if re.search(r"banana@banana-os[^$\n]*\$ (?=\n|$|[A-Za-z0-9_-]+:|browser worker:|app \S+ exited \()", text[since:]):
                quiet = quiet or time.monotonic()
                if time.monotonic() - quiet > 0.7:
                    return True
            if proc.poll() is not None:
                return False
        return False

    def processors():
        """where each processor is, some times over, and what is on its stack: into LOG.hang.txt (for a system
        that stopped answering, or a command that did not end)"""
        path = a.log + ".hang.txt"
        try:
            m = socket.create_connection(("127.0.0.1", mon_port), timeout=2)
            m.settimeout(0.5)
            with open(path, "a", encoding="utf-8") as f:
                for q in ([b"info registers -a"] * 8 + [b"cpu 0", b"x/160gx $sp", b"cpu 1", b"x/160gx $sp", b"cpu 2", b"x/160gx $sp",
                          b"cpu 3", b"x/160gx $sp", b"cpu 0", b"info lapic 0", b"info lapic 1"] + [b"info registers -a"] * 4):
                    m.sendall(q + b"\n")
                    try:
                        while True:
                            d = m.recv(65536)
                            if not d: break
                            f.write(d.decode("latin-1").replace("\r", ""))
                    except socket.timeout:
                        pass
            m.close()
            regs = re.findall(r"[RE]IP=([0-9a-f]+)", open(path, encoding="utf-8").read())
            print("    processors at " + " ".join(regs[:32]) + f" ({path})")
        except OSError as e:
            print("    (no answer from QEMU's monitor: %s)" % e)

    results = []
    try:
        print("booting...", flush=True)
        if not wait_prompt(0, a.boot_timeout):
            print("no shell prompt on the serial console (log: %s)" % a.log)
            print(text[-1500:])
            return 1
        for line in cmds:
            if line.startswith("#wait"):
                end = time.monotonic() + float(line.split()[1])
                while time.monotonic() < end:
                    pump()
                continue
            c, _, expect = line.partition(" ## ")
            interactive = " ##? " in line
            if interactive: c, expect = line.split(" ##? ", 1)
            mark = len(text)
            print(f"$ {c}", flush=True)
            for b in c.encode("utf-8") + b"\r":
                sock.sendall(bytes([b]))
                time.sleep(0.01)
            ok = (wait_text(mark + len(c), expect, a.timeout) if interactive
                  else wait_prompt(mark + len(c), a.timeout))
            out = text[mark:]
            failure = command_failure(out, c.strip() == "selftest browser isolation")
            for l in out.splitlines()[1:-1]:
                print("    " + l)
            why = failure
            if ok and not failure and expect and not expected_output_present(out.encode("latin-1", "replace").decode("utf-8", "replace"), expect):
                why = f"expected {expect!r}"
            status = "FAIL" if why or not ok else "ok"
            if not ok:
                print("    (no prompt within %d s)" % a.timeout)
                if proc.poll() is None:
                    processors()
            results.append((c, status, why))
            if "PANIC" in failure.upper():
                break
            if not ok and len(text) == mark and proc.poll() is None:
                # not even the typed command came back: nothing after it would either
                results.append(("(the system)", "FAIL", "it stopped answering"))
                break
    except EOFError:
        results.append(("(QEMU)", "FAIL", "the serial port closed - the VM stopped or reset"))
    finally:
        if a.keep and proc.poll() is None:
            print("\nQEMU stays open - close its window to go on", flush=True)
            try:
                while proc.poll() is None:
                    try:
                        pump()
                    except EOFError:
                        break
            except KeyboardInterrupt:
                pass
        proc.kill()
        log.close()

    print("\nresults:")
    for c, st, why in results:
        print(f"  {st:4}  {c}" + (f"   <- {why}" if why else ""))
    return 0 if results and all(st == "ok" for _, st, _ in results) else 1

if __name__ == "__main__":
    sys.exit(main())

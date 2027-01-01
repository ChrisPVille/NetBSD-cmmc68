#!/usr/bin/env python3
"""
cmmc68 monitor test: the ROM monitor's debugger on a running NetBSD.

    montest.py <image>      (cmmc68-mram.bin)

The kernel drives the MMU itself and keeps its text in a context of its
own (context 1; its data is in context 0, a process in one from 2 up), so
one address is different memory to what is run and what is read.  The
monitor has to find the MMU's state out from the card, read each memory
through the right context, and leave everything as it was.

Starts the emulator with the monitor ROM, boots the image over the
network ("boot net"), logs in, and twice stops the machine with Ctrl-C on
the monitor's console: once idle (in the kernel) and once with a shell
loop running (in a process).  Each time: the monitor's view of the MMU,
a backtrace, a disassembly, and "go"; NetBSD must then still answer.

Environment: SIM (emulator binary), MONITOR (monitor.bin), VERBOSE=1.
"""
import termios
import os
import re
import select
import subprocess
import sys
import time
import tty

EMU = os.path.expanduser("~/git/cmmc-68/emu/cmmc-68")
SIM = os.environ.get("SIM") or EMU + "/build/sim"
MONITOR = os.environ.get("MONITOR") or os.path.expanduser(
    "~/git/cmmc-68/monitor/bin/monitor.bin")
SERVER = EMU + "/tools/netboot_server.py"
VERBOSE = os.environ.get("VERBOSE")
PORT = "6869"
PROMPT = rb"(?:^|\n)> $"      # not the "-> " inside a line of output


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    image = sys.argv[1]
    srv = subprocess.Popen([sys.executable, SERVER, PORT, image],
                           stdout=subprocess.DEVNULL,
                           stderr=subprocess.DEVNULL)
    sim = subprocess.Popen(
        [SIM, "-pty", "-log", "none", "-ethnet", PORT, MONITOR],
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
        stdin=subprocess.DEVNULL)
    results = []

    def step(name, ok, note=""):
        results.append(bool(ok))
        print("%-10s %s  %s" % (name, "ok  " if ok else "FAIL", note))

    try:
        out, fds, t0 = b"", {}, time.time()
        while time.time() - t0 < 5 and len(fds) < 2:
            if select.select([sim.stdout], [], [], 0.2)[0]:
                out += os.read(sim.stdout.fileno(), 4096)
            for key, pat in (("mon", rb"MFP \(monitor console\) PTY: (\S+)"),
                             ("cons", rb"DUART Channel A PTY: (\S+)")):
                m = re.search(pat, out)
                if m and key not in fds:
                    fds[key] = os.open(m.group(1).decode(),
                                       os.O_RDWR | os.O_NOCTTY)
                    tty.setraw(fds[key], termios.TCSANOW)
        if len(fds) < 2:
            sys.exit("no PTYs from the emulator:\n"
                     + out.decode(errors="replace"))
        text = {"mon": b"", "cons": b""}

        def expect(key, pattern, secs):
            t0 = time.time()
            while True:
                m = re.search(pattern, text[key])
                if m:
                    got = text[key][:m.end()]
                    text[key] = text[key][m.end():]
                    return got.decode(errors="replace")
                if time.time() - t0 > secs or sim.poll() is not None:
                    return None
                r = select.select([fds["mon"], fds["cons"], sim.stdout],
                                  [], [], 0.2)[0]
                for k in ("mon", "cons"):
                    if fds[k] in r:
                        c = os.read(fds[k], 4096)
                        text[k] += c
                        if VERBOSE:
                            sys.stderr.write(c.decode(errors="replace"))
                if sim.stdout in r:
                    os.read(sim.stdout.fileno(), 65536)

        def send(key, s):
            time.sleep(0.3)
            os.write(fds[key], s.encode())

        def mon(cmd):
            send("mon", cmd + "\r")
            return expect("mon", PROMPT, 60) or ""

        def alive():
            # The interrupt character can arrive while the monitor is
            # still handing the machine back, and is then lost with the
            # rest of the line: ask more than once.
            for _ in range(3):
                time.sleep(1)
                text["cons"] = b""
                send("cons", "\x03\r")
                send("cons", "echo ALI\"\"VE\r")
                if expect("cons", rb"ALIVE", 20) is not None:
                    return True
            return False

        def stopped(where, want_mode):
            """Ctrl-C on the monitor; what it then shows of the machine."""
            # The stop lands where the machine happens to be: a looping
            # process is in the kernel for every clock tick, so ask again
            # when it is not where this step wants it.
            for _ in range(10):
                text["mon"] = b""
                send("mon", "\x03")
                rep = expect("mon", PROMPT, 30) or ""
                m = re.search(r"MMU: on, (\w+) mode, context (\d+)", rep)
                if not m or m.group(1) == want_mode:
                    break
                send("mon", "go\r")
                time.sleep(1.3)
            step(where + " stop", m and m.group(1) == want_mode and
                 (want_mode == "supervisor" or int(m.group(2)) >= 2),
                 (m.group(0) if m else "no MMU line in the stop report"))
            bt = mon("bt")
            calls = re.findall(r"^\s+[0-9A-F]{8}: [0-9A-F]{8} [* ] [0-9A-F]{8}"
                               r"\s+(?:JSR|BSR)", bt, re.M)
            step(where + " bt", len(calls) >= 3,
                 "%d calls found on the stack, each disassembled" % len(calls))
            di = mon("di .pc 4")
            lines = [l for l in di.splitlines() if re.match(r"[0-9A-F]{8}: ", l)]
            step(where + " di", len(lines) == 4 and "Bus Fault" not in di and
                 "not mapped" not in di, "the instructions at the PC")
            return rep

        if not expect("mon", PROMPT, 90):
            sys.exit("no monitor prompt")
        send("mon", "boot net\r")
        ok = expect("cons", rb"login: ", 900) is not None
        step("boot", ok, "login prompt")
        if not ok:
            raise SystemExit
        send("cons", "root\r")
        expect("cons", rb"assword:", 60)
        send("cons", "root\r")
        expect("cons", rb"# ", 120)
        time.sleep(3)

        # Idle: the kernel, whose text is in context 1 only
        stopped("kernel", "supervisor")
        st = mon("md st:10000 st:10010")
        boot = open(image, "rb").read()
        m = re.search(r"81010000: ((?:[0-9A-F]{2} ){16})", st)
        first = bytes.fromhex(m.group(1)) if m else b""
        step("kernel st:", bool(first) and first in boot,
             "context 1 at 10000 is the kernel's first instructions")
        sd = mon("md 10000 10010")
        step("kernel sd:", "not mapped" in sd and "Context 0" in sd,
             "context 0 has no page there (the kernel's text is not data)")
        pa = mon("pa st:10000")
        step("kernel pa", re.search(r"Context 1: 010000 -> \w+ +entry \w+ +M - - X", pa),
             "read-only and executable, as the kernel left the entry")
        mon("br 10000")         # never reached again: start is run once
        send("mon", "go\r")
        step("kernel go", alive(), "NetBSD answers after go, a breakpoint set")
        text["mon"] = b""
        send("mon", "\x03")
        expect("mon", PROMPT, 30)
        mon("nobr 10000")
        pa2 = mon("pa st:10000")
        step("kernel bp", pa2.split("entry")[-1] == pa.split("entry")[-1],
             "the breakpoint left no mark in the page's entry")
        send("mon", "go\r")
        alive()

        # A process running: a context from 2 up
        send("cons", "while :; do :; done\r")
        time.sleep(2)
        stopped("process", "user")
        pa = mon("pa .pc")
        step("process pa", re.search(r"Context (\d+): \w+ -> \w+ +entry \w+ +M U", pa),
             "the PC is in the process's own context")
        send("mon", "go\r")
        step("process go", alive(), "NetBSD answers after go")
    finally:
        sim.kill()
        sim.wait()
        srv.kill()
        srv.wait()
    print("RESULT:", "PASS" if results and all(results) else "FAIL")
    sys.exit(0 if results and all(results) else 1)


if __name__ == "__main__":
    main()

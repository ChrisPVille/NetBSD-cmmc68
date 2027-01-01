#!/usr/bin/env python3
"""
cmmc68 network boot test: the monitor's "boot net" loads the image.

  netboottest.py <full mram image>

Starts the emulator with the monitor ROM, the MMU and the Ethernet card
on a network that is the emulator's tools/netboot_server.py (BOOTP and
TFTP), types "boot net" at the monitor and waits for NetBSD's login
prompt on the console.  Then: le0 has attached (the monitor used the
card before the kernel did) and root is the image's root file system.

This also checks the boot header: the monitor shows the body size it
reads at offset 0x030, which must be the file's less the 512-byte header.

Environment: SIM (emulator binary), MONITOR (monitor.bin), VERBOSE=1.
About 20 seconds.
"""
import termios
import os, re, select, subprocess, sys, time, tty

EMU = os.path.expanduser("~/git/cmmc-68/emu/cmmc-68")
SIM = os.environ.get("SIM") or EMU + "/build/sim"
MONITOR = os.environ.get("MONITOR") or os.path.expanduser(
    "~/git/cmmc-68/monitor/bin/monitor.bin")
SERVER = EMU + "/tools/netboot_server.py"
VERBOSE = os.environ.get("VERBOSE")
PORT = "6868"


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    image = sys.argv[1]
    srv = subprocess.Popen([sys.executable, SERVER, PORT, image],
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    sim = subprocess.Popen(
        [SIM, "-pty", "-log", "none", "-ethnet", PORT, MONITOR],
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
        stdin=subprocess.DEVNULL)
    results = []

    def step(name, ok, note=""):
        results.append(bool(ok))
        print("%-8s %s  %s" % (name, "ok  " if ok else "FAIL", note))

    try:
        # the monitor talks on the MFP, NetBSD on DUART channel A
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
        simout = [out]

        def expect(key, pattern, secs):
            t0 = time.time()
            while True:
                m = re.search(pattern, text[key])
                if m:
                    text[key] = text[key][m.end():]
                    return m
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
                    simout.append(os.read(sim.stdout.fileno(), 65536))

        def send(key, s):
            time.sleep(0.3)
            os.write(fds[key], s.encode())

        if not expect("mon", rb"> $", 60):
            sys.exit("no monitor prompt")
        send("mon", "boot net\r")
        m = expect("mon", rb"Body: +(\d+) bytes", 600)
        size = int(m.group(1)) if m else -1
        step("load", size == os.path.getsize(image) - 512,
             "the monitor loaded the image; its header says a body of %d bytes" % size)
        # (one checksum: the image has no initrd while that is shelved)
        ok = expect("cons", rb"Kernel: checksum ok", 60) is not None
        step("loader", ok, "our bootloader found the kernel intact")
        ok = expect("cons", rb"login: ", 600) is not None
        step("boot", ok, "login prompt")
        if ok:
            send("cons", "root\r")
            expect("cons", rb"assword:", 60)
            send("cons", "root\r")
            expect("cons", rb"# ", 120)
            send("cons", "dmesg | grep -e '^le0' -e 'root on'; "
                 "mount | head -1; echo D\"\"ONE\r")
            expect("cons", rb"echo D", 60)
            m = expect("cons", rb"(?s)(.*)DONE", 120)
            out = m.group(1).decode(errors="replace") if m else ""
            step("system", "le0 at mainbus0" in out and "link up" in out
                 and "root on md0a" in out and "read-only" in out,
                 "le0 attached after the monitor used the card, root on md0a")
        viol = b"".join(simout).count(b"VIOLATION")
        step("model", viol == 0, "%d violations in the Ethernet model" % viol)
    finally:
        sim.kill()
        srv.kill()
    print("RESULT: %s" % ("PASS" if results and all(results) else "FAIL"))
    sys.exit(0 if results and all(results) else 1)


if __name__ == "__main__":
    main()

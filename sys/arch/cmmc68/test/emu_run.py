#!/usr/bin/env python3
# Drive the cmmc-68 emulator: boot an image, capture channel A console,
# optionally send scripted input when patterns appear.
import os, re, select, subprocess, sys, time, termios, tty

img = sys.argv[1]
secs = float(sys.argv[2]) if len(sys.argv) > 2 else 120
script = []  # (pattern, send)
for a in sys.argv[3:]:
    pat, send = a.split("=>", 1)
    script.append((pat, send.encode().decode("unicode_escape")))

sim = os.environ.get("SIM") or os.path.expanduser("~/git/cmmc-68/emu/cmmc-68/build/sim")
p = subprocess.Popen([sim, "-pty", "-log", os.environ.get("EMULOG", "serial"), img],
                     stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                     stdin=subprocess.DEVNULL)
buf = b""
pty = None
t0 = time.time()
while time.time() - t0 < 10:
    r, _, _ = select.select([p.stdout], [], [], 0.5)
    if r:
        chunk = os.read(p.stdout.fileno(), 4096)
        buf += chunk
        m = re.search(rb"Channel A PTY: (/dev/pts/\d+)", buf)
        if m:
            pty = m.group(1).decode()
            break
if not pty:
    print("no pty found:\n", buf.decode(errors="replace"))
    p.kill()
    sys.exit(1)

fd = os.open(pty, os.O_RDWR | os.O_NOCTTY)
tty.setraw(fd, termios.TCSANOW)
# BOOTKEY: a key for the bootloader's menu, sent before the menu is up:
# the emulator runs faster than real time, so a key sent when the prompt
# has been seen arrives after the menu's wait is over.
if os.environ.get("BOOTKEY"):
    os.write(fd, os.environ["BOOTKEY"].encode())
out = b""
t0 = time.time()
dump_at = float(os.environ.get("DUMP_AT", "0"))
dumped = False
logbuf = []
exit_on = os.environ.get("EXIT_ON")
exit_rx = re.compile(exit_on.encode()) if exit_on else None
seen = b""
stop_at = 0
while time.time() - t0 < secs and p.poll() is None:
    if stop_at and time.time() > stop_at:
        break
    r, _, _ = select.select([fd, p.stdout], [], [], 0.2)
    if fd in r:
        try:
            c = os.read(fd, 4096)
        except OSError:
            break
        out += c
        sys.stdout.write(c.decode(errors="replace"))
        sys.stdout.flush()
        if exit_rx and not stop_at:
            seen = (seen + c)[-4096:]
            if exit_rx.search(seen):
                stop_at = time.time() + 1.0     # drain the rest of the line
        if script and re.search(script[0][0].encode(), out):
            time.sleep(0.3)
            os.write(fd, script[0][1].encode())
            out = b""
            script.pop(0)
    if p.stdout in r:
        lg = os.read(p.stdout.fileno(), 65536)
        if os.environ.get("GREP"):
            pend = (globals().get("_pend", b"") + lg).split(b"\n")
            globals()["_pend"] = pend.pop()
            rx = re.compile(os.environ["GREP"].encode())
            lg = b"".join(l + b"\n" for l in pend if rx.search(l))
        if os.environ.get("FULLLOG") or (dump_at and time.time() - t0 > dump_at - 5):
            logbuf.append(lg)
    if dump_at and not dumped and time.time() - t0 > dump_at:
        import signal
        p.send_signal(signal.SIGUSR2)
        if os.environ.get("DUMP_EVERY"):
            dump_at += float(os.environ["DUMP_EVERY"])
        else:
            dumped = True
p.kill()
if logbuf:
    txt = b"".join(logbuf).decode(errors="replace")
    txt = txt if os.environ.get("FULLLOG") else "\n".join(l for l in txt.splitlines() if "DUART" not in l)
    print("\n[emu logs]\n" + txt[-6000:])
print("\n[emu_run: done after %.0fs]" % (time.time() - t0))

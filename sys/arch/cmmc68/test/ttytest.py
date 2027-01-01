#!/usr/bin/env python3
"""
Serial output of the CMMC-68 NetBSD port: what a program writes to the
console line arrives whole and in order, and stopping and flushing it
work.  The driver sends a piece of the tty's output queue from the
interrupt (duart.c, duart_fastintr in locore.s); these are the cases
where a piece ends early or the queue wraps.

  ttytest.py <mram image>

Steps (each prints PASS or FAIL; the last line is RESULT: PASS|FAIL):

  lines     300 numbered lines from a shell loop: all there, in order
  block     6000 characters written at once (more than the output
            queue holds): all there, nothing else
  stop      Ctrl-S in the middle of the lines: output stops; Ctrl-Q:
            it goes on, and no line is lost or doubled
  flush     Ctrl-C in the middle of the lines: the shell comes back
            and the next command's output is its own
  raw       the same block with output processing off (stty -opost)
  alive     no panic

Environment: SIM, VERBOSE=1 (nettest.py).
"""
import re, sys, time

import nettest

LOOP = ('i=0; while [ $i -lt 300 ]; do '
        'echo "line $i abcdefghijklmnopqrstuvwxyz0123456789"; '
        'i=$((i+1)); done; echo "@@"end"@@"\r')


def lines_ok(text):
    got = [int(n) for n in re.findall(
        r"^line (\d+) abcdefghijklmnopqrstuvwxyz0123456789\r?$", text, re.M)]
    return got == list(range(300))


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    # -realtime: the stop and flush steps send a key while the machine
    # is printing, and the emulator at full speed has printed it all by
    # the time the key is there
    m = nettest.Machine(sys.argv[1], ["-realtime"])
    ok = True

    def step(name, good, note=""):
        nonlocal ok
        ok = ok and bool(good)
        print("%-9s %s %s" % (name, "PASS" if good else "FAIL", note))
        sys.stdout.flush()

    try:
        if not m.login():
            step("login", False)
            return 1
        m.run("stty -echo")

        # lines
        m.buf = b""
        m.send(LOOP)
        e = m.expect(rb"@@end@@", 600)
        step("lines", e and lines_ok(e.string[:e.start()].decode("latin-1")))

        # block: one write of 6000 characters
        blk = "dd if=/dev/zero bs=6000 count=1 2>/dev/null | tr '\\000' x"
        st, out = m.run(blk, 300)
        xs = re.sub(r"\s", "", out)
        step("block", st == 0 and xs == "x" * 6000, "%d characters" % len(xs))

        # stop: Ctrl-S after line 40, nothing more comes; Ctrl-Q
        m.buf = b""
        m.send(LOOP)
        seen = b""
        e = m.expect(rb"line 40 [^\n]*\n", 300)
        if e:
            seen = e.string[:e.end()]
        m.send("\x13")
        time.sleep(1.0)
        m.wait(lambda: False, 2)        # what was on its way
        seen += m.buf
        m.buf = b""
        m.wait(lambda: False, 5)
        quiet = len(m.buf) == 0
        m.send("\x11")
        e = m.expect(rb"@@end@@", 600)
        if e:
            seen += e.string[:e.start()]
        step("stop", e and quiet and lines_ok(seen.decode("latin-1")),
             "" if quiet else "output went on after Ctrl-S")

        # flush: Ctrl-C after line 40; then a command of its own
        m.buf = b""
        m.send(LOOP)
        e = m.expect(rb"line 40 [^\n]*\n", 300)
        m.send("\x03")
        m.wait(lambda: False, 3)
        st, out = m.run("echo flushed-ok", 120)
        step("flush", e and st == 0 and out.strip() == "flushed-ok",
             repr(out.strip()[-40:]) if out.strip() != "flushed-ok" else "")

        # raw: the block again without output processing
        st, out = m.run("stty -opost; %s; stty opost" % blk, 300)
        xs = re.sub(r"\s", "", out)
        step("raw", st == 0 and xs == "x" * 6000, "%d characters" % len(xs))

        st, out = m.run("echo still-here", 120)
        step("alive", st == 0 and "still-here" in out
             and b"panic" not in m.simout)
    finally:
        m.p.kill()
    print("RESULT: %s" % ("PASS" if ok else "FAIL"))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())

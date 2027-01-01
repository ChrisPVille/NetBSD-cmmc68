#!/usr/bin/env python3
"""
cmmc68 floppy disk test.  See README.md.

  fdtest.py <full mram image with the rootfs as default root>

Boots the image in the emulator with the floppy card fitted, logs in on
the console and uses the drives.  The steps of the first boot are run
twice: with the DMA card ("dma:", the data is moved by the MC68450) and
without it ("pio:", by the CPU).

  attach    the card and two drives are found, and the data goes the
            way it is meant to
  fm-read   a single density disk (26 x 128, FM) is recognised in drive
            1 and read
  format    fdformat of a blank disk in drive 0: 77 cylinders, 2 sides,
            15 sectors of 512 bytes, every track verified
  raw       what was read from drive 1 is written to the raw device and
            read back; the disk image then has it, and it is what this
            script put on the single density disk
  ffs       newfs, mount, copy files, unmount, fsck_ffs, mount, compare
  formats   the other formats, by partition: two cylinders formatted,
            written and read back; "a" recognises each of them
  timing    the emulator saw no command that came too early after a
            head load, a change of side or a write; with DMA also: the
            channel never reported an error, and the commands for runs
            of sectors worked (one in fifty may be ended too late by
            the driver, which then does it again; bytes lost are those
            of the sectors the WD2793 went on to meanwhile)
  protect   another boot: a write protected disk can be read and not
            written
  empty     a drive with no disk in it fails with ENODEV
  nocable   another boot, the DMA card present and the floppy card's
            DMA link not cabled to it: the driver notices and goes on
            with programmed I/O

Exit status 0 means every step passed.

Environment: SIM (emulator binary), VERBOSE=1 (echo the console),
FDARGS (more emulator options, for example "-fdload 35").
"""
import termios
import os, re, select, subprocess, sys, tempfile, time, tty

VERBOSE = os.environ.get("VERBOSE")
SIM = os.environ.get("SIM") or os.path.expanduser(
    "~/git/cmmc-68/emu/cmmc-68/build/sim")

SSSD = 77 * 26 * 128            # IBM 3740
CHUNK = 26 * 128 * 6            # six tracks of it


def pattern():
    """A single density disk on which every sector differs."""
    return bytes((i * 7 + j) & 0xff
                 for i in range(77 * 26) for j in range(128))


class Machine:
    def __init__(self, image, fdargs, log):
        self.log = log
        self.p = subprocess.Popen(
            [SIM, "-pty", "-log", "fdc+dmac"] + fdargs
            + os.environ.get("FDARGS", "").split() + [image],
            stdout=subprocess.DEVNULL, stderr=open(log, "wb"),
            stdin=subprocess.DEVNULL)
        path = None
        t0 = time.time()
        while path is None and time.time() - t0 < 5:
            time.sleep(0.2)
            m = re.search(rb"DUART Channel A PTY: (/dev/pts/\d+)",
                          open(log, "rb").read())
            if m:
                path = m.group(1).decode()
        if path is None:
            self.p.kill()
            sys.exit("no console PTY from the emulator:\n"
                     + open(log, errors="replace").read())
        self.cons = os.open(path, os.O_RDWR | os.O_NOCTTY)
        tty.setraw(self.cons, termios.TCSANOW)
        self.buf = b""
        self.seq = 0

    def pump(self, wait):
        r, _, _ = select.select([self.cons], [], [], wait)
        if r:
            c = os.read(self.cons, 4096)
            self.buf += c
            if VERBOSE:
                sys.stderr.write(c.decode(errors="replace"))

    def expect(self, pattern, secs):
        rx = re.compile(pattern)
        t0 = time.time()
        while True:
            m = rx.search(self.buf)
            if m:
                self.buf = self.buf[m.end():]
                return m
            if time.time() - t0 > secs or self.p.poll() is not None:
                return None
            self.pump(0.2)

    def send(self, text):
        time.sleep(0.3)
        os.write(self.cons, text.encode())

    def run(self, cmd, secs=120):
        """Run a shell command: (exit status, output), status None if
        it did not come back.  The tty takes lines of 255 characters."""
        assert len(cmd) < 220, cmd
        self.seq += 1
        self.buf = b""
        self.send('%s; echo "@@"%d"@@"$?\r' % (cmd, self.seq))
        m = self.expect(("@@%d@@" % self.seq + r"(\d+)").encode(), secs)
        if not m:
            return None, self.buf.decode(errors="replace")
        out = m.string[:m.start()].decode(errors="replace")
        return int(m.group(1)), out.split('@@"$?', 1)[-1]

    def login(self):
        if not self.expect(rb"login: ", 400):
            return False
        self.send("root\r")
        if not self.expect(rb"assword:", 60):
            return False
        self.send("root\r")
        if self.expect(rb"# ", 120) is None:
            return False
        self.run("stty -echo")
        return True

    def model(self):
        """(violations, bytes lost) as the emulator last reported them,
        which it does when the drives are deselected."""
        log = open(self.log, errors="replace").read()
        m = re.findall(r"(\d+) (?:timing )?violations, (\d+) bytes lost", log)
        return (int(m[-1][0]), int(m[-1][1]), log.count("VIOLATION")) \
            if m else None

    def dma(self):
        """What the emulator's DMA controller and floppy card logged:
        (blocks the channel completed, errors of the channel, commands
        for several sectors, those of them that did not work: ended by
        the WD2793 itself, or by the driver so late that the WD2793
        had gone on to a sector nobody wanted and lost its bytes)."""
        log = open(self.log, errors="replace").read()
        runs = failed = 0
        for part in re.split(r"\[FDC\] cmd (?=[9b][0-9a-f] given)", log)[1:]:
            runs += 1
            part = re.split(r"\[FDC\] cmd .. given", part[10:])[0]
            if re.search(r"cmd [9b][0-9a-f] done|lost read byte", part):
                failed += 1
        return (len(re.findall(r"\[DMAC\] channel 0: complete", log)),
                len(re.findall(r"\[DMAC\] channel \d: error", log)),
                runs, failed)


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    image = sys.argv[1]
    results = []

    def step(name, ok, note=""):
        results.append(ok)
        print("%-9s %s  %s" % (name, "ok  " if ok else "FAIL", note))
        sys.stdout.flush()

    tmp = tempfile.mkdtemp(prefix="fdtest")
    blank = os.path.join(tmp, "blank.img")
    sssd = os.path.join(tmp, "sssd.img")
    prot = os.path.join(tmp, "protected.img")
    open(blank, "wb").close()
    pat = pattern()
    for name in sssd, prot:
        with open(name, "wb") as f:
            f.write(pat)
    os.chmod(prot, 0o444)

    for way in "dma", "pio":
        open(blank, "wb").close()
        first_boot(way, image, tmp, blank, sssd, pat, step)

    m = Machine(image, ["-fd0", prot, "-fd1", "-"],
                os.path.join(tmp, "sim2.log"))
    try:
        if not m.login():
            sys.exit("no login prompt")
        st, out = m.run("dd if=/dev/zero of=/dev/rfd0a bs=128 count=1")
        st2, out2 = m.run("dd if=/dev/rfd0a of=/tmp/q bs=128 count=26")
        step("protect", st != 0 and "Read-only file system" in out
             and st2 == 0 and open(prot, "rb").read() == pat)
        st, out = m.run("dd if=/dev/rfd1a of=/dev/null count=1")
        step("empty", st != 0 and "not supported by device" in out)
    finally:
        m.p.kill()

    m = Machine(image, ["-fd0", prot, "-fddma", "none"],
                os.path.join(tmp, "sim3.log"))
    try:
        if not m.login():
            sys.exit("no login prompt")
        st, out = m.run("dd if=/dev/rfd0a of=/tmp/q bs=%d skip=3 count=6"
                        " && dd if=/dev/rfd0a of=/tmp/p bs=%d skip=3 "
                        "count=6 && diff /tmp/p /tmp/q && ls -l /tmp/q"
                        % (CHUNK // 6, CHUNK // 6), 300)
        st2, out2 = m.run("dmesg | grep 'fdc0: DMA channel 0 does not'")
        step("nocable", st == 0 and str(CHUNK) in out and st2 == 0,
             out[-200:] if st else "")
    finally:
        m.p.kill()

    ok = all(results)
    print("RESULT: %s" % ("PASS" if ok else "FAIL"))
    if ok:
        for f in os.listdir(tmp):
            os.chmod(os.path.join(tmp, f), 0o644)
            os.unlink(os.path.join(tmp, f))
        os.rmdir(tmp)
    else:
        print("disk images and emulator logs are in %s" % tmp)
    sys.exit(0 if ok else 1)


def first_boot(way, image, tmp, blank, sssd, pat, step0):
    def step(name, ok, note=""):
        step0(way + ":" + name, ok, note)

    m = Machine(image, ["-fd0", blank, "-fd1", sssd]
                + ([] if way == "dma" else ["-dmac", "none"]),
                os.path.join(tmp, "sim-%s.log" % way))
    try:
        if not m.login():
            sys.exit("no login prompt")

        st, out = m.run("dmesg | grep -c '^fdc*[0-9] at'")
        st2, out2 = m.run("dmesg | grep '^fdc0: data by'")
        step("attach", st == 0 and out.split()[-1:] == ["3"] and st2 == 0
             and ("DMA, channel 0" if way == "dma" else "programmed I/O")
             in out2, out2.strip()[-60:])

        # six tracks from cylinder 3 on; the image has them at the same
        # offset
        st, out = m.run("dd if=/dev/rfd1a of=/tmp/fm bs=%d skip=3 count=6"
                        % (CHUNK // 6), 300)
        st2, out2 = m.run("ls -l /tmp/fm")
        step("fm-read", st == 0 and "6+0 records in" in out
             and str(CHUNK) in out2)

        st, out = m.run("echo y | fdformat -f /dev/rfd0a", 1800)
        step("format", st == 0 and "154 tracks total complete" in out
             and "ERROR" not in out, "" if st == 0 else out[-300:])

        # the raw device: write, read back, compare here and there
        m.run("dd if=/tmp/fm of=/dev/rfd0a bs=%d seek=3" % CHUNK, 300)
        st, out = m.run("dd if=/dev/rfd0a of=/tmp/q bs=%d skip=3 count=1 &&"
                        " diff /tmp/fm /tmp/q" % CHUNK, 300)
        m.run("sleep 4")        # the driver deselects: the image is saved
        want = pat[3 * 26 * 128:3 * 26 * 128 + CHUNK]
        with open(blank, "rb") as f:
            f.seek(3 * CHUNK)
            got = f.read(CHUNK)
        step("raw", st == 0 and got == want,
             "" if got == want else "the disk image differs")

        m.run("dd if=/bin/sh of=/tmp/big bs=1k count=300 2>/dev/null")
        st, out = m.run("newfs /dev/rfd0a >/dev/null 2>&1 && "
                        "mount /dev/fd0a /mnt && "
                        "cp /tmp/big /etc/floppytab /mnt && umount /mnt",
                        900)
        st2, out2 = m.run("fsck_ffs -fn /dev/rfd0a", 900)
        st3, out3 = m.run("mount -r /dev/fd0a /mnt && diff /tmp/big "
                          "/mnt/big && diff /etc/floppytab /mnt/floppytab",
                          600)
        m.run("umount /mnt")
        step("ffs", st == 0 and st2 == 0 and st3 == 0
             and "3 files" in out2, (out + out2 + out3)[-300:]
             if (st or st2 or st3) else "")

        # the other formats, two cylinders each: 6 KB fits them all
        m.run("cd /dev; mknod rfd0b c 16 1; mknod rfd0e c 16 4; "
              "mknod rfd0f c 16 5; mknod rfd0g c 16 6; cd /")
        m.run("dd if=/tmp/big of=/tmp/p bs=1k count=6 2>/dev/null")
        bad = []
        for part in "befg":
            dev = "/dev/rfd0" + part
            st, out = m.run("echo y | fdformat -f %s -C 2" % dev, 300)
            if st != 0 or "complete" not in out or "ERROR" in out:
                bad.append(part + ": format")
                continue
            st, out = m.run("dd if=/tmp/p of=%s bs=1k && dd if=%s of=/tmp/q"
                            " bs=1k count=6 && diff /tmp/p /tmp/q"
                            % (dev, dev), 300)
            if st != 0:
                bad.append(part + ": data")
            st, out = m.run("dd if=/dev/rfd0a of=/tmp/q bs=1k count=6 && "
                            "diff /tmp/p /tmp/q", 300)
            if st != 0:
                bad.append(part + ": not recognised")
        step("formats", not bad, ", ".join(bad))

        m.run("sleep 4")
        got = m.model()
        ok = got is not None and got[0] == 0 and got[2] == 0
        note = "no report" if got is None else \
            "%d violations; %d bytes lost and read again" % got[:2]
        if way == "dma":
            d = m.dma()
            ok = ok and d[0] > 500 and d[1] == 0 \
                and d[2] > 100 and d[3] <= d[2] // 50
            note = "%d violations, %d bytes lost; DMA: %d blocks, %d " \
                "errors, %d commands for runs of sectors, %d failed" \
                % (got[:2] + d) if got else note
        st, out = m.run("dmesg | grep '^fd[c0-9]*: .*\\(status\\|timeout"
                        "\\|DMA channel\\)'")
        step("timing", ok and st != 0, note + (out[-200:] if st == 0
                                               else ""))
    finally:
        m.p.kill()


if __name__ == "__main__":
    main()

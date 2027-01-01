#!/usr/bin/env python3
"""
cmmc68 multi-user, multitasking limit test.  See README.md.

  multiuser.py <full mram image with the rootfs as default root>

Boots the image in the emulator, logs in as root on both DUART channels
(the console and ttyd1) and loads the machine from both logins until it
reaches a limit, three ways:

  users      one "user" at a time, alternating between the two logins:
             a shell CPU loop, a four-stage pipeline loop and a shell
             holding MEM_KB of data.  Stops when a start or a probe
             fails, or when the probe takes longer than SLOW_S.
  processes  sleeping processes until fork fails (NPROC).
  memory     shells holding MEM_KB each until one cannot be started or
             the kernel kills one.

After every step it records the free kernel VA (sysctl machdep), the
free pages, the process count and how long a probe (ls -l /bin and
ps ax) takes on the second login, in seconds of the machine's own
clock.  After every phase it stops the load and checks that both logins
still answer.  Exit status 0 means the machine answered on both logins
after every limit.

The emulator has more RAM than the standard machine (3 MB more: it
answers at 0xC00000-0xEFFFFF), so the test first fills a tmpfs with
BALLAST_KB of zeros, which pins that much memory.  BALLAST_KB=0 uses
all of the emulator's RAM.

Environment: SIM (emulator binary), BALLAST_KB (3072), MEM_KB (128),
SLOW_S (120), MAXUSERS (12), VERBOSE=1 (echo both consoles).
"""
import termios
import os, re, select, subprocess, sys, time, tty

BALLAST_KB = int(os.environ.get("BALLAST_KB", "3072"))
MEM_KB = int(os.environ.get("MEM_KB", "128"))
SLOW_S = int(os.environ.get("SLOW_S", "120"))
MAXUSERS = int(os.environ.get("MAXUSERS", "12"))
VERBOSE = os.environ.get("VERBOSE")
SIM = os.environ.get("SIM") or os.path.expanduser(
    "~/git/cmmc-68/emu/cmmc-68/build/sim")

KERNEL_NOISE = re.compile(
    rb"(UVM: [^\r\n]*killed[^\r\n]*|proc: table is full[^\r\n]*|panic[^\r\n]*)")


class Machine:
    def __init__(self, image):
        self.p = subprocess.Popen(
            [SIM, "-pty", "-log", "none", image],
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
            stdin=subprocess.DEVNULL)
        buf = b""
        t0 = time.time()
        ptys = {}
        while time.time() - t0 < 10 and len(ptys) < 2:
            r, _, _ = select.select([self.p.stdout], [], [], 0.5)
            if r:
                buf += os.read(self.p.stdout.fileno(), 4096)
                for ch, path in re.findall(
                        rb"Channel ([AB]) PTY: (/dev/pts/\d+)", buf):
                    ptys[ch.decode()] = path.decode()
        if len(ptys) < 2:
            self.p.kill()
            sys.exit("no PTYs from the emulator:\n" + buf.decode(errors="replace"))
        self.fd = {}
        self.buf = {}
        for ch, path in ptys.items():
            self.fd[ch] = os.open(path, os.O_RDWR | os.O_NOCTTY)
            tty.setraw(self.fd[ch], termios.TCSANOW)
            self.buf[ch] = b""
        self.seq = 0
        self.kernel = []        # kernel messages seen on the console
        self.relogins = 0       # times a login shell was lost
        self.jobs = set()       # process groups of the load started

    def pump(self, wait):
        """Read whatever both channels have; True if anything came."""
        fds = list(self.fd.values()) + [self.p.stdout]
        r, _, _ = select.select(fds, [], [], wait)
        got = False
        for ch, fd in self.fd.items():
            if fd in r:
                try:
                    c = os.read(fd, 4096)
                except OSError:
                    continue
                got = True
                self.buf[ch] += c
                if VERBOSE:
                    sys.stderr.write("%s| %s" % (ch, c.decode(errors="replace")))
                if ch == "A":
                    for m in KERNEL_NOISE.findall(c):
                        self.kernel.append(m.decode(errors="replace"))
        if self.p.stdout in r:
            os.read(self.p.stdout.fileno(), 65536)
        return got

    def expect(self, ch, pattern, secs, giveup=None):
        """Wait for a regex on one channel; return the match, or None
        after secs or once the giveup regex has shown up instead."""
        rx = re.compile(pattern)
        t0 = time.time()
        while True:
            m = rx.search(self.buf[ch])
            if m:
                out = self.buf[ch][:m.end()]
                self.buf[ch] = self.buf[ch][m.end():]
                self.last = out
                return m
            if giveup and re.search(giveup, self.buf[ch]):
                self.pump(0.5)
                return None
            if time.time() - t0 > secs or self.p.poll() is not None:
                return None
            self.pump(0.2)

    def send(self, ch, text):
        time.sleep(0.3)         # let the reader get to its prompt
        os.write(self.fd[ch], text.encode())

    def run(self, ch, cmd, secs=120):
        """Run a shell command; return (exit status, output) or (None, output)
        if it did not come back in time.  The shell drops the rest of a
        line when it cannot fork, so that message ends the wait too."""
        self.seq += 1
        mark = "@@%d@@" % self.seq
        self.buf[ch] = b""
        # the typed line has quotes inside the marker; the output has not
        sep = " " if cmd.rstrip().endswith("&") else ";"
        self.send(ch, '%s%s echo "@@"%d"@@"$?\r' % (cmd, sep, self.seq))
        m = self.expect(ch, (mark + r"(\d+)").encode(), secs,
                        rb"Cannot v?fork|login: $")
        if cmd.rstrip().endswith("&"):
            # "[3] 192": the shell names each job's process, which leads
            # the job's process group
            text = (self.last if m else self.buf[ch]).decode(errors="replace")
            self.jobs.update(int(p) for p in
                             re.findall(r"\[\d+\] +(\d+)\s*$", text, re.M))
        if not m:
            out = self.buf[ch].decode(errors="replace")
            if self.buf[ch].endswith(b"login: "):
                # the kernel killed the login shell and getty is back
                self.relogins += 1
                self.login(ch)
            return None, out
        out = self.last.decode(errors="replace")
        out = out[:out.rfind(mark)]
        typed = '"@@"%d"@@"$?' % self.seq       # the tty's echo, if any
        if typed in out:
            out = out[out.rfind(typed) + len(typed):]
        return int(m.group(1)), out

    def login(self, ch):
        if not self.expect(ch, rb"login: ", 400):
            return False
        self.send(ch, "root\r")
        if not self.expect(ch, rb"assword:", 60):
            return False
        self.send(ch, "root\r")
        if not self.expect(ch, rb"# ", 120):
            return False
        st, _ = self.run(ch, "stty -echo 2>/dev/null; :")
        # the jobs are quiet: when a fork fails they just try again
        self.run(ch, "cpu() { while :; do :; done; }")
        self.run(ch, "pip() { while :; do cat /etc/rc | sed s/a/b/ | "
                     "sort | wc -l; done >/dev/null 2>&1; }")
        self.run(ch, "mem() { x=$(dd if=/dev/zero bs=1k count=$1 "
                     "2>/dev/null | tr '\\0' x); sleep 100000; } "
                     "2>/dev/null")
        return st is not None

    def close(self):
        self.p.kill()


class Test:
    def __init__(self, m):
        self.m = m
        self.rows = []
        self.ok = True

    def stats(self, ch="A"):
        """(kva_free KB, kmem_free KB, free KB, processes) or None."""
        st, out = self.m.run(
            ch, "echo ST $(sysctl -n machdep.kva_free machdep.kmem_free) "
            "$(vmstat -s | sed -n 4p) $(ps -ax | wc -l) TS", 600)
        mm = re.search(r"ST (\d+) (\d+) (\d+) pages free (\d+) TS", out)
        if not mm:
            return None
        n = [int(x) for x in mm.groups()]
        return n[0], n[1], n[2] * 4, n[3] - 1

    def probe(self):
        """Seconds of machine time for ls -l /bin and ps ax on login B."""
        st, out = self.m.run(
            "B", "a=$(date +%s); ls -l /bin >/dev/null && ps ax >/dev/null; "
            "r=$?; b=$(date +%s); echo P $a $b $r E", SLOW_S * 4)
        mm = re.search(r"P (\d+) (\d+) 0 E", out)
        if st is None or not mm:
            return None
        return int(mm.group(2)) - int(mm.group(1))

    def row(self, phase, what, note=""):
        s = self.stats()
        t = self.probe()
        self.rows.append((phase, what, s, t, note))
        s_txt = "%5d %5d %6d %4d" % s if s else "    -     -      -    -"
        print("%-10s %-22s %s %5s  %s" % (
            phase, what, s_txt, t if t is not None else "-", note), flush=True)
        return s, t

    def cleanup(self, phase):
        """Stop all load, then both logins must answer.  Only shell
        builtins are used: with the process table full nothing can be
        started.  Each job is a process group (the shells are
        interactive), so this reaches the children of a job as well."""
        jobs = " ".join("%%%d" % i for i in range(1, 61))
        for ch in "AB":
            self.m.run(ch, "kill %s 2>/dev/null; wait 2>/dev/null; :" % jobs, 600)
        # When the kernel killed a login shell, its jobs lost their
        # parent and no shell has them in its job table, and they may
        # hold all the memory there is, so that nothing can be run to
        # look for them.  The shell said which processes they were
        # when it started them: kill those, with the builtin again.
        pids = sorted(self.m.jobs)
        self.m.jobs = set()
        for i in range(0, len(pids), 20):
            part = pids[i:i + 20]
            self.m.run("B", "kill -- %s 2>/dev/null; :"
                       % " ".join("-%d" % p for p in part), 300)
            self.m.run("B", "kill %s 2>/dev/null; :"
                       % " ".join("%d" % p for p in part), 300)
        # What is left of such jobs belongs to init without leading a
        # session; their own children become such when they are gone,
        # hence twice.
        for _ in range(2):
            self.m.run("B", "kill $(ps -ax -o pid,ppid,stat | awk "
                            "'$2 == 1 && $3 !~ /s/ { print $1 }') "
                            "2>/dev/null; :", 300)
        alive = all(self.m.run(ch, "echo alive", 300)[0] == 0 for ch in "AB")
        s, t = self.row(phase, "load stopped",
                        "" if alive else "A LOGIN DOES NOT ANSWER")
        if not alive or s is None or t is None:
            self.ok = False
        return alive


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    m = Machine(sys.argv[1])
    t = Test(m)
    try:
        if not m.login("A"):
            sys.exit("no login on the console")
        if not m.login("B"):
            sys.exit("no login on channel B (ttyd1)")
        print("%-10s %-22s %5s %5s %6s %4s %5s" % (
            "phase", "step", "kva", "kmem", "free", "proc", "probe"))
        print("%-10s %-22s %5s %5s %6s %4s %5s" % (
            "", "", "KB", "KB", "KB", "", "s"))
        t.row("start", "idle, two logins")
        if BALLAST_KB:
            st, out = m.run(
                "A", "mkdir /tmp/ballast && mount_tmpfs -s %dk tmpfs "
                "/tmp/ballast && dd if=/dev/zero of=/tmp/ballast/f bs=64k "
                "count=%d 2>/dev/null" % (BALLAST_KB + 128, BALLAST_KB // 64),
                600)
            if st != 0:
                sys.exit("cannot pin the ballast: " + out)
            t.row("start", "%d KB pinned" % BALLAST_KB)

        # users
        n = 0
        why = "MAXUSERS reached"
        while n < MAXUSERS:
            ch = "AB"[n % 2]
            st, out = m.run(ch, "cpu & pip & mem %d &" % MEM_KB, 300)
            if st != 0 or "annot" in out:
                why = "could not start user %d" % (n + 1)
                break
            n += 1
            m.run(ch, "sleep 5", 600)       # let the mem shell fill
            s, p = t.row("users", "%d users" % n)
            if s is None or p is None:
                why = "a command could not be run with %d users" % n
                if m.kernel:
                    why += " (kernel: %s)" % m.kernel[-1]
                break
            if p > SLOW_S:
                why = "probe slower than %d s with %d users" % (SLOW_S, n)
                break
        print("users: stopped: %s" % why, flush=True)
        t.cleanup("users")

        # processes
        n = 0
        while True:
            st, out = m.run("A", "sleep 100000 & sleep 100000 &", 300)
            if st != 0 or "annot" in out:
                break
            n += 2
            if n % 8 == 0:
                t.row("processes", "%d sleeping" % n)
            if n > 200:
                break
        # the table is full, so the stats themselves cannot fork: make room
        m.run("A", "kill %1 %2 %3 2>/dev/null; wait %1 %2 %3 2>/dev/null; :", 120)
        t.row("processes", "limit near %d sleeping" % n, "fork failed")
        print("processes: fork failed after %d sleeping processes" % n, flush=True)
        t.cleanup("processes")

        # memory
        n = 0
        kills = len(m.kernel)
        why = "limit not reached"
        while n < 60:
            ch = "AB"[n % 2]
            st, out = m.run(ch, "mem %d &" % MEM_KB, 300)
            if st != 0 or "annot" in out:
                why = "could not start holder %d" % (n + 1)
                break
            n += 1
            m.run(ch, "sleep 4", 600)
            if len(m.kernel) > kills:
                why = "kernel: " + m.kernel[-1]
                break
            if n % 2 == 0:
                s, p = t.row("memory", "%d x %d KB held" % (n, MEM_KB))
                if s is None or p is None:
                    why = "a command could not be run with %d holders" % n
                    if len(m.kernel) > kills:
                        why = "kernel: " + m.kernel[-1]
                    break
        t.row("memory", "%d x %d KB held" % (n, MEM_KB), "limit")
        print("memory: stopped: %s" % why, flush=True)
        t.cleanup("memory")

        if m.relogins:
            print("login shells killed by the kernel and logged in again: %d"
                  % m.relogins)
        if m.kernel:
            print("kernel messages:")
            for k in sorted(set(m.kernel)):
                print("  %dx %s" % (m.kernel.count(k), k))
        if any("panic" in k for k in m.kernel):
            t.ok = False
        print("RESULT: %s" % ("PASS" if t.ok else "FAIL"))
    finally:
        m.close()
    sys.exit(0 if t.ok else 1)


if __name__ == "__main__":
    main()

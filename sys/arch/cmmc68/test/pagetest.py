#!/usr/bin/env python3
"""
cmmc68 paging test: the system with too little RAM for what it runs.

  pagetest.py <full mram image>

Boots the image in the emulator with a SCSI disk to swap on, and runs
several awk at once, each building an array of some megabytes and then
reading every element back, twice: together more than the 7 MB of RAM
that are free.

The MMU card keeps no Referenced and no Modified bit; the pmap keeps
them from faults (cmmc68/pmap.c).  Nothing asks for them until memory
is short: the page daemon clears Referenced to see what is in use and
clears Modified when a page has been written to swap.  This is the
test where those run, and a page wrongly taken for clean or unused
shows as a wrong number or a dead process.

  swap     the swap partition is added
  fill     every array is built and read back right, twice, and each
           awk's sum of it is the one computed here
  paged    pages went out to swap and came back while it ran
  soft     the pmap's own faults (pmap_soft_faults, read from /dev/kmem
           at the address in the kernel's symbol table, which is next
           to the image: KERNEL names another) were taken
  again    a second run, with what the first left in swap
  alive    the shell and a new program still work afterwards

Environment: SIM (emulator binary), VERBOSE=1 (console to stderr),
COPIES (how many awk, default 3), N (elements each, default 60000),
KERNEL (the kernel's ELF file, for the step "soft").
"""
import os
import re
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import nettest                                  # noqa: E402

COPIES = int(os.environ.get("COPIES", "3"))
N = int(os.environ.get("N", "60000"))
DISK_MB = 24

LABEL = """# /dev/rsd0c:
type: SCSI
disk: test
label: pagetest
bytes/sector: 512
sectors/track: 63
tracks/cylinder: 16
sectors/cylinder: 1008
cylinders: %(cyl)d
total sectors: %(total)d
rpm: 3600
interleave: 1

3 partitions:
 b: %(b)d 64 swap
 c: %(total)d 0 unused 0 0
"""

AWK = ("awk 'BEGIN { n = %d; for (i = 0; i < n; i++) a[i] = i * 7 + 1; "
       "for (r = 0; r < 2; r++) for (i = 0; i < n; i++) { "
       "if (a[i] != i * 7 + 1) bad++; s += a[i] } "
       "printf \"SUM %%d BAD %%d\\n\", s, bad }'")


def soft_addr(image):
    """Where pmap_soft_faults is, from the kernel next to the image."""
    kernel = os.environ.get("KERNEL") or os.path.join(
        os.path.dirname(os.path.abspath(image)), "..", "sys", "arch",
        "cmmc68", "compile", "CMMC68", "netbsd")
    nm = shutil.which("m68k-elf-nm") or shutil.which("nm")
    if not os.path.exists(kernel) or not nm:
        return None
    out = subprocess.run([nm, kernel], stdout=subprocess.PIPE,
                         stderr=subprocess.DEVNULL).stdout.decode()
    m = re.search(r"^([0-9a-f]+) \w pmap_soft_faults$", out, re.M)
    return int(m.group(1), 16) if m else None


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    image = sys.argv[1]
    tmp = tempfile.mkdtemp(prefix="pagetest")
    results = []

    def step(name, ok, note=""):
        results.append(bool(ok))
        print("%-8s %s  %s" % (name, "ok  " if ok else "FAIL", note))
        sys.stdout.flush()

    disk = os.path.join(tmp, "sd0.img")
    with open(disk, "wb") as f:
        f.truncate(DISK_MB << 20)
    m = nettest.Machine(image, ["-scsi0", disk])
    try:
        if not m.login():
            sys.exit("no login prompt")
        m.run("stty -echo")
        total = DISK_MB << 11
        label = LABEL % {"cyl": total // 1008, "total": total,
                         "b": total - 64}
        # (the terminator needs its line to itself: run() adds to the
        # last line of what it sends)
        m.run("cat > /tmp/label << 'EOF'\n%sEOF\ntrue" % label)
        st, out = m.run("disklabel -R -r sd0 /tmp/label 2>&1; "
                        "swapctl -a /dev/sd0b 2>&1; swapctl -l; "
                        "sysctl -n hw.physmem")
        ok = st == 0 and re.search(r"^/dev/sd0b\s+\d+", out, re.M) is not None
        phys = re.findall(r"^(\d+)\s*$", out, re.M)
        step("swap", ok, "%d MB of swap, %s bytes of RAM" %
             (DISK_MB, phys[-1] if phys else "?") if ok else out[-300:])

        addr = soft_addr(image)

        def soft():
            if addr is None:
                return None
            st, out = m.run("dd if=/dev/kmem bs=1 skip=%d count=4 "
                            "2>/dev/null | hexdump -e '\"CNT %%08x\\n\"'"
                            % addr)
            mm = re.search(r"CNT ([0-9a-f]{8})", out)
            return int(mm.group(1), 16) if mm else None

        def counts():
            st, out = m.run("vmstat -s")
            d = {}
            for key in ("pages swapped out", "pages swapped in",
                        "pageout requests", "pagein requests"):
                mm = re.search(r"(\d+) " + key, out)
                d[key] = int(mm.group(1)) if mm else -1
            return d

        want = "SUM %d BAD 0" % (2 * sum(i * 7 + 1 for i in range(N)))
        many = " ".join("%s > /tmp/out%d &" % (AWK % N, i)
                        for i in range(COPIES))
        many += " sleep 20; ps -ax -o rss,vsz,comm | grep awk; wait; cat " \
            + " ".join("/tmp/out%d" % i for i in range(COPIES))

        def fill():
            st, out = m.run(many, 3000)
            ok = st == 0 and out.count(want) == COPIES
            sizes = re.findall(r"^\s*(\d+)\s+(\d+) awk", out, re.M)
            return ok, ("%d awk of %d elements each, read twice: %s"
                        % (COPIES, N, want) if ok else
                        "status %s, wanted %d of %s: %s"
                        % (st, COPIES, want, out[-400:])), sizes

        s0, c0 = soft(), counts()
        ok, note, sizes = fill()
        step("fill", ok, note)
        s1, c1 = soft(), counts()
        outp = c1["pages swapped out"] - c0["pages swapped out"]
        inp = c1["pagein requests"] - c0["pagein requests"]
        step("paged", outp > 100 and inp > 100,
             "%d pages out to swap, %d requests to read pages back"
             % (outp, inp))
        if s0 is None or s1 is None:
            step("soft", False, "pmap_soft_faults not found "
                 "(KERNEL names the kernel's ELF file)")
        else:
            step("soft", s1 - s0 > 100,
                 "%d faults settled by the pmap itself" % (s1 - s0))
        ok, note, sizes = fill()
        step("again", ok, "the same once more" if ok else note)
        st, out = m.run("ls / >/dev/null && echo STILL $((6 * 7))")
        step("alive", st == 0 and "STILL 42" in out,
             "the shell and ls afterwards")
    finally:
        m.p.kill()
        m.p.wait()
        shutil.rmtree(tmp, ignore_errors=True)
    print("RESULT: %s" % ("PASS" if all(results) else "FAIL"))
    sys.exit(0 if all(results) else 1)


if __name__ == "__main__":
    main()

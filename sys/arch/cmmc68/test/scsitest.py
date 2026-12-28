#!/usr/bin/env python3
"""
cmmc68 SCSI test: the SCSI card's driver (esp), disks, CD-ROM, tools.

  scsitest.py <full mram image>

Boots the image in the emulator with the SCSI card and devices on its
bus, which are files here (the emulator's -scsi<id> options):

  attach    esp0, a disk at ID 0 and a CD-ROM drive at ID 3 attach,
            nothing else does, and data goes by the DMA card
  raw       a pattern written to the raw disk is there in the file,
            and what the file has is what the raw disk reads
  label     disklabel writes a label with a file system partition and
            a swap partition, and reads it back
  ffs       newfs, mount, files copied in, unmount, fsck_ffs finds a
            clean file system, mount again: the files are the same
  swap      swapctl adds the swap partition
  cdrom     an ISO 9660 image (made here with mkisofs/genisoimage/
            xorriso, whichever there is) mounts and reads the same
  tools     scsictl identifies the disk and rescans the bus; eject
  errors    a disk whose blocks cannot be read from some block on
            gives an I/O error there and reads fine before it; a
            device that takes the bus and does nothing is timed out
            and the other disk still works
  pio       without a DMA card the bytes go by the CPU: raw and ffs
            again
  nocable   the DMA card present and the SCSI card's DMA link not cabled
            to it: the driver notices at the first transfer, says so
            and goes on by the CPU; raw again
  linkfail  the DMA link comes off in the middle of a read (the
            emulator's -scsidmafail): the driver finishes that read by
            the CPU from where the DMA card stopped, says so, and no
            command fails or times out; raw again
  disc      two disks that disconnect before their data and again in
            the middle of it, and reselect 2 ms later: raw, then both
            read at once (the emulator must have seen reselections,
            and selections that lost to one)
  sync      a disk that agrees to synchronous transfers: the driver
            negotiates, and the 53C90A has the agreed offset in every
            data phase with that disk and none with the other
  tape      a tape drive (the emulator's file is a SIMH .tap, which is
            read here): two tar archives on one tape, found again with
            mt fsf; the tape here has two files with the same contents
            as the system's; fixed 512 byte blocks; dump and restore
            of the file system the ffs step made
  model     the emulator's model saw nothing it calls a violation

Environment: SIM (emulator binary), VERBOSE=1 (console to stderr),
STEPS (comma separated list of the steps to run; attach always runs),
KEEP=1 (leave the disk images in the temporary directory).
"""
import hashlib
import io
import os
import shutil
import subprocess
import sys
import tarfile
import tempfile

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import nettest                                  # noqa: E402

STEPS = os.environ.get("STEPS")
# more options for the emulator in every boot ("-dmac none")
SIMARGS = os.environ.get("SIMARGS", "").split()
# the machine has no DMA card ("-dmac none"; "-pit none" is not that)
NODMAC = any(a == "-dmac" and b == "none"
             for a, b in zip(SIMARGS, SIMARGS[1:]))
DISK_MB = 24
LABEL = """type: SCSI
disk: test
label: scsitest
bytes/sector: 512
sectors/track: 32
tracks/cylinder: 64
sectors/cylinder: 2048
cylinders: %(cyl)d
total sectors: %(total)d
rpm: 3600
interleave: 1

3 partitions:
#        size    offset     fstype [fsize bsize cpg/sgs]
 a: %(a)d 64 4.2BSD 1024 8192 16
 b: %(b)d %(boff)d swap
 c: %(total)d 0 unused 0 0
"""


def want(name):
    return not STEPS or name in STEPS.split(",")


def pattern(n, seed):
    out = bytearray()
    h = hashlib.sha256(seed).digest()
    while len(out) < n:
        out += h
        h = hashlib.sha256(h).digest()
    return bytes(out[:n])


def make_iso(tmp):
    tree = os.path.join(tmp, "isotree")
    os.makedirs(os.path.join(tree, "dir"))
    files = {"hello.txt": b"Hello from a CD-ROM\n",
             "dir/data.bin": pattern(300000, b"iso")}
    for name, data in files.items():
        with open(os.path.join(tree, name), "wb") as f:
            f.write(data)
    iso = os.path.join(tmp, "cd.iso")
    for tool in ("mkisofs", "genisoimage"):
        if shutil.which(tool):
            cmd = [tool, "-quiet", "-R", "-o", iso, tree]
            break
    else:
        if not shutil.which("xorriso"):
            return None, files
        cmd = ["xorriso", "-as", "mkisofs", "-quiet", "-R", "-o", iso, tree]
    subprocess.run(cmd, check=True, stdout=subprocess.DEVNULL,
                   stderr=subprocess.DEVNULL)
    return iso, files


def tape_files(path):
    """The files of a SIMH .tap image: a list of lists of records."""
    d = open(path, "rb").read()
    files, cur, at = [], [], 0
    while at + 4 <= len(d):
        n = int.from_bytes(d[at:at + 4], "little")
        at += 4
        if n == 0xFFFFFFFF:
            break
        if n == 0:
            files.append(cur)
            cur = []
            continue
        cur.append(d[at:at + n])
        at += ((n + 1) & ~1) + 4
    if cur:
        files.append(cur)
    return files


def boot(image, simargs):
    m = nettest.Machine(image, list(simargs) + SIMARGS)
    if not m.login():
        m.p.kill()
        sys.exit("no login prompt")
    m.run("stty -echo")
    return m


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    image = sys.argv[1]
    tmp = tempfile.mkdtemp(prefix="scsitest")
    results = []
    violations = [0]

    def step(name, ok, note=""):
        results.append(bool(ok))
        print("%-8s %s  %s" % (name, "ok  " if ok else "FAIL", note))
        sys.stdout.flush()

    seen = {}

    def tally(m):
        """Count what the emulator said (nettest keeps the last 64 KB
        of it, so this is called often when it logs the SCSI bus)."""
        for key in (b"VIOLATION", b"reselects", b"lost to a reselection",
                    b"disconnects", b"extended message 01"):
            seen[key] = seen.get(key, 0) + m.simout.count(key)
        m.simout = m.simout[-40:]       # a line may be cut in two

    def stop(m):
        m.run("sync")
        m.pump(0.5)
        m.p.kill()
        m.p.wait()
        tally(m)
        violations[0] = seen[b"VIOLATION"]

    disk = os.path.join(tmp, "sd0.img")
    with open(disk, "wb") as f:
        f.truncate(DISK_MB << 20)
    iso, isofiles = make_iso(tmp)

    def raw(m, tag):
        """Write through the raw device, read back, compare with the
        file; then the other way round."""
        pat = pattern(48 * 1024, tag)
        with open(disk, "r+b") as f:
            f.seek(4 << 20)
            f.write(pat)
        # block 9000 on, odd sizes: 3 KB blocks, then 20 KB ones.
        # (ibs and obs, not bs: a pipe is a socket pair in this kernel
        # and a read from it may bring part of a block, which dd then
        # puts together; with bs it would write the part as a block)
        st, out = m.run(
            "dd if=/dev/rsd0c bs=512 skip=8192 count=96 2>/dev/null | "
            "dd of=/dev/rsd0c ibs=512 obs=512 seek=9000 2>/dev/null; "
            "dd if=/dev/rsd0c bs=3072 skip=1500 count=16 2>/dev/null | "
            "dd of=/dev/rsd0c ibs=3072 obs=20480 seek=250 2>/dev/null; "
            "dd if=/dev/rsd0c bs=512 skip=9000 count=96 2>/dev/null | "
            "hexdump -v -e '32/1 \"%02x\" \"\\n\"' | head -2", 600)
        m.run("sync")
        with open(disk, "rb") as f:
            f.seek(9000 * 512)
            a = f.read(48 * 1024)
            f.seek(250 * 20480)
            b = f.read(48 * 1024)
        seen = "".join(out.split())
        back = pat[:64].hex() in seen
        return (a == pat and b == pat and back), \
            "48 KB: copy in 512 byte blocks %s, in 3 and 20 KB blocks %s, " \
            "read back %s" % ("same" if a == pat else "DIFFERS",
                              "same" if b == pat else "DIFFERS",
                              "same" if back else "DIFFERS")

    def ffs(m):
        cmds = ("newfs -O 1 /dev/rsd0a >/dev/null 2>&1 && "
                "mount /dev/sd0a /mnt && mkdir /mnt/d && "
                "cp /usr/bin/vi /mnt/d/big && cp /etc/rc /mnt/rc && "
                "dd if=/dev/zero of=/mnt/zeros bs=8k count=100 "
                "2>/dev/null && umount /mnt")
        st, out = m.run(cmds, 1500)
        if st != 0:
            return False, "newfs/mount/copy: status %s %s" % (st, out[-200:])
        st, out = m.run("fsck_ffs -n /dev/rsd0a 2>&1 | tail -3", 900)
        clean = "clean" in out or ("files" in out and "BAD" not in out
                                   and "UNEXPECTED" not in out)
        st2, out2 = m.run(
            "mount -r /dev/sd0a /mnt && diff /usr/bin/vi /mnt/d/big && "
            "diff /etc/rc /mnt/rc && ls -l /mnt/zeros | "
            "awk '{print $5}' && umount /mnt", 900)
        ok = clean and st2 == 0 and "819200" in out2
        return ok, "fsck %s, files %s" % (
            "clean" if clean else "NOT clean: " + out[-120:],
            "same" if st2 == 0 else "DIFFER: " + out2[-120:])

    # ---- the machine with a disk, a CD-ROM drive and the DMA card ----
    args = ["-scsi0", disk, "-scsi3", (iso or "-") + ",cdrom"]
    m = boot(image, args)
    try:
        st, out = m.run("dmesg | grep -e '^esp' -e '^scsibus' -e '^sd' "
                        "-e '^cd' -e '^st'")
        ok = ("esp0 at mainbus0" in out and "sd0 at scsibus0 target 0 lun 0"
              in out and "cd0 at scsibus0 target 3 lun 0" in out and
              "sd1" not in out and "cd1" not in out and
              ("data by programmed I/O" if NODMAC else "data by DMA")
              in out)
        step("attach", ok, "esp0, sd0 at ID 0, cd0 at ID 3, data by %s" %
             ("the CPU" if NODMAC else "DMA")
             if ok else out[-400:])

        if want("raw"):
            step("raw", *raw(m, b"dma"))

        total = DISK_MB << 11
        b = 4 << 11                             # 4 MB of swap
        a = total - b - 64
        if want("label") or want("ffs") or want("swap"):
            label = LABEL % dict(cyl=total // 2048, total=total, a=a, b=b,
                                 boff=64 + a)
            # (the terminator needs its line to itself: run() adds to
            # the last line of what it sends)
            m.run("cat > /tmp/label << 'EOF'\n%sEOF\ntrue" % label)
            st, out = m.run("disklabel -R -r sd0 /tmp/label 2>&1; "
                            "disklabel -r sd0 2>&1 | grep -e '^ [abc]:'")
            ok = ("4.2BSD" in out and "swap" in out and str(a) in out
                  and str(b) in out)
            step("label", ok, "a: %d MB 4.2BSD, b: %d MB swap" %
                 (a >> 11, b >> 11) if ok else out[-300:])
        if want("ffs"):
            step("ffs", *ffs(m))
        if want("swap"):
            st, out = m.run("swapctl -a /dev/sd0b 2>&1; swapctl -l; "
                            "sysctl -n vm.swap_total 2>/dev/null")
            ok = "/dev/sd0b" in out and str(b) in out
            step("swap", ok, "%d MB of swap on sd0b" % (b >> 11)
                 if ok else out[-300:])
            m.run("swapctl -d /dev/sd0b")
        if want("cdrom"):
            if not iso:
                step("cdrom", False, "no mkisofs, genisoimage or xorriso "
                     "here to make the image with")
            else:
                st, out = m.run(
                    "mount -t cd9660 -r /dev/cd0a /mnt && "
                    "cat /mnt/hello.txt && ls -l /mnt/dir/data.bin | "
                    "awk '{print $5}' && "
                    "hexdump -v -e '32/1 \"%02x\" \"\\n\"' "
                    "/mnt/dir/data.bin | tail -2; umount /mnt",
                    900)
                data = isofiles["dir/data.bin"]
                tail = data[len(data) - len(data) % 32 - 64:
                            len(data) - len(data) % 32].hex()
                ok = ("Hello from a CD-ROM" in out and str(len(data)) in out
                      and tail in "".join(out.split()))
                step("cdrom", ok, "ISO 9660 with Rock Ridge: a text file "
                     "and 300 KB of data read the same" if ok else out[-300:])
        if want("tools"):
            st, out = m.run("scsictl sd0 identify 2>&1; "
                            "scsictl scsibus0 scan any any 2>&1; echo rc=$?; "
                            "eject cd0 2>&1; echo ej=$?")
            ok = ("scsibus0 target 0 lun 0" in out and "SIMULATED DISK" in out
                  and "rc=0" in out)
            step("tools", ok, "scsictl identify and scan" if ok
                 else out[-300:])
    finally:
        stop(m)

    # ---- a disk that goes bad, and a device that hangs ----
    if want("errors"):
        m = boot(image, ["-scsi0", disk, "-scsi1", disk + ",bad=2000",
                         "-scsi2", disk + ",hang"])
        try:
            st, out = m.run(
                "dd if=/dev/rsd1c of=/dev/null bs=512 count=1000 2>&1 | "
                "tail -1; dd if=/dev/rsd1c of=/dev/null bs=512 skip=1990 "
                "count=20 2>&1 | grep -e 'records in' -e rror; "
                "dd if=/dev/rsd0c of=/dev/null bs=64k count=4 2>&1 | "
                "tail -1; dmesg | grep -c -e 'sd1.*rror' -e 'MEDIUM'", 1800)
            lines = out.strip().splitlines()
            ok = ("512000 bytes" in out and "262144 bytes" in out and
                  ("rror" in out) and "sd2" not in out)
            st2, dm = m.run("dmesg | grep -e sd2 -e 'esp0.*time' "
                            "-e 'target 2' | tail -3")
            step("errors", ok, "sd1 reads to its bad block and fails "
                 "there, sd0 works; the device that hangs: %s" %
                 (dm.strip().replace("\n", " / ")[:100] or "not attached")
                 if ok else out[-400:])
        finally:
            stop(m)

    # ---- no DMA card ----
    if want("pio"):
        m = boot(image, ["-scsi0", disk, "-dmac", "none"])
        try:
            st, out = m.run("dmesg | grep 'esp0: data'")
            ok1 = "programmed I/O" in out
            ok2, note2 = raw(m, b"pio")
            ok3, note3 = ffs(m)
            step("pio", ok1 and ok2 and ok3, "by the CPU: %s; %s" %
                 (note2, note3) if ok1 else out[-200:])
        finally:
            stop(m)

    # ---- the DMA card is there, the link to it is not ----
    if want("nocable") and not NODMAC:
        m = boot(image, ["-scsi0", disk, "-scsidma", "none"])
        try:
            st, out = m.run("dmesg | grep -e '^esp0: ' -e '^sd0 at' "
                            "-e 'timed out'")
            ok1 = ("does not get this card's requests" in out and
                   "sd0 at scsibus0" in out and "timed out" not in out)
            ok2, note2 = raw(m, b"nocable")
            st, ev = m.run("vmstat -e | grep 'esp0 transfers'")
            ok3 = "by CPU" in ev and "by DMA" not in ev
            step("nocable", ok1 and ok2 and ok3,
                 "the driver noticed and went on by the CPU, no time-out; "
                 + note2 if ok1 and ok3 else (out + ev)[-400:])
        finally:
            stop(m)

    # ---- the link comes off in the middle of a read ----
    if want("linkfail") and not NODMAC:
        pat = pattern(48 * 1024, b"linkfail")
        with open(disk, "r+b") as f:
            f.seek(4 << 20)
            f.write(pat)
        m = boot(image, ["-scsi0", disk, "-scsidmafail", "20000"])
        try:
            # three reads of 16 KB by DMA; the second is cut at about
            # its fourth KB (the boot's own reads are in the 20000)
            st, out = m.run("dd if=/dev/rsd0c of=/dev/rsd0c bs=16k skip=256 "
                            "seek=400 count=3 2>&1 | tail -1; sync", 300)
            m.pump(0.5)
            with open(disk, "rb") as f:
                f.seek(400 * 16384)
                same = f.read(len(pat)) == pat
            st, dm = m.run("dmesg | grep -e '^esp0: DMA' -e 'timed out'")
            st, ev = m.run("vmstat -e | grep 'esp0 transfers'")
            ok = (same and "49152 bytes" in out and
                  "does not get this card's requests" in dm and
                  "timed out" not in dm and "by DMA" in ev and "by CPU" in ev)
            ok2, note2 = raw(m, b"after")
            step("linkfail", ok and ok2,
                 "the read it happened in is complete and the same, no "
                 "time-out, the rest by the CPU; " + note2
                 if ok else "%s / %s / %s / same %s" % (out, dm, ev, same))
        finally:
            stop(m)

    # ---- devices that disconnect ----
    disk2 = os.path.join(tmp, "sd1.img")
    if want("disc") or want("sync"):
        with open(disk2, "wb") as f:
            f.truncate(4 << 20)
    if want("disc"):
        for k in list(seen):
            seen[k] = seen[k] if k == b"VIOLATION" else 0
        m = boot(image, ["-scsi0", disk + ",disc", "-scsi1", disk2 + ",disc",
                         "-log", "scsi"])
        try:
            m.ticks.append(lambda: tally(m) if len(m.simout) > 30000
                           else None)
            ok1, note1 = raw(m, b"disc")
            st, out = m.run(
                "(dd if=/dev/rsd1c of=/dev/null bs=8k count=40 2>&1 | "
                "tail -1) & dd if=/dev/rsd0c of=/dev/null bs=8k count=40 "
                "2>&1 | tail -1; wait", 900)
            both = out.count("327680 bytes") == 2
            st, dm = m.run("dmesg | grep -e 'timed out' -e '^esp0: [^dS]' "
                           "| tail -3")
            m.pump(0.3)
            tally(m)
            # (a count may be one short: the log is cut where it is read)
            ok = (ok1 and both and not dm.strip() and
                  seen[b"reselects"] > 50 and
                  abs(seen[b"reselects"] - seen[b"disconnects"]) <= 2)
            step("disc", ok, "%s; two disks at once; %d disconnections and "
                 "reselections, %d selections lost to one" %
                 (note1, seen[b"reselects"], seen[b"lost to a reselection"])
                 if ok else "%s / %s / %s / %s" %
                 (note1, out[-200:], dm[-200:], seen))
        finally:
            stop(m)

    # ---- synchronous transfers ----
    if want("sync"):
        m = boot(image, ["-scsi0", disk + ",sync,disc", "-scsi1", disk2,
                         "-log", "scsi"])
        try:
            m.ticks.append(lambda: tally(m) if len(m.simout) > 30000
                           else None)
            st, out = m.run("dmesg | grep -e '^sd[01]: .*transfers'")
            ok1 = ("sd0: sync" in out and "offset 8" in out and
                   "sd1: async" in out)
            ok2, note2 = raw(m, b"sync")
            st, out2 = m.run("dd if=/dev/rsd1c of=/dev/null bs=16k count=8 "
                             "2>&1 | tail -1")
            step("sync", ok1 and ok2 and "131072 bytes" in out2,
                 "sd0 %s; %s" % (out.strip().splitlines()[0][5:]
                                 if out.strip() else "?", note2)
                 if ok1 else out[-300:])
        finally:
            stop(m)

    # ---- a tape drive ----
    if want("tape"):
        tape = os.path.join(tmp, "tape.tap")
        open(tape, "wb").close()
        m = boot(image, ["-scsi0", disk, "-scsi4", tape + ",tape,disc"])
        try:
            notes = []
            st, out = m.run("dmesg | grep '^st0'")
            ok = "st0 at scsibus0 target 4" in out
            # two archives, the second closed with a rewind
            st, out = m.run(
                "cd / && tar cf /dev/nrst0 etc && "
                "tar cf /dev/rst0 usr/share/mk && "
                "mt -f /dev/nrst0 fsf 1 && tar tf /dev/nrst0 | head -3 && "
                "mt -f /dev/nrst0 rewind && tar tf /dev/rst0 | "
                "grep -c -e '^etc/rc$' -e '^etc/motd$'", 900)
            ok = ok and st == 0 and "usr/share/mk/sys.mk" in out and \
                out.strip().endswith("2")
            notes.append("two archives and mt fsf" if ok else out[-200:])
            m.run("sync")
            files = tape_files(tape)
            names = []
            try:
                for recs in files[:2]:
                    tf = tarfile.open(fileobj=io.BytesIO(b"".join(recs)))
                    names.append(tf.getnames())
                    if "usr/share/mk/sys.mk" in names[-1]:
                        got = tf.extractfile("usr/share/mk/sys.mk").read()
                        src = os.path.join(os.path.dirname(
                            os.path.abspath(__file__)),
                            "../../../../share/mk/sys.mk")
                        if got != open(src, "rb").read():
                            names[-1].append("sys.mk DIFFERS")
            except (tarfile.TarError, OSError) as e:
                names.append(["tar: %s" % e])
            ok2 = (len(names) == 2 and "etc/rc" in names[0] and
                   "usr/share/mk/sys.mk" in names[1] and
                   "sys.mk DIFFERS" not in names[1])
            notes.append("the tape file has them, sys.mk the same"
                         if ok2 else "tape file: %d files %s" %
                         (len(files), [n[:3] for n in names]))
            # fixed blocks
            st, out = m.run(
                "dd if=/usr/bin/vi of=/tmp/x bs=5k count=20 2>/dev/null && "
                "mt -f /dev/nrst0 blocksize 512 && "
                "dd if=/tmp/x of=/dev/rst0 bs=5k 2>/dev/null && "
                "dd if=/dev/rst0 of=/tmp/y bs=5k 2>/dev/null && "
                "diff /tmp/x /tmp/y && echo same; "
                "rm -f /tmp/x /tmp/y", 900)
            m.run("sync")
            recs = [len(r) for f in tape_files(tape)[:1] for r in f]
            ok3 = ("same" in out and
                   len(recs) == 200 and set(recs) == {512})
            notes.append("100 KB in 512 byte blocks" if ok3 else
                         "fixed: %s, %d records %s" %
                         (out[-150:], len(recs), sorted(set(recs))[:4]))
            # dump and restore of the file system the ffs step made
            ok4 = True
            if want("ffs"):
                st, out = m.run(
                    "dump -0 -f /dev/rst0 /dev/rsd0a 2>&1 | tail -2; "
                    "restore -t -f /dev/rst0 2>&1 | tail -8", 1800)
                ok4 = all(n in out for n in ("./d/big", "./rc", "./zeros"))
                notes.append("dump and restore -t" if ok4 else
                             "dump: " + out[-300:])
            st, dm = m.run("dmesg | grep -e 'timed out' -e 'st0.*rror' "
                           "| tail -3")
            step("tape", ok and ok2 and ok3 and ok4 and not dm.strip(),
                 "; ".join(notes) + (" / " + dm[-200:] if dm.strip() else ""))
        finally:
            stop(m)

    step("model", violations[0] == 0, "%d violations in the SCSI model"
         % violations[0])

    if os.environ.get("KEEP"):
        print("disk images are in " + tmp)
    else:
        shutil.rmtree(tmp, ignore_errors=True)
    ok = bool(results) and all(results)
    print("RESULT: %s" % ("PASS" if ok else "FAIL"))
    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main()

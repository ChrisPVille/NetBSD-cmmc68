#!/usr/bin/env python3
#
# mkmram.py -- build the NetBSD/cmmc68 MRAM image.
#
# MRAM (nonvolatile, PA 0x000000-0x7FFFFF) holds fixed slots, defined in
# sys/arch/cmmc68/include/cmmc68_mem.h (the single source of truth, parsed
# here):
#
#   MRAM_BOOT_OFF    4 KB boot header + bootloader (boot.bin)
#   MRAM_KERN_OFF    netbsd.bin (text/rodata run in place, .data image)
#   MRAM_INITRD_OFF  initrd.fs (static rescue root)
#   MRAM_ROOTFS_OFF  rootfs.fs (normal root)
#   MRAM_FREE_OFF    residual MRAM (given to UVM by the kernel)
#
# The header page records the size of every slot, so after rebuilding a
# single component download that slot's file plus the header page
# (mram-boot.bin); the other slots stay as they are in MRAM.
#
# Outputs (in --out):
#   cmmc68-mram.bin   whole image from MRAM offset 0 (first download, and
#                     what the simulator runs)
#   mram-boot.bin     header page          -> image base + MRAM_BOOT_OFF
#   mram-kernel.bin   kernel slot contents -> image base + MRAM_KERN_OFF
#   mram-initrd.bin   initrd slot contents -> image base + MRAM_INITRD_OFF
#   mram-rootfs.bin   rootfs slot contents -> image base + MRAM_ROOTFS_OFF
#
# The header is sealed as docs/bootloader_image_format.md in the hardware
# repository asks (header version 2): the body's offset (0x200, it
# follows the header) and size, magic, header version, a checksum of the
# body and a checksum of the header.  The monitor and the simulator
# refuse an image without them.  mram-boot.bin carries the checksum of the
# whole image as built here; written to MRAM next to slots from an earlier
# build, its header is still good (which is all that is checked when an
# image in memory is started) but the image checksum is not.
#
# Usage:
#   mkmram.py --boot boot.bin --kernel netbsd --kernel-bin netbsd.bin
#             [--initrd initrd.fs] [--rootfs rootfs.fs]
#             [--default-root rootfs|initrd|disk] [--single]
#             [--no-checksum] [--out DIR]
#

import argparse
import hashlib
import itertools
import os
import re
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
DEFAULT_HDR = os.path.join(HERE, "..", "include", "cmmc68_mem.h")

PAGE = 0x1000


def die(msg):
    sys.stderr.write("mkmram: %s\n" % msg)
    sys.exit(1)


def fletcher32(blob):
    """Sums of big-endian 16-bit words, both modulo 65535; even length."""
    words = struct.unpack(">%dH" % (len(blob) // 2), blob)
    a = sum(words) % 65535
    b = sum(itertools.accumulate(words)) % 65535
    return b << 16 | a


def parse_header(path):
    """Collect '#define NAME <integer literal>' lines."""
    defs = {}
    rx = re.compile(r"^\s*#\s*define\s+(\w+)\s+(0[xX][0-9a-fA-F]+|\d+)\b")
    with open(path) as f:
        for line in f:
            m = rx.match(line)
            if m:
                defs[m.group(1)] = int(m.group(2), 0)
    return defs


def elf_symbols(path, wanted):
    """Return {name: value} for the wanted symbols of an ELF32 file."""
    with open(path, "rb") as f:
        data = f.read()
    if data[:4] != b"\x7fELF":
        die("%s: not an ELF file" % path)
    if data[4] != 1:
        die("%s: not ELF32" % path)
    end = ">" if data[5] == 2 else "<"
    (e_shoff,) = struct.unpack_from(end + "I", data, 0x20)
    e_shentsize, e_shnum = struct.unpack_from(end + "HH", data, 0x2E)
    secs = []
    for i in range(e_shnum):
        off = e_shoff + i * e_shentsize
        secs.append(struct.unpack_from(end + "IIIIIIIIII", data, off))
    found = {}
    for sh in secs:
        sh_type, sh_offset, sh_size, sh_link, sh_entsize = \
            sh[1], sh[4], sh[5], sh[6], sh[9]
        if sh_type != 2:            # SHT_SYMTAB
            continue
        strtab = secs[sh_link]
        str_off = strtab[4]
        for j in range(sh_size // sh_entsize):
            st_name, st_value = struct.unpack_from(
                end + "II", data, sh_offset + j * sh_entsize)
            n_end = data.index(b"\0", str_off + st_name)
            name = data[str_off + st_name:n_end].decode()
            if name in wanted:
                found[name] = st_value
    return found


def rd(path):
    with open(path, "rb") as f:
        return f.read()


def be32(buf, off, val):
    struct.pack_into(">I", buf, off, val & 0xFFFFFFFF)


def main():
    ap = argparse.ArgumentParser(description="Build the NetBSD/cmmc68 MRAM image")
    ap.add_argument("--header", default=DEFAULT_HDR,
                    help="cmmc68_mem.h (default: %(default)s)")
    ap.add_argument("--boot", required=True, help="boot.bin")
    ap.add_argument("--kernel", required=True, help="netbsd (ELF)")
    ap.add_argument("--kernel-bin", required=True, help="netbsd.bin")
    ap.add_argument("--initrd", help="initrd.fs")
    ap.add_argument("--rootfs", help="rootfs.fs")
    ap.add_argument("--default-root", choices=("rootfs", "initrd", "disk"),
                    default="rootfs",
                    help="root used when no key is pressed at the boot "
                         "prompt (falls back to whichever is present)")
    ap.add_argument("--single", action="store_true",
                    help="boot single user by default")
    ap.add_argument("--no-seed", action="store_true",
                    help="leave the kernel's entropy seed empty "
                    "(two builds of the same kernel are then the same)")
    ap.add_argument("--no-checksum", action="store_true",
                    help="do not record checksums")
    ap.add_argument("--out", default=".", help="output directory")
    a = ap.parse_args()

    d = parse_header(a.header)
    need = ["MRAM_BOOT_OFF", "MRAM_BOOT_SIZE", "MRAM_KERN_OFF",
            "MRAM_KERN_SIZE", "MRAM_INITRD_OFF", "MRAM_INITRD_SIZE",
            "MRAM_ROOTFS_OFF", "MRAM_ROOTFS_SIZE", "MRAM_FREE_OFF",
            "CMMC68_MRAM_SIZE", "CMMC68_KERNBASE", "CMMC68_KVA_END",
            "CMMC68_KDATA_PA", "CMMC68_RAM_END", "CMMC68_KSTATIC_EXTRA",
            "CMMC68_CONS_BAUD",
            "CMMC68_BOOT_ROOT_INITRD", "CMMC68_BOOT_SINGLE",
            "CMMC68_MRAM_MAGIC", "BH_KERN_SIZE", "BH_RAMDISK_SIZE",
            "BH_BAUD", "BH_BODY_OFF", "BH_BODY_SIZE", "BH_MRAM_MAGIC", "BH_DATA_OFF", "BH_KERN_MEMSZ",
            "BH_INITRD_SIZE", "BH_ROOTFS_SIZE", "BH_FLAGS", "BH_KERN_SUM",
            "BH_INITRD_SUM", "BH_MAGIC", "BH_VERSION", "BH_BODY_SUM",
            "BH_HEADER_SUM", "CMMC68_BOOT_MAGIC", "CMMC68_BOOT_VERSION"]
    missing = [n for n in need if n not in d]
    if missing:
        die("%s: missing %s" % (a.header, ", ".join(missing)))

    # ---- Boot page ----
    boot = rd(a.boot)
    if len(boot) > d["MRAM_BOOT_SIZE"]:
        die("boot.bin is %d bytes, slot is %d" % (len(boot),
                                                  d["MRAM_BOOT_SIZE"]))
    hdr = bytearray(d["MRAM_BOOT_SIZE"])
    hdr[:len(boot)] = boot

    # ---- Kernel ----
    kbase = d["CMMC68_KERNBASE"]
    syms = elf_symbols(a.kernel, {"__data_start", "_end", "end", "_edata",
                                  "edata", "cmmc68_rndseed"})
    if "__data_start" not in syms:
        die("%s: no __data_start symbol" % a.kernel)
    kend = syms.get("_end", syms.get("end"))
    if kend is None:
        die("%s: no _end symbol" % a.kernel)
    data_off = syms["__data_start"] - kbase
    memsz = kend - kbase
    if data_off & (PAGE - 1):
        die("__data_start (0x%x) is not page aligned; check kern.ldscript"
            % syms["__data_start"])

    kbin = bytearray(rd(a.kernel_bin))
    ksize = len(kbin)
    if ksize < data_off:
        die("netbsd.bin (%d bytes) ends before .data (offset 0x%x)"
            % (ksize, data_off))
    edata = syms.get("_edata", syms.get("edata"))
    if edata is not None:
        # objcopy stops at the last section's contents; edata may be a
        # little further (alignment).  locore clears BSS from edata, so
        # the bootloader's .data copy must reach it: pad with zeros.
        gap = (edata - kbase) - ksize
        if gap < 0 or gap > PAGE:
            die("netbsd.bin is %d bytes but edata - KERNBASE is %d; "
                "was netbsd.bin made from this ELF?" % (ksize, edata - kbase))
        kbin += bytes(gap)
        ksize = len(kbin)
    # The entropy seed: 512 bytes from this machine's generator into
    # the kernel's cmmc68_rndseed (an rndsave_t: the bits it is worth,
    # the bytes, SHA-1 of both), new for every image.  The board has
    # nothing random of its own; see machdep.c.
    seeded = False
    if "cmmc68_rndseed" in syms and not a.no_seed:
        off = syms["cmmc68_rndseed"] - kbase
        if off < data_off or off + 536 > ksize:
            die("cmmc68_rndseed (0x%x) is not in the kernel's data"
                % syms["cmmc68_rndseed"])
        body = struct.pack(">I", 512 * 8) + os.urandom(512)
        kbin[off:off + 536] = body + hashlib.sha1(body).digest()
        seeded = True
    if ksize > d["MRAM_KERN_SIZE"]:
        die("netbsd.bin is %d bytes, kernel slot is %d"
            % (ksize, d["MRAM_KERN_SIZE"]))
    kstatic_end = kbase + ((memsz + PAGE - 1) & ~(PAGE - 1)) + \
        d["CMMC68_KSTATIC_EXTRA"]
    if kstatic_end > d["CMMC68_KVA_END"]:
        die("kernel static map ends at 0x%x, past KVA end" % kstatic_end)
    sram_need = kstatic_end - (kbase + data_off)
    if d["CMMC68_KDATA_PA"] + sram_need > d["CMMC68_RAM_END"]:
        die("kernel data/bss needs %d bytes of SRAM" % sram_need)

    # Pad to 16 bytes (the bootloader sums 16-byte blocks)
    kbin += bytes((-ksize) & 15)

    def sum32(blob):
        if a.no_checksum:
            return 0
        s = 0
        for (w,) in struct.iter_unpack(">I", blob):
            s += w
        return s & 0xFFFFFFFF

    ksum = sum32(kbin)

    # ---- Root images ----
    def load_fs(path, slot_size, label):
        if not path:
            return b""
        fs = rd(path)
        if len(fs) > slot_size:
            die("%s is %d bytes, slot is %d" % (label, len(fs), slot_size))
        # Pad to 16 bytes, like the kernel, for the bootloader's sum
        # (of the initrd)
        return fs + bytes((-len(fs)) & 15)

    initrd = load_fs(a.initrd, d["MRAM_INITRD_SIZE"], "initrd")
    rootfs = load_fs(a.rootfs, d["MRAM_ROOTFS_SIZE"], "rootfs")
    if not initrd and not rootfs:
        sys.stderr.write("mkmram: no root image: the root is the first "
                         "SCSI disk (sd0a)\n")

    flags = 0
    if a.default_root == "initrd":
        flags |= d["CMMC68_BOOT_ROOT_INITRD"]
    if a.default_root == "disk":
        flags |= d["CMMC68_BOOT_ROOT_DISK"]
    if a.single:
        flags |= d["CMMC68_BOOT_SINGLE"]

    # ---- Header descriptor ----
    be32(hdr, d["BH_KERN_SIZE"], ksize)
    be32(hdr, d["BH_RAMDISK_SIZE"], len(initrd))
    be32(hdr, d["BH_BAUD"], d["CMMC68_CONS_BAUD"])
    be32(hdr, d["BH_MRAM_MAGIC"], d["CMMC68_MRAM_MAGIC"])
    be32(hdr, d["BH_DATA_OFF"], data_off)
    be32(hdr, d["BH_KERN_MEMSZ"], memsz)
    be32(hdr, d["BH_INITRD_SIZE"], len(initrd))
    be32(hdr, d["BH_ROOTFS_SIZE"], len(rootfs))
    be32(hdr, d["BH_FLAGS"], flags)
    be32(hdr, d["BH_KERN_SUM"], ksum)
    isum = sum32(initrd)
    be32(hdr, d["BH_INITRD_SUM"], isum)

    # Whole image: up to the end of the last populated slot
    parts = [(d["MRAM_BOOT_OFF"], hdr), (d["MRAM_KERN_OFF"], kbin)]
    if initrd:
        parts.append((d["MRAM_INITRD_OFF"], initrd))
    if rootfs:
        parts.append((d["MRAM_ROOTFS_OFF"], rootfs))
    total = max(off + len(b) for off, b in parts)
    total += total & 1          # the checksums are over 16-bit words
    # The header says how long the image is: a loader that reads it
    # from a disk has nothing else to go by.
    be32(hdr, d["BH_BODY_OFF"], 0x200)      # directly behind the header
    be32(hdr, d["BH_BODY_SIZE"], total - 0x200)

    # ---- Seal: nothing in the image changes after this ----
    img = bytearray(total)
    for off, b in parts:
        img[off:off + len(b)] = b
    be32(hdr, d["BH_MAGIC"], d["CMMC68_BOOT_MAGIC"])
    be32(hdr, d["BH_VERSION"], d["CMMC68_BOOT_VERSION"] << 16)
    be32(hdr, d["BH_BODY_SUM"], fletcher32(bytes(img[0x200:])))
    be32(hdr, d["BH_HEADER_SUM"], fletcher32(bytes(hdr[:d["BH_HEADER_SUM"]])))
    img[d["MRAM_BOOT_OFF"]:d["MRAM_BOOT_OFF"] + len(hdr)] = hdr

    # ---- Write ----
    os.makedirs(a.out, exist_ok=True)

    def wr(name, blob):
        with open(os.path.join(a.out, name), "wb") as f:
            f.write(blob)

    wr("mram-boot.bin", hdr)
    wr("mram-kernel.bin", kbin)
    if initrd:
        wr("mram-initrd.bin", initrd)
    if rootfs:
        wr("mram-rootfs.bin", rootfs)

    wr("cmmc68-mram.bin", img)

    # ---- Report ----
    def slot(name, off, size, used):
        print("  %-8s @ +0x%06x  %8d / %8d bytes  (%3d%%)"
              % (name, off, used, size, 100 * used // size if size else 0))

    print("NetBSD/cmmc68 MRAM image (%s)" % os.path.join(a.out,
                                                          "cmmc68-mram.bin"))
    slot("boot", d["MRAM_BOOT_OFF"], d["MRAM_BOOT_SIZE"], len(boot))
    slot("kernel", d["MRAM_KERN_OFF"], d["MRAM_KERN_SIZE"], ksize)
    slot("initrd", d["MRAM_INITRD_OFF"], d["MRAM_INITRD_SIZE"], len(initrd))
    slot("rootfs", d["MRAM_ROOTFS_OFF"], d["MRAM_ROOTFS_SIZE"], len(rootfs))
    print("  free     @ +0x%06x  %8d bytes (to UVM if CMMC68_MRAM_FREE_TO_UVM)"
          % (d["MRAM_FREE_OFF"], d["CMMC68_MRAM_SIZE"] - d["MRAM_FREE_OFF"]))
    print("  kernel: text+rodata %d, .data image %d, memsz %d, "
          "SRAM %d, checksum 0x%08x"
          % (data_off, ksize - data_off, memsz, sram_need, ksum))
    print("  initrd: checksum 0x%08x" % isum)
    print("  default root: %s%s, console %d baud"
          % (a.default_root, ", single user" if a.single else "",
             d["CMMC68_CONS_BAUD"]))
    print("  entropy seed: %s" % ("new, 512 bytes" if seeded else "none"))
    print("  whole image: %d bytes, sealed" % total)


if __name__ == "__main__":
    main()

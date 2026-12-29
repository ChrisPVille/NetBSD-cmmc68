#!/usr/bin/env python3
#	$NetBSD$
#
# mkdisk.py -- a SCSI disk that NetBSD/cmmc68 boots from and lives on
#
#   mkdisk.py --image cmmc68-mram.bin --root root.fs --out disk.img
#             [--swap MB] [--size MB]
#
# --image is what mkmram.py made from a bootloader and a kernel and no
# root image (the CMMC68_DISK kernel); --root is the file system of
# distrib/cmmc68/disk.  The disk:
#
#   sector 0        the image's info block (its header), saying that
#                   the body is 64 KB further on: the monitor's "boot"
#                   finds it there, puts the body into MRAM and starts
#                   it (docs/bootloader_image_format.md in the
#                   hardware repository)
#   sector 2        the NetBSD disk label (<machine/disklabel.h>)
#   64 KB           the image's body: bootloader and kernel
#   2 MB        a   the root file system
#   behind it   b   swap (--swap, 32 MB)
#   behind it   e   the rest of a disk of --size MB, if any: not
#                   formatted (newfs /dev/rsd0e, and a line in
#                   /etc/fstab)
#               c   the whole disk
#
# The same machine also starts from this disk with the kernel already
# in MRAM (mkmram.py --default-root disk, or "d" at the bootloader's
# prompt): then only the partitions are used.
#
# No dependencies beyond the standard library.

import argparse
import itertools
import os
import struct
import sys

SECTOR = 512
BODY_AT = 0x10000               # the image's body on the disk
ROOT_AT = 0x200000              # partition a
BH_BODY_OFF, BH_BODY_SIZE, BH_MAGIC, BH_HEADER_SUM = 0x02C, 0x030, 0x1F0, 0x1FC
DISKMAGIC = 0x82564557
FS_UNUSED, FS_SWAP, FS_BSDFFS = 0, 1, 7
DTYPE_SCSI = 4


def die(msg):
    sys.exit('mkdisk.py: ' + msg)


def fletcher32(blob):
    words = struct.unpack('>%dH' % (len(blob) // 2), blob)
    a = sum(words) % 65535
    b = sum(itertools.accumulate(words)) % 65535
    return b << 16 | a


def disklabel(total, parts):
    """struct disklabel, big endian.  parts: 8 of (size, offset, fstype,
    fsize, frag) in sectors, or None."""
    spt, heads = 32, 64                 # what sd(4) makes up as well
    spc = spt * heads
    head = struct.pack('>IHH16s16s6I', DISKMAGIC, DTYPE_SCSI, 0,
                       b'SCSI disk', b'cmmc68', SECTOR, spt, heads,
                       total // spc, spc, total)
    head += struct.pack('>HHIHHHHIII', 0, 0, 0, 3600, 1, 0, 0, 0, 0, 0)
    head += struct.pack('>10I', *([0] * 10))
    tail = b''
    for p in parts:
        size, offset, fstype, fsize, frag = p or (0, 0, FS_UNUSED, 0, 0)
        tail += struct.pack('>IIIBBH', size, offset, fsize, fstype, frag, 0)

    def whole(cksum):
        return head + struct.pack('>IHHII', DISKMAGIC, cksum, len(parts),
                                  8192, 8192) + tail
    raw = whole(0)
    x = 0
    for (w,) in struct.iter_unpack('>H', raw):
        x ^= w
    return whole(x)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--image', required=True, help='cmmc68-mram.bin')
    ap.add_argument('--root', required=True, help='root.fs')
    ap.add_argument('--out', required=True)
    ap.add_argument('--swap', type=int, default=32, help='MB (32)')
    ap.add_argument('--size', type=int, default=0,
                    help='MB of the whole disk; the rest is partition e')
    a = ap.parse_args()

    image = open(a.image, 'rb').read()
    if len(image) < 0x200 or image[BH_MAGIC:BH_MAGIC + 4] != b'CMMC':
        die('%s is not a boot image' % a.image)
    header = bytearray(image[:0x200])
    body = image[struct.unpack_from('>I', header, BH_BODY_OFF)[0]:]
    if len(body) != struct.unpack_from('>I', header, BH_BODY_SIZE)[0]:
        die('%s: the body is not the size its header says' % a.image)
    if BODY_AT + len(body) > ROOT_AT:
        die('the image does not fit in front of the root (%d bytes of %d)'
            % (len(body), ROOT_AT - BODY_AT))
    struct.pack_into('>I', header, BH_BODY_OFF, BODY_AT)
    struct.pack_into('>I', header, BH_HEADER_SUM,
                     fletcher32(bytes(header[:BH_HEADER_SUM])))

    root = os.path.getsize(a.root)
    if root % SECTOR:
        die('%s is not a whole number of sectors' % a.root)
    swap_at = ROOT_AT + root
    end = swap_at + (a.swap << 20)
    total = max(end, a.size << 20)
    if a.size and (a.size << 20) < end:
        die('root and swap need %d MB' % ((end + 0xFFFFF) >> 20))
    s = lambda n: n // SECTOR
    parts = [None] * 8
    parts[0] = (s(root), s(ROOT_AT), FS_BSDFFS, 1024, 8)
    parts[1] = (s(a.swap << 20), s(swap_at), FS_SWAP, 0, 0)
    parts[2] = (s(total), 0, FS_UNUSED, 0, 0)
    if total > end:
        parts[4] = (s(total - end), s(end), FS_BSDFFS, 1024, 8)

    with open(a.out, 'wb') as f:
        f.truncate(total)
        f.write(header)
        f.seek(2 * SECTOR)
        f.write(disklabel(s(total), parts))
        f.seek(BODY_AT)
        f.write(body)
        f.seek(ROOT_AT)
        with open(a.root, 'rb') as r:
            while True:
                piece = r.read(1 << 20)
                if not piece:
                    break
                if piece.count(0) != len(piece):        # keep it sparse
                    f.write(piece)
                else:
                    f.seek(len(piece), 1)
    mb = lambda n: '%d MB' % (n >> 20)
    print('%s: %s; image at 64 KB (%d KB), a: root %s at 2 MB, b: swap %s%s'
          % (a.out, mb(total), len(body) >> 10, mb(root), mb(a.swap << 20),
             ', e: %s unformatted' % mb(total - end) if total > end else ''))


if __name__ == '__main__':
    main()

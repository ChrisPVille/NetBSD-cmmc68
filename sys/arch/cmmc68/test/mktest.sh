#!/bin/sh
#
# mktest.sh -- build a freestanding test as /sbin/init in a tiny FFS root
# and wrap it in an MRAM image with the given kernel.
#
#   mktest.sh <test.c> <kernel-build-dir> <outdir>
#
# <kernel-build-dir> must contain netbsd and netbsd.bin (objcopy -O binary)
# and lib/kern/libkern.a (for the 68010 multiply/divide helpers).
# Run the result with:  ./emu_run.py <outdir>/cmmc68-mram.bin 120 'init died=>'
#
set -e
[ $# -eq 3 ] || { echo "usage: $0 test.c kernel-build-dir outdir" >&2; exit 1; }
SRC=$1; KB=$(cd "$2" && pwd); OUT=$3
HERE=$(cd "$(dirname "$0")" && pwd)
TOP=$(cd "$HERE/../../../.." && pwd)
if [ -z "$TOOLDIR" ]; then
	for d in "$TOP"/obj/tooldir.*/bin; do
		[ -x "$d/m68010--netbsdelf-gcc" ] && TOOLDIR=$d
	done
fi
[ -n "$TOOLDIR" ] || { echo "no tooldir with m68010--netbsdelf-gcc" >&2; exit 1; }
T=$TOOLDIR/m68010--netbsdelf

mkdir -p "$OUT/root/sbin" "$OUT/root/dev"
$T-gcc -m68010 -Os -fno-pic -fno-pie -no-pie -ffreestanding -nostdlib \
    -static -fno-builtin -Wl,-Ttext-segment=0x1000 \
    -Wl,-z,max-page-size=0x1000 -Wl,-e,_start \
    -o "$OUT/root/sbin/init" "$SRC" "$KB/lib/kern/libkern.a"
rm -f "$OUT/test.fs"
"$TOOLDIR/nbmakefs" -t ffs -B be -s 256k -o density=8192 \
    -F "$HERE/spec" "$OUT/test.fs" "$OUT/root" >/dev/null
python3 "$HERE/../stand/mkmram.py" --boot "$HERE/../stand/boot/boot.bin" \
    --kernel "$KB/netbsd" --kernel-bin "$KB/netbsd.bin" \
    --rootfs "$OUT/test.fs" --out "$OUT"

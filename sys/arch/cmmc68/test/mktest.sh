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

DESTDIR=${DESTDIR:-$TOP/obj/destdir.cmmc68}
FP882=$HERE/../fp882

# libfp882, the MC68882 library, built into the output directory.
build_fp882() {
	[ -f "$OUT/fp882/libfp882.a" ] && return
	${MAKE:-make} -s -C "$FP882" CROSS="$T-" BUILD="$OUT/fp882" ||
	    { echo "libfp882 build failed" >&2; exit 1; }
}

mkdir -p "$OUT/root/sbin" "$OUT/root/dev"
# A test that includes fp882.h (fputest.c) gets the library, its
# self-test and libgcc (for the conversions the library leaves alone).
EXTRA=
if grep -q 'fp882/fp882\.h' "$SRC"; then
	build_fp882
	EXTRA="$FP882/test/selftest.c $OUT/fp882/libfp882.a $DESTDIR/usr/lib/libgcc.a"
fi
# kmemtest.c needs the address of something in the kernel's .data.
DEFS=
if grep -q KMEMTEST_DATA "$SRC"; then
	DEFS=-DKMEMTEST_DATA=0x$($T-nm "$KB/netbsd" |
	    awk '$3 == "cmmc68_boot_flags" { print $1 }')
fi
# Where the kernel's rodata starts: the lowest address of the image that
# /dev/kmem has (text is not mapped where data cycles go).
if grep -q KERN_RODATA "$SRC"; then
	DEFS="$DEFS -DKERN_RODATA=0x$($T-nm "$KB/netbsd" |
	    awk '$3 == "__rodata_start" { print $1 }')"
fi
# mmutest.c reads the pmap's count of TAS faults.
if grep -q MMUTEST_SOFTCNT "$SRC"; then
	DEFS=-DMMUTEST_SOFTCNT=0x$($T-nm "$KB/netbsd" |
	    awk '$3 == "pmap_soft_faults" { print $1 }')
fi
$T-gcc -m68010 -Os -fno-pic -fno-pie -no-pie -ffreestanding -nostdlib \
    -static -fno-builtin -Wl,-Ttext-segment=0x1000 \
    -Wl,-z,max-page-size=0x1000 -Wl,-e,_start $DEFS \
    -o "$OUT/root/sbin/init" "$SRC" $EXTRA "$KB/lib/kern/libkern.a"
# perftest.c runs its floating-point tests from /sbin/fptest: the same
# source with -DPERFTEST_FP, linked with libm and libgcc's soft-float
# routines (and the libc members libm uses) from the distribution build.
# They go before libkern, which then only fills in what they lack.
# /sbin/fptest882 is the same again with libfp882 ahead of them, so the
# arithmetic and the libm entry points it covers go to the MC68882.
if grep -q PERFTEST_FP "$SRC"; then
	LIBS=
	for l in libm.a libgcc.a libc.a libgcc.a; do
		[ -f "$DESTDIR/usr/lib/$l" ] ||
		    { echo "$DESTDIR/usr/lib/$l missing" >&2; exit 1; }
		LIBS="$LIBS $DESTDIR/usr/lib/$l"
	done
	$T-gcc -m68010 -Os -fno-pic -fno-pie -no-pie -ffreestanding -nostdlib \
	    -static -fno-builtin -Wl,-Ttext-segment=0x1000 \
	    -Wl,-z,max-page-size=0x1000 -Wl,-e,_start -DPERFTEST_FP \
	    -o "$OUT/root/sbin/fptest" "$SRC" $LIBS "$KB/lib/kern/libkern.a"
	build_fp882
	$T-gcc -m68010 -Os -fno-pic -fno-pie -no-pie -ffreestanding -nostdlib \
	    -static -fno-builtin -Wl,-Ttext-segment=0x1000 \
	    -Wl,-z,max-page-size=0x1000 -Wl,-e,_start \
	    -DPERFTEST_FP -DPERFTEST_FP882 \
	    -o "$OUT/root/sbin/fptest882" "$SRC" "$OUT/fp882/libfp882.a" \
	    $LIBS "$KB/lib/kern/libkern.a"
fi
rm -f "$OUT/test.fs"
"$TOOLDIR/nbmakefs" -t ffs -B be -s 512k -o density=8192 \
    -F "$HERE/spec" "$OUT/test.fs" "$OUT/root" >/dev/null
python3 "$HERE/../stand/mkmram.py" --boot "$HERE/../stand/boot/boot.bin" \
    --kernel "$KB/netbsd" --kernel-bin "$KB/netbsd.bin" \
    --rootfs "$OUT/test.fs" --out "$OUT"

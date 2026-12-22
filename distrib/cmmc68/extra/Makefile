#	$NetBSD$
#
# Programs for the cmmc68 root image whose sources are not in the
# NetBSD tree.  The sources are not in this repository either:
#
#	nbmake-cmmc68 obj
#	nbmake-cmmc68 fetch
#
# downloads them into this directory's object directory, checks them
# against the checksums in fetch.sh and unpacks them.  The root image
# (../rootfs) then includes the programs (list.extra); without the
# sources it is built without them.
#
#	lrz, lsz	X/Y/ZMODEM file transfer	(GPL 2)
#
# Each subdirectory has a makefile that builds from the unpacked
# sources, and where the program needs one, a config.h written for
# NetBSD in place of the one its configure script would make.

.include <bsd.own.mk>

fetch: .PHONY
	sh ${.CURDIR}/fetch.sh ${.OBJDIR}

.include <bsd.obj.mk>

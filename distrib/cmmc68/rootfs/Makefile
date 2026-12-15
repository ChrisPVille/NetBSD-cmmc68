#	$NetBSD$
#
# Operational rootfs — dynamically linked individual binaries.
# ~65 programs + 10 shared libraries + ld.elf_so.
# Requires shared library build (NOPIC removed, diet libc with MKLIBCMIN).

.include <bsd.own.mk>
.include "${NETBSDSRCDIR}/distrib/common/Makefile.distrib"

IMAGE=		rootfs.fs
IMAGESIZE=	5120k
MAKEFS_FLAGS+=	-f 128
WARNS=		1

LISTS=		${.CURDIR}/list
MTREECONF=	${.CURDIR}/mtree.cmmc68
IMAGEENDIAN=	be
MAKEDEVTARGETS=	ramdisk

IMAGEDEPENDS+=	dot.profile \
		${NETBSDSRCDIR}/etc/group \
		${.CURDIR}/master.passwd \
		${.CURDIR}/etc.rc \
		${.CURDIR}/gettytab \
		${NETBSDSRCDIR}/etc/etc.cmmc68/ttys \
		${.CURDIR}/motd

.include "${DISTRIBDIR}/common/Makefile.makedev"
.include "${DISTRIBDIR}/common/Makefile.image"

release::

.include <bsd.prog.mk>

#	$NetBSD$
#
# Operational rootfs: one static crunched binary (rootfsbin) with every
# program hard-linked to it, like the initrd.  The port has no shared
# libraries: 68010 PIC needs toolchain changes, and on this CPU ld.elf_so
# costs ~10x the exec time of a static binary.  One crunched binary still
# shares its text between all processes through the page cache.

.include <bsd.own.mk>
.include "${NETBSDSRCDIR}/distrib/common/Makefile.distrib"

IMAGE=		rootfs.fs
IMAGESIZE=	5120k
MAKEFS_FLAGS+=	-f 128
WARNS=		1
DBG=		-Os

CRUNCHBIN=	rootfsbin

# Link at VA 0x1000 (page 0 is the null guard); max-page-size matches the
# 4 KB MMU page.  See ../initrd/Makefile for the OBJCOPY_REMOVE_FLAGS reason.
CRUNCHGEN_FLAGS=	-V LDSTATIC=-static \
	-V DBG="${DBG}" -V NOMAN= -V NOLIBCSANITIZER= \
	-V NOSANITIZER= -V NOPIE= -V NOSSP= -V NOFORT= \
	-V LDFLAGS=-Wl,-Ttext-segment=0x1000,-z,max-page-size=0x1000
CRUNCHENV+=	OBJCOPY_REMOVE_FLAGS="-R .eh_frame_hdr -R .note -R .ident -R .comment -R .copyright -R .note.netbsd.mcmodel"
LISTS=		${.CURDIR}/list
# Programs from outside the NetBSD tree, when their sources have been
# fetched (see ../extra/Makefile).
EXTRAOBJ!=	cd ${.CURDIR}/../extra && ${PRINTOBJDIR}
.if exists(${EXTRAOBJ}/.fetched)
LISTS+=		${.CURDIR}/list.extra
.endif
# Local additions to the image (programs built outside the tree, data
# files): list.local, same format as list, not in the repository.
.if exists(${.CURDIR}/list.local)
LISTS+=		${.CURDIR}/list.local
.endif
MTREECONF=	${.CURDIR}/mtree.cmmc68
IMAGEENDIAN=	be
MAKEDEVTARGETS=	ramdisk

IMAGEDEPENDS+=	${CRUNCHBIN} \
		${.CURDIR}/../common/dot.profile \
		${NETBSDSRCDIR}/etc/group \
		${.CURDIR}/../common/master.passwd \
		${.CURDIR}/../common/etc.rc \
		${.CURDIR}/../common/rc.test \
		${.CURDIR}/../common/gettytab \
		${NETBSDSRCDIR}/etc/etc.cmmc68/ttys \
		${.CURDIR}/../common/motd \
		${.CURDIR}/../common/remote \
		${.CURDIR}/../common/ppp.options \
		${.CURDIR}/../common/floppytab

# libhack: small replacements for large libc pieces (and for jemalloc,
# which does not work on this machine).
HACKSRC=	${DISTRIBDIR}/utils/libhack
.include	"${HACKSRC}/Makefile.inc"
${CRUNCHBIN}:	libhack.o

# libmandoc is not installed: it comes from the object directory of a
# full build.
MANDOCLIBDIR!=	cd ${NETBSDSRCDIR}/external/bsd/mdocml/lib/libmandoc && ${PRINTOBJDIR}
PARSELISTENV+=	MANDOCLIBDIR=${MANDOCLIBDIR:Q}

# crunchgen asks each program's makefile for its objects, and passes
# MAKEFLAGS on.  mandoc's makefile runs a make of its own, which fails
# with a parallel build's job server flags (crunchgen does not pass the
# job server itself on), so crunchgen gets no flags.
TOOL_CRUNCHGEN:=	MAKEFLAGS= ${TOOL_CRUNCHGEN}

SMALLPROG=	0
CRUNCHGEN_FLAGS+=	-V USE_PAM=no -V USE_KERBEROS=no -V USE_SKEY=no \
	-V USE_YP=no -V MKIPSEC=no
.include "${DISTRIBDIR}/common/Makefile.crunch"
.include "${DISTRIBDIR}/common/Makefile.makedev"

# A second set of the device nodes in /etc/dev: /etc/rc copies it into
# the tmpfs that it mounts on /dev.
MTREECONF+=	etcdev.spec
CLEANFILES+=	etcdev.spec
etcdev.spec: ${MAKEDEVSPEC}
	${TOOL_SED} -e 's,^\./dev/,./etc/dev/,' ${MAKEDEVSPEC} > ${.TARGET}

# /etc/root.mtree: what /etc/rc.test checks the programs and data
# files against (type, size, link count, CRC).  Not in it: the
# directories whose contents are expected to change.  The programs are
# hard links to one file, and mtree would read it once for each, so
# only the first link to a file keeps its CRC.
ROOTMTREE=	${WORKDIR}/etc/root.mtree
IMAGEPREBUILD=	rm -f ${ROOTMTREE}; \
	( cd ${WORKDIR} && ${TOOL_MTREE} -c -k type,size,nlink,link,cksum \
	    -p . -X ${.CURDIR}/mtree.exclude ) | ${TOOL_MTREE} -C \
	    -k type,size,nlink,link,cksum | ${TOOL_AWK} ' \
	    $$2 != "type=file" { sub(/ nlink=[0-9]+/, "") } \
	    / nlink=[0-9]+/ && !/ nlink=1 / { \
		match($$0, / cksum=[0-9]+/); \
		if (seen[substr($$0, RSTART, RLENGTH)]++) \
			sub(/ cksum=[0-9]+/, "") } \
	    { print }' > ${ROOTMTREE}.tmp && \
	    mv ${ROOTMTREE}.tmp ${ROOTMTREE}

.include "${DISTRIBDIR}/common/Makefile.image"

release::

.include <bsd.prog.mk>

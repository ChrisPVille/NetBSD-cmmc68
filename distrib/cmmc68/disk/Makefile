#	$NetBSD$
#
# The root for a SCSI disk: as complete a NetBSD as this machine can
# run, where the MRAM root (../rootfs) is 87 programs in 5 MB.
#
#	nbmake-cmmc68 obj
#	nbmake-cmmc68			# root.fs and report.txt
#
# What goes in is what "build.sh distribution" installed (DESTDIR),
# chosen by the rules in "select"; mkroot.py applies them, leaves out
# the programs that cannot run in this machine's address space, and
# writes report.txt, the list of what is in and what is out, and why.
# On top of that:
#
#   - the programs of rebuild.sh, built again here without Kerberos and
#     TLS (a static login(1) with Kerberos is 4 MB; without, 400 KB);
#   - the programs from outside the tree (../extra), when their
#     sources have been fetched;
#   - etc/: the start-up scripts and configuration of this root.  The
#     stock /etc/rc and its 130 scripts in /etc/rc.d need a quarter of
#     an hour at 8 MHz.
#
# The disk image (label, boot image, root, swap) is made from root.fs
# and a kernel by sys/arch/cmmc68/stand/mkdisk.py.

.include <bsd.own.mk>
.include "${NETBSDSRCDIR}/distrib/common/Makefile.distrib"

ROOTSIZE?=	0		# bytes; 0: what is needed and FREE more
FREE?=		64		# MB of free space in the file system

MAKEDEVTARGETS=	disk
.include "${DISTRIBDIR}/common/Makefile.makedev"

# The programs built again here: rebuild.sh has the list.
rebuilt: .PHONY
	TOOLDIR=${TOOLDIR} MAKE=${MAKE:Q} ${HOST_SH} ${.CURDIR}/rebuild.sh \
	    ${NETBSDSRCDIR} ${.OBJDIR}/rb

EXTRAOBJ!=	cd ${.CURDIR}/../extra && ${PRINTOBJDIR}

root.fs: ${MAKEDEVSPEC} rebuilt .PHONY
	${HOST_SH} -c 'exec python3 ${.CURDIR}/mkroot.py \
	    --destdir ${DESTDIR} --src ${.CURDIR} --obj ${.OBJDIR} \
	    --devices ${MAKEDEVSPEC} --extra ${EXTRAOBJ} \
	    --rebuilt ${.OBJDIR}/rb \
	    --strip ${STRIP} --size ${TOOL_M68K_ELF_SIZE:U${SIZE}} \
	    --makefs "${TOOL_MAKEFS}" --free ${FREE} --rootsize ${ROOTSIZE} \
	    --memh ${NETBSDSRCDIR}/sys/arch/cmmc68/include/cmmc68_mem.h'

all realall: root.fs

CLEANDIRFILES+=	rb work
CLEANFILES+=	root.fs root.spec report.txt

.include <bsd.obj.mk>
.include <bsd.subdir.mk>

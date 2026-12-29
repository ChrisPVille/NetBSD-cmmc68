#	$NetBSD$
#
# dma-mbox-create: makes a user's mailbox for dma (set-user-ID root,
# for group mail to run)

.include "${.CURDIR}/../Makefile.extra"

PROG=	dma-mbox-create
BINDIR=	/usr/libexec
.PATH:	${EXTSRC}/dma
SRCS=	dma-mbox-create.c
CPPFLAGS+=	-I${EXTSRC}/dma -DDMA_VERSION=\"v0.14\" \
		-DLIBEXEC_PATH=\"/usr/libexec\" -DCONF_PATH=\"/etc/dma\" \
		-DHAVE_STRLCPY -DHAVE_GETPROGNAME \
		-DDMA_ROOT_USER=\"daemon\"

.include <bsd.prog.mk>

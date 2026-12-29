#	$NetBSD$
#
# dma: the DragonFly Mail Agent (BSD licence), version 0.14.  A mail
# transfer agent that is not a daemon: it takes a message from
# sendmail(8)'s command line, delivers it to a local mailbox or to the
# recipient's mail exchanger, and keeps it in /var/spool/dma to try
# again if that fails ("dma -q", from cron).

.include "${.CURDIR}/../Makefile.extra"

PROG=	dma
BINDIR=	/usr/libexec
.PATH:	${EXTSRC}/dma
SRCS=	aliases_parse.y aliases_scan.l base64.c conf.c crypto.c dma.c \
	dns.c local.c mail.c net.c spool.c util.c dfcompat.c
YHEADER=	1
CPPFLAGS+=	-I. -I${EXTSRC}/dma -include ${EXTSRC}/dma/dfcompat.h -DDMA_VERSION=\"v0.14\" \
		-DLIBEXEC_PATH=\"/usr/libexec\" -DCONF_PATH=\"/etc/dma\" \
		-DHAVE_STRLCPY -DHAVE_GETPROGNAME \
		-DDMA_ROOT_USER=\"daemon\"
LDADD+=		-lssl -lcrypto -lcrypt -lpthread
DPADD+=		${LIBSSL} ${LIBCRYPTO} ${LIBCRYPT} ${LIBPTHREAD}

.include <bsd.prog.mk>

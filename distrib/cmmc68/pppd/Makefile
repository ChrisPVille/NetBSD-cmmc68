#	$NetBSD$
#
# pppd for the cmmc68 root image.  The sources are those of
# external/bsd/ppp; config.h here turns off everything that needs
# OpenSSL (MS-CHAP, MPPE, EAP-TLS, PEAP), libpcap (packet filters),
# plugins, multilink and callback.  That leaves PAP, CHAP-MD5 and
# EAP-MD5, which is what a serial link to a dial-in server uses.

.include <bsd.own.mk>

DIST=	${NETBSDSRCDIR}/external/bsd/ppp/dist
PPPDDIR=${DIST}/pppd
.PATH:	${PPPDDIR} ${NETBSDSRCDIR}/external/bsd/ppp/usr.sbin/pppd

PROG=	pppd
BINDIR=	/usr/sbin
NOMAN=	# defined
WARNS=	1

SRCS=	auth.c ccp.c chap-md5.c chap.c crypto.c demand.c eap.c ecp.c \
	event-handler.c fsm.c ipcp.c lcp.c magic.c main.c options.c \
	ppp-md5.c session.c sys-bsd.c tty.c upap.c utils.c

# This directory first: its config.h and pppdconf.h replace the ones
# in external/bsd/ppp/include.
CPPFLAGS+= -I${.CURDIR} -DHAVE_CONFIG_H -DSUPPORT_UTMP -DSUPPORT_UTMPX
CPPFLAGS+= -I${PPPDDIR} -I${DIST}/include -DSYSCONFDIR=\"/etc\"
CPPFLAGS+= -DPPPD_PLUGIN_DIR=\"/usr/libexec/ppp\"
COPTS+=	-fno-strict-aliasing -Wno-deprecated-declarations
# Without OpenSSL and multilink the sources have unused variables and
# stubs without prototypes: warnings, not errors.
NOGCCERROR=	yes

LDADD+=	-lcrypt -lutil
DPADD+=	${LIBCRYPT} ${LIBUTIL}

.include <bsd.prog.mk>

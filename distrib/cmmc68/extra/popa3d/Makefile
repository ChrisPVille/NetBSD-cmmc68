#	$NetBSD$
#
# popa3d: a POP3 server for mailboxes in /var/mail (Solar Designer,
# version 1.0.3; its licence lets it be used and changed freely).
# Started by inetd.
#
# Its settings are #defines in params.h, so the sources are copied
# here and that file is changed: passwords are those of
# master.passwd (it is BSD), and it gives up its rights to the user
# "nobody" (it has no user of its own here) while nobody is logged in.

.include "${.CURDIR}/../Makefile.extra"

PROG=	popa3d
BINDIR=	/usr/libexec
SRCS=	version.c startup.c standalone.c virtual.c auth_passwd.c \
	auth_shadow.c auth_pam.c pop_root.c pop_auth.c pop_trans.c \
	protocol.c database.c mailbox.c misc.c md5.c
CPPFLAGS+=	-I.
LDADD+=		-lcrypt
DPADD+=		${LIBCRYPT}

${SRCS}: .copied
.copied:
	cp ${EXTSRC}/popa3d/*.[ch] ${EXTSRC}/popa3d/md5/md5.[ch] .
	mkdir -p md5 && cp ${EXTSRC}/popa3d/md5/md5.h md5/
	${TOOL_SED} -e '/define AUTH_PASSWD/s/0$$/1/' \
	    -e '/define AUTH_SHADOW/s/1$$/0/' \
	    -e '/define POP_USER/s/POP_SERVER$$/"nobody"/' \
	    ${EXTSRC}/popa3d/params.h > params.h
	touch ${.TARGET}
CLEANFILES+=	.copied *.h

.include <bsd.prog.mk>

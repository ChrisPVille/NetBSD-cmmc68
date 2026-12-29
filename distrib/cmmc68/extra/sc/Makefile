#	$NetBSD$
#
# sc: the spreadsheet calculator (public domain), version 7.16

.include "${.CURDIR}/../Makefile.extra"

PROG=	sc
.PATH:	${EXTSRC}/sc
SRCS=	abbrev.c cmds.c color.c crypt.c format.c frame.c gram.y help.c \
	interp.c lex.c pipe.c range.c sc.c screen.c sort.c version.c \
	vi.c vmtbl.c xmalloc.c
YHEADER=	1
CPPFLAGS+=	-I. -I${EXTSRC}/sc -include ${.CURDIR}/compat.h -DSYSV3 -DSIGVOID -DREGCOMP -DDOBACKUPS \
		-DDFLT_PAGER=\"less\" -DHISTORY_FILE=\"~/.sc_history\" \
		-DSAVENAME=\"SC.SAVE\" -DLIBDIR=\"/usr/share/sc\"
COPTS+=		-fcommon -std=gnu89
LDADD+=		-lcurses -lterminfo -lm
DPADD+=		${LIBCURSES} ${LIBTERMINFO} ${LIBM}

# The sources name the parser's header by yacc's name for it, and want
# two lists of the grammar's reserved words.
DPSRCS+=	y.tab.h experres.h statres.h
CLEANFILES+=	y.tab.h experres.h statres.h sc.1
y.tab.h: gram.h
	cp gram.h ${.TARGET}
experres.h: gram.y eres.sed
	${TOOL_SED} -f ${EXTSRC}/sc/eres.sed < ${EXTSRC}/sc/gram.y > ${.TARGET}
statres.h: gram.y sres.sed
	${TOOL_SED} -f ${EXTSRC}/sc/sres.sed < ${EXTSRC}/sc/gram.y > ${.TARGET}

# The manual, as the program's own makefile makes it
sc.1: sc.doc torev
	name=sc NAME=SC LIBDIR=/usr/share/sc ${HOST_SH} ${EXTSRC}/sc/torev \
	    ${EXTSRC}/sc/sc.doc > ${.TARGET}

.include <bsd.prog.mk>

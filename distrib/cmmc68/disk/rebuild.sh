#!/bin/sh
#	$NetBSD$
#
# rebuild.sh <source tree> <directory>
#
# Builds some programs of the tree again for the disk root, with other
# options than "build.sh distribution" used: without Kerberos, PAM and
# S/Key everywhere, and what the last column says.  A program is built
# in <directory>/<name>, from the tree's own makefile, against the
# libraries of DESTDIR; <directory>/install lists what goes where, for
# mkroot.py.
#
# Why: every program is static, so one that can use Kerberos has all
# of Kerberos and OpenSSL in it.  login(1) is 4.1 MB that way and
# 0.4 MB this way, and nothing here has a KDC to ask.
#
# The programs from outside the tree (../extra) are built here in the
# same way, each when its sources have been fetched.
#
# name		source directory	program		installed as		mode:owner:group	more variables
LIST='
libtelnet	lib/libtelnet		libtelnet.a	-			-	-
login		usr.bin/login		login		usr/bin/login		4555:root:wheel	-
su		usr.bin/su		su		usr/bin/su		4555:root:wheel	-
passwd		usr.bin/passwd		passwd		usr/bin/passwd		4555:root:wheel	-
telnet		usr.bin/telnet		telnet		usr/bin/telnet		-	LIBTELNETDIR=@/libtelnet
telnetd		libexec/telnetd		telnetd		usr/libexec/telnetd	-	LIBTELNETDIR=@/libtelnet
syslogd		usr.sbin/syslogd	syslogd		usr/sbin/syslogd	-	DBG=-O2__-DDISABLE_TLS__-DDISABLE_SIGN
httpd		libexec/httpd		bozohttpd	usr/libexec/bozohttpd	-	DBG=-O2__-DNO_SSL_SUPPORT__-DNO_LUA_SUPPORT
tmux		external/bsd/tmux/usr.bin/tmux	tmux	usr/bin/tmux		-	DBG=-O2__-DTMUX_NO_UTF8_LOCALE
smtpd		distrib/cmmc68/smtpd	smtpd		usr/libexec/smtpd	-	-
lrz		distrib/cmmc68/extra/lrz	lrz	usr/bin/lrz		-	-
lsz		distrib/cmmc68/extra/lsz	lsz	usr/bin/lsz		-	-
sc		distrib/cmmc68/extra/sc	sc		usr/bin/sc		-	-
sc.1		distrib/cmmc68/extra/sc	sc.1		usr/share/man/man1/sc.1	0444:root:wheel	-
dma		distrib/cmmc68/extra/dma	dma	usr/libexec/dma		2555:root:mail	-
dma-mbox-create	distrib/cmmc68/extra/dma-mbox-create	dma-mbox-create	usr/libexec/dma-mbox-create	4554:root:mail	-
popa3d		distrib/cmmc68/extra/popa3d	popa3d	usr/libexec/popa3d	-	-
'
set -e
src=$1
dir=$2
mkdir -p "$dir"
: > "$dir/install.tmp"
extra=$(cd "$src/distrib/cmmc68/extra" && $MAKE -V .OBJDIR)
echo "$LIST" | while read name sub prog dest mode vars; do
	case "$name" in ''|'#'*) continue;; esac
	case "$sub" in
	distrib/cmmc68/extra/*)
		# its sources: lrz and lsz are both lrzsz
		pkg=${sub##*/}
		case "$pkg" in lrz|lsz) pkg=lrzsz;; dma-mbox-create) pkg=dma;; esac
		[ -d "$extra/$pkg" ] || continue;;
	esac
	mkdir -p "$dir/$name"
	[ "$vars" = - ] && vars=
	vars=$(echo "$vars" | sed -e "s,@,$dir,g" -e 's,__, ,g')
	printf '.PATH: %s\n.CURDIR:= %s\n.include "${.CURDIR}/Makefile"\n' \
	    "$src/$sub" "$src/$sub" > "$dir/$name/Makefile.rb"
	if ! ( cd "$dir/$name" && $MAKE -f Makefile.rb NOMAN= MKKERBEROS=no \
	    USE_KERBEROS=no USE_PAM=no USE_SKEY=no USE_YP=no MKDEBUG=no \
	    ${vars:+"$vars"} "$prog" ) > "$dir/$name.log" 2>&1; then
		echo "rebuild.sh: $name failed:" >&2
		grep -v "^/usr/tools/bin/.*gcc \|^\*\*\* Failed command" "$dir/$name.log" | tail -15 >&2
		exit 1
	fi
	[ "$mode" = - ] && mode=0555:root:wheel
	[ "$dest" = - ] || echo "$dir/$name/$prog $dest $mode" | tr : ' ' >> "$dir/install.tmp"
done
mv "$dir/install.tmp" "$dir/install"

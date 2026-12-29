/*	$NetBSD$	*/

/*
 * smtpd: take mail from the network and hand it to sendmail(8).
 *
 * The machine's mail transfer agent (dma, see ../extra/dma) sends mail
 * and delivers it to local mailboxes, but does not listen: this is the
 * part that does.  inetd(8) starts one for each caller, as "nobody",
 * with the connection as standard input and output:
 *
 *	smtp stream tcp nowait nobody /usr/libexec/smtpd smtpd
 *
 * What it accepts:
 *
 * - mail to a user or an alias (/etc/mail/aliases) of this machine:
 *   an address without a domain, or with the host name, "localhost",
 *   or a name in /etc/mail/local-host-names (one a line);
 * - mail to anywhere, from this machine itself (127.0.0.1) and from
 *   callers whose address begins with a line of /etc/mail/relay-from
 *   ("192.168.1." is that network).  Nobody else relays through it.
 *
 * Each accepted message is piped to "sendmail -f sender recipients",
 * whose exit status is the answer to the caller.  No TLS and no
 * authentication: for a private network, as the machine is.
 */

#include <sys/param.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/wait.h>

#include <netinet/in.h>
#include <arpa/inet.h>

#include <ctype.h>
#include <err.h>
#include <limits.h>
#include <pwd.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <syslog.h>
#include <time.h>
#include <unistd.h>

#define	SENDMAIL	"/usr/sbin/sendmail"
#define	ALIASES		"/etc/mail/aliases"
#define	LOCALNAMES	"/etc/mail/local-host-names"
#define	RELAYFROM	"/etc/mail/relay-from"
#define	TIMEOUT		300		/* seconds for the caller to speak */
#define	MAXRCPT		50
#define	MAXSIZE		(4L * 1024 * 1024)
#define	LINE		1002		/* RFC 5321: 1000 with the CR LF */

static char host[MAXHOSTNAMELEN + 1];
static char peer[INET_ADDRSTRLEN] = "local";
static char helo[256] = "unknown";
static char sender[256];
static char *rcpt[MAXRCPT];
static int nrcpt, have_sender, may_relay;

static void
reply(const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	vprintf(fmt, ap);
	va_end(ap);
	fputs("\r\n", stdout);
	fflush(stdout);
}

static void
timeout(int sig)
{
	static const char msg[] = "421 timeout\r\n";

	(void)sig;
	(void)write(STDOUT_FILENO, msg, sizeof(msg) - 1);
	_exit(1);
}

/* A line without its CR LF; NULL at the end of the connection */
static char *
getline_crlf(char *buf, size_t size, int *toolong)
{
	size_t n;

	alarm(TIMEOUT);
	if (fgets(buf, (int)size, stdin) == NULL)
		return NULL;
	alarm(0);
	n = strlen(buf);
	*toolong = n > 0 && buf[n - 1] != '\n';
	if (*toolong) {
		int c;

		while ((c = getchar()) != EOF && c != '\n')
			continue;
	}
	while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r'))
		buf[--n] = '\0';
	return buf;
}

/* Is word a line of the file?  With prefix, does word begin with one? */
static int
in_file(const char *path, const char *word, int prefix, int upto)
{
	char line[256];
	FILE *fp;
	int found = 0;

	if ((fp = fopen(path, "r")) == NULL)
		return 0;
	while (!found && fgets(line, sizeof(line), fp) != NULL) {
		char *p = line + strspn(line, " \t");
		size_t n = strcspn(p, upto ? ":# \t\r\n" : "# \t\r\n");

		if (n == 0)
			continue;
		p[n] = '\0';
		found = prefix ? strncmp(word, p, n) == 0 :
		    strcasecmp(word, p) == 0;
	}
	fclose(fp);
	return found;
}

/* The address between < and >, or the first word; NULL if there is none */
static char *
address(char *arg)
{
	char *p, *q;

	if ((p = strchr(arg, '<')) != NULL) {
		if ((q = strchr(++p, '>')) == NULL)
			return NULL;
		*q = '\0';
	} else {
		p = arg + strspn(arg, " \t");
		p[strcspn(p, " \t")] = '\0';
	}
	/* a source route: @a,@b:user@host */
	if (*p == '@' && (q = strchr(p, ':')) != NULL)
		p = q + 1;
	for (q = p; *q != '\0'; q++)
		if (!isprint((unsigned char)*q) || isspace((unsigned char)*q) ||
		    strchr("<>()[]\\,;:\"|`$&'", *q) != NULL)
			return NULL;
	return strlen(p) < sizeof(sender) ? p : NULL;
}

static int
is_local_domain(const char *domain)
{
	const char *dot = strchr(host, '.');

	return strcasecmp(domain, host) == 0 ||
	    strcasecmp(domain, "localhost") == 0 ||
	    (dot != NULL && strncasecmp(domain, host, dot - host) == 0 &&
	    domain[dot - host] == '\0') ||
	    in_file(LOCALNAMES, domain, 0, 0);
}

/* 0: accepted, with *addr what to give sendmail; else the reply's code */
static int
check_rcpt(char *addr)
{
	char *at = strrchr(addr, '@');

	if (*addr == '\0' || *addr == '-')
		return 553;
	if (at != NULL && !is_local_domain(at + 1))
		return may_relay ? 0 : 551;
	if (at != NULL)
		*at = '\0';
	if (*addr == '\0')
		return 553;
	if (getpwnam(addr) != NULL || in_file(ALIASES, addr, 0, 1) ||
	    strcasecmp(addr, "postmaster") == 0)
		return 0;
	return 550;
}

static void
reset(void)
{
	while (nrcpt > 0)
		free(rcpt[--nrcpt]);
	have_sender = 0;
}

/* The message, to sendmail; what to answer */
static void
data(void)
{
	char line[LINE], date[64];
	const char *argv[MAXRCPT + 6];
	int p[2], status, i, n = 0, toolong, lost = 0;
	long size = 0;
	time_t now = time(NULL);
	FILE *out;
	pid_t pid;

	argv[n++] = "sendmail";
	argv[n++] = "-f";
	argv[n++] = sender;
	argv[n++] = "--";
	for (i = 0; i < nrcpt; i++)
		argv[n++] = rcpt[i];
	argv[n] = NULL;

	signal(SIGPIPE, SIG_IGN);
	if (pipe(p) == -1 || (pid = fork()) == -1) {
		syslog(LOG_ERR, "pipe, fork: %m");
		reply("451 no resources, try later");
		return;
	}
	if (pid == 0) {
		dup2(p[0], STDIN_FILENO);
		close(p[0]);
		close(p[1]);
		close(STDOUT_FILENO);
		execv(SENDMAIL, __UNCONST(argv));
		_exit(127);
	}
	close(p[0]);
	out = fdopen(p[1], "w");
	reply("354 go ahead, end with a dot on a line of its own");

	strftime(date, sizeof(date), "%a, %d %b %Y %H:%M:%S %z",
	    localtime(&now));
	fprintf(out, "Received: from %s ([%s])\n\tby %s (smtpd); %s\n",
	    helo, peer, host, date);
	for (;;) {
		char *l = getline_crlf(line, sizeof(line), &toolong);

		if (l == NULL) {		/* gone in the middle */
			kill(pid, SIGKILL);
			fclose(out);
			waitpid(pid, &status, 0);
			exit(1);
		}
		if (l[0] == '.' && l[1] == '\0' && !toolong)
			break;
		if (l[0] == '.')
			l++;
		size += (long)strlen(l) + 1;
		if (size > MAXSIZE)
			lost = 1;
		else if (fputs(l, out) == EOF ||
		    (!toolong && putc('\n', out) == EOF))
			lost = 2;
	}
	if (lost)
		kill(pid, SIGKILL);
	if (fclose(out) == EOF && !lost)
		lost = 2;
	if (waitpid(pid, &status, 0) == -1)
		status = -1;
	if (lost == 1)
		reply("552 message too large (%ld bytes at most)", MAXSIZE);
	else if (lost || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
		syslog(LOG_ERR, "sendmail failed (status %#x) from %s",
		    status, peer);
		reply("451 could not take the message, try later");
	} else {
		syslog(LOG_INFO, "from <%s> at %s, %d recipient%s, %ld bytes",
		    sender, peer, nrcpt, nrcpt == 1 ? "" : "s", size);
		reply("250 accepted");
	}
	reset();
}

int
main(void)
{
	struct sockaddr_in sin;
	socklen_t len = sizeof(sin);
	char line[LINE], *arg, *a;
	int toolong, bad = 0;

	openlog("smtpd", LOG_PID, LOG_MAIL);
	signal(SIGALRM, timeout);
	if (gethostname(host, sizeof(host) - 1) == -1 || host[0] == '\0')
		strlcpy(host, "localhost", sizeof(host));
	if (getpeername(STDIN_FILENO, (struct sockaddr *)&sin, &len) == 0 &&
	    sin.sin_family == AF_INET)
		inet_ntop(AF_INET, &sin.sin_addr, peer, sizeof(peer));
	may_relay = strcmp(peer, "local") == 0 ||
	    strncmp(peer, "127.", 4) == 0 || in_file(RELAYFROM, peer, 1, 0);

	reply("220 %s SMTP", host);
	while (getline_crlf(line, sizeof(line), &toolong) != NULL) {
		if (toolong) {
			reply("500 line too long");
			continue;
		}
		arg = line + strcspn(line, " \t");
		if (*arg != '\0')
			*arg++ = '\0';
		if (strcasecmp(line, "HELO") == 0 ||
		    strcasecmp(line, "EHLO") == 0) {
			arg += strspn(arg, " \t");
			arg[strcspn(arg, " \t")] = '\0';
			for (a = arg; *a != '\0'; a++)
				if (!isalnum((unsigned char)*a) &&
				    strchr(".-[]:", *a) == NULL)
					*a = '?';
			strlcpy(helo, *arg != '\0' ? arg : "unknown",
			    sizeof(helo));
			reset();
			if (toupper((unsigned char)line[0]) == 'E')
				reply("250-%s\r\n250-8BITMIME\r\n250 SIZE %ld",
				    host, MAXSIZE);
			else
				reply("250 %s", host);
		} else if (strcasecmp(line, "MAIL") == 0) {
			if (strncasecmp(arg, "FROM:", 5) != 0 ||
			    (a = address(arg + 5)) == NULL) {
				reply("501 MAIL FROM:<address>");
				bad++;
			} else if (have_sender)
				reply("503 one sender a message");
			else {
				strlcpy(sender, a, sizeof(sender));
				have_sender = 1;
				reply("250 ok");
			}
		} else if (strcasecmp(line, "RCPT") == 0) {
			int code;

			if (!have_sender)
				reply("503 MAIL first");
			else if (strncasecmp(arg, "TO:", 3) != 0 ||
			    (a = address(arg + 3)) == NULL) {
				reply("501 RCPT TO:<address>");
				bad++;
			} else if (nrcpt == MAXRCPT)
				reply("452 too many recipients");
			else if ((code = check_rcpt(a)) != 0) {
				syslog(LOG_INFO, "refused <%s> from %s (%d)",
				    a, peer, code);
				reply(code == 551 ? "551 no relaying" :
				    code == 550 ? "550 no such user here" :
				    "553 bad address");
				bad++;
			} else if ((rcpt[nrcpt] = strdup(a)) == NULL)
				reply("452 no memory");
			else {
				nrcpt++;
				reply("250 ok");
			}
		} else if (strcasecmp(line, "DATA") == 0) {
			if (nrcpt == 0)
				reply("503 no recipients");
			else
				data();
		} else if (strcasecmp(line, "RSET") == 0) {
			reset();
			reply("250 ok");
		} else if (strcasecmp(line, "NOOP") == 0)
			reply("250 ok");
		else if (strcasecmp(line, "VRFY") == 0)
			reply("252 send some mail and see");
		else if (strcasecmp(line, "QUIT") == 0) {
			reply("221 %s closing", host);
			return 0;
		} else {
			reply("500 unknown command");
			bad++;
		}
		if (bad > 20) {
			reply("421 too many errors");
			return 1;
		}
	}
	return 0;
}

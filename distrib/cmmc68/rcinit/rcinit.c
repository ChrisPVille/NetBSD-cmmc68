/*	$NetBSD$	*/

/*
 * rcinit: the boot-time setup of the cmmc68 root images, called by
 * /etc/rc.
 *
 * This was ten lines of shell.  At 8 MHz every program the shell
 * starts costs 0.6 to 0.8 s, and "cp -Rp /etc/dev /dev" took 3.5 s, so
 * the script needed 8.7 s for what this does in 3.7 s (see
 * sys/arch/cmmc68/test/PERFORMANCE.md, "Boot time").
 *
 * The root image is in MRAM and mounted read-only.  Everything that
 * must be writable is on tmpfs (anonymous memory, lost at reboot):
 *
 *   /tmp, /var	scratch space; the sizes are caps, not reservations
 *   /dev	so that device nodes can change owner and mode: login(1)
 *		gives the terminal to the user, and anything that takes
 *		a pty has to re-own it.  The nodes are made from /etc/dev,
 *		a second set the image build makes from the same list,
 *		because the image's own /dev cannot be reached once it
 *		is covered.  rc and init keep the console they have open.
 *
 * Each step is named on the console as it starts, on the line that rc
 * began, because a whole boot has to fit a 24 line terminal.
 *
 * Exit status: 0, 1 if a mount failed, or 2 on a test boot ("t" at
 * the bootloader's prompt, sysctl machdep.selftest), for which rc then
 * runs /etc/rc.test.  Asking here saves rc a program.
 */

#include <sys/param.h>
#include <sys/mount.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/sysctl.h>

#include <fs/tmpfs/tmpfs_args.h>

#include <dirent.h>
#include <err.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int failed;

static void
step(const char *name)
{

	(void)write(STDOUT_FILENO, name, strlen(name));
}

static void
tmpfs(const char *dir, off_t size, mode_t mode)
{
	struct tmpfs_args ta;

	memset(&ta, 0, sizeof(ta));
	ta.ta_version = TMPFS_ARGS_VERSION;
	ta.ta_size_max = size;
	ta.ta_root_mode = mode;
	if (mount(MOUNT_TMPFS, dir, 0, &ta, sizeof(ta)) == -1) {
		warn("%s", dir);
		failed = 1;
	}
}

/* Make in /dev a copy of every device node in /etc/dev. */
static void
devices(void)
{
	char from[MAXPATHLEN], to[MAXPATHLEN];
	struct dirent *de;
	struct stat st;
	DIR *d;

	if ((d = opendir("/etc/dev")) == NULL) {
		warn("/etc/dev");
		failed = 1;
		return;
	}
	while ((de = readdir(d)) != NULL) {
		if (de->d_name[0] == '.')
			continue;
		(void)snprintf(from, sizeof(from), "/etc/dev/%s", de->d_name);
		(void)snprintf(to, sizeof(to), "/dev/%s", de->d_name);
		if (lstat(from, &st) == -1 ||
		    (!S_ISCHR(st.st_mode) && !S_ISBLK(st.st_mode)))
			continue;
		if (mknod(to, st.st_mode, st.st_rdev) == -1)
			warn("%s", to);
		else if (st.st_uid != 0 || st.st_gid != 0)
			(void)chown(to, st.st_uid, st.st_gid);
	}
	(void)closedir(d);
}

/*
 * Work that the boot does not wait for, at the lowest priority from
 * its first instruction, so that it only uses time the logins do not
 * want:
 *
 * - the loopback interface's address, and what /etc/rc.net finds to
 *   configure (/etc/ifconfig.le0 and friends: see there);
 * - the device name database, a cache for devname(3) and ttyname(3).
 *   Without it they lstat every node in /dev, which costs ps(1) 0.4 s
 *   a process and login(1) 0.3 s.  Building it takes 2.5 to 6.6 s of
 *   CPU, different every time, because cdbw_output(3) tries random
 *   hash seeds until one fits.
 *
 * The rescue image has no dev_mkdb and goes without both.
 */
static void
background(void)
{

	if (access("/usr/sbin/dev_mkdb", X_OK) == -1)
		return;
	switch (fork()) {
	case -1:
		warn("fork");
		break;
	case 0:
		(void)setpriority(PRIO_PROCESS, 0, PRIO_MAX);
		(void)execl("/bin/sh", "sh", "-c",
		    "ifconfig lo0 127.0.0.1; "
		    "if [ -f /etc/rc.net ]; then . /etc/rc.net; fi; "
		    "dev_mkdb", (char *)NULL);
		_exit(1);
	}
}

int
main(void)
{
	static const struct {
		const char *path;
		mode_t mode;
	} dirs[] = {
		{ "/var/run", 0755 },
		{ "/var/log", 0755 },
		{ "/var/tmp", 01777 },
		{ "/var/spool", 0755 },
		{ "/var/spool/lock", 0755 },
	};
	/* login(1) complains when its accounting files are missing */
	static const char *files[] = {
		"/var/run/utmpx", "/var/log/wtmpx", "/var/log/lastlogx",
	};
	size_t i, len;
	int fd, test;

	(void)umask(0);

	step(" /tmp /var");
	tmpfs("/tmp", 1024 * 1024, 01777);
	tmpfs("/var", 512 * 1024, 0755);

	step(" /dev");
	tmpfs("/dev", 64 * 1024, 0755);
	devices();

	step(" directories");
	for (i = 0; i < __arraycount(dirs); i++)
		if (mkdir(dirs[i].path, dirs[i].mode) == -1)
			warn("%s", dirs[i].path);
	for (i = 0; i < __arraycount(files); i++) {
		if ((fd = open(files[i], O_WRONLY | O_CREAT, 0644)) == -1)
			warn("%s", files[i]);
		else
			(void)close(fd);
	}

	background();
	if (failed)
		return 1;
	len = sizeof(test);
	if (sysctlbyname("machdep.selftest", &test, &len, NULL, 0) == 0 &&
	    test != 0)
		return 2;
	return 0;
}

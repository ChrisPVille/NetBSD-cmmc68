/*
 * Freestanding copyin()/copyout() test, run as /sbin/init.
 * No libc, no %a5: raw syscalls only.  See README.md.
 *
 * copyin() and copyout() reach the process's address space with
 * "moves" (m68k/m68k/copy.s): the kernel has an address space of its
 * own, and the MMU translates a moves with the process's table and
 * checks it as a user access.  From 256 bytes of a page up, the port
 * instead borrows the process's page into the kernel's table where its
 * entry allows the access (cmmc68/pmap.c), and has to make the same
 * checks itself.  This tests the copies and the checks both ways,
 * through read and write on a pipe (write = copyin, read = copyout)
 * and pread on /dev/kmem (copyout):
 *
 *   1. data: every alignment of source and destination, lengths from
 *      1 byte to more than a page, with the bytes around the
 *      destination untouched;
 *   2. faults that must be resolved: pages never touched (zero fill),
 *      as source and as destination, and copy-on-write after fork;
 *   3. faults that must fail with EFAULT and change nothing: a
 *      read-only page, the program's text, an unmapped page (also as
 *      the second page of a buffer);
 *   4. the two address spaces: an address the kernel has mapped and
 *      the process has not is refused; a page of the process at the
 *      address of kernel rodata is the process's page; a buffer that
 *      runs past the end of user space or wraps is refused, one that
 *      ends exactly at the end of user space is allowed.
 *   5. the kernel's end missing: a file read for the first time comes
 *      from a window on the file's pages that has nothing mapped yet.
 *      The copy takes the fault with moves and goes on by the borrowed
 *      page; the same bytes must arrive as in pieces too small to
 *      borrow for.
 *
 * Result is reported through the kernel's "init died" panic:
 *   exit 44   all checks passed
 *   exit 1    at least one check failed (each is printed)
 */
typedef unsigned long size_t;
#define SYSCALL(name, num) \
	__asm__(".text\n.globl " #name "\n" #name ":\n" \
	    "\tmovel #" #num ",%d0\n\ttrap #0\n\tbccs 1f\n\tnegl %d0\n1:\trts\n")
SYSCALL(sys_exit, 1);
SYSCALL(sys_read, 3);
SYSCALL(sys_write, 4);
SYSCALL(sys_open, 5);
SYSCALL(sys_munmap, 73);
SYSCALL(sys_mprotect, 74);
SYSCALL(sys_pread, 173);
SYSCALL(sys_mmap, 197);
SYSCALL(sys_wait4, 449);
SYSCALL(sys_pipe2, 453);
/* fork: d1 != 0 in the child */
__asm__(".text\n.globl sys_fork\nsys_fork:\n"
    "\tmovel #2,%d0\n\ttrap #0\n\tbccs 1f\n\tnegl %d0\n\trts\n"
    "1:\ttstl %d1\n\tbeqs 2f\n\tmoveq #0,%d0\n2:\trts\n");
int sys_exit(int) __attribute__((noreturn));
int sys_read(int, void *, size_t);
int sys_write(int, const void *, size_t);
int sys_open(const char *, int, int);
int sys_munmap(void *, size_t);
int sys_mprotect(void *, size_t, int);
/* fd, buf, nbyte, pad, 64-bit offset as two longs (big endian) */
int sys_pread(int, void *, size_t, int, long, unsigned long);
long sys_mmap(void *, size_t, int, int, int, long, long, long);
int sys_wait4(int, int *, int, void *);
int sys_pipe2(int *, int);
int sys_fork(void);

#define	EFAULT		14
#define	PAGE		4096
#define	USER_END	0xFFF000UL	/* CMMC68_USER_END */
/* mktest.sh defines KERN_RODATA, where the kernel's rodata starts */
#define	KTEXT		KERN_RODATA	/* kernel rodata, through /dev/kmem */
#define	KTEXT2		(KERN_RODATA + 8 * PAGE) /* more of it; free in this process */
#define	KDATA		0x180000UL	/* somewhere in the kernel's data */

static int con = -1, bad, p[2], q[2], kmem;

static void puts_(const char *s)
{ const char *e = s; while (*e) e++; sys_write(con, s, e - s); }
static void puthex(unsigned long v)
{ static const char h[] = "0123456789abcdef"; char b[9]; int i;
  for (i = 0; i < 8; i++) b[i] = h[(v >> (28 - 4 * i)) & 15]; b[8] = 0;
  puts_(b); }

static void
fail(const char *what, unsigned long a, unsigned long b)
{

	puts_("TEST: FAILED: "); puts_(what); puts_(" 0x"); puthex(a);
	puts_(" 0x"); puthex(b); puts_("\r\n");
	bad++;
}

static void
want(const char *what, long got, long wanted)
{

	if (got != wanted)
		fail(what, got, wanted);
}

static char *
anon(size_t len)
{
	long a = sys_mmap(0, len, 3, 0x1000 | 0x0002, -1, 0, 0, 0);

	if (a < 0 && a > -4096) {
		puts_("TEST: mmap failed\r\n");
		sys_exit(2);
	}
	return (char *)a;
}

static unsigned char
pat(unsigned i)
{

	return (unsigned char)(i * 7 + (i >> 8) + 1);
}

/* 1. Data through the pipe, at every alignment. */
static void
data(void)
{
	static const int lens[] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 15, 16, 17,
	    63, 64, 65, 255, 256, 257, 1023, 4095, 4096, 4097, 4099 };
	static char src[PAGE + 16], dst[PAGE + 32];
	unsigned l, so, d, i;
	int n;

	for (l = 0; l < sizeof(lens) / sizeof(lens[0]); l++) {
		n = lens[l];
		for (so = 0; so < 4; so++) {
			for (d = 0; d < 4; d++) {
				for (i = 0; i < (unsigned)n; i++)
					src[so + i] = pat(i + so + d);
				for (i = 0; i < sizeof(dst); i++)
					dst[i] = 0x5a;
				if (sys_write(p[1], src + so, n) != n ||
				    sys_read(p[0], dst + 8 + d, n) != n) {
					fail("pipe", n, so * 4 + d);
					return;
				}
				for (i = 0; i < 8 + d; i++)
					if (dst[i] != 0x5a)
						break;
				if (i != 8 + d)
					fail("before", n, so * 4 + d);
				for (i = 0; i < (unsigned)n; i++)
					if ((unsigned char)dst[8 + d + i] !=
					    pat(i + so + d))
						break;
				if (i != (unsigned)n)
					fail("data", n, so * 4 + d);
				for (i = 8 + d + n; i < sizeof(dst); i++)
					if (dst[i] != 0x5a)
						break;
				if (i != sizeof(dst))
					fail("after", n, so * 4 + d);
			}
		}
	}
	puts_("TEST: data done\r\n");
}

static int
same(const char *a, const char *b, size_t n)
{

	while (n--)
		if (*a++ != *b++)
			return 0;
	return 1;
}

/* 2. Faults that the copy has to get resolved. */
static void
resolved(void)
{
	char *ref = anon(3 * PAGE), *fresh, *cow;
	int pid, st, i;

	/* reference: three pages of kernel rodata into touched memory */
	for (i = 0; i < 3 * PAGE; i++)
		ref[i] = 1;
	want("kmem ref", sys_pread(kmem, ref, 3 * PAGE, 0, 0, KTEXT), 3 * PAGE);

	/* copyout to pages never touched, starting mid-page and odd */
	fresh = anon(5 * PAGE);
	want("zfod out", sys_pread(kmem, fresh + PAGE - 1001, 3 * PAGE, 0, 0,
	    KTEXT), 3 * PAGE);
	if (!same(fresh + PAGE - 1001, ref, 3 * PAGE))
		fail("zfod out data", 0, 0);

	/* copyin from pages never touched: zeros */
	fresh = anon(2 * PAGE);
	want("zfod in", sys_write(p[1], fresh + PAGE - 100, 200), 200);
	want("zfod in read", sys_read(p[0], ref, 200), 200);
	for (i = 0; i < 200; i++)
		if (ref[i] != 0)
			break;
	if (i != 200)
		fail("zfod in data", i, ref[i]);
	want("kmem ref", sys_pread(kmem, ref, 3 * PAGE, 0, 0, KTEXT), 3 * PAGE);

	/* copy-on-write: the child's copyout must not reach the parent */
	cow = anon(3 * PAGE);
	for (i = 0; i < 3 * PAGE; i++)
		cow[i] = 0x33;
	pid = sys_fork();
	if (pid == 0) {
		if (sys_pread(kmem, cow, 3 * PAGE, 0, 0, KTEXT) != 3 * PAGE ||
		    !same(cow, ref, 3 * PAGE))
			sys_exit(1);
		sys_exit(0);
	}
	if (pid < 0 || sys_wait4(pid, &st, 0, 0) != pid || st != 0)
		fail("cow child", pid, st);
	for (i = 0; i < 3 * PAGE; i++)
		if (cow[i] != 0x33)
			break;
	if (i != 3 * PAGE)
		fail("cow parent changed", i, cow[i]);
	/* and the parent's own write to the pages it now shares */
	want("cow parent", sys_pread(kmem, cow, 3 * PAGE, 0, 0, KTEXT),
	    3 * PAGE);
	if (!same(cow, ref, 3 * PAGE))
		fail("cow parent data", 0, 0);

	/*
	 * The same the other way round, with the child alive: the parent's
	 * entries are there but read-only, which a copy that borrows the
	 * page has to notice for itself (a missing entry stops anything).
	 */
	for (i = 0; i < 3 * PAGE; i++)
		cow[i] = 0x55;
	if (sys_pipe2(q, 0) < 0)
		fail("cow pipe", 0, 0);
	pid = sys_fork();
	if (pid == 0) {
		char c;

		if (sys_read(q[0], &c, 1) != 1)
			sys_exit(2);
		for (i = 0; i < 3 * PAGE; i++)
			if (cow[i] != 0x55)
				sys_exit(1);
		sys_exit(0);
	}
	want("cow shared out", sys_pread(kmem, cow, 3 * PAGE, 0, 0, KTEXT),
	    3 * PAGE);
	if (!same(cow, ref, 3 * PAGE))
		fail("cow shared data", 0, 0);
	want("cow go", sys_write(q[1], "x", 1), 1);
	if (pid < 0 || sys_wait4(pid, &st, 0, 0) != pid || st != 0)
		fail("cow child saw the parent's copyout", pid, st);
	puts_("TEST: resolved faults done\r\n");
}

/* 3. Faults that have to fail, and 4. the range check. */
static void
refused(void)
{
	char *ro = anon(PAGE), *hole = anon(2 * PAGE), *own;
	extern char _start[];
	unsigned long text0 = *(unsigned long *)_start;
	int i;

	for (i = 0; i < PAGE; i++)
		ro[i] = 0x44;
	want("mprotect", sys_mprotect(ro, PAGE, 1), 0);
	want("ro out", sys_pread(kmem, ro, 64, 0, 0, KTEXT), -EFAULT);
	want("ro in", sys_write(p[1], ro, 64), 64);
	want("ro in read", sys_read(p[0], hole, 64), 64);
	for (i = 0; i < PAGE; i++)
		if (ro[i] != 0x44)
			break;
	if (i != PAGE)
		fail("ro changed", i, ro[i]);

	/* and with enough of a page for the copy that borrows it */
	want("ro out, 1 KB", sys_pread(kmem, ro + 100, 1024, 0, 0, KTEXT),
	    -EFAULT);
	want("fresh out, 4000", sys_pread(kmem, hole + PAGE - 2000, 4000, 0,
	    0, KTEXT), 4000);
	want("ro in, 1 KB", sys_write(p[1], ro + 100, 1024), 1024);
	want("ro in read", sys_read(p[0], hole, 1024), 1024);
	for (i = 0; i < 1024; i++)
		if (hole[i] != 0x44)
			break;
	want("ro in data", i, 1024);
	for (i = 0; i < PAGE; i++)
		if (ro[i] != 0x44)
			break;
	if (i != PAGE)
		fail("ro changed by 1 KB", i, ro[i]);

	want("text out", sys_pread(kmem, _start, 64, 0, 0, KTEXT), -EFAULT);
	want("text out, 512", sys_pread(kmem, _start, 512, 0, 0, KTEXT),
	    -EFAULT);
	if (*(unsigned long *)_start != text0)
		fail("text changed", *(unsigned long *)_start, text0);

	want("munmap", sys_munmap(hole + PAGE, PAGE), 0);
	want("hole out", sys_pread(kmem, hole + PAGE, 64, 0, 0, KTEXT),
	    -EFAULT);
	want("hole in", sys_write(p[1], hole + PAGE, 64), -EFAULT);
	want("half out", sys_pread(kmem, hole + PAGE - 32, 64, 0, 0, KTEXT),
	    -EFAULT);
	want("half in", sys_write(p[1], hole + PAGE - 32, 64), -EFAULT);
	want("half out, 2 KB", sys_pread(kmem, hole + PAGE - 1024, 2048, 0, 0,
	    KTEXT), -EFAULT);
	want("half in, 2 KB", sys_write(p[1], hole + PAGE - 1024, 2048),
	    -EFAULT);
	want("hole out, 1 KB", sys_pread(kmem, hole + PAGE + 8, 1024, 0, 0,
	    KTEXT), -EFAULT);
	want("past out, 1 KB", sys_pread(kmem, (void *)(USER_END - 512), 1024,
	    0, 0, KTEXT), -EFAULT);
	want("past in, 1 KB", sys_write(p[1], (void *)(USER_END - 512), 1024),
	    -EFAULT);

	/* what the kernel has at an address is not the process's */
	want("ktext in", sys_write(p[1], (void *)KTEXT2, 64), -EFAULT);
	want("kdata in", sys_write(p[1], (void *)KDATA, 64), -EFAULT);
	want("kdata out", sys_pread(kmem, (void *)KDATA, 64, 0, 0, KTEXT),
	    -EFAULT);
	/* the top of the stack is mapped: to the end is fine, past it not */
	want("end in", sys_write(p[1], (void *)(USER_END - 16), 16), 16);
	want("end read", sys_read(p[0], hole, 16), 16);
	want("past in", sys_write(p[1], (void *)(USER_END - 16), 32), -EFAULT);
	want("past out", sys_pread(kmem, (void *)(USER_END - 16), 32, 0, 0,
	    KTEXT), -EFAULT);
	want("wrap in", sys_write(p[1], (void *)0xFFFFFFF0UL, 32), -EFAULT);
	/*
	 * A page of our own at the address of kernel rodata: copyin takes
	 * our bytes, and copyout writes our page (kernel rodata is read
	 * only, and what it holds is what arrives).
	 */
	own = (char *)sys_mmap((void *)KTEXT2, PAGE, 3, 0x1000 | 0x0002 |
	    0x0010, -1, 0, 0, 0);
	want("own map", (long)own, (long)KTEXT2);
	if (own == (char *)KTEXT2) {
		for (i = 0; i < 64; i++)
			own[i] = pat(i);
		want("own in", sys_write(p[1], own, 64), 64);
		want("own read", sys_read(p[0], hole, 64), 64);
		for (i = 0; i < 64; i++)
			if ((unsigned char)hole[i] != pat(i))
				break;
		want("own data", i, 64);
		want("own kmem", sys_pread(kmem, own, 64, 0, 0, KTEXT2), 64);
		want("ref kmem", sys_pread(kmem, hole, 64, 0, 0, KTEXT2), 64);
		want("own is ktext", same(own, hole, 64), 1);
	}
	/* nothing may be left in the pipe by the refused writes */
	want("probe", sys_write(p[1], "x", 1), 1);
	want("probe read", sys_read(p[0], hole, 64), 1);
	puts_("TEST: refused faults done\r\n");
}

/* 5. A file through its window, in one piece and in small ones. */
static void
file(void)
{
	char *big = anon(4 * PAGE), *ref = anon(4 * PAGE);
	int fd = sys_open("/sbin/init", 0, 0), n, m, i;

	if (fd < 0) {
		fail("file open", fd, 0);
		return;
	}
	for (i = 0; i < 4 * PAGE; i++)
		big[i] = ref[i] = 0x5a;
	/* first of all, so that the window is new: odd, across pages */
	n = sys_pread(fd, big + PAGE - 301, 2 * PAGE + 600, 0, 0, 3);
	if (n < PAGE + 600)
		fail("file read", n, PAGE + 600);
	for (m = 0; m < n; m += i) {
		i = sys_pread(fd, ref + m, n - m < 64 ? n - m : 64, 0, 0, 3 + m);
		if (i <= 0) {
			fail("file pieces", i, m);
			return;
		}
	}
	if (!same(big + PAGE - 301, ref, n))
		fail("file data", 0, 0);
	if (big[PAGE - 302] != 0x5a || big[PAGE - 301 + n] != 0x5a)
		fail("file guard", 0, 0);
}

int
cmain(void)
{

	con = sys_open("/dev/console", 2, 0);
	kmem = sys_open("/dev/kmem", 0, 0);
	if (kmem < 0 || sys_pipe2(p, 0) < 0) {
		puts_("TEST: setup failed\r\n");
		sys_exit(2);
	}
	data();
	resolved();
	refused();
	file();
	puts_(bad ? "TEST: FAILED\r\n" : "TEST: passed\r\n");
	sys_exit(bad ? 1 : 44);
}
__asm__(".text\n.globl _start\n_start:\n\tjsr cmain\n1:\tbras 1b\n");
/* NetBSD ELF note: required by the kernel's native ELF probe */
__asm__(".section .note.netbsd.ident,\"a\",@note\n\t.p2align 2\n"
    "\t.long 7\n\t.long 4\n\t.long 1\n\t.ascii \"NetBSD\\0\\0\"\n"
    "\t.long 1199000500\n\t.text\n");

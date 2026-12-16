/*
 * Freestanding pmap/context stress test, run as /sbin/init.
 * No libc, no %a5: raw syscalls only.  See README.md.
 *
 * Round 1 forks 110 children (more than NPROC, so fork must fail cleanly
 * with EAGAIN), rounds 2 and 3 fork 40 and 8.  Each child breaks COW on
 * .data and bss pages, blocks on a pipe until all siblings exist (forcing
 * context steals when there are more processes than contexts), then
 * checks that its memory and the parent's are intact.
 *
 * Result is reported through the kernel's "init died" panic:
 *   exit N (N < 200)  all rounds passed; N = children forked in round 1
 *   exit 200+mask     failure: bit0-2 = round 1-3, bit3 = parent memory
 */
typedef unsigned long size_t;

#define SYSCALL(name, num) \
	__asm__(".text\n.globl " #name "\n" #name ":\n" \
	    "\tmovel #" #num ",%d0\n\ttrap #0\n\tbccs 1f\n\tnegl %d0\n1:\trts\n")

SYSCALL(sys_exit, 1);
SYSCALL(sys_read, 3);
SYSCALL(sys_write, 4);
SYSCALL(sys_open, 5);
SYSCALL(sys_close, 6);
SYSCALL(sys_getpid, 20);
SYSCALL(sys_yield, 350);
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
int sys_close(int);
int sys_getpid(void);
int sys_yield(void);
int sys_wait4(int, int *, int, void *);
int sys_pipe2(int *, int);
int sys_fork(void);

static int con = -1;
static int lastforked;

static void
puts_(const char *s)
{
	const char *e = s;
	while (*e)
		e++;
	sys_write(con, s, e - s);
}

static void
putn(unsigned long v)
{
	char b[12];
	int i = 11;
	b[i] = 0;
	do {
		b[--i] = '0' + v % 10;
		v /= 10;
	} while (v);
	puts_(&b[i]);
}

#define NPG	6			/* bss pages touched */
static unsigned char big[NPG * 4096];	/* zero-fill, then COW */
volatile int shared_val = 0x1234;	/* .data, COW */

static int
check_parent_pattern(void)
{
	int i;
	for (i = 0; i < NPG; i++)
		if (big[i * 4096 + 17] != (unsigned char)(i + 1))
			return 0;
	return shared_val == 0x1234;
}

static void
child(int n, int rfd)
{
	char c;
	int i, ok;

	/* private writes (COW break) */
	shared_val = 0x4000 + n;
	for (i = 0; i < NPG; i += 3)
		big[i * 4096 + 99] = (unsigned char)(n ^ i);

	/* block until the parent closes the write end */
	while (sys_read(rfd, &c, 1) > 0)
		;

	/* after possible context steal: everything must still be ours */
	ok = (shared_val == 0x4000 + n);
	for (i = 0; i < NPG; i++) {
		if (big[i * 4096 + 17] != (unsigned char)(i + 1))
			ok = 0;
		if (i % 3 == 0 && big[i * 4096 + 99] != (unsigned char)(n ^ i))
			ok = 0;
	}
	sys_exit(ok ? (n & 0x3f) : 99);
}

static int
round_(int nchild, int r)
{
	int p[2], i, pid, st, good = 0, bad = 0, forked = 0;

	if (sys_pipe2(p, 0) < 0) {
		puts_("TEST: pipe2 failed\n");
		return 0;
	}
	for (i = 0; i < nchild; i++) {
		pid = sys_fork();
		if (pid == 0) {
			sys_close(p[1]);
			child(i, p[0]);
		}
		if (pid < 0) {
			puts_("TEST: fork failed at ");
			putn(i);
			puts_(" err ");
			putn(-pid);
			puts_("\n");
			break;
		}
		forked++;
	}
	lastforked = forked;
	sys_close(p[0]);
	if (!check_parent_pattern())
		puts_("TEST: PARENT MEMORY CORRUPTED\n");
	sys_close(p[1]);		/* release the children */
	for (i = 0; i < forked; i++) {
		pid = sys_wait4(-1, &st, 0, 0);
		if (pid <= 0) {
			puts_("TEST: wait4 error\n");
			break;
		}
		if (((st >> 8) & 0xff) == 99 || (st & 0x7f) != 0)
			bad++;
		else
			good++;
	}
	puts_("TEST: round ");
	putn(r);
	puts_(": forked ");
	putn(forked);
	puts_(" ok ");
	putn(good);
	puts_(" bad ");
	putn(bad);
	puts_(check_parent_pattern() ? " parent ok\n" : " PARENT BAD\n");
	return bad == 0 && good == forked;
}

void
cmain(void)
{
	int i, res;

	con = sys_open("/dev/console", 2, 0);
	puts_("TEST: pmap/context test, pid ");
	putn(sys_getpid());
	puts_("\n");

	for (i = 0; i < NPG; i++) {
		if (big[i * 4096 + 17] != 0)
			puts_("TEST: BSS NOT ZERO\n");
		big[i * 4096 + 17] = (unsigned char)(i + 1);
	}
	if (!check_parent_pattern())
		puts_("TEST: BSS PATTERN BAD\n");

	res = 0;
	if (!round_(110, 1)) res |= 1;
	int f1 = lastforked;
	if (!round_(40, 2)) res |= 2;
	if (!round_(8, 3)) res |= 4;
	if (!check_parent_pattern()) res |= 8;
	puts_(res == 0 ? "TEST: ALL PASSED\n" : "TEST: FAILURES\n");
	/* report through the kernel's "init died" panic: 42 = pass */
	sys_exit(res == 0 ? f1 : 200 + res);
}

__asm__(".text\n.globl _start\n_start:\n\tjsr cmain\n1:\tbras 1b\n");

/* NetBSD ELF note: required by the kernel's native ELF probe */
__asm__(".section .note.netbsd.ident,\"a\",@note\n\t.p2align 2\n"
    "\t.long 7\n\t.long 4\n\t.long 1\n\t.ascii \"NetBSD\\0\\0\"\n"
    "\t.long 1199000500\n\t.text\n");

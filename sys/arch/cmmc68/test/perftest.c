/*
 * Freestanding kernel microbenchmarks, run as /sbin/init.
 * No libc, no %a5: raw syscalls only.  See PERFORMANCE.md.
 *
 * Every result is in CPU cycles.  Time comes from clock_gettime(), whose
 * only timecounter is the clock interrupt: the PI/T runs from the CPU
 * clock, so one tick is PIT_CLK_HZ/hz cycles whatever the real crystal
 * is, and elapsed ms * (PIT_CLK_HZ / 1000) is a cycle count.  Each test
 * starts on a tick edge and its iteration count is scaled until it runs
 * at least MIN_MS, so the one-tick quantisation stays below 1%.  An
 * untimed warm-up run first takes one-time costs (pool and context
 * allocation, page cache fills) out of the numbers.  Results include the
 * clock interrupt's share, as a program sees it; clock_tick reports
 * that share separately.
 *
 * Output: one "PERF <name> <cycles/op> <ops> <total cycles>" line per
 * test, then "PERF done"; init then exits 99.
 */
typedef unsigned long size_t;

#define	CYC_PER_MS	8000UL		/* PIT_CLK_HZ / 1000 (pitreg.h) */
#define	MIN_MS		4000UL		/* >= 200 ticks at 50 Hz */
#define	PG		4096

#define SYSCALL(name, num) \
	__asm__(".text\n.globl " #name "\n" #name ":\n" \
	    "\tmovel #" #num ",%d0\n\ttrap #0\n\tbccs 1f\n\tnegl %d0\n1:\trts\n")

SYSCALL(sys_exit, 1);
SYSCALL(sys_read, 3);
SYSCALL(sys_write, 4);
SYSCALL(sys_open, 5);
SYSCALL(sys_getpid, 20);
SYSCALL(sys_execve, 59);
SYSCALL(sys_munmap, 73);
SYSCALL(sys_pread, 173);
SYSCALL(sys_mmap, 197);
SYSCALL(sys_sysctl, 202);
SYSCALL(sys_clock_gettime, 427);
SYSCALL(sys_wait4, 449);
SYSCALL(sys_pipe2, 453);
/* fork: d1 != 0 in the child */
__asm__(".text\n.globl sys_fork\nsys_fork:\n"
    "\tmovel #2,%d0\n\ttrap #0\n\tbccs 1f\n\tnegl %d0\n\trts\n"
    "1:\ttstl %d1\n\tbeqs 2f\n\tmoveq #0,%d0\n2:\trts\n");

/* struct timespec: 64-bit tv_sec is 8-byte aligned, so 16 bytes */
struct ts { long sec_hi, sec_lo, nsec, pad; };

int sys_exit(int) __attribute__((noreturn));
int sys_read(int, void *, size_t);
int sys_write(int, const void *, size_t);
int sys_open(const char *, int, int);
int sys_getpid(void);
int sys_execve(const char *, char *const *, char *const *);
int sys_munmap(void *, size_t);
long sys_pread(int, void *, size_t, int, long, long);
long sys_mmap(void *, size_t, int, int, int, long, long, long);
int sys_sysctl(const int *, unsigned, void *, size_t *, const void *, size_t);
int sys_clock_gettime(int, struct ts *);
int sys_wait4(int, int *, int, void *);
int sys_pipe2(int *, int);
int sys_fork(void);

static int con = -1;
static int fail;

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

static unsigned long
now_ms(void)
{
	struct ts t;
	sys_clock_gettime(3 /* CLOCK_MONOTONIC */, &t);
	return (unsigned long)t.sec_lo * 1000 + (unsigned long)t.nsec / 1000000;
}

/* Wait for the next clock tick so a run starts on a tick edge. */
static unsigned long
tick_edge(void)
{
	unsigned long a = now_ms(), b;
	while ((b = now_ms()) == a)
		;
	return b;
}

/* ---- the operations; each runs n times ---- */

static void
op_spin(unsigned long n)
{
	/* subq.l #1,Dn 8 + bne.b taken 10 = 18 cycles per iteration */
	__asm__ volatile("1:\tsubql #1,%0\n\tbnes 1b" : "+d"(n));
}
#define	SPIN_CYC	18

static void
op_getpid(unsigned long n)
{
	while (n--)
		sys_getpid();
}

static void
op_fork(unsigned long n)
{
	int st;
	while (n--) {
		if (sys_fork() == 0)
			sys_exit(0);
		sys_wait4(-1, &st, 0, 0);
	}
}

#define	COWPG	8
static volatile unsigned char cowbuf[COWPG * PG];	/* else the stores go */

static void
op_fork_cow(unsigned long n)
{
	int st, i;
	for (i = 0; i < COWPG; i++)
		cowbuf[i * PG] = 1;		/* parent owns the pages */
	while (n--) {
		if (sys_fork() == 0) {
			for (i = 0; i < COWPG; i++)
				cowbuf[i * PG] = 2;	/* one COW fault each */
			sys_exit(0);
		}
		sys_wait4(-1, &st, 0, 0);
	}
}

static void
op_fork_exec(unsigned long n)
{
	static char *const argv[] = { "init", "x", 0 };
	static char *const envp[] = { 0 };
	int st;
	while (n--) {
		if (sys_fork() == 0) {
			sys_execve("/sbin/init", argv, envp);
			sys_exit(1);
		}
		sys_wait4(-1, &st, 0, 0);
		if (st != 0)
			fail |= 1;
	}
}

#define	ZFPG	64
static void
op_zfod(unsigned long n)
{
	/* n rounds of: mmap 64 anonymous pages, touch each, munmap */
	while (n--) {
		long p = sys_mmap(0, ZFPG * PG, 3, 0x1000 | 0x0002, -1, 0, 0, 0);
		int i;
		if (p < 0 && p > -4096) {
			fail |= 2;
			return;
		}
		for (i = 0; i < ZFPG; i++)
			((volatile char *)p)[i * PG] = 1;
		sys_munmap((void *)p, ZFPG * PG);
	}
}

static int pfd[2], qfd[2];

static void
op_pipe(unsigned long n)
{
	char c = 0;
	int st;
	if (sys_fork() == 0) {
		while (sys_read(pfd[0], &c, 1) == 1 && c)
			sys_write(qfd[1], &c, 1);
		sys_exit(0);
	}
	while (n--) {
		c = 1;
		sys_write(pfd[1], &c, 1);
		sys_read(qfd[0], &c, 1);
	}
	c = 0;
	sys_write(pfd[1], &c, 1);
	sys_wait4(-1, &st, 0, 0);
}

static int rfd;
static char rbuf[PG];

static void
op_pread(unsigned long n)
{
	while (n--)
		if (sys_pread(rfd, rbuf, PG, 0, 0, 0) != PG)
			fail |= 4;
}

/* ---- driver ---- */

static unsigned long
run(void (*op)(unsigned long), unsigned long n)
{
	unsigned long t0 = tick_edge();
	op(n);
	return now_ms() - t0;
}

/*
 * Scale n until a run takes MIN_MS; print and return cycles per op
 * (times "scale", so cheap ops keep some precision).
 */
static unsigned long
measure(const char *name, void (*op)(unsigned long), unsigned long n,
    unsigned long per)
{
	unsigned long ms, cyc;

	op(n);			/* warm up: pools, contexts, page cache */
	for (;;) {
		ms = run(op, n);
		if (ms >= MIN_MS)
			break;
		if (ms < 200)
			n *= 10;
		else
			n = n * (MIN_MS + MIN_MS / 8) / ms;
	}
	cyc = ms * CYC_PER_MS;
	puts_("PERF ");
	puts_(name);
	puts_(" ");
	putn(cyc / (n * per));
	puts_(" ");
	putn(n * per);
	puts_(" ");
	putn(cyc);
	puts_("\n");
	return cyc;
}

void
cmain(void)
{
	unsigned long n, cyc;

	if (sys_getpid() != 1)
		sys_exit(0);		/* exec'd by op_fork_exec */

	con = sys_open("/dev/console", 2, 0);
	puts_("PERF start\n");

	/* CPU left to a user loop: 10000 = 100.00% */
	n = 1000000;
	for (;;) {
		unsigned long ms = run(op_spin, n);
		if (ms >= MIN_MS) {
			cyc = ms * CYC_PER_MS;
			break;
		}
		n *= 2;
	}
	puts_("PERF user_cpu_avail_x10000 ");
	putn(n * SPIN_CYC / (cyc / 10000));
	puts_(" ");
	putn(n);
	puts_(" ");
	putn(cyc);
	puts_("\n");

	/* What each clock tick took from the loop, in cycles */
	{
		static const int mib[2] = { 1, 12 };	/* kern.clockrate */
		int ci[5];				/* struct clockinfo */
		size_t len = sizeof(ci);
		if (sys_sysctl(mib, 2, ci, &len, 0, 0) < 0 || ci[0] <= 0) {
			fail |= 32;
		} else {
			unsigned long ticks = cyc / (CYC_PER_MS * 1000 / ci[0]);
			puts_("PERF clock_tick ");
			putn((cyc - n * SPIN_CYC) / ticks);
			puts_(" ");
			putn(ticks);
			puts_(" ");
			putn(cyc - n * SPIN_CYC);
			puts_("\n");
		}
	}

	measure("getpid", op_getpid, 1000, 1);
	measure("fork_exit_wait", op_fork, 10, 1);
	measure("fork_cow8_exit_wait", op_fork_cow, 10, 1);
	measure("fork_exec_exit_wait", op_fork_exec, 10, 1);
	measure("zfod_fault", op_zfod, 1, ZFPG);

	if (sys_pipe2(pfd, 0) < 0 || sys_pipe2(qfd, 0) < 0)
		fail |= 8;
	measure("pipe_roundtrip", op_pipe, 100, 1);

	rfd = sys_open("/sbin/init", 0, 0);
	if (rfd < 0)
		fail |= 16;
	measure("pread_4k", op_pread, 100, 1);

	puts_(fail ? "PERF FAILED " : "PERF done ");
	putn(fail);
	puts_("\n");
	sys_exit(fail ? 200 + fail : 99);
}

__asm__(".text\n.globl _start\n_start:\n\tjsr cmain\n1:\tbras 1b\n");

/* NetBSD ELF note: required by the kernel's native ELF probe */
__asm__(".section .note.netbsd.ident,\"a\",@note\n\t.p2align 2\n"
    "\t.long 7\n\t.long 4\n\t.long 1\n\t.ascii \"NetBSD\\0\\0\"\n"
    "\t.long 1199000500\n\t.text\n");

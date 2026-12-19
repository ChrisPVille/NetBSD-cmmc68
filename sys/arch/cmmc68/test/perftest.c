/*
 * Freestanding kernel microbenchmarks, run as /sbin/init.
 * No libc, no %a5: raw syscalls only.  See PERFORMANCE.md.
 *
 * mktest.sh also builds this file with -DPERFTEST_FP, linked with libm,
 * libgcc's soft-float routines and the few libc members libm needs, as
 * /sbin/fptest, and once more with libfp882 (arch/cmmc68/fp882) linked
 * ahead of them as /sbin/fptest882, which does the same arithmetic on the
 * MC68882.  init forks and execs them last, so that their size does not
 * change the fork and exec numbers.
 *
 * Every result is in CPU cycles.  Time comes from clock_gettime(), whose
 * timecounter is the PI/T: it runs from the CPU clock, so one tick is
 * PIT_CLK_HZ/hz cycles whatever the real crystal is, and elapsed
 * ms * (PIT_CLK_HZ / 1000) is a cycle count.  Each test
 * starts as the millisecond changes and its iteration count is scaled
 * until it runs at least MIN_MS, so the rounding and the one clock
 * interrupt more or less in the window stay below 1%.  An
 * untimed warm-up run first takes one-time costs (pool and context
 * allocation, page cache fills) out of the numbers.  Results include the
 * clock interrupt's share, as a program sees it; clock_tick reports
 * that share separately.  The sf_* and lm_* floating-point results are
 * the exception: they are user-mode CPU work, so the clock share and the
 * loop overhead are taken out.
 *
 * For its first ~11 s of uptime the kernel is busy with background work
 * of its own.  Nothing is measured until SETTLE_MS: the time before it is
 * spent in 1 s spin windows, and boot_background reports the cycles the
 * kernel took from them beyond the steady state.
 *
 * Output: one "PERF <name> <cycles/op> <ops> <total cycles>" line per
 * test, then "PERF done"; init then exits 99.
 */
typedef unsigned long size_t;

#define	CYC_PER_MS	8000UL		/* PIT_CLK_HZ / 1000 (pitreg.h) */
#define	MIN_MS		4000UL		/* >= 200 ticks at 50 Hz */
#define	SETTLE_MS	20000UL		/* uptime before measuring anything */
#define	AVAIL_MS	16000UL		/* >= 800 ticks for user_cpu_avail */
#define	WIN_ITER	444444UL	/* ~1 s spin window */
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

/* Wait for the millisecond to change so a run starts on its edge. */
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

/* ---- boot background, CPU share, clock tick ---- */

static unsigned long avail_x10000;	/* user share of the CPU, 10000 = 100% */

static void
print3(const char *name, unsigned long a, unsigned long b, unsigned long c)
{
	puts_("PERF ");
	puts_(name);
	puts_(" ");
	putn(a);
	puts_(" ");
	putn(b);
	puts_(" ");
	putn(c);
	puts_("\n");
}

static void
settle_and_calibrate(void)
{
	static unsigned long win[64];
	unsigned long t0, t1, nw = 0, i, n, cyc, ms, steady, elapsed;

	/* 1 s spin windows until SETTLE_MS of uptime */
	t1 = tick_edge();
	elapsed = 0;
	do {
		t0 = t1;
		op_spin(WIN_ITER);
		t1 = now_ms();
		win[nw] = (t1 - t0) * CYC_PER_MS;
		elapsed += win[nw++];
	} while (t1 < SETTLE_MS && nw < 64);

	/* CPU left to a user loop, over >= AVAIL_MS */
	n = 4000000;
	for (;;) {
		ms = run(op_spin, n);
		if (ms >= AVAIL_MS)
			break;
		n = n * (AVAIL_MS + AVAIL_MS / 8) / ms;
	}
	cyc = ms * CYC_PER_MS;
	avail_x10000 = n * SPIN_CYC / (cyc / 10000);
	print3("user_cpu_avail_x10000", avail_x10000, n, cyc);

	/*
	 * Background work: window time beyond the steady state.  The last
	 * windows must be steady (within 2 ticks), or the kernel was still
	 * busy at SETTLE_MS.
	 */
	steady = WIN_ITER * SPIN_CYC / avail_x10000 * 10000 +
	    WIN_ITER * SPIN_CYC % avail_x10000 * 10000 / avail_x10000;
	for (i = nw - 3; i < nw; i++)
		if (win[i] > steady + 2 * CYC_PER_MS * 20 ||
		    win[i] + 2 * CYC_PER_MS * 20 < steady)
			fail |= 64;
	print3("boot_background", elapsed > nw * steady ?
	    elapsed - nw * steady : 0, nw, elapsed);

	/* What each clock tick took from the loop, in cycles */
	{
		static const int mib[2] = { 1, 12 };	/* kern.clockrate */
		int ci[5];				/* struct clockinfo */
		size_t len = sizeof(ci);
		if (sys_sysctl(mib, 2, ci, &len, 0, 0) < 0 || ci[0] <= 0) {
			fail |= 32;
		} else {
			unsigned long ticks = cyc / (CYC_PER_MS * 1000 / ci[0]);
			print3("clock_tick", (cyc - n * SPIN_CYC) / ticks, ticks,
			    cyc - n * SPIN_CYC);
		}
	}
}

#ifdef PERFTEST_FP
/*
 * ---- floating point, in user-mode CPU cycles ----
 *
 * /sbin/fptest has libgcc's soft-float routines and libm (sf_, lm_).
 * /sbin/fptest882 is the same code linked with libfp882 first, so the
 * same operations go to the MC68882 (fp_, fm_).
 */

double sqrt(double), sin(double), exp(double), log(double), atan(double);

#ifdef PERFTEST_FP882
double fp882_dot(const double *, const double *, unsigned);
#define	SF	"fp_"
#define	LM	"fm_"
#else
#define	SF	"sf_"
#define	LM	"lm_"
#endif

#define	NV	16
static volatile double dv[NV] = { 1.5, 2.25, 3.125, 0.7, 12.5, 99.75, 0.031,
    7.0, 10.0, 0.25, 60.2, 3.3, 4.4, 5.5, 6.6, 0.123 };
static volatile float fv[NV] = { 1.5f, 2.25f, 3.125f, 0.7f, 12.5f, 99.75f,
    0.031f, 7.0f, 10.0f, 0.25f, 60.2f, 3.3f, 4.4f, 5.5f, 6.6f, 0.123f };
static volatile double dres;
static volatile float fres;

#define	BINOP(nm, T, v, r, expr)						\
static void nm(unsigned long n) {					\
	unsigned long i;						\
	for (i = 0; i < n; i++) {					\
		T a = v[i & 15], b = v[(i + 5) & 15];			\
		r = (expr);						\
	}								\
}
#define	UNOP(nm, T, v, r, expr)						\
static void nm(unsigned long n) {					\
	unsigned long i;						\
	for (i = 0; i < n; i++) {					\
		T a = v[i & 15];					\
		r = (expr);						\
	}								\
}
#define	BASE2(nm, T, v, r)		/* the loop, both loads and the store */	\
static void nm(unsigned long n) {					\
	unsigned long i;						\
	for (i = 0; i < n; i++) {					\
		T a = v[i & 15], b = v[(i + 5) & 15];			\
		(void)b;						\
		r = a;							\
	}								\
}
BASE2(op_dbase2, double, dv, dres)
BASE2(op_fbase2, float, fv, fres)
UNOP(op_dbase1, double, dv, dres, a)
BINOP(op_dadd, double, dv, dres, a + b)
BINOP(op_dmul, double, dv, dres, a * b)
BINOP(op_ddiv, double, dv, dres, a / b)
BINOP(op_fadd, float, fv, fres, a + b)
BINOP(op_fmul, float, fv, fres, a * b)
BINOP(op_fdiv, float, fv, fres, a / b)
UNOP(op_sqrt, double, dv, dres, sqrt(a))
UNOP(op_sin, double, dv, dres, sin(a))
UNOP(op_exp, double, dv, dres, exp(a))
UNOP(op_log, double, dv, dres, log(a))
UNOP(op_atan, double, dv, dres, atan(a))

/* 16-element dot product: the C loop, and the library's routine */
static double da[NV] = { 1.5, 2.25, 3.125, 0.7, 12.5, 99.75, 0.031, 7.0,
    10.0, 0.25, 60.2, 3.3, 4.4, 5.5, 6.6, 0.123 };
static double db[NV] = { 0.5, 1.25, 2.5, 8.0, 0.75, 1.0, 3.0, 0.2,
    4.0, 16.0, 0.1, 2.0, 9.0, 0.3, 1.1, 7.7 };

static void
op_dot(unsigned long n)
{
	const volatile double *a = da, *b = db;
	unsigned long i;
	unsigned j;

	for (i = 0; i < n; i++) {
		double s = 0;
		for (j = 0; j < NV; j++)
			s += a[j] * b[j];
		dres = s;
	}
}

#ifdef PERFTEST_FP882
static void
op_dot882(unsigned long n)
{
	unsigned long i;

	for (i = 0; i < n; i++)
		dres = fp882_dot(da, db, NV);
}
#endif

/* Like measure(), but report user-mode CPU cycles less "base" per op. */
static unsigned long
measure_cpu(const char *name, void (*op)(unsigned long), unsigned long n,
    unsigned long base)
{
	unsigned long ms, per;

	op(n);
	for (;;) {
		ms = run(op, n);
		if (ms >= MIN_MS)
			break;
		if (ms < 200)
			n *= 10;
		else
			n = n * (MIN_MS + MIN_MS / 8) / ms;
	}
	per = ms * CYC_PER_MS / n * avail_x10000 / 10000;
	per = per > base ? per - base : 0;
	if (name != 0)
		print3(name, per, n, ms * CYC_PER_MS);
	return per;
}

static void
fp_tests(void)
{
	unsigned long b2d, b2f, b1d;

	b2d = measure_cpu(0, op_dbase2, 10000, 0);
	b2f = measure_cpu(0, op_fbase2, 10000, 0);
	b1d = measure_cpu(0, op_dbase1, 10000, 0);
	measure_cpu(SF "dadd", op_dadd, 1000, b2d);
	measure_cpu(SF "dmul", op_dmul, 1000, b2d);
	measure_cpu(SF "ddiv", op_ddiv, 1000, b2d);
	measure_cpu(SF "fadd", op_fadd, 1000, b2f);
	measure_cpu(SF "fmul", op_fmul, 1000, b2f);
	measure_cpu(SF "fdiv", op_fdiv, 1000, b2f);
	measure_cpu(LM "sqrt", op_sqrt, 100, b1d);
	measure_cpu(LM "sin", op_sin, 100, b1d);
	measure_cpu(LM "exp", op_exp, 100, b1d);
	measure_cpu(LM "log", op_log, 100, b1d);
	measure_cpu(LM "atan", op_atan, 100, b1d);
	/* per 16-element dot product, loop included */
	measure_cpu(SF "dot16", op_dot, 100, 0);
#ifdef PERFTEST_FP882
	measure_cpu(SF "dot16_lib", op_dot882, 100, 0);
#endif
}

#endif

/*
 * Fork and exec an fptest binary, passing the user CPU share.  Returns
 * zero if it ran to the end.
 */
static int
run_fptest(const char *path)
{
	char num[12], *argv[3], *envp[1];
	unsigned long v = avail_x10000;
	int i = sizeof(num) - 1, pid, st;

	num[i] = 0;
	do {
		num[--i] = '0' + v % 10;
		v /= 10;
	} while (v);
	argv[0] = "fptest";
	argv[1] = &num[i];
	argv[2] = 0;
	envp[0] = 0;
	if ((pid = sys_fork()) == 0) {
		sys_execve(path, argv, envp);
		sys_exit(1);
	}
	return pid < 0 || sys_wait4(pid, &st, 0, 0) != pid || st != 0;
}

void
cmain(long *sp)
{
	if (sys_getpid() != 1) {
#ifdef PERFTEST_FP
		/* sp: argc, argv[0], argv[1] = user CPU share */
		const char *a = (const char *)sp[2];

		con = sys_open("/dev/console", 2, 0);
		avail_x10000 = 0;
		while (a != 0 && *a >= '0' && *a <= '9')
			avail_x10000 = avail_x10000 * 10 + (*a++ - '0');
		if (avail_x10000 == 0)
			sys_exit(2);
		fp_tests();
		sys_exit(0);
#endif
		sys_exit(0);		/* exec'd by op_fork_exec */
	}

	con = sys_open("/dev/console", 2, 0);
	puts_("PERF start\n");

	settle_and_calibrate();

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

	if (run_fptest("/sbin/fptest"))
		fail |= 128;
	/* Dies on SIGBUS at its first FPU access if there is no MC68882. */
	if (run_fptest("/sbin/fptest882"))
		puts_("PERF fp882 skipped: no MC68882, or no /sbin/fptest882\n");

	puts_(fail ? "PERF FAILED " : "PERF done ");
	putn(fail);
	puts_("\n");
	sys_exit(fail ? 200 + fail : 99);
}

__asm__(".text\n.globl _start\n_start:\n\tmovel %sp,%sp@-\n\tjsr cmain\n1:\tbras 1b\n");

/* NetBSD ELF note: required by the kernel's native ELF probe */
__asm__(".section .note.netbsd.ident,\"a\",@note\n\t.p2align 2\n"
    "\t.long 7\n\t.long 4\n\t.long 1\n\t.ascii \"NetBSD\\0\\0\"\n"
    "\t.long 1199000500\n\t.text\n");

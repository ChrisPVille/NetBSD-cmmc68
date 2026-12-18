/*
 * fputest -- MC68882 peripheral test for NetBSD/cmmc68, run as /sbin/init.
 *
 * Freestanding (no libc), linked with libfp882 (arch/cmmc68/fp882).
 * It checks the library against known results and then the kernel's
 * side of the bargain (cmmc68/fpu_periph.c): every LWP sees a 68882 of
 * its own, whatever the others do with it.
 *
 *   selftest   libfp882's own checks; also the FPCR the kernel hands a
 *              new process
 *   isolate    two processes alternate, each with its own FP7, rounding
 *              mode and results; the child starts with the parent's
 *              state (fork)
 *   dialog     the 68882 changes owner in the middle of an instruction,
 *              between the longs of an operand and of a result
 *   signal     a handler that uses the FPU interrupts an instruction;
 *              the interrupted state comes back, also when another
 *              process took the 68882 in between
 *   exec       a new image starts with a reset 68882
 *   thread     two LWPs in one address space each keep their own state
 *   switch     cycles per change of owner (reported, not judged)
 *
 * Output: "FPUTEST <name> ok" or "FPUTEST <name> FAIL <n>" per test,
 * then init exits 88 if everything passed and 200 + failures otherwise.
 * Without the FPU card it says so and exits 89.
 * Without an FPU the first access is a bus error: init dies on SIGBUS.
 */

#include "../fp882/fp882.h"
#include "../fp882/test/selftest.h"

typedef unsigned long size_t;
typedef unsigned long u32;

#define	CYC_PER_MS	8000UL		/* PIT_CLK_HZ / 1000 (pitreg.h) */

#define SYSCALL(name, num) \
	__asm__(".text\n.globl " #name "\n" #name ":\n" \
	    "\tmovel #" #num ",%d0\n\ttrap #0\n\tbccs 1f\n\tnegl %d0\n1:\trts\n")

SYSCALL(sys_exit, 1);
SYSCALL(sys_read, 3);
SYSCALL(sys_write, 4);
SYSCALL(sys_open, 5);
SYSCALL(sys_getpid, 20);
SYSCALL(sys_kill, 37);
SYSCALL(sys_execve, 59);
SYSCALL(sys_getcontext, 307);
SYSCALL(sys_lwp_create, 309);
SYSCALL(sys_lwp_exit, 310);
SYSCALL(sys_sigaction, 340);
SYSCALL(sys_sched_yield, 350);
SYSCALL(sys_clock_gettime, 427);
SYSCALL(sys_wait4, 449);
SYSCALL(sys_pipe2, 453);
/* fork: d1 != 0 in the child */
__asm__(".text\n.globl sys_fork\nsys_fork:\n"
    "\tmovel #2,%d0\n\ttrap #0\n\tbccs 1f\n\tnegl %d0\n\trts\n"
    "1:\ttstl %d1\n\tbeqs 2f\n\tmoveq #0,%d0\n2:\trts\n");
/*
 * Signal trampoline (version 2): the handler returns here with the
 * signal number at 0(%sp) and the ucontext pointer at 8(%sp);
 * setcontext(ucp) resumes what was interrupted.
 */
__asm__(".text\n.globl sigtramp\nsigtramp:\n"
    "\tmovel %sp@(8),%sp@(4)\n\tmovel #308,%d0\n\ttrap #0\n"
    "\tmovel #1,%d0\n\ttrap #0\n");

/* struct timespec: 64-bit tv_sec is 8-byte aligned, so 16 bytes */
struct ts { long sec_hi, sec_lo, nsec, pad; };
struct sigact { void (*handler)(int); u32 mask[4]; int flags; };

int sys_exit(int) __attribute__((noreturn));
int sys_read(int, void *, size_t);
int sys_write(int, const void *, size_t);
int sys_open(const char *, int, int);
int sys_getpid(void);
int sys_kill(int, int);
int sys_execve(const char *, char *const *, char *const *);
int sys_getcontext(void *);
int sys_lwp_create(const void *, unsigned long, int *);
int sys_lwp_exit(void) __attribute__((noreturn));
int sys_sigaction(int, const struct sigact *, struct sigact *, const void *,
    int);
int sys_sched_yield(void);
int sys_clock_gettime(int, struct ts *);
int sys_wait4(int, int *, int, void *);
int sys_pipe2(int *, int);
int sys_fork(void);
extern char sigtramp[];

double sqrt(double);

static int con = -1;
static int failures;

static void
putc_(int c)
{
	char ch = c;

	sys_write(con, &ch, 1);
}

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

static void
report(const char *name, int bad)
{
	puts_("FPUTEST ");
	puts_(name);
	if (bad) {
		failures++;
		puts_(" FAIL ");
		putn(bad);
		puts_("\n");
	} else
		puts_(" ok\n");
}

static unsigned long
now_ms(void)
{
	struct ts t;

	sys_clock_gettime(3 /* CLOCK_MONOTONIC */, &t);
	return (unsigned long)t.sec_lo * 1000 + (unsigned long)t.nsec / 1000000;
}

/* Wait for a child; 0 if it exited with status 0. */
static int
reap(int pid)
{
	int st;

	if (pid < 0 || sys_wait4(pid, &st, 0, 0) != pid)
		return 1;
	return st != 0;
}

/* ---- raw access to the 68882, one CIR access at a time ---- */

#define	CIR16(o)	(*(volatile unsigned short *)(FP882_BASE + (o)))
#define	CIR32(o)	(*(volatile u32 *)(FP882_BASE + (o)))

static void
fp_cmd(unsigned cmd)
{
	CIR16(FP882_COMMAND) = cmd;
	while (CIR16(FP882_RESPONSE) == FP882_RESP_BUSY)
		continue;
}

/* FP7 is never touched by the library: a per-LWP mark. */
static void
fp7_set(long v)
{
	fp_cmd(FP882_CMD_MR(FP882_OP_MOVE, FP882_FMT_L, 7));
	CIR32(FP882_OPERAND) = v;
}

static long
fp7_get(void)
{
	fp_cmd(FP882_CMD_OUT(FP882_FMT_L, 7));
	return CIR32(FP882_OPERAND);
}

static volatile double d1 = 1.0, d2 = 2.0, d3 = 3.0;

static int
dbits_are(double d, u32 hi, u32 lo)
{
	union { double d; u32 w[2]; } u;

	u.d = d;
	return u.w[0] == hi && u.w[1] == lo;
}

/* ---- isolate ---- */

/* The checks one side of the pair repeats; nonzero on a mismatch. */
static int
side(long mark, u32 cr, u32 lo_third, int rounds)
{
	int i;

	for (i = 0; i < rounds; i++) {
		sys_sched_yield();
		if (fp7_get() != mark)
			return 1;
		if (fp882_getcr() != cr)
			return 2;
		if (!dbits_are(d1 / d3, 0x3fd55555UL, lo_third))
			return 3;
	}
	return 0;
}

static int
test_isolate(void)
{
	int pid, bad;

	fp7_set(1111);
	fp882_setcr(FP882_FPCR_PD | FP882_FPCR_RP);
	if ((pid = sys_fork()) == 0) {
		/* the child starts with a copy of the parent's state */
		if (fp7_get() != 1111 ||
		    fp882_getcr() != (FP882_FPCR_PD | FP882_FPCR_RP))
			sys_exit(10);
		fp7_set(2222);
		fp882_setcr(FP882_FPCR_PD | FP882_FPCR_RZ);
		sys_exit(side(2222, FP882_FPCR_PD | FP882_FPCR_RZ,
		    0x55555555UL, 300));
	}
	bad = side(1111, FP882_FPCR_PD | FP882_FPCR_RP, 0x55555556UL, 300);
	if (reap(pid))
		bad += 16;
	fp882_setcr(FP882_FPCR_DEFAULT);
	return bad;
}

/* ---- dialog ---- */

/*
 * a + b with a system call between every two accesses to the 68882:
 * hand() gives the other process (or a signal handler) the chance to
 * use the FPU while this instruction is half done.
 */
static double
slow_add(const volatile u32 *a, const volatile u32 *b, void (*hand)(void))
{
	union { double d; u32 w[2]; } r;

	fp_cmd(FP882_CMD_MR(FP882_OP_MOVE, FP882_FMT_D, 0));
	hand();
	CIR32(FP882_OPERAND) = a[0];
	hand();
	CIR32(FP882_OPERAND) = a[1];
	hand();
	CIR16(FP882_COMMAND) = FP882_CMD_MR(FP882_OP_ADD, FP882_FMT_D, 0);
	hand();
	while (CIR16(FP882_RESPONSE) == FP882_RESP_BUSY)
		continue;
	hand();
	CIR32(FP882_OPERAND) = b[0];
	hand();
	CIR32(FP882_OPERAND) = b[1];
	hand();
	fp_cmd(FP882_CMD_OUT(FP882_FMT_D, 0));
	hand();
	r.w[0] = CIR32(FP882_OPERAND);
	hand();
	r.w[1] = CIR32(FP882_OPERAND);
	return r.d;
}

static void
hand_yield(void)
{
	sys_sched_yield();
}

static const volatile u32 a15[2] = { 0x3ff80000UL, 0 };		/* 1.5 */
static const volatile u32 a225[2] = { 0x40020000UL, 0 };	/* 2.25 */
static const volatile u32 a10[2] = { 0x40240000UL, 0 };		/* 10 */
static const volatile u32 a05[2] = { 0x3fe00000UL, 0 };		/* 0.5 */

static int
dialog_side(const volatile u32 *a, const volatile u32 *b, u32 hi, int rounds)
{
	int i;

	for (i = 0; i < rounds; i++)
		if (!dbits_are(slow_add(a, b, hand_yield), hi, 0))
			return 1;
	return 0;
}

static int
test_dialog(void)
{
	int pid, bad;

	if ((pid = sys_fork()) == 0)
		sys_exit(dialog_side(a10, a05, 0x40250000UL, 60));  /* 10.5 */
	bad = dialog_side(a15, a225, 0x400e0000UL, 60);		    /* 3.75 */
	if (reap(pid))
		bad += 16;
	return bad;
}

/* ---- signal ---- */

static volatile int sig_seen, sig_bad;

static void
handler(int sig)
{
	(void)sig;
	sig_seen++;
	/* a whole computation of its own, and a different FP7 */
	if (!dbits_are(sqrt(d2), 0x3ff6a09eUL, 0x667f3bcdUL))
		sig_bad++;
	fp7_set(9999);
}

static void
hand_signal(void)
{
	sys_kill(sys_getpid(), 30 /* SIGUSR1 */);
}

/* Let the other process take the 68882 away first. */
static void
hand_yield_signal(void)
{
	sys_sched_yield();
	hand_signal();
}

static int
test_signal(void)
{
	struct sigact sa = { handler, { 0, 0, 0, 0 }, 0 };
	int bad = 0, pid, st;

	if (sys_sigaction(30, &sa, 0, sigtramp, 2) < 0)
		return 1;
	fp7_set(4444);
	sig_seen = 0;
	/* nine deliveries, each at a different point of the instruction */
	if (!dbits_are(slow_add(a15, a225, hand_signal), 0x400e0000UL, 0))
		bad |= 2;
	if (sig_seen != 9)
		bad |= 4;
	if (sig_bad)
		bad |= 8;
	if (fp7_get() != 4444)		/* the handler's FP7 is gone */
		bad |= 16;

	/*
	 * Again while another process keeps using the FPU, so that the
	 * signals arrive when this one has an instruction in progress
	 * but no longer owns the 68882.
	 */
	if ((pid = sys_fork()) == 0) {
		for (;;) {
			fp7_set(8888);
			sys_sched_yield();
		}
	}
	sig_seen = 0;
	if (!dbits_are(slow_add(a15, a225, hand_yield_signal), 0x400e0000UL, 0))
		bad |= 32;
	if (sig_seen != 9 || sig_bad)
		bad |= 64;
	if (fp7_get() != 4444)
		bad |= 128;
	if (pid < 0 || sys_kill(pid, 9) < 0 || sys_wait4(pid, &st, 0, 0) != pid)
		bad |= 256;
	return bad;
}

/* ---- exec ---- */

static int
test_exec(void)
{
	char *argv[3], *envp[1];
	int pid;

	argv[0] = "init";
	argv[1] = "x";
	argv[2] = 0;
	envp[0] = 0;
	if ((pid = sys_fork()) == 0) {
		fp7_set(7777);
		fp882_setcr(FP882_FPCR_PD | FP882_FPCR_RZ);
		sys_execve("/sbin/init", argv, envp);
		sys_exit(9);
	}
	return reap(pid);
}

/* What the exec'ed image finds. */
static int
after_exec(void)
{
	if (fp882_getcr() != FP882_FPCR_DEFAULT)
		return 1;
	if (fp7_get() == 7777)
		return 2;
	return 0;
}

/* ---- thread ---- */

static volatile int thr_state;		/* 1 running, 2 passed, 3 failed */
static char thr_stack[4096];
static u32 thr_uc[256];			/* ucontext_t: 1024 bytes */

static void
thread_main(void)
{
	fp7_set(6666);
	fp882_setcr(FP882_FPCR_PD | FP882_FPCR_RZ);
	thr_state = side(6666, FP882_FPCR_PD | FP882_FPCR_RZ,
	    0x55555555UL, 200) ? 3 : 2;
	sys_lwp_exit();
}

static int
test_thread(void)
{
	int lid, bad, i;

	fp7_set(5555);
	fp882_setcr(FP882_FPCR_PD | FP882_FPCR_RP);
	if (sys_getcontext(thr_uc) < 0)
		return 1;
	/* gregs start at 36: A7 is register 15, the PC 16 */
	thr_uc[9 + 15] = (u32)(thr_stack + sizeof(thr_stack) - 16);
	thr_uc[9 + 16] = (u32)thread_main;
	thr_state = 1;
	if (sys_lwp_create(thr_uc, 0, &lid) < 0)
		return 2;
	bad = side(5555, FP882_FPCR_PD | FP882_FPCR_RP, 0x55555556UL, 200);
	for (i = 0; thr_state == 1 && i < 100000; i++)
		sys_sched_yield();
	if (thr_state != 2)
		bad += 16;
	/* the dead LWP was the last owner: take the 68882 back */
	if (fp7_get() != 5555)
		bad += 32;
	fp882_setcr(FP882_FPCR_DEFAULT);
	return bad;
}

/* ---- switch ---- */

static int pfd[2], qfd[2];

/* Ping-pong over two pipes; with fpu set, both sides use the 68882. */
static unsigned long
pingpong(int rounds, int fpu)
{
	unsigned long t0;
	char c = 0;
	int pid, i;

	if ((pid = sys_fork()) == 0) {
		for (;;) {
			if (sys_read(pfd[0], &c, 1) != 1 || c == 'q')
				sys_exit(0);
			if (fpu)
				(void)fp7_get();
			sys_write(qfd[1], &c, 1);
		}
	}
	t0 = now_ms();
	for (i = 0; i < rounds; i++) {
		if (fpu)
			(void)fp7_get();
		sys_write(pfd[1], &c, 1);
		sys_read(qfd[0], &c, 1);
	}
	t0 = now_ms() - t0;
	c = 'q';
	sys_write(pfd[1], &c, 1);
	reap(pid);
	return t0;
}

static void
test_switch(void)
{
	unsigned long base, fpu, per;
	const int rounds = 1500;

	if (sys_pipe2(pfd, 0) < 0 || sys_pipe2(qfd, 0) < 0)
		return;
	(void)pingpong(50, 1);
	base = pingpong(rounds, 0);
	fpu = pingpong(rounds, 1);
	/* each round changes the owner twice */
	per = fpu > base ? (fpu - base) * CYC_PER_MS / (2 * rounds) : 0;
	puts_("FPUTEST switch ");
	putn(per);
	puts_(" cycles per owner change, including one FP7 read\n");
}

void
cmain(long *sp)
{
	int pid, st = -1;

	if (sys_getpid() != 1) {
		(void)sp;
		sys_exit(after_exec());		/* exec'ed by test_exec() */
	}

	con = sys_open("/dev/console", 2, 0);
	puts_("FPUTEST start\n");

	/*
	 * Without the FPU card the first access is a bus error.  Find
	 * out in a child: init itself is not killed by SIGBUS.
	 */
	if ((pid = sys_fork()) == 0) {
		(void)fp882_getcr();
		sys_exit(0);
	}
	if (pid < 0 || sys_wait4(pid, &st, 0, 0) != pid || st != 0) {
		puts_("FPUTEST no FPU: first access ended with status ");
		putn(st);
		puts_("\n");
		sys_exit(89);
	}

	report("selftest", fp882_selftest(putc_));
	report("isolate", test_isolate());
	report("dialog", test_dialog());
	report("signal", test_signal());
	report("exec", test_exec());
	report("thread", test_thread());
	test_switch();

	puts_(failures ? "FPUTEST FAILED\n" : "FPUTEST done\n");
	sys_exit(failures ? 200 + failures : 88);
}

__asm__(".text\n.globl _start\n_start:\n\tmovel %sp,%sp@-\n\tjsr cmain\n1:\tbras 1b\n");

/* NetBSD ELF note: required by the kernel's native ELF probe */
__asm__(".section .note.netbsd.ident,\"a\",@note\n\t.p2align 2\n"
    "\t.long 7\n\t.long 4\n\t.long 1\n\t.ascii \"NetBSD\\0\\0\"\n"
    "\t.long 1199000500\n\t.text\n");

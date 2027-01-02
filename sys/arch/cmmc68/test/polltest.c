/*
 * Freestanding test of poll(2)'s timeout, run as /sbin/init.
 * No libc: raw syscalls only.  See README.md.
 *
 * poll() on eight pipes that never become readable, 200 ms, 400 times,
 * begun at every phase of the clock, each timed with clock_gettime(CLOCK_MONOTONIC).  A wait may end late
 * (the clock tick, other work) but not early by more than a tick.
 * Prints the shortest and the longest wait and how many were short of
 * 180 ms (200 ms less one 20 ms tick).
 *   exit 61            pass: none short
 *   exit 62            some were short
 *   exit 100+errno     a system call failed
 */
typedef unsigned long size_t;

#define SYSCALL(name, num) \
	__asm__(".text\n.globl " #name "\n" #name ":\n" \
	    "\tmovel #" #num ",%d0\n\ttrap #0\n\tbccs 1f\n\tnegl %d0\n1:\trts\n")

SYSCALL(sys_exit, 1);
SYSCALL(sys_write, 4);
SYSCALL(sys_open, 5);
SYSCALL(sys_poll, 209);
SYSCALL(sys_clock_gettime, 427);
SYSCALL(sys_pipe2, 453);

struct timespec { long long tv_sec; long tv_nsec; };
struct pollfd { int fd; short events, revents; };

int sys_exit(int) __attribute__((noreturn));
int sys_write(int, const void *, size_t);
int sys_open(const char *, int, int);
int sys_poll(struct pollfd *, unsigned, int);
int sys_clock_gettime(int, struct timespec *);
int sys_pipe2(int *, int);

#define	CLOCK_MONOTONIC	3
#define	POLLIN		0x0001
#define	NPIPE		8
#define	WAIT_MS		200
#define	SHORT_MS	180
#define	ROUNDS		400

static int con;

static void
put(const char *s)
{
	size_t n = 0;

	while (s[n] != '\0')
		n++;
	sys_write(con, s, n);
}

static void
putn(long v)
{
	char b[12];
	int i = sizeof(b);

	b[--i] = '\0';
	do {
		b[--i] = '0' + v % 10;
		v /= 10;
	} while (v != 0);
	put(&b[i]);
}

static long
now_ms(void)
{
	struct timespec ts;
	int e;

	if ((e = sys_clock_gettime(CLOCK_MONOTONIC, &ts)) < 0)
		sys_exit(100 + (-e & 0x3f));
	return (long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

void cmain(void);

void
cmain(void)
{
	struct pollfd pfd[NPIPE];
	int p[2], i, e, nshort = 0;
	long t, d, lo = 1000000, hi = 0;
	volatile long spin;

	con = sys_open("/dev/console", 2, 0);
	if (con < 0)
		sys_exit(100 + (-con & 0x3f));
	for (i = 0; i < NPIPE; i++) {
		if ((e = sys_pipe2(p, 0)) < 0)
			sys_exit(100 + (-e & 0x3f));
		pfd[i].fd = p[0];
		pfd[i].events = POLLIN;
	}
	for (i = 0; i < ROUNDS; i++) {
		/*
		 * Begin each wait somewhere else in the 100 ms between
		 * two updates of the kernel's cached time: up to about
		 * 110 ms of work, a different amount each round.
		 */
		for (spin = (i * 37) % 101 * 400L; spin > 0; spin--)
			__asm__ volatile("nop");
		t = now_ms();
		if ((e = sys_poll(pfd, NPIPE, WAIT_MS)) != 0)
			sys_exit(100 + (-e & 0x3f));
		d = now_ms() - t;
		if (d < lo)
			lo = d;
		if (d > hi)
			hi = d;
		if (d < SHORT_MS) {
			nshort++;
			put("short wait: "); putn(d); put(" ms\r\n");
		}
	}
	put("POLL waits of 200 ms: shortest "); putn(lo);
	put(" ms, longest "); putn(hi);
	put(" ms, short "); putn(nshort); put(" of "); putn(ROUNDS);
	put("\r\n");
	sys_exit(nshort == 0 ? 61 : 62);
}
__asm__(".text\n.globl _start\n_start:\n\tjsr cmain\n1:\tbras 1b\n");

/* NetBSD ELF note: required by the kernel's native ELF probe */
__asm__(".section .note.netbsd.ident,\"a\",@note\n\t.p2align 2\n"
    "\t.long 7\n\t.long 4\n\t.long 1\n\t.ascii \"NetBSD\\0\\0\"\n"
    "\t.long 1199000500\n\t.text\n");

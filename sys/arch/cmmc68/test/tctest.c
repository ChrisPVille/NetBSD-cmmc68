/*
 * Freestanding timecounter test, run as /sbin/init.
 * No libc, no %a5: raw syscalls only.  See README.md.
 *
 * The PI/T timecounter (pit.c) builds the time from the ticks taken and
 * the counter's position in the current one.  Read the monotonic clock
 * in a tight loop across a few hundred ticks and check that
 *   - it never goes back (a tick counted twice or not at all around the
 *     reload shows up as a step back on that read or the next one);
 *   - it moves in steps much shorter than a tick, so the counter is
 *     really being read;
 *   - no two reads are far apart (the kernel's own work can hold the
 *     loop up for a few ticks, a wrong count is seconds or hours);
 *   - a loop of 18,000,000 CPU cycles, 2.25 s, takes that long plus the
 *     share the clock interrupt and the boot background take.
 *
 * Result is reported through the kernel's "init died" panic:
 *   exit 55   all of these hold
 *   exit 1    one did not (the figures are printed either way)
 */
typedef unsigned long size_t;
#define SYSCALL(name, num) \
	__asm__(".text\n.globl " #name "\n" #name ":\n" \
	    "\tmovel #" #num ",%d0\n\ttrap #0\n\tbccs 1f\n\tnegl %d0\n1:\trts\n")
SYSCALL(sys_exit, 1);
SYSCALL(sys_write, 4);
SYSCALL(sys_open, 5);
SYSCALL(sys_clock_gettime, 427);
/* struct timespec: 64-bit tv_sec is 8-byte aligned, so 16 bytes */
struct ts { long sec_hi; unsigned long sec_lo; long nsec, pad; };
int sys_exit(int) __attribute__((noreturn));
int sys_write(int, const void *, size_t);
int sys_open(const char *, int, int);
int sys_clock_gettime(int, struct ts *);

#define	READS	20000
#define	LOOP_US	2250000		/* 1,000,000 passes of 18 cycles at 8 MHz */

static int con = -1;
static void puts_(const char *s)
{ const char *e = s; while (*e) e++; sys_write(con, s, e - s); }
static void putn(unsigned long v)
{ char b[12]; int i = 11; b[i] = 0;
  do { b[--i] = '0' + v % 10; v /= 10; } while (v);
  puts_(&b[i]); }

static unsigned long
now_us(void)
{
	struct ts t;

	sys_clock_gettime(3 /* CLOCK_MONOTONIC */, &t);
	return t.sec_lo * 1000000 + (unsigned long)t.nsec / 1000;
}

int
cmain(void)
{
	unsigned long first, prev, now, d, loop, min = ~0UL, max = 0;
	unsigned long back = 0, steps = 0;
	int i, bad;

	con = sys_open("/dev/console", 2, 0);

	first = now_us();
	i = 1000000;
	__asm volatile("1: subql #1,%0; jne 1b" : "+d" (i));
	now = now_us();
	loop = now - first;
	puts_("TEST: 18000000 cycle loop took "); putn(loop);
	puts_(" us\r\n");
	first = prev = now_us();
	for (i = 0; i < READS; i++) {
		now = now_us();
		if (now < prev) {
			if (back++ == 0) {
				puts_("TEST: back from "); putn(prev);
				puts_(" to "); putn(now); puts_(" us\r\n");
			}
		} else if (now > prev) {
			d = now - prev;
			steps++;
			if (d < min)
				min = d;
			if (d > max)
				max = d;
		}
		prev = now;
	}
	puts_("TEST: "); putn(READS); puts_(" reads in ");
	putn(prev - first); puts_(" us, "); putn(steps);
	puts_(" steps of "); putn(min); puts_(" to "); putn(max);
	puts_(" us, "); putn(back); puts_(" back\r\n");

	bad = back != 0 || steps == 0 || min >= 2000 || max >= 500000 ||
	    loop < LOOP_US || loop > LOOP_US + LOOP_US / 2;
	puts_(bad ? "TEST: FAILED\r\n" : "TEST: passed\r\n");
	sys_exit(bad ? 1 : 55);
}
__asm__(".text\n.globl _start\n_start:\n\tjsr cmain\n1:\tbras 1b\n");
/* NetBSD ELF note: required by the kernel's native ELF probe */
__asm__(".section .note.netbsd.ident,\"a\",@note\n\t.p2align 2\n"
    "\t.long 7\n\t.long 4\n\t.long 1\n\t.ascii \"NetBSD\\0\\0\"\n"
    "\t.long 1199000500\n\t.text\n");

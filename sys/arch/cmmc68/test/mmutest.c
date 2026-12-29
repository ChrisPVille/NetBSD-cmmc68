/*
 * Freestanding test of what the MMU card gives the port, run as
 * /sbin/init.  No libc, no %a5: raw syscalls only.  See README.md.
 *
 *   1. A process has the whole 16 MB less the top page: fixed
 *      mappings from 1 MB up to the page under the stack hold their
 *      data, also at addresses where the kernel has its own text,
 *      data and devices, and a 12 MB mapping can be made and used
 *      end to end.
 *   2. The stack is at the top, under CMMC68_USER_END.
 *   3. Page 0 faults (SIGSEGV), in a child for a read and a write.
 *      (The page above user space is the MC68882's: fputest.c.)
 *   4. Modified, which the card does not keep: the pmap maps a page
 *      that is not yet modified without the write flag, and the first
 *      write is a fault that pmap_fault() settles by itself.  A page
 *      first read and then written takes exactly one (counted in
 *      pmap_soft_faults; mktest.sh defines MMUTEST_SOFTCNT as its
 *      address and the test reads it through /dev/kmem); a page that
 *      was written before it was mapped again takes none.  The write
 *      is a TAS, whose two halves are one bus cycle: also on a page
 *      never touched and on a copy-on-write page after fork.
 *
 * Result is reported through the kernel's "init died" panic:
 *   exit 99   all checks passed
 *   exit 1    at least one check failed (each is printed)
 */
typedef unsigned long size_t;
#define SYSCALL(name, num) \
	__asm__(".text\n.globl " #name "\n" #name ":\n" \
	    "\tmovel #" #num ",%d0\n\ttrap #0\n\tbccs 1f\n\tnegl %d0\n1:\trts\n")
SYSCALL(sys_exit, 1);
SYSCALL(sys_write, 4);
SYSCALL(sys_open, 5);
SYSCALL(sys_munmap, 73);
SYSCALL(sys_mprotect, 74);
SYSCALL(sys_pread, 173);
SYSCALL(sys_mmap, 197);
SYSCALL(sys_wait4, 449);
/* fork: d1 != 0 in the child */
__asm__(".text\n.globl sys_fork\nsys_fork:\n"
    "\tmovel #2,%d0\n\ttrap #0\n\tbccs 1f\n\tnegl %d0\n\trts\n"
    "1:\ttstl %d1\n\tbeqs 2f\n\tmoveq #0,%d0\n2:\trts\n");
/* tas(p): the byte's old value; bit 7 is set afterwards */
__asm__(".text\n.globl tas\ntas:\n\tmovel %sp@(4),%a0\n\tmoveq #0,%d0\n"
    "\tmoveb %a0@,%d0\n\ttas %a0@\n\trts\n");
int sys_exit(int) __attribute__((noreturn));
int sys_write(int, const void *, size_t);
int sys_open(const char *, int, int);
int sys_munmap(void *, size_t);
int sys_mprotect(void *, size_t, int);
int sys_pread(int, void *, size_t, int, long, unsigned long);
long sys_mmap(void *, size_t, int, int, int, long, long, long);
int sys_wait4(int, int *, int, void *);
int sys_fork(void);
int tas(volatile unsigned char *);

#define	PAGE		4096
#define	USER_END	0xFFF000UL	/* CMMC68_USER_END */
#define	MAP_ANON_PRIV	(0x1000 | 0x0002)
#define	MAP_FIXED	0x0010
#define	SIGSEGV		11

static int con = -1, bad, kmem;

static void puts_(const char *s)
{ const char *e = s; while (*e) e++; sys_write(con, s, e - s); }
static void puthex(unsigned long v)
{ static const char h[] = "0123456789abcdef"; char b[9]; int i;
  for (i = 0; i < 8; i++) b[i] = h[(v >> (28 - 4 * i)) & 15]; b[8] = 0;
  puts_(b); }

static void
want(const char *what, long got, long wanted)
{

	if (got == wanted)
		return;
	puts_("TEST: FAILED: "); puts_(what); puts_(" 0x"); puthex(got);
	puts_(" 0x"); puthex(wanted); puts_("\r\n");
	bad++;
}

static unsigned long
tascnt(void)
{
	unsigned long n = 0;

	want("kmem", sys_pread(kmem, &n, sizeof(n), 0, 0, MMUTEST_SOFTCNT),
	    sizeof(n));
	return n;
}

/* 1. The address space */
static void
space(void)
{
	/* numbers the kernel uses too: its text, data and dynamic VA */
	static const unsigned long at[] = { 0x100000, 0x010000, 0x180000,
	    0x7FF000, 0x800000, 0xA00000, 0xC00000, 0xEFF000 - PAGE,
	    0xFC0000 - 0x200000, 0xD00000 };
	unsigned long a, big, i;
	volatile unsigned long *p;
	long r;

	for (i = 0; i < sizeof(at) / sizeof(at[0]); i++) {
		r = sys_mmap((void *)at[i], PAGE, 3,
		    MAP_ANON_PRIV | MAP_FIXED, -1, 0, 0, 0);
		want("fixed map", r, at[i]);
		if ((unsigned long)r != at[i])
			return;
		p = (volatile unsigned long *)at[i];
		p[0] = at[i] ^ 0x5a5a5a5a;
		p[PAGE / 4 - 1] = ~at[i];
	}
	/* a system call in between: the kernel runs at these numbers */
	(void)tascnt();
	for (i = 0; i < sizeof(at) / sizeof(at[0]); i++) {
		p = (volatile unsigned long *)at[i];
		want("fixed data", p[0], at[i] ^ 0x5a5a5a5a);
		want("fixed data", p[PAGE / 4 - 1], ~at[i]);
		want("fixed unmap", sys_munmap((void *)at[i], PAGE), 0);
	}

	/* 12 MB in one piece, a word in every 16th page */
	big = sys_mmap(0, 12UL << 20, 3, MAP_ANON_PRIV, -1, 0, 0, 0);
	if ((long)big < 0 && (long)big > -4096) {
		want("12 MB map", big, 0);
		return;
	}
	puts_("TEST: 12 MB at 0x"); puthex(big); puts_("\r\n");
	for (a = big; a < big + (12UL << 20); a += 16 * PAGE)
		*(volatile unsigned long *)a = a;
	*(volatile unsigned long *)(big + (12UL << 20) - 4) = 0x12345678;
	for (a = big; a < big + (12UL << 20); a += 16 * PAGE)
		if (*(volatile unsigned long *)a != a)
			break;
	want("12 MB data", a, big + (12UL << 20));
	want("12 MB end", *(volatile unsigned long *)(big + (12UL << 20) - 4),
	    0x12345678);
	want("12 MB unmap", sys_munmap((void *)big, 12UL << 20), 0);

	/* 2. the stack */
	a = (unsigned long)&a;
	puts_("TEST: stack at 0x"); puthex(a); puts_("\r\n");
	want("stack", a >= USER_END - 16 * PAGE && a < USER_END, 1);
}

/* 3. A child that touches addr has to die of SIGSEGV */
static void
segv(const char *what, unsigned long addr, int wr)
{
	int pid, st = 0;

	pid = sys_fork();
	if (pid == 0) {
		if (wr)
			*(volatile unsigned char *)addr = 1;
		else
			(void)*(volatile unsigned char *)addr;
		sys_exit(0);
	}
	want("fork", pid > 0, 1);
	want("wait", sys_wait4(pid, &st, 0, 0), pid);
	want(what, st & 0x7f, SIGSEGV);
}

/* 4. TAS */
static void
tastest(void)
{
	volatile unsigned char *p;
	unsigned long n0, n1;
	int pid, st = 0;

	p = (volatile unsigned char *)sys_mmap(0, 4 * PAGE, 3, MAP_ANON_PRIV,
	    -1, 0, 0, 0);

	/*
	 * A page first read: it is there, may be written, and is not
	 * modified.  The first write is the pmap's own fault, once.
	 */
	want("read fresh", p[3 * PAGE], 0);
	n0 = tascnt();
	want("tas clean", tas(p + 3 * PAGE), 0);
	n1 = tascnt();
	want("tas clean new", p[3 * PAGE], 0x80);
	puts_("TEST: faults for Modified: 0x"); puthex(n1 - n0); puts_("\r\n");
	puts_("TEST: since boot: 0x"); puthex(n1); puts_("\r\n");
	p[3 * PAGE] = 0x22;
	want("tas old 2", tas(p + 3 * PAGE), 0x22);
	want("tas new 2", p[3 * PAGE], 0xa2);
	want("no more of them", tascnt() - n1, 0);

	/*
	 * A page written, unmapped by taking all access away, given back
	 * and read: mapped by a read again, but known to be modified.
	 */
	p[0] = 0x11;
	want("prot none", sys_mprotect((void *)p, PAGE, 0), 0);
	want("prot rw", sys_mprotect((void *)p, PAGE, 3), 0);
	want("read back", p[0], 0x11);
	n0 = tascnt();
	want("tas old", tas(p), 0x11);
	want("tas new", p[0], 0x91);
	want("none for a page already modified", tascnt() - n0, 0);

	/* a page never touched */
	want("tas fresh", tas(p + PAGE), 0);
	want("tas fresh new", p[PAGE], 0x80);

	/* copy-on-write: the child's TAS must not reach the parent */
	p[2 * PAGE] = 0x33;
	pid = sys_fork();
	if (pid == 0) {
		if (tas(p + 2 * PAGE) != 0x33 || p[2 * PAGE] != 0xb3)
			sys_exit(1);
		sys_exit(0);
	}
	want("fork", pid > 0, 1);
	want("wait", sys_wait4(pid, &st, 0, 0), pid);
	want("tas cow child", st, 0);
	want("tas cow parent", p[2 * PAGE], 0x33);
	want("tas cow parent tas", tas(p + 2 * PAGE), 0x33);
	want("tas cow parent new", p[2 * PAGE], 0xb3);
}

int
cmain(void)
{

	con = sys_open("/dev/console", 2, 0);
	kmem = sys_open("/dev/kmem", 0, 0);
	if (kmem < 0) {
		puts_("TEST: setup failed\r\n");
		sys_exit(2);
	}
	space();
	puts_("TEST: address space done\r\n");
	segv("page 0 read", 0, 0);
	segv("page 0 write", 8, 1);
	puts_("TEST: faults done\r\n");
	tastest();
	puts_("TEST: TAS done\r\n");

	puts_(bad ? "TEST: FAILED\r\n" : "TEST: passed\r\n");
	sys_exit(bad ? 1 : 99);
}
__asm__(".text\n.globl _start\n_start:\n\tjsr cmain\n1:\tbras 1b\n");
/* NetBSD ELF note: required by the kernel's native ELF probe */
__asm__(".section .note.netbsd.ident,\"a\",@note\n\t.p2align 2\n"
    "\t.long 7\n\t.long 4\n\t.long 1\n\t.ascii \"NetBSD\\0\\0\"\n"
    "\t.long 1199000500\n\t.text\n");

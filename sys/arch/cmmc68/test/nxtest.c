/*
 * Freestanding no-execute test, run as /sbin/init.
 * No libc, no %a5: raw syscalls only.  See README.md.
 *
 * The MMU's EX bit gates instruction fetches (rev2), and the pmap sets
 * it only on executable mappings.  Each case runs in a child, which
 * calls a two-byte function ("rts") placed somewhere:
 *   - in .data, on the stack, in a read/write mmap: the child must die
 *     of SIGSEGV;
 *   - in a read/write/execute mmap, and in a read/write mmap made
 *     executable with mprotect after it was written (so the page is
 *     already mapped without EX): the call must return;
 *   - in a mapping whose execute permission mprotect took away again:
 *     SIGSEGV.
 *
 * Result is reported through the kernel's "init died" panic:
 *   exit 66   all cases behaved
 *   exit 1    at least one did not (each is printed)
 */
typedef unsigned long size_t;
#define SYSCALL(name, num) \
	__asm__(".text\n.globl " #name "\n" #name ":\n" \
	    "\tmovel #" #num ",%d0\n\ttrap #0\n\tbccs 1f\n\tnegl %d0\n1:\trts\n")
SYSCALL(sys_exit, 1);
SYSCALL(sys_write, 4);
SYSCALL(sys_open, 5);
SYSCALL(sys_mprotect, 74);
SYSCALL(sys_mmap, 197);
SYSCALL(sys_wait4, 449);
__asm__(".text\n.globl sys_fork\nsys_fork:\n"
    "\tmovel #2,%d0\n\ttrap #0\n\tbccs 1f\n\tnegl %d0\n\trts\n"
    "1:\ttstl %d1\n\tbeqs 2f\n\tmoveq #0,%d0\n2:\trts\n");
int sys_exit(int) __attribute__((noreturn));
int sys_write(int, const void *, size_t);
int sys_open(const char *, int, int);
int sys_mprotect(void *, size_t, int);
long sys_mmap(void *, size_t, int, int, int, long, long, long);
int sys_wait4(int, int *, int, void *);
int sys_fork(void);

#define	PROT_R	1
#define	PROT_W	2
#define	PROT_X	4
#define	SIGSEGV	11
#define	RTS	0x4E75

static int con = -1, bad;
static void puts_(const char *s)
{ const char *e = s; while (*e) e++; sys_write(con, s, e - s); }
static void puthex(unsigned long v)
{ static const char h[] = "0123456789abcdef"; char b[9]; int i;
  for (i = 0; i < 8; i++) b[i] = h[(v >> (28 - 4 * i)) & 15]; b[8] = 0;
  puts_(b); }

static volatile unsigned short in_data[2] = { RTS, RTS };

static unsigned short *
map(int prot)
{
	/* MAP_ANON|MAP_PRIVATE, fd -1, pad, off 0 */
	long p = sys_mmap(0, 4096, prot, 0x1000 | 0x0002, -1, 0, 0, 0);

	if (p < 0 && p > -4096) {
		puts_("TEST: mmap failed\r\n");
		sys_exit(3);
	}
	return (unsigned short *)p;
}

static void
call(volatile unsigned short *code)
{
	((void (*)(void))code)();
}

static void
child(int n)
{
	volatile unsigned short on_stack[2];
	unsigned short *p;

	switch (n) {
	case 0:
		call(in_data);
		break;
	case 1:
		on_stack[0] = RTS;
		call(on_stack);
		break;
	case 2:
		p = map(PROT_R | PROT_W);
		*p = RTS;
		call(p);
		break;
	case 3:
		p = map(PROT_R | PROT_W | PROT_X);
		*p = RTS;
		call(p);
		break;
	case 4:
		p = map(PROT_R | PROT_W);
		*p = RTS;
		if (sys_mprotect(p, 4096, PROT_R | PROT_X) != 0)
			sys_exit(4);
		call(p);
		break;
	case 5:
		p = map(PROT_R | PROT_W | PROT_X);
		*p = RTS;
		call(p);
		if (sys_mprotect(p, 4096, PROT_R | PROT_W) != 0)
			sys_exit(4);
		call(p);
		break;
	}
	sys_exit(0);
}

int
cmain(void)
{
	static const struct { const char *what; int want; } t[] = {
		{ ".data", SIGSEGV },
		{ "stack", SIGSEGV },
		{ "mmap rw", SIGSEGV },
		{ "mmap rwx", 0 },
		{ "mmap rw, mprotect rx", 0 },
		{ "mmap rwx, mprotect rw", SIGSEGV },
	};
	int n, pid, st;

	con = sys_open("/dev/console", 2, 0);
	for (n = 0; n < 6; n++) {
		pid = sys_fork();
		if (pid == 0)
			child(n);
		st = -1;
		if (pid < 0 || sys_wait4(pid, &st, 0, 0) != pid) {
			puts_("TEST: fork/wait failed\r\n");
			sys_exit(2);
		}
		puts_("TEST: call into "); puts_(t[n].what);
		puts_(" -> status 0x"); puthex(st);
		if (st != t[n].want) {
			puts_(" FAILED, wanted 0x"); puthex(t[n].want);
			bad++;
		}
		puts_("\r\n");
	}
	puts_(bad ? "TEST: FAILED\r\n" : "TEST: passed\r\n");
	sys_exit(bad ? 1 : 66);
}
__asm__(".text\n.globl _start\n_start:\n\tjsr cmain\n1:\tbras 1b\n");
/* NetBSD ELF note: required by the kernel's native ELF probe */
__asm__(".section .note.netbsd.ident,\"a\",@note\n\t.p2align 2\n"
    "\t.long 7\n\t.long 4\n\t.long 1\n\t.ascii \"NetBSD\\0\\0\"\n"
    "\t.long 1199000500\n\t.text\n");

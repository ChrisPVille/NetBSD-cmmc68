/*
 * Freestanding out-of-memory test, run as /sbin/init.
 * No libc, no %a5: raw syscalls only.  See README.md.
 *
 * Three rounds: fork a child that maps and touches 256 KB anonymous
 * chunks until mmap fails or the kernel kills it ("UVM: ... killed:
 * out of swap"; there is no swap).  The system must come back each
 * time: no hang in the pagedaemon, no panic.
 *
 * Result is reported through the kernel's "init died" panic:
 *   exit 103  all rounds completed (status of each child printed)
 */
typedef unsigned long size_t;
#define SYSCALL(name, num) \
	__asm__(".text\n.globl " #name "\n" #name ":\n" \
	    "\tmovel #" #num ",%d0\n\ttrap #0\n\tbccs 1f\n\tnegl %d0\n1:\trts\n")
SYSCALL(sys_exit, 1);
SYSCALL(sys_write, 4);
SYSCALL(sys_open, 5);
SYSCALL(sys_wait4, 449);
SYSCALL(sys_mmap, 197);
__asm__(".text\n.globl sys_fork\nsys_fork:\n"
    "\tmovel #2,%d0\n\ttrap #0\n\tbccs 1f\n\tnegl %d0\n\trts\n"
    "1:\ttstl %d1\n\tbeqs 2f\n\tmoveq #0,%d0\n2:\trts\n");
int sys_exit(int) __attribute__((noreturn));
int sys_write(int, const void *, size_t);
int sys_open(const char *, int, int);
int sys_wait4(int, int *, int, void *);
long sys_mmap(void *, size_t, int, int, int, long, long, long);
int sys_fork(void);

static int con = -1;
static void puts_(const char *s)
{ const char *e = s; while (*e) e++; sys_write(con, s, e - s); }
static void putn(unsigned long v)
{ char b[12]; int i = 11; b[i] = 0;
  do { b[--i] = '0' + v % 10; v /= 10; } while (v); puts_(&b[i]); }

#define CHUNK	(256 * 1024)

static void
hog(void)
{
	int n;
	for (n = 0; ; n++) {
		/* PROT_READ|WRITE, MAP_ANON|MAP_PRIVATE, fd -1, pad, off 0 */
		long p = sys_mmap(0, CHUNK, 3, 0x1000 | 0x0002, -1, 0, 0, 0);
		if (p < 0 && p > -4096) {
			puts_("TEST: mmap failed after ");
			putn(n); puts_(" chunks\r\n");
			sys_exit(1);
		}
		for (long o = 0; o < CHUNK; o += 4096)
			((volatile char *)p)[o] = 1;
		puts_(".");
	}
}

int
cmain(void)
{
	int r, st, pid, ok = 0;
	con = sys_open("/dev/console", 2, 0);
	for (r = 1; r <= 3; r++) {
		puts_("TEST: round "); putn(r); puts_("\r\n");
		pid = sys_fork();
		if (pid == 0)
			hog();
		if (pid < 0) { puts_("TEST: fork failed\r\n"); continue; }
		st = 0;
		if (sys_wait4(pid, &st, 0, 0) != pid) { puts_("TEST: wait failed\r\n"); continue; }
		puts_("\r\nTEST: child status 0x");
		{ static const char h[] = "0123456789abcdef"; char b[9]; int i;
		  for (i = 0; i < 8; i++) b[i] = h[(st >> (28 - 4 * i)) & 15]; b[8] = 0; puts_(b); }
		puts_("\r\n");
		ok++;
	}
	puts_("TEST: done\r\n");
	sys_exit(100 + ok);
}
__asm__(".text\n.globl _start\n_start:\n\tjsr cmain\n1:\tbras 1b\n");
/* NetBSD ELF note: required by the kernel's native ELF probe */
__asm__(".section .note.netbsd.ident,\"a\",@note\n\t.p2align 2\n"
    "\t.long 7\n\t.long 4\n\t.long 1\n\t.ascii \"NetBSD\\0\\0\"\n"
    "\t.long 1199000500\n\t.text\n");

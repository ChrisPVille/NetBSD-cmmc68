/*
 * Freestanding console tty test, run as /sbin/init.
 * No libc, no %a5: raw syscalls only.  See README.md.
 *
 * Opens /dev/console, writes a line, prompts "type: " and reads a line.
 * Result via the kernel's "init died" panic:
 *   exit = first character typed       success
 *   exit 100+errno                     open failed
 *   exit 170+errno                     write/read failed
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

void cmain(void);

void
cmain(void)
{
	int w;
	con = sys_open("/dev/console", 2, 0);
	if (con < 0)
		sys_exit(100 + (-con & 0x3f));
	w = sys_write(con, "HELLO FROM USERLAND\r\n", 21);
	if (w < 0)
		sys_exit(170 + (-w & 0x3f));
	{
		char b[16];
		sys_write(con, "type: ", 6);
		w = sys_read(con, b, sizeof b);
		if (w < 0)
			sys_exit(170 + (-w & 0x3f));
		sys_exit(b[0]);
	}
}
__asm__(".text\n.globl _start\n_start:\n\tjsr cmain\n1:\tbras 1b\n");

/* NetBSD ELF note: required by the kernel's native ELF probe */
__asm__(".section .note.netbsd.ident,\"a\",@note\n\t.p2align 2\n"
    "\t.long 7\n\t.long 4\n\t.long 1\n\t.ascii \"NetBSD\\0\\0\"\n"
    "\t.long 1199000500\n\t.text\n");

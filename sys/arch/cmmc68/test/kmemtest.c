/*
 * Freestanding /dev/mem and /dev/kmem access test, run as /sbin/init.
 * No libc, no %a5: raw syscalls only.  See README.md.
 *
 * Checks what mm_md_kernacc() (machdep.c) and mm_md_physacc() (the
 * shared one, going by the RAM probe's phys_seg_list[]) let through:
 * the kernel image may be read, its rodata may not be written, and
 * device space is refused instead of being touched.  (The kernel's
 * text is not in /dev/kmem at all: it is fetched through an MMU context
 * of its own, and its addresses are dynamic kernel memory to a data
 * cycle.  /dev/mem has it, in MRAM.)
 *
 * Result is reported through the kernel's "init died" panic:
 *   exit 77   all checks passed
 *   exit 1    at least one check failed (each is printed)
 *
 * mktest.sh defines KMEMTEST_DATA as the address of cmmc68_boot_flags,
 * a word of kernel .data that does not change after boot, and
 * KERN_RODATA as where the kernel's rodata starts.
 */
typedef unsigned long size_t;
#define SYSCALL(name, num) \
	__asm__(".text\n.globl " #name "\n" #name ":\n" \
	    "\tmovel #" #num ",%d0\n\ttrap #0\n\tbccs 1f\n\tnegl %d0\n1:\trts\n")
SYSCALL(sys_exit, 1);
SYSCALL(sys_write, 4);
SYSCALL(sys_open, 5);
SYSCALL(sys_pread, 173);
SYSCALL(sys_pwrite, 174);
int sys_exit(int) __attribute__((noreturn));
int sys_write(int, const void *, size_t);
int sys_open(const char *, int, int);
/* fd, buf, nbyte, pad, 64-bit offset as two longs (big endian) */
int sys_pread(int, void *, size_t, int, long, unsigned long);
int sys_pwrite(int, const void *, size_t, int, long, unsigned long);

#define	EFAULT	14

static int con = -1, bad;
static void puts_(const char *s)
{ const char *e = s; while (*e) e++; sys_write(con, s, e - s); }
static void puthex(unsigned long v)
{ static const char h[] = "0123456789abcdef"; char b[9]; int i;
  for (i = 0; i < 8; i++) b[i] = h[(v >> (28 - 4 * i)) & 15]; b[8] = 0;
  puts_(b); }

static char buf[16];

/* Read (or write back what was just read) n bytes; want n or -errno. */
static void
check(const char *what, int fd, int wr, unsigned long off, int n, int want)
{
	int r = wr ? sys_pwrite(fd, buf, n, 0, 0, off) :
	    sys_pread(fd, buf, n, 0, 0, off);

	puts_("TEST: "); puts_(what); puts_(wr ? " write 0x" : " read 0x");
	puthex(off); puts_(" -> 0x"); puthex(r);
	if (r != want) {
		puts_(" FAILED, wanted 0x"); puthex(want);
		bad++;
	}
	puts_("\r\n");
}

int
cmain(void)
{
	int mem, kmem;

	con = sys_open("/dev/console", 2, 0);
	mem = sys_open("/dev/mem", 0, 0);
	kmem = sys_open("/dev/kmem", 2, 0);
	if (mem < 0 || kmem < 0) {
		puts_("TEST: open failed\r\n");
		sys_exit(2);
	}

	/* Kernel rodata: read only */
	check("kmem rodata", kmem, 0, KERN_RODATA, 16, 16);
	check("kmem rodata", kmem, 1, KERN_RODATA, 16, -EFAULT);
	/* Kernel data: read and write (the same value back) */
	check("kmem data", kmem, 0, KMEMTEST_DATA, 4, 4);
	check("kmem data", kmem, 1, KMEMTEST_DATA, 4, 4);
	/* Below the kernel, pmap scratch slots, DUART, monitor ROM: refused */
	check("kmem low", kmem, 0, 0x001000, 4, -EFAULT);
	check("kmem scratch", kmem, 0, 0xEF8000, 4, -EFAULT);
	check("kmem duart", kmem, 0, 0xFD9000, 4, -EFAULT);
	check("kmem rom", kmem, 0, 0xFE0000, 4, -EFAULT);

	/* Physical: RAM is readable, device space is not */
	check("mem mram", mem, 0, 0x000000, 16, 16);
	check("mem sram", mem, 0, 0x800000, 16, 16);
	check("mem duart", mem, 0, 0xFD9000, 4, -EFAULT);
	check("mem rom", mem, 0, 0xFE0000, 4, -EFAULT);

	puts_(bad ? "TEST: FAILED\r\n" : "TEST: passed\r\n");
	sys_exit(bad ? 1 : 77);
}
__asm__(".text\n.globl _start\n_start:\n\tjsr cmain\n1:\tbras 1b\n");
/* NetBSD ELF note: required by the kernel's native ELF probe */
__asm__(".section .note.netbsd.ident,\"a\",@note\n\t.p2align 2\n"
    "\t.long 7\n\t.long 4\n\t.long 1\n\t.ascii \"NetBSD\\0\\0\"\n"
    "\t.long 1199000500\n\t.text\n");

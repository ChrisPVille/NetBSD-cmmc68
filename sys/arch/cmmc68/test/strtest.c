/*
 * strtest.c -- memset, memcpy and memmove of libkern, which are the
 * sources libc uses too (common/lib/libc/arch/m68k/string), against
 * byte loops: every alignment of destination and source, lengths on
 * both sides of each path in them (bytes, long words, eight long words,
 * the 96-byte movem rounds from 256 bytes up), the bytes on either
 * side untouched, and for memmove both directions of overlap.
 *
 * Exit 73 = all passed.  Anything else is the number of the check.
 */
typedef unsigned long size_t;
void *memset(void *, int, size_t);
void *memcpy(void *, const void *, size_t);
void *memmove(void *, const void *, size_t);

#define	SYSCALL(name, num) \
	__asm__(".text\n.globl " #name "\n" #name ":\n" \
	    "\tmovel #" #num ",%d0\n\ttrap #0\n\tbccs 1f\n\tnegl %d0\n1:\trts\n")
SYSCALL(sys_exit, 1);
SYSCALL(sys_write, 4);
SYSCALL(sys_open, 5);
long sys_exit(long);
long sys_write(long, const void *, long);
long sys_open(const char *, long, long);

#define	GUARD	8
#define	MAXLEN	1100
static unsigned char a[MAXLEN + 2 * GUARD + 8], b[MAXLEN + 2 * GUARD + 8],
    ref[MAXLEN + 2 * GUARD + 8];
static unsigned seed = 12345;

static unsigned
rnd(void)
{
	seed = seed * 1103515245u + 12345u;
	return seed >> 16;
}

static void
fill(unsigned char *p, size_t n)
{
	while (n--)
		*p++ = rnd();
}

static int
same(const unsigned char *p, const unsigned char *q, size_t n)
{
	while (n--)
		if (*p++ != *q++)
			return 0;
	return 1;
}

static const unsigned short lens[] = {
	0, 1, 2, 3, 4, 5, 7, 8, 9, 14, 15, 16, 17, 31, 32, 33, 35, 63, 64, 65,
	95, 96, 97, 127, 128, 129, 191, 192, 193, 254, 255, 256, 257, 258,
	259, 260, 261, 287, 288, 289, 351, 352, 353, 355, 383, 384, 385, 447,
	448, 449, 511, 512, 513, 1023, 1024, 1025, 1027, 1090,
};
#define	NLENS	(sizeof lens / sizeof lens[0])

int
_start(void)
{
	int con = sys_open("/dev/console", 2, 0);
	unsigned i, da, sa;

	for (i = 0; i < NLENS; i++) {
		size_t n = lens[i];

		for (da = 0; da < 4; da++) {
			unsigned char *d = a + GUARD + da;
			int c = rnd() & 0xFF;
			size_t k;

			/* memset */
			fill(a, sizeof a);
			for (k = 0; k < sizeof a; k++)
				ref[k] = a[k];
			for (k = 0; k < n; k++)
				ref[GUARD + da + k] = c;
			if (memset(d, c | 0x5500, n) != d)
				sys_exit(1);
			if (!same(a, ref, sizeof a))
				sys_exit(2);

			for (sa = 0; sa < 4; sa++) {
				unsigned char *s = b + GUARD + sa;

				/* memcpy between two arrays */
				fill(a, sizeof a);
				fill(b, sizeof b);
				for (k = 0; k < sizeof a; k++)
					ref[k] = a[k];
				for (k = 0; k < n; k++)
					ref[GUARD + da + k] = s[k];
				if (memcpy(d, s, n) != d)
					sys_exit(3);
				if (!same(a, ref, sizeof a))
					sys_exit(4);

				/* memmove within one, destination below ... */
				fill(a, sizeof a);
				for (k = 0; k < sizeof a; k++)
					ref[k] = a[k];
				s = a + GUARD + da + 4 + sa;	/* 4 to 7 above */
				if (s + n <= a + sizeof a - GUARD) {
					for (k = 0; k < n; k++)
						ref[GUARD + da + k] = s[k];
					if (memmove(d, s, n) != d)
						sys_exit(5);
					if (!same(a, ref, sizeof a))
						sys_exit(6);
				}

				/* ... and above the source */
				fill(a, sizeof a);
				for (k = 0; k < sizeof a; k++)
					ref[k] = a[k];
				s = a + GUARD + sa;
				d = s + 4 + da;
				if (d + n <= a + sizeof a - GUARD) {
					for (k = n; k-- > 0; )
						ref[GUARD + sa + 4 + da + k] = s[k];
					if (memmove(d, s, n) != d)
						sys_exit(7);
					if (!same(a, ref, sizeof a))
						sys_exit(8);
				}
				d = a + GUARD + da;
			}
		}
	}
	sys_write(con, "strtest: all passed\n", 20);
	sys_exit(73);
	return 0;
}

/* NetBSD ELF note: required by the kernel's native ELF probe */
__asm__(".section .note.netbsd.ident,\"a\",@note\n\t.p2align 2\n"
    "\t.long 7\n\t.long 4\n\t.long 1\n\t.ascii \"NetBSD\\0\\0\"\n"
    "\t.long 1199000500\n\t.text\n");

/*
 * cmpdf.c -- double comparisons for the soft-float ABI, in integer code.
 *
 * A compare through the 68882 costs more than this (two operand loads
 * and a condition dialog).  The functions are here because libgcc keeps
 * its compare core in the same object as __adddf3 and friends: with
 * these defined, that object is never pulled into the link.
 *
 * A double argument arrives as two 32-bit words, high word first.
 */

typedef unsigned long u32;

/* -1, 0, 1 for a < b, a == b, a > b; 2 if either is a NaN */
static inline int
cmp(u32 ah, u32 al, u32 bh, u32 bl)
{
	u32 am = ah & 0x7fffffffUL, bm = bh & 0x7fffffffUL;
	int neg;

	if (am > 0x7ff00000UL || (am == 0x7ff00000UL && al != 0) ||
	    bm > 0x7ff00000UL || (bm == 0x7ff00000UL && bl != 0))
		return 2;
	if ((am | bm | al | bl) == 0)
		return 0;			/* +0 == -0 */
	neg = (ah >> 31) != 0;
	if (neg != ((bh >> 31) != 0))
		return neg ? -1 : 1;
	if (ah == bh && al == bl)
		return 0;
	if (am < bm || (am == bm && al < bl))
		return neg ? 1 : -1;
	return neg ? -1 : 1;
}

/* libgcc's contracts: what each returns when the operands are unordered
 * makes the caller's test (== 0, < 0, >= 0, ...) come out false. */

int
__cmpdf2(u32 ah, u32 al, u32 bh, u32 bl)
{
	int r = cmp(ah, al, bh, bl);
	return r == 2 ? 1 : r;
}

int
__eqdf2(u32 ah, u32 al, u32 bh, u32 bl)
{
	return cmp(ah, al, bh, bl) != 0;
}

int
__nedf2(u32 ah, u32 al, u32 bh, u32 bl)
{
	return cmp(ah, al, bh, bl) != 0;
}

int
__ltdf2(u32 ah, u32 al, u32 bh, u32 bl)
{
	int r = cmp(ah, al, bh, bl);
	return r == 2 ? 1 : r;
}

int
__ledf2(u32 ah, u32 al, u32 bh, u32 bl)
{
	int r = cmp(ah, al, bh, bl);
	return r == 2 ? 1 : r;
}

int
__gtdf2(u32 ah, u32 al, u32 bh, u32 bl)
{
	int r = cmp(ah, al, bh, bl);
	return r == 2 ? -1 : r;
}

int
__gedf2(u32 ah, u32 al, u32 bh, u32 bl)
{
	int r = cmp(ah, al, bh, bl);
	return r == 2 ? -1 : r;
}

/*
 * cmpsf.c -- single comparisons for the soft-float ABI, in integer code.
 * See cmpdf.c for why they are part of this library.
 */

typedef unsigned long u32;

/* -1, 0, 1 for a < b, a == b, a > b; 2 if either is a NaN */
static inline int
cmp(u32 a, u32 b)
{
	u32 am = a & 0x7fffffffUL, bm = b & 0x7fffffffUL;
	int neg;

	if (am > 0x7f800000UL || bm > 0x7f800000UL)
		return 2;
	if ((am | bm) == 0)
		return 0;			/* +0 == -0 */
	neg = (a >> 31) != 0;
	if (neg != ((b >> 31) != 0))
		return neg ? -1 : 1;
	if (a == b)
		return 0;
	if (am < bm)
		return neg ? 1 : -1;
	return neg ? -1 : 1;
}

int
__cmpsf2(u32 a, u32 b)
{
	int r = cmp(a, b);
	return r == 2 ? 1 : r;
}

int
__eqsf2(u32 a, u32 b)
{
	return cmp(a, b) != 0;
}

int
__nesf2(u32 a, u32 b)
{
	return cmp(a, b) != 0;
}

int
__ltsf2(u32 a, u32 b)
{
	int r = cmp(a, b);
	return r == 2 ? 1 : r;
}

int
__lesf2(u32 a, u32 b)
{
	int r = cmp(a, b);
	return r == 2 ? 1 : r;
}

int
__gtsf2(u32 a, u32 b)
{
	int r = cmp(a, b);
	return r == 2 ? -1 : r;
}

int
__gesf2(u32 a, u32 b)
{
	int r = cmp(a, b);
	return r == 2 ? -1 : r;
}

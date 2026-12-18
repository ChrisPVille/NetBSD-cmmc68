/*
 * selftest.c -- checks libfp882 against known results.
 *
 * Exact operations (add, subtract, multiply, divide, sqrt, fmod,
 * remainder, rint, trunc) must match IEEE 754 bit for bit.  The
 * transcendental functions must be within a few units in the last
 * place.  Operands are volatile so the compiler cannot fold anything.
 *
 * No libc or libm: the only outside calls are the ones under test and
 * the integer/conversion helpers of libgcc.
 */

#include "../fp882.h"
#include "selftest.h"

double	sqrt(double), sin(double), cos(double), tan(double), asin(double),
	acos(double), atan(double), sinh(double), cosh(double), tanh(double),
	atanh(double), exp(double), expm1(double), exp2(double), log(double),
	log10(double), log2(double), log1p(double), rint(double),
	trunc(double), fmod(double, double), remainder(double, double);
float	sqrtf(float), sinf(float), expf(float), logf(float), atanf(float),
	fmodf(float, float), rintf(float);

typedef unsigned long u32;
typedef unsigned long long u64;

static void (*out)(int);
static int fails;

static void
puts_(const char *s)
{
	while (*s)
		out(*s++);
}

static void
hex32(u32 v)
{
	int i;

	for (i = 28; i >= 0; i -= 4)
		out("0123456789abcdef"[(v >> i) & 15]);
}

static u64
dbits(double d)
{
	union { double d; u32 w[2]; } u;

	u.d = d;
	return ((u64)u.w[0] << 32) | u.w[1];
}

static u32
fbits(float f)
{
	union { float f; u32 w; } u;

	u.f = f;
	return u.w;
}

static void
result(const char *name, int ok, u64 got, u64 want)
{
	if (ok)
		return;
	fails++;
	puts_("FAIL ");
	puts_(name);
	puts_(": got ");
	hex32((u32)(got >> 32));
	out(' ');
	hex32((u32)got);
	puts_(" want ");
	hex32((u32)(want >> 32));
	out(' ');
	hex32((u32)want);
	out('\n');
}

/* got must be within ulps units in the last place of want */
static void
dnear(const char *name, double got, u64 want, unsigned ulps)
{
	u64 g = dbits(got);
	u64 diff = g > want ? g - want : want - g;

	result(name, diff <= ulps, g, want);
}

static void
dexact(const char *name, double got, u64 want)
{
	dnear(name, got, want, 0);
}

static void
fnear(const char *name, float got, u32 want, unsigned ulps)
{
	u32 g = fbits(got);
	u32 diff = g > want ? g - want : want - g;

	result(name, diff <= ulps, g, want);
}

static void
check(const char *name, int ok)
{
	result(name, ok, 0, 0);
}

static volatile double d0 = 0.0, d1 = 1.0, d2 = 2.0, d3 = 3.0, d10 = 10.0,
    dp1 = 0.1, dp2 = 0.2, d15 = 1.5, d225 = 2.25, d35 = 3.5, d105 = 10.5,
    d25 = 2.5, dm27 = -2.7, d16 = 16.0, d8 = 8.0, d1000 = 1000.0,
    dhalf = 0.5, dbig = 1e308, dm1 = -1.0;
static volatile float f1 = 1.0f, f3 = 3.0f, fp1 = 0.1f, fp2 = 0.2f,
    f2 = 2.0f, f105 = 10.5f, f25 = 2.5f, f0 = 0.0f;

/* 2^-53 + 2^-105: see the double-rounding check */
static volatile union { u32 w[2]; double d; } tiny = { { 0x3ca00000UL, 1 } };
/* smallest denormal */
static volatile union { u32 w[2]; double d; } denorm = { { 0, 1 } };

#define	PI_BITS		0x400921fb54442d18ULL
#define	INF_BITS	0x7ff0000000000000ULL

static void
arith(void)
{
	volatile double nan;

	dexact("1.5+2.25", d15 + d225, 0x400e000000000000ULL);
	dexact("0.1+0.2", dp1 + dp2, 0x3fd3333333333334ULL);
	dexact("1.5-2.25", d15 - d225, 0xbfe8000000000000ULL);
	dexact("2*3.5", d2 * d35, 0x401c000000000000ULL);
	dexact("0.1*0.2", dp1 * dp2, 0x3f947ae147ae147cULL);
	dexact("1/3", d1 / d3, 0x3fd5555555555555ULL);
	dexact("2/3", d2 / d3, 0x3fe5555555555555ULL);
	dexact("1/10", d1 / d10, 0x3fb999999999999aULL);
	dexact("sqrt 2", sqrt(d2), 0x3ff6a09e667f3bcdULL);
	dexact("sqrt 16", sqrt(d16), 0x4010000000000000ULL);
	dexact("fmod 10.5,3", fmod(d105, d3), 0x3ff8000000000000ULL);
	dexact("remainder 10.5,3", remainder(d105, d3),
	    0xbff8000000000000ULL);
	dexact("rint 2.5", rint(d25), 0x4000000000000000ULL);
	dexact("trunc -2.7", trunc(dm27), 0xc000000000000000ULL);

	/*
	 * 1 + (2^-53 + 2^-105) lies just above the midpoint between 1 and
	 * the next double, so it rounds up.  A 68882 left rounding to
	 * extended first drops the 2^-105 and then rounds the exact
	 * midpoint to even, giving 1: this fails unless the FPCR rounds
	 * to double (FP882_FPCR_DEFAULT).
	 */
	dexact("round once", d1 + tiny.d, 0x3ff0000000000001ULL);

	/* special values */
	dexact("1/0", d1 / d0, INF_BITS);
	dexact("-1/0", dm1 / d0, 0xfff0000000000000ULL);
	dexact("1e308*10", dbig * d10, INF_BITS);
	dexact("denormal*1", denorm.d * d1, 1);
	dexact("-(0)", -d0, 0x8000000000000000ULL);
	nan = d0 / d0;
	check("0/0 is NaN", nan != nan);
	check("NaN == NaN false", !(nan == nan));
	check("NaN < 1 false", !(nan < d1));
	check("NaN > 1 false", !(nan > d1));
	nan = sqrt(dm1);
	check("sqrt -1 is NaN", nan != nan);

	/* comparisons */
	check("-1 < 1", dm1 < d1);
	check("2 > 1", d2 > d1);
	check("1 <= 1", d1 <= d1);
	check("1 >= 2 false", !(d1 >= d2));
	check("-0 == 0", -d0 == d0);
	check("-2.7 < -1", dm27 < dm1);
	check("0.1 != 0.2", dp1 != dp2);

	/* single precision */
	fnear("1f/3f", f1 / f3, 0x3eaaaaabUL, 0);
	fnear("0.1f+0.2f", fp1 + fp2, 0x3e99999aUL, 0);
	fnear("0.1f*0.2f", fp1 * fp2, 0x3ca3d70bUL, 0);
	fnear("1f-3f", f1 - f3, 0xc0000000UL, 0);
	fnear("sqrtf 2", sqrtf(f2), 0x3fb504f3UL, 0);
	fnear("fmodf 10.5,3", fmodf(f105, f3), 0x3fc00000UL, 0);
	fnear("rintf 2.5", rintf(f25), 0x40000000UL, 0);
	fnear("-(0f)", -f0, 0x80000000UL, 0);
	check("1f < 3f", f1 < f3);
	check("3f > 1f", f3 > f1);
	check("0.1f != 0.2f", fp1 != fp2);
}

static void
transcendental(void)
{
	double pi = atan(d1) * 4.0;

	dnear("4*atan 1", pi, PI_BITS, 1);
	dexact("sin 0", sin(d0), 0);
	dexact("cos 0", cos(d0), 0x3ff0000000000000ULL);
	dexact("exp 0", exp(d0), 0x3ff0000000000000ULL);
	dexact("log 1", log(d1), 0);
	dnear("sin pi/6", sin(pi / 6.0), 0x3fe0000000000000ULL, 2);
	dnear("cos pi/3", cos(pi / 3.0), 0x3fe0000000000000ULL, 4);
	dnear("tan pi/4", tan(pi / 4.0), 0x3ff0000000000000ULL, 2);
	dnear("asin 0.5", asin(dhalf) * 6.0, PI_BITS, 2);
	dnear("acos 0.5", acos(dhalf) * 3.0, PI_BITS, 2);
	dnear("exp 1", exp(d1), 0x4005bf0a8b145769ULL, 1);
	dnear("log 10", log(d10), 0x40026bb1bbb55516ULL, 1);
	dnear("log10 1000", log10(d1000), 0x4008000000000000ULL, 1);
	dnear("log2 8", log2(d8), 0x4008000000000000ULL, 1);
	dnear("exp2 10", exp2(d10), 0x4090000000000000ULL, 1);
	dnear("expm1 1", expm1(d1), 0x3ffb7e151628aed2ULL, 1);
	dnear("log1p 1", log1p(d1), 0x3fe62e42fefa39efULL, 1);
	dnear("sinh 1", sinh(d1), 0x3ff2cd9fc44eb982ULL, 2);
	dnear("cosh 1", cosh(d1), 0x3ff8b07551d9f550ULL, 2);
	dnear("tanh 1", tanh(d1), 0x3fe85efab514f394ULL, 2);
	dnear("atanh 0.5", atanh(dhalf), 0x3fe193ea7aad030bULL, 2);
	dexact("log 0", log(d0), 0xfff0000000000000ULL);

	fnear("sinf 1", sinf(f1), 0x3f576aa4UL, 1);
	fnear("expf 1", expf(f1), 0x402df854UL, 1);
	fnear("logf 2", logf(f2), 0x3f317218UL, 1);
	fnear("atanf 1", atanf(f1), 0x3f490fdbUL, 1);
}

static void
control(void)
{
	volatile double sink;
	static const double a[3] = { 1.0, 2.0, 3.0 }, b[3] = { 4.0, 5.0, 6.0 };
	u32 cr = fp882_getcr();

	check("FPCR is the default", cr == FP882_FPCR_DEFAULT);

	fp882_setcr(FP882_FPCR_PD | FP882_FPCR_RP);
	dexact("1/3 rounded up", d1 / d3, 0x3fd5555555555556ULL);
	fp882_setcr(FP882_FPCR_PD | FP882_FPCR_RZ);
	dexact("2/3 rounded to zero", d2 / d3, 0x3fe5555555555555ULL);
	dexact("0.1+0.2 rounded to zero", dp1 + dp2, 0x3fd3333333333333ULL);
	fp882_setcr(cr);
	check("FPCR restored", fp882_getcr() == cr);

	fp882_setsr(0);
	check("FPSR cleared", (fp882_getsr() & 0xf8) == 0);
	sink = d1 / d0;		/* stored, so that the division is done */
	check("divide by zero flagged", (fp882_getsr() & FP882_FPSR_ADZ) != 0);
	sink = d1 / d3;
	check("inexact flagged", (fp882_getsr() & FP882_FPSR_AINEX) != 0);
	(void)sink;
	fp882_setsr(0);

	dexact("dot product", fp882_dot(a, b, 3), 0x4040000000000000ULL);
	dexact("empty dot product", fp882_dot(a, b, 0), 0);
}

int
fp882_selftest(void (*putc)(int))
{
	out = putc;
	fails = 0;
	arith();
	transcendental();
	control();
	if (fails == 0)
		puts_("fp882 selftest: all passed\n");
	else
		puts_("fp882 selftest: FAILED\n");
	return fails;
}

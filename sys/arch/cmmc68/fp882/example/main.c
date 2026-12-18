/*
 * main.c -- bare-metal libfp882 example for the CMMC-68.
 *
 * Runs the library self-test and prints a few results on DUART channel
 * A (19200 8N1, as the other CMMC-68 examples do).  Floating-point code
 * is ordinary C: the compiler's calls to __adddf3 and friends, and the
 * <math.h> functions, resolve to libfp882 because it is linked ahead of
 * libm and libgcc.
 */

#include "cmmc68.h"
#include "fp882.h"
#include "fp882reg.h"
#include "test/selftest.h"

double	sqrt(double), atan(double);

static void
serial_init(void)
{
	volatile uint8_t *du = DUART_REGS;

	du[DU_CRA] = CR_RST_MR;
	du[DU_CRA] = CR_RST_RX;
	du[DU_CRA] = CR_RST_TX;
	du[DU_CRA] = CR_RST_ERR;
	du[DU_CRA] = CR_RST_MR;
	du[DU_MRA] = MR1_CS8 | MR1_PNONE;
	du[DU_MRA] = MR2_STOP1;
	du[DU_ACR] = DUART_BAUD_ACR;
	du[DU_CSRA] = DUART_BAUD_CSR;
	du[DU_IMR] = 0;
	du[DU_CRA] = CR_ENA_TX | CR_ENA_RX;
}

static void
putc_(int c)
{
	volatile uint8_t *du = DUART_REGS;

	if (c == '\n')
		putc_('\r');
	while (!(du[DU_SRA] & SR_TXRDY))
		continue;
	du[DU_THRA] = c;
}

static void
print(const char *s)
{
	while (*s)
		putc_(*s++);
}

/* Print x with six decimals, using only arithmetic the library provides. */
static void
print_double(double x)
{
	unsigned long whole, frac;
	int i;
	char buf[12];

	if (x < 0) {
		putc_('-');
		x = -x;
	}
	whole = (unsigned long)x;
	frac = (unsigned long)((x - (double)whole) * 1000000.0 + 0.5);
	i = 0;
	do {
		buf[i++] = '0' + whole % 10;
		whole /= 10;
	} while (whole != 0);
	while (i > 0)
		putc_(buf[--i]);
	putc_('.');
	for (i = 5; i >= 0; i--) {
		buf[i] = '0' + frac % 10;
		frac /= 10;
	}
	for (i = 0; i < 6; i++)
		putc_(buf[i]);
}

int
main(void)
{
	volatile double two = 2.0, one = 1.0;

	serial_init();
	print("\nlibfp882 example\n");

	/*
	 * The loader turned the MMU on and mapped only what the common
	 * bootloader header lists, which does not include the FPU card.
	 * Map its page, one to one, for supervisor mode.
	 */
	MMU_PTBL[FP882_BASE >> 12] = PTE_KERN_RW | (FP882_BASE >> 12);

	fp882_init();		/* reset the 68882, load the default FPCR */

	print("sqrt(2)   = ");
	print_double(sqrt(two));
	print("\n4*atan(1) = ");
	print_double(4.0 * atan(one));
	print("\n");

	return fp882_selftest(putc_);
}

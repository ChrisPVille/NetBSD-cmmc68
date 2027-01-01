/*	$NetBSD$	*/

/*
 * MC68230 PI/T (Parallel Interface / Timer) driver for CMMC68.
 *
 * Timer: 24-bit countdown at 8 MHz / 32 = 250 kHz, generates
 * hz interrupts (vector 0x50) for the system clock.  The same counter
 * is the timecounter, so the time of day has 4 us resolution; sleeps
 * and timeouts are still counted in ticks.
 *
 * Parallel port: Port A output, Port B input (printer stub).
 */

#include <sys/param.h>
#include <sys/systm.h>
#include <sys/kernel.h>
#include <sys/device.h>
#include <sys/timetc.h>

#include <m68k/m68k.h>
#include <m68k/frame.h>
#include <machine/autoconf.h>
#include <machine/cpu.h>
#include <machine/vectors.h>
#include <machine/pitreg.h>

void pit_timer_start(void);
void pit_timer_intr(struct clockframe *);

static int pit_match(device_t, cfdata_t, void *);
static void pit_attach(device_t, device_t, void *);

CFATTACH_DECL_NEW(pit, 0,
    pit_match, pit_attach, NULL, NULL);

static volatile uint8_t *pit_regs;	/* the card, wherever its jumpers put it */
int pit_present;		/* set by pit_attach, checked by cpu_initclocks */

static u_int pit_get_timecount(struct timecounter *);

static uint32_t pit_period;	/* counts per tick, preload + 1 */
static uint32_t pit_base;	/* counts in the ticks taken so far */
static uint32_t pit_last;	/* what pit_get_timecount() last returned */

static struct timecounter pit_timecounter = {
	.tc_get_timecount = pit_get_timecount,
	.tc_counter_mask = ~0u,
	.tc_frequency = PIT_CLK_HZ / PIT_PRESCALER,
	.tc_name = "pit",
	.tc_quality = 100,
};

static int
pit_match(device_t parent, cfdata_t cf, void *aux)
{
	return !pit_present;
}

static void
pit_attach(device_t parent, device_t self, void *aux)
{
	struct mainbus_attach_args *ma = aux;
	volatile uint8_t *pit;
	extern char intrhand_autovec[];

	pit = pit_regs = (volatile uint8_t *)ma->ma_pa;
	pit_present = 1;

	/* Set Timer Interrupt Vector Register */
	pit[PIT_TIVR] = PIT_TIMER_VEC;

	/* Install interrupt handler at vector 0x50 */
	vec_set_entry(PIT_TIMER_VEC, intrhand_autovec);

	/* Configure parallel port: Port A = output, Port B = input */
	pit[PIT_PGCR] = 0x00;	/* Unidirectional mode */
	pit[PIT_PADDR] = 0xFF;	/* Port A all outputs */
	pit[PIT_PBDDR] = 0x00;	/* Port B all inputs */
	pit[PIT_PCDDR] = 0x00;	/* Port C all inputs */

	aprint_normal(": MC68230 PI/T, parallel port and %d Hz clock\n", hz);
	mainbus_note(self);
}

/*
 * Start the PIT timer at hz (options HZ, 100 by default).
 * Called from cpu_initclocks().
 */
void
pit_timer_start(void)
{
	volatile uint8_t *pit = pit_regs;
	const uint32_t preload = PIT_PRELOAD(hz);

	/* pit_get_timecount() reads the low two counter bytes only */
	KASSERT(preload > 0 && preload <= 0xFFFF);
	pit_period = preload + 1;

	/*
	 * Halt the timer first: the counter is loaded from the preload
	 * when it goes from halted to running, and a timer that something
	 * else left running would otherwise finish its old period.  Then
	 * drop a zero detect left over from before.
	 */
	pit[PIT_TCR] = 0;
	pit[PIT_TSR] = TSR_ZDS;

	/* Load the 24-bit preload value */
	pit[PIT_CPRH] = (preload >> 16) & 0xFF;
	pit[PIT_CPRM] = (preload >> 8) & 0xFF;
	pit[PIT_CPRL] = preload & 0xFF;

	/* Run: CLK/32, reload at zero, vectored interrupt on TOUT */
	pit[PIT_TCR] = TCR_TOUT_VECTORED | TCR_CLK_32 | TCR_ENABLE;

	tc_init(&pit_timecounter);
}

/*
 * The timecounter: counts since the timer was started, from the ticks
 * taken so far and how far the counter is into the current one.
 */
static u_int
pit_get_timecount(struct timecounter *tc)
{
	volatile uint8_t *pit = pit_regs;
	uint32_t count, left;
	uint8_t mid, low;
	bool zds;
	int s;

	s = splhigh();

	/*
	 * The counter is not latched for reading and one count is only
	 * 32 CPU clocks, so the low byte can borrow from the middle one
	 * between the two reads.  Take the pair again when it did.
	 *
	 * Zero detect is set when the counter reaches zero, one count
	 * before it reloads, and stays set until the tick interrupt has
	 * run and added the tick to pit_base.  It is read before the
	 * counter and again after it; when it came on in between, there
	 * is no telling which side of the reload the counter was read
	 * on, and everything is read again.
	 */
	do {
		zds = (pit[PIT_TSR] & TSR_ZDS) != 0;
		do {
			mid = pit[PIT_CNTM];
			low = pit[PIT_CNTL];
		} while (mid != pit[PIT_CNTM]);
	} while (!zds && (pit[PIT_TSR] & TSR_ZDS) != 0);
	left = (mid << 8) | low;
	count = pit_base + pit_period - 1 - left;

	/*
	 * Zero detect set: the counter has reloaded and pit_base is one
	 * tick behind, unless the counter is still at zero.  This holds
	 * however long the interrupt has been kept waiting, up to a
	 * whole tick (a line of console output with interrupts off is
	 * most of one).  A counter at zero with zero detect clear is
	 * the other way round: the interrupt was faster than the reload
	 * and pit_base is a tick ahead.
	 */
	if (zds) {
		if (left != 0)
			count += pit_period;
	} else if (left == 0)
		count -= pit_period;

	/*
	 * Kept waiting for more than a whole tick, the interrupt is one
	 * interrupt for two reloads: zero detect was set already when
	 * the counter came to zero again.  A line of 78 characters or
	 * more on the console does that (the kernel sends it with
	 * interrupts off, 0.26 ms a character).  hardclock() never
	 * hears of that tick, and the count here would be a tick short
	 * from the second reload on: 20 ms back.  The timecounter code
	 * takes a step back for nearly 2^32 counts forward and makes a
	 * random part of a second of it.  A count behind the last one
	 * given out is such a tick: put it in.
	 */
	if ((int32_t)(count - pit_last) < 0) {
		pit_base += pit_period;
		count += pit_period;
	}
	pit_last = count;

	splx(s);
	return count;
}

/*
 * PIT timer interrupt handler.
 * Called from intr_dispatch() when vector 0x50 is received.
 */
void
pit_timer_intr(struct clockframe *cf)
{
	volatile uint8_t *pit = pit_regs;

	/* Clear zero detect status (write 1 to clear) */
	pit[PIT_TSR] = TSR_ZDS;
	pit_base += pit_period;

	/* hardclock handles timekeeping, softints, callouts */
	hardclock(cf);
}

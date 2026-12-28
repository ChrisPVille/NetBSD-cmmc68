/*	$NetBSD: clock.c,v 1.1 2024/01/01 00:00:00 cmmc68 Exp $ */

/*
 * Copyright (c) 2024 The NetBSD Foundation, Inc.
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 */

/*
 * Clock/timer driver for CMMC68.
 *
 * The system clock is the MC68230 PI/T's timer at hz (options HZ) when
 * that card is fitted, and the counter/timer of the first serial card's
 * MC68681 when it is not (duart.c; the time of day then moves a tick
 * at a time).  cpu_initclocks() starts it; the entropy pool's boot seed
 * and delay() are here too.
 */

#include <sys/param.h>
#include <sys/systm.h>
#include <sys/kernel.h>
#include <sys/time.h>
#include <sys/device.h>
#include <sys/cpu.h>
#include <sys/rndsource.h>

#include <m68k/m68k.h>
#include <m68k/frame.h>
#include <machine/autoconf.h>
#include <machine/param.h>
#include <machine/duartreg.h>

/* Forward declarations */
extern void pit_timer_start(void);
extern int pit_present;
extern int duart_clock_start(void);

/*
 * Initialize clock
 */
void
cpu_initclocks(void)
{
	if (pit_present) {
		pit_timer_start();
		aprint_verbose("Clock initialized: %d Hz (PIT)\n", hz);
		return;
	}
	/* No PI/T card: the serial card's counter/timer */
	if (!duart_clock_start())
		panic("cpu_initclocks: no PI/T and no duart0 for the clock");
	aprint_normal("clock: no PI/T, %d Hz from duart0's timer; "
	    "time of day in %d ms steps\n", hz, 1000 / hz);
}

/*
 * Seed the entropy pool, from cpu_configure(): before anything asks
 * for random numbers, which would otherwise put "WARNING: system needs
 * entropy" on the console a moment before "entropy: ready".
 *
 * CMMC68 has no hardware RNG, no persistent storage for saved
 * entropy, and nothing has happened yet whose timing the PI/T
 * timecounter could sample.  Without seeding, the first
 * getrandom() call blocks indefinitely waiting for entropy.
 *
 * Provide a boot-time seed from available system state.  This is
 * NOT cryptographically strong entropy, but it's the best we can
 * do on an embedded system with no HWRNG.  Still while cold, so
 * entropy_enter_early() credits bits directly to E->bitsneeded.
 */
void
cmmc68_seed_entropy(void)
{
	static struct krndsource boot_rndsource;
	uint32_t seed[8]; /* 32 bytes = 256 bits */
	extern paddr_t kernel_data_pa;
	extern volatile uint32_t cmmc68_image_pa;

	seed[0] = (uint32_t)&seed;		/* stack address */
	seed[1] = (uint32_t)kernel_data_pa ^ cmmc68_image_pa;
	seed[2] = physmem;
	seed[3] = hz;
	seed[4] = (uint32_t)DUART_REGS[DU_SRA];  /* DUART state */
	seed[5] = (uint32_t)curcpu();
	seed[6] = (uint32_t)&boot_rndsource;	/* BSS address */
	seed[7] = 0xCCCC6810;			/* platform tag */

	rnd_attach_source(&boot_rndsource, "cmmc68boot",
	    RND_TYPE_UNKNOWN, RND_FLAG_COLLECT_VALUE);
	rnd_add_data(&boot_rndsource, seed, sizeof(seed), 256);
}

/*
 * Start clock
 */
void
setstatclockrate(int newhz)
{
	/* Nothing to do for now */
	(void)newhz;
}

/*
 * Delay for n microseconds.
 *
 * A busy loop, timed by counting cycles, so it also works with
 * interrupts off (cpu_reboot() uses it that way).  On the 8 MHz
 * MC68010 one pass of "subql #1,Dn; jne" takes 8 + 10 = 18 clock
 * cycles, 2.25 us, so n microseconds are n * 4/9 passes;
 * n/2 - n/16 + n/128 is that to within 0.2% without a multiply or a
 * divide.  The call adds about 10 us, which only matters for delays
 * too short to be meaningful on this machine anyway.
 */
void
_delay(u_int n)
{
	u_int passes = (n >> 1) - (n >> 4) + (n >> 7);

	if (passes == 0)
		return;
	__asm volatile("1: subql #1,%0; jne 1b" : "+d" (passes));
}

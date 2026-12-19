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
 * The system clock is driven by the MC68230 PIT timer at hz (options HZ).
 * cpu_initclocks() installs the DUART interrupt vector and starts the PIT.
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
#include <machine/vectors.h>
#include <machine/duartreg.h>

/* Forward declarations */
int clock_intr(void *);
uint32_t getclocktick(void);
void clock_handler(struct clockframe *frame);
extern void pit_timer_start(void);
extern int pit_present;

/*
 * Clock state
 */
static volatile uint32_t clock_count;

/*
 * Initialize clock
 */
void
cpu_initclocks(void)
{
	extern char intrhand_autovec[];

	clock_count = 0;

	/* Install DUART interrupt vector */
	vec_set_entry(DUART_VEC, intrhand_autovec);

	/* Start the PIT system clock timer */
	if (!pit_present)
		panic("cpu_initclocks: PIT timer not found");
	pit_timer_start();
	aprint_verbose("Clock initialized: %d Hz (PIT)\n", hz);

	/*
	 * Seed the entropy pool.
	 *
	 * CMMC68 has no hardware RNG, no persistent storage for saved
	 * entropy, and the clockinterrupt timecounter produces perfectly
	 * predictable deltas (constant ticks), so rnd_delta_estimate()
	 * never credits any entropy samples.  Without seeding, the first
	 * getrandom() call blocks indefinitely waiting for entropy.
	 *
	 * Provide a boot-time seed from available system state.  This is
	 * NOT cryptographically strong entropy, but it's the best we can
	 * do on an embedded system with no HWRNG.  Still while cold, so
	 * entropy_enter_early() credits bits directly to E->bitsneeded.
	 */
	{
		static struct krndsource boot_rndsource;
		uint32_t seed[8]; /* 32 bytes = 256 bits */
		extern paddr_t kernel_data_pa;
		extern volatile uint32_t cmmc68_image_pa;

		seed[0] = (uint32_t)&seed;		/* stack address */
		seed[1] = (uint32_t)kernel_data_pa ^ cmmc68_image_pa;
		seed[2] = physmem;
		seed[3] = clock_count;
		seed[4] = (uint32_t)DUART_REGS[DU_SRA];  /* DUART state */
		seed[5] = (uint32_t)curcpu();
		seed[6] = (uint32_t)&boot_rndsource;	/* BSS address */
		seed[7] = 0xCCCC6810;			/* platform tag */

		rnd_attach_source(&boot_rndsource, "cmmc68boot",
		    RND_TYPE_UNKNOWN, RND_FLAG_COLLECT_VALUE);
		rnd_add_data(&boot_rndsource, seed, sizeof(seed), 256);
	}

}

/*
 * Clock interrupt handler
 */
int
clock_intr(void *arg)
{
	struct clockframe *cf = (struct clockframe *)arg;

	clock_count++;

	/* Call hardclock */
	hardclock(cf);

	return 1;
}

/*
 * Clock handler (called from assembly)
 */
void
clock_handler(struct clockframe *frame)
{
	clock_intr(frame);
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

/*
 * Get current time tick
 */
uint32_t
getclocktick(void)
{
	return clock_count;
}

/*
 * Clock autoconfig
 */
static int clock_attached;

static int
clock_match(device_t parent, cfdata_t cf, void *aux)
{
	return !clock_attached;
}

static void
clock_attach(device_t parent, device_t self, void *aux)
{
	clock_attached = 1;
	aprint_normal(": system clock, %d Hz\n", hz);
	mainbus_note(" %s (%d Hz)", device_xname(self), hz);
}

CFATTACH_DECL_NEW(clock, 0,
    clock_match, clock_attach, NULL, NULL);

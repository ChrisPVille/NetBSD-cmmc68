/*$NetBSD: intr.c,v 1.2 2024/01/01 00:00:00 cmmc68 Exp $ */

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
 * Interrupt management for CMMC68
 * Platform-specific initialization and control
 */

#include <sys/param.h>
#include <sys/systm.h>
#include <sys/device.h>
#include <sys/intr.h>
#include <sys/cpu.h>
#include <sys/kernel.h>

#include <m68k/m68k.h>
#include <m68k/frame.h>
#include <machine/param.h>
#include <machine/intr.h>
#include <machine/cpu.h>
#include <machine/pitreg.h>
#include <machine/duartreg.h>
#include <machine/dmacvar.h>
#include <machine/fdcreg.h>
#include <machine/lereg.h>
#include <machine/espreg.h>

#include "dmac.h"
#include "fdc.h"
#include "le.h"
#include "esp.h"

/*
 * Dispatch interrupt
 * Called from intrhand_autovec in locore.s with clockframe pointer.
 *
 * The clockframe contains saved d0/d1/a0/a1, then the MC68010
 * hardware exception frame: SR, PC, and format/vector word.
 * We extract the vector number from cf_vo to dispatch to the
 * correct handler.
 *
 * Vector assignments:
 *   0x50       PIT timer
 *   0x54       floppy disk controller
 *   0x58-0x5B  DUART units 0 to 3 (unit 0 is also the clock when
 *              there is no PIT)
 */
void
intr_dispatch(struct clockframe *cf)
{
	extern void pit_timer_intr(struct clockframe *);
	extern void duart_intr(int, struct clockframe *);
#if NFDC > 0
	extern void fdc_intr(void);
#endif

	/*
	 * The frame is a packed structure, which the compiler reads a
	 * byte at a time; it lies on a word boundary, so take its
	 * fields as words: 8 is the SR, 9 and 10 the PC, 11 the vector
	 * offset.  This runs for every interrupt.
	 */
	const uint16_t *w = (const uint16_t *)cf;
	int vecnum = (w[11] & 0x0FFF) >> 2;

	if (vecnum == (PIT_TIMER_VEC)) {
		pit_timer_intr(cf);
	} else if (vecnum >= DUART_VEC && vecnum < DUART_VEC + DUART_NUNITS) {
		duart_intr(vecnum - DUART_VEC, cf);
#if NFDC > 0
	} else if (vecnum == FDC_VEC) {
		fdc_intr();
#endif
#if NDMAC > 0
	} else if (vecnum >= DMAC_VEC && vecnum < DMAC_VEC + 2 * DMAC_NCHAN) {
		dmac_intr(vecnum - DMAC_VEC);
#endif
#if NESP > 0
	} else if (vecnum == ESP_VEC) {
		esp_intr();
#endif
#if NLE > 0
	} else if (vecnum >= LE_VEC && vecnum < LE_VEC + LE_NUNITS) {
		le_intr(vecnum - LE_VEC);
#endif
	}

	/*
	 * MC68010 uses restartable atomic sequences (RAS) for CAS.
	 * If an interrupt fired during a CAS sequence, restart it.
	 */
	if ((w[8] & PSL_S) != 0) {
		u_long pc = ((u_long)w[9] << 16) | w[10];

		if (pc < (u_long)&_atomic_cas_ras_end &&
		    pc > (u_long)&_atomic_cas_ras_start)
			cf->cf_pc = (u_long)&_atomic_cas_ras_start;
	}
}

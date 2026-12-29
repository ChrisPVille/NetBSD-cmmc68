/*	$NetBSD: autoconf.c,v 1.1 2024/01/01 00:00:00 cmmc68 Exp $	*/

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
 * Device autoconfiguration for CMMC68 - minimal version
 */

#include <sys/param.h>
#include <sys/systm.h>
#include <sys/reboot.h>
#include <sys/device.h>
#include <sys/conf.h>

#include <machine/autoconf.h>
#include <machine/cpu.h>
#include <machine/cmmc68_mem.h>
#include <m68k/m68k.h>

/*
 * Configure all devices on system
 */
void
cpu_configure(void)
{
	const int howto = boothowto;

	cmmc68_seed_entropy();

	/*
	 * The console gets one packed list of the devices found, which
	 * mainbus prints as the drivers report in (mainbus_note()).  AB_SILENT keeps the
	 * usual line per device off the console but not out of the
	 * message buffer; boot -v shows those and not the packed line.
	 */
	if ((boothowto & AB_VERBOSE) == 0)
		boothowto |= AB_SILENT;
	if (config_rootfound("mainbus", NULL) == NULL)
		panic("autoconfig failed, no root");
	boothowto = howto;

	/* Enable interrupts */
	spl0();
	aprint_verbose("Interrupts enabled.\n");
}

/*
 * Root device setup
 */
void
cpu_rootconf(void)
{
	extern volatile uint32_t cmmc68_boot_flags;

	if ((cmmc68_boot_flags & CMMC68_BOOT_ROOT_DISK) && rootspec == NULL)
		rootspec = "sd0a";
	rootconf();
}



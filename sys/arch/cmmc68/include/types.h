/*	$NetBSD: types.h,v 1.1 2024/01/01 00:00:00 cmmc68 Exp $	*/

#ifndef _CMMC68_TYPES_H_
#define _CMMC68_TYPES_H_

#include <m68k/types.h>

#define __HAVE_DEVICE_REGISTER
#define __HAVE_MM_MD_KERNACC
/* The port prints its own, compact, start-up banner (cmmc68/machdep.c) */
#define __HAVE_CPU_STARTUP_PRINT_BANNER
/*
 * The MC68882 is a peripheral here (cmmc68/fpu_periph.c), and the port
 * provides the fpu_save()/fpu_restore() that the m68k signal code calls.
 * switch_subr.s already has stubs under those names for kernels without
 * a coprocessor, so the C names are redirected to the port's versions.
 */
#define __HAVE_M68K_PERIPH_FPU
#if defined(_KERNEL) && !defined(_LOCORE)
#define	fpu_save	fpu_periph_save
#define	fpu_restore	fpu_periph_restore
#endif

#endif /* !_CMMC68_TYPES_H_ */

/*	$NetBSD$	*/

/*
 * No driver here uses bus_space(9) or bus_dma(9); MI code only needs
 * the types (sys/bus.h).  The shared m68k versions provide them.
 */

#ifndef _CMMC68_BUS_H_
#define _CMMC68_BUS_H_

#include <m68k/bus_space_simple.h>
#include <m68k/bus_dma.h>

#endif /* _CMMC68_BUS_H_ */

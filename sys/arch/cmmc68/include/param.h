/*	$NetBSD: param.h,v 1.1 2024/01/01 00:00:00 cmmc68 Exp $	*/

/*
 * Machine dependent constants for CMMC68 (MC68010-based system).
 * Based on HP300 implementation.
 */

#ifndef	_CMMC68_PARAM_H_
#define	_CMMC68_PARAM_H_

/*
 * Machine identification
 */
#define	_MACHINE	cmmc68
#define	MACHINE		"cmmc68"
#define	_MACHINE_ARCH	m68000
#define	MACHINE_ARCH	"m68000"

/*
 * Page shift and kernel base must be defined before including m68k/param.h
 */
#define	PGSHIFT		12		/* LOG2(NBPG) */
#define	KERNBASE	0x00C00000	/* start of kernel virtual */

#define	UPAGES		2		/* pages of u-area */

#include <m68k/param.h>

/*
 * Page size definitions for UVM (compile-time constant)
 */
#define	PAGE_SIZE	NBPG
#define	PAGE_SHIFT	PGSHIFT
#define	PAGE_MASK	(PAGE_SIZE - 1)

/*
 * CPU model - MC68010
 */
#define	M68010
#define	M68K_MMU_CMMC68

/*
 * Number of physical RAM pages: 8 MB MRAM + 4 MB SRAM (see cmmc68_mem.h).
 */
#define	LOWPAGES	0xC00		/* 12MB / 4KB = 3072 pages */

#define	NPTEPG		(NBPG/(sizeof (pt_entry_t)))

/*
 * Largest raw I/O transfer, and (via MAXBSIZE) the largest file system
 * block size and the buffer cache's pool page size.  The MI 64 KB costs
 * 64 KB of KVA per buffer-size pool plus 64 KB of emergency pager VA;
 * 16 KB is plenty for md(4) and the 4 KB-block images built for MRAM.
 * File systems with blocks larger than 16 KB cannot be mounted.
 */
#define	MAXPHYS		(16 * 1024)

/*
 * Concurrent exec limit.
 * exec_map size = MAXEXEC * NCARGS (256KB). Default MAXEXEC=16 → 4MB, which
 * would take most of the ~6.9MB of dynamic KVA.  Keep at 1 for a 256KB
 * exec_map.
 */
#define	MAXEXEC		1

/*
 * Minimum and maximum sizes of the kernel malloc arena in PAGE_SIZE-sized
 * logical pages.
 * CMMC68 kernel VA: 0x700000-0xEFFFFF (8MB).  The static kernel image at
 * 0xC00000 takes ~1.1MB, leaving ~6.9MB of dynamic KVA (the root image
 * in MRAM is read by physical address and takes none), split roughly as:
 *   kmem arena (pools, kmem)  1792 KB  ~380 KB used at boot
 *   exec_map (NCARGS)          256 KB
 *   pager_map                   64 KB  (PAGER_MAP_SIZE in the config)
 *   UBC windows                 64 KB
 *   buffer cache pools         ~64 KB  (MAXBSIZE chunks, BUFPAGES)
 *   kernel_map (u-areas etc.)  the rest, ~4.6 MB
 * Each process costs ~9 KB of kmem (proc, lwp, vmspace, map entries,
 * filedesc, sigacts, ...) plus an 8 KB u-area.  Once KVA runs out,
 * allocations sleep forever (a hang, not an error), so the budget must
 * stay well above what physical memory can support: RAM, not KVA, is
 * what limits the number of processes now.  vmem qcache is disabled for
 * arenas < 2MB (see uvm_km.c) to avoid 64KB pool page allocations, so
 * keep the arena just below that.
 */
#define	NKMEMPAGES_MIN_DEFAULT	((32 * 1024) >> PAGE_SHIFT)   /* 32KB min */
#define	NKMEMPAGES_MAX_DEFAULT	((1792 * 1024) >> PAGE_SHIFT) /* 1.75MB max */

/*
 * Unified Buffer Cache (UBC) configuration: 8 windows (see the KVA
 * budget above).
 */
#define	UBC_NWINS	8

#if defined(_KERNEL) && !defined(_LOCORE)
#include <machine/intr.h>

#define	delay(us)	_delay(us)
#define DELAY(us)	delay(us)

void	_delay(u_int);
#endif /* _KERNEL && !_LOCORE */

#endif	/* !_CMMC68_PARAM_H_ */

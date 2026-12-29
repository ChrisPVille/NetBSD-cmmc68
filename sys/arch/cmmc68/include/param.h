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
 * Page shift and kernel base must be defined before including m68k/param.h.
 * UPAGES, MAXEXEC (1) and the 32 UBC windows come from <m68k/param.h>'s
 * 68010 section.
 */
#define	PGSHIFT		12		/* LOG2(NBPG) */
#define	KERNBASE	0x00010000	/* start of kernel virtual */

/*
 * Minimum and maximum sizes of the kernel malloc arena in PAGE_SIZE-sized
 * logical pages (defined before <m68k/param.h>, which otherwise sets its
 * 68010 defaults).
 * CMMC68 kernel VA: 0x010000-0xEFFFFF (15 MB, the kernel's own address
 * space).  The static kernel image takes ~1.2 MB of it (1.4 MB with
 * NFS, CMMC68_DISK); the root image in MRAM is read by physical
 * address and takes none.  The rest is spent like this:
 *   kmem arena (pools, kmem)  up to 5 MB (address space; RAM as it is
 *                                        used.  ~600 KB at an idle
 *                                        login, 10-16 KB a process)
 *   exec_map (NCARGS)           64 KB    (ARG_MAX, <sys/syslimits.h>)
 *   pager_map                   64 KB    (PAGER_MAP_SIZE in the config;
 *                                        one 16-page read, the largest
 *                                        a page fault asks for)
 *   UBC windows                256 KB    (32 x 8 KB)
 *   kernel_map                the rest:  u-areas (8 KB per LWP: 2 MB
 *                                        for the 250 processes of
 *                                        NPROC), buffer cache pages
 *                                        (128 KB to 2 MB, by the RAM
 *                                        found: machdep.c), pipe
 *                                        buffers, and the vm_page
 *                                        array (88 bytes a page:
 *                                        2.8 MB for a 128 MB SDRAM
 *                                        card)
 * Measured: a process costs ~16 KB of kmem (proc, lwp, vmspace, map
 * entries, filedesc, sigacts, ...) plus an 8 KB u-area, and walking the
 * whole root file system grows the vnode caches by ~140 KB of kmem.
 * sysctl machdep.kva_free and machdep.kmem_free show what is left.
 * (uvm_km.c turns the vmem quantum cache off for an arena under 2 MB;
 * this one is not any more.)
 */
#define	NKMEMPAGES_MIN_DEFAULT	((32 * 1024) >> PAGE_SHIFT)   /* 32KB min */
#define	NKMEMPAGES_MAX_DEFAULT	((5 * 1024 * 1024) >> PAGE_SHIFT)

#include <m68k/param.h>

/*
 * Page size definitions for UVM (compile-time constant)
 */
#define	PAGE_SIZE	(1 << PGSHIFT)	/* not NBPG: <m68k/param.h> omits it for _MODULE */
#define	PAGE_SHIFT	PGSHIFT
#define	PAGE_MASK	(PAGE_SIZE - 1)

/*
 * Number of physical RAM pages: 8 MB MRAM + 4 MB SRAM (see cmmc68_mem.h).
 */
#define	LOWPAGES	0xC00		/* 12MB / 4KB = 3072 pages */

/*
 * Largest raw I/O transfer, and (via MAXBSIZE) the largest file system
 * block size and the buffer cache's pool page size.  The MI 64 KB costs
 * 64 KB of KVA per buffer-size pool plus 64 KB of emergency pager VA;
 * 16 KB is plenty for md(4) and the 4 KB-block images built for MRAM.
 * File systems with blocks larger than 16 KB cannot be mounted.
 */
#define	MAXPHYS		(16 * 1024)


#if defined(_KERNEL) && !defined(_LOCORE)
#include <machine/intr.h>

#define	delay(us)	_delay(us)
#define DELAY(us)	delay(us)

void	_delay(u_int);
#endif /* _KERNEL && !_LOCORE */

#endif	/* !_CMMC68_PARAM_H_ */

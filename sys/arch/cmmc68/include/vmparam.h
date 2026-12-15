/*	$NetBSD: vmparam.h,v 1.3 2024/01/01 00:00:00 cmmc68 Exp $ */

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

#ifndef _CMMC68_VMPARAM_H_
#define _CMMC68_VMPARAM_H_

#include <machine/cmmc68_mem.h>

/*
 * CMMC68 virtual address space (MC68010, 24-bit, custom MMU with 128
 * hardware contexts).  All boundaries come from <machine/cmmc68_mem.h>.
 *
 * VA 0x000000-0x6FFFFF  User space (7 MB, per MMU context)
 * VA 0x700000-0xBFFFFF  FS window: root image in MRAM, supervisor
 *                       read-only, used by md(4).  Temporary until real
 *                       storage exists; userland built for this layout
 *                       stays below it and keeps working afterwards.
 * VA 0xC00000-0xEFFFFF  Kernel (text/rodata in MRAM, data/bss in SRAM,
 *                       then free KVA)
 * VA 0xF00000-0xFFFFFF  I/O hardware (1 MB, identity mapped,
 *                       supervisor-only)
 */

/*
 * User and kernel address space boundaries
 */
#define	VM_MIN_USER_ADDRESS	((vaddr_t)0x00000000)
#define	VM_MAX_USER_ADDRESS	((vaddr_t)CMMC68_USER_END)
#define	VM_MAXUSER_ADDRESS	((vaddr_t)CMMC68_USER_END)
#define	VM_MIN_ADDRESS		((vaddr_t)0x00000000)
#define	VM_MIN_KERNEL_ADDRESS	((vaddr_t)CMMC68_KERNBASE)
#define	VM_MAX_KERNEL_ADDRESS	((vaddr_t)CMMC68_KVA_END)

/*
 * MMU and device address space (identity mapped, supervisor-only)
 */
#define	MMU_CTRL_PHYS		((paddr_t)(CMMC68_MMU_CTRL & ~1))
#define	MMU_CTRL_REGION_SIZE	0x2000		/* 8 KB */
#define	MMU_PAGETABLE_PHYS	((paddr_t)CMMC68_MMU_PTW)
#define	MMU_PAGETABLE_REGION_SIZE	0x2000	/* 8 KB */
#define	MMU_CTRL_VIRT		((vaddr_t)0x00FD0000)
#define	MMU_PAGETABLE_VIRT	((vaddr_t)0x00FD2000)

#define	VM_MIN_MMU_ADDRESS	((vaddr_t)0x00FD0000)
#define	VM_MAX_MMU_ADDRESS	((vaddr_t)0x00FD3FFF)
#define	VM_MIN_DEVICE_ADDRESS	((vaddr_t)0x00FD0000)
#define	VM_MAX_ADDRESS		((vaddr_t)0x00FFFFFF)

/*
 * User address space layout
 * USRSTACK at top of user VA (CMMC68_USER_END), stack grows down.
 * Programs link at VA 0x1000 (page 1); page 0 is null guard.
 * Low placement enables m68k short addressing modes.
 *
 * Data (heap) limits set to full user VA — brk() grows freely
 * until it collides with the stack region in uvm_map().
 *
 * Stack limits must be explicit because exec reserves the full
 * MAXSSIZ as address space upfront (PROT_NONE for demand-fault
 * growth).  USRSTACK - MAXSSIZ must stay above the highest
 * plausible program end.
 */
#define	USRSTACK		CMMC68_USER_END	/* Top of user stack */
#define	MAXSSIZ			(1*1024*1024)	/* 1 MB — noaccess base at 0x600000 */
#define	DFLSSIZ			(512*1024)	/* 512 KB initial accessible stack */
#define	MAXDSIZ			VM_MAXUSER_ADDRESS  /* uncapped — uvm_map enforces */
#define	DFLDSIZ			VM_MAXUSER_ADDRESS  /* uncapped — uvm_map enforces */

/*
 * mmap hint address override.
 *
 * The default VM_DEFAULT_ADDRESS_BOTTOMUP computes:
 *   round_page(data_addr + maxdmap)
 * On a 24-bit address space (7 MB user VA), maxdmap = MAXDSIZ pushes
 * the hint past VM_MAXUSER_ADDRESS, causing mmap(0,...) to fail with
 * ENOMEM.  Use a fixed gap above the data segment instead.  The hint is
 * not only advisory: exec maps the ELF interpreter (ld.elf_so) at
 * exactly this address, so it must clear the program's data+bss
 * (hinting at the data segment itself made every dynamic exec fail).
 */
#define	VM_DEFAULT_ADDRESS_BOTTOMUP(da, sz) \
	round_page((vaddr_t)(da) + CMMC68_MMAP_GAP)

/*
 * Kernel map sizing
 */
#define	VM_PHYSSEG_MAX		16
#define	VM_PHYSSEG_STRAT	VM_PSTRAT_BSEARCH
#define	VM_NFREEPOOL		1
#define	VM_NFREELIST		1
#define	VM_FREELIST_DEFAULT	0

/*
 * UVM parameters
 */
#define	USRIOSIZE		512
#define	VM_MMAP_SIZE		64
#define	VM_MAXGUEST_KMEM	((vsize_t)0)

/*
 * Address translation macros
 */
#define	VA_TO_VPN(va)		(((va) >> PGSHIFT) & 0xFFF)
#define	PA_TO_PPN(pa)		(((pa) >> PGSHIFT) & 0xFFF)
#define	VPN_TO_PA(vpn)		((vpn) << PGSHIFT)
#define	PTE_TO_PA(pte)		(((pte) & PTE_PPN) << PGSHIFT)

/*
 * Kernel map
 */
#define	VM_MAP_SIZE(vmsize)	round_page((vmsize) / 4)

/*
 * Page size range for userspace (jemalloc).
 * CMMC68 always uses 4KB pages.
 */
#if !defined(_KERNEL)
#define	MIN_PAGE_SHIFT	12
#define	MAX_PAGE_SHIFT	12
#define	MIN_PAGE_SIZE	(1 << MIN_PAGE_SHIFT)
#define	MAX_PAGE_SIZE	(1 << MAX_PAGE_SHIFT)
#endif /* !_KERNEL */

#endif /* _CMMC68_VMPARAM_H_ */

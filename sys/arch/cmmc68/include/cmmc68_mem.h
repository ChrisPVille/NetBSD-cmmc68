/*	$NetBSD$	*/

/*
 * CMMC68 machine constants — the single source of truth.
 *
 * This header is shared by:
 *   - the kernel (C and locore assembly, via <machine/cmmc68_mem.h>)
 *   - the bootloader (stand/boot/boot.S, via a relative #include)
 *   - the MRAM image builder (stand/mkmram.sh parses the MRAM_* and
 *     BH_* lines below with a simple "#define NAME value" scanner, so keep
 *     those as plain hexadecimal literals on one line each)
 *
 * Only plain #defines with integer literals or simple arithmetic belong
 * here: no casts, no C types, nothing the assembler cannot digest.
 */

#ifndef _CMMC68_MEM_H_
#define _CMMC68_MEM_H_

/* ------------------------------------------------------------------ */
/* Hardware page size (MMU) */
#define	CMMC68_PGSHIFT		12
#define	CMMC68_NBPG		0x1000

/* ------------------------------------------------------------------ */
/*
 * Physical memory.
 *
 * The physical address is 28 bits, 256 MB.  What follows is all in
 * the low 16 MB, which is what there is with the MMU off.
 *
 * MRAM is nonvolatile and zero-wait-state.  SRAM is volatile and also
 * zero-wait-state.  Read-only, persistent things (kernel text/rodata,
 * root filesystem images) execute/are read in place from MRAM.  All
 * writable kernel state lives in SRAM.  Unused MRAM past the image
 * slots is handed to UVM as ordinary page memory.
 *
 * The sizes below are the standard configuration, which is what the
 * bootloader and the image builder assume: the image lives in MRAM and
 * the kernel's .data/.bss at the start of SRAM.  The kernel itself does
 * not rely on them for sizing memory; it probes for RAM (see below).
 */
#define	CMMC68_MRAM_PA		0x000000
#define	CMMC68_MRAM_SIZE	0x800000	/* 8 MB */
#define	CMMC68_SRAM_PA		0x800000
#define	CMMC68_SRAM_SIZE	0x400000	/* 4 MB */
#define	CMMC68_RAM_END		0xC00000	/* end of standard RAM (exclusive) */

/*
 * RAM probe (pmap_ram_init()): the kernel reads one byte at every
 * CMMC68_RAM_PROBE_STEP of the 256 MB physical address space, less
 * the megabyte of the I/O space.  A bus error means that step is not
 * populated; a successful read means all of it is RAM.  Memory above
 * 16 MB (the SDRAM card) can only be reached through the MMU.
 */
#define	CMMC68_RAM_PROBE_STEP	0x040000	/* 256 KB */
#define	CMMC68_RAM_PROBE_END	0x10000000	/* 256 MB: PA27-PA0 */
#define	CMMC68_IO_PA		0xF00000	/* the I/O space: not probed */
#define	CMMC68_IO_PA_END	0x1000000

/* Monitor ROM/SRAM (identity mapped, owned by the ROM monitor) */
#define	CMMC68_MON_ROM_PA	0xFE0000
#define	CMMC68_MON_ENTRY	0xFE0200	/* monitor cold start */
#define	CMMC68_MON_SRAM_PA	0xFF0000

/* ------------------------------------------------------------------ */
/*
 * I/O (identity mapped VA == PA in the kernel's address space,
 * supervisor only; no process has any of it).
 *
 * The MMU card (hw/MMU/extended_address_plan.md in the hardware
 * repository) has the 64 KB at 0xFC0000 for supervisor cycles, which
 * it answers itself and never translates:
 *   0xFC0000-0xFC3FFF  table window of the context in the control
 *                      register: a long word for each page,
 *                      flags << 16 | page number (<machine/mmu.h>)
 *   0xFC4001           control register, reads back: enable | context
 *   0xFCFFFF           the card's identifier
 * Supervisor cycles are translated by context 0 (data) or 1 (program)
 * whatever the register holds; user cycles (and moves with a user function code) by the
 * register's context.
 */
#define	CMMC68_IO_VA		0xF00000
#define	CMMC68_IO_VPN		0xF00
#define	CMMC68_MMU_PTW		0xFC0000	/* table window (register's ctx) */
#define	CMMC68_MMU_CTRL		0xFC4001	/* ENABLE|CTX; reads back */
#define	CMMC68_MMU_ENABLE	0x80
#define	CMMC68_MMU_CTX_MASK	0x7F
#define	CMMC68_MMU_IDENT	0xFCFFFF	/* reads CMMC68_ID_MMU */
#define	CMMC68_NCONTEXTS	128
/*
 * Supervisor cycles do not use the context register: a data cycle is
 * translated by context 0 and a program cycle (opcodes, extension
 * words, PC-relative operands) by context 1.  Processes have the rest.
 */
#define	CMMC68_CTX_KDATA	0
#define	CMMC68_CTX_KTEXT	1
#define	CMMC68_CTX_USER		2	/* the first of a process */
/*
 * Card slots: a card is in any slot of the pool of its size, where its
 * jumpers put it, and says what it is in the last byte of the slot
 * (cmmc68/mainbus.c).  Slots are numbered by rising address.  The
 * fifth 64 KB slot is the MMU card's and is not in the pool.
 */
#define	CMMC68_SLOT_64K_PA	0xF80000
#define	CMMC68_NSLOTS_64K	4
#define	CMMC68_SLOT_4K_PA	0xFD0000
#define	CMMC68_NSLOTS_4K	16
#define	CMMC68_NSLOTS		(CMMC68_NSLOTS_64K + CMMC68_NSLOTS_4K)
#define	CMMC68_ID_SERIAL	0x01	/* MC68681 */
#define	CMMC68_ID_PIT		0x02	/* MC68230 */
#define	CMMC68_ID_FPU		0x03	/* MC68881 or MC68882 */
#define	CMMC68_ID_SOUND		0x04
#define	CMMC68_ID_DMA		0x05	/* MC68450 */
#define	CMMC68_ID_FLOPPY	0x06	/* 8" floppy, WD2793 */
#define	CMMC68_ID_SCSI		0x07	/* 53C90A */
#define	CMMC68_ID_ETHERNET	0x08	/* Am7990 */
#define	CMMC68_ID_RTC		0x09
#define	CMMC68_ID_MMU		0x0A	/* at CMMC68_MMU_IDENT only */
/*
 * The three cards that have no identifier yet, at the one address each
 * is looked for.  One serial card only until it has one.
 */
#define	CMMC68_FPU_PA		0xFD6000	/* MC68882 CIRs, alone in their page */
#define	CMMC68_DUART_PA		0xFD9000
#define	CMMC68_PIT_PA		0xFDA000	/* docs/card_map.ods */

/* ------------------------------------------------------------------ */
/*
 * Console: DUART channel A, 3.6864 MHz crystal.
 * 38400 baud = ACR[7]=0 (BRG set 1), CSR code 0xCC
 * (same table as examples/common/cmmc68.h in the hardware repo).
 */
#define	CMMC68_CONS_BAUD	38400
#define	CMMC68_DUART_ACR	0x00
#define	CMMC68_DUART_CSR	0xCC

/* ------------------------------------------------------------------ */
/*
 * MRAM image layout.  Offsets are relative to the image base, which is
 * normally PA 0 (the bootloader computes it from its own PC, so the
 * image is position independent).  Every slot is fixed so each one can
 * be re-downloaded on its own with the monitor without touching the
 * others.  Slots must be page aligned.
 */
#define	MRAM_BOOT_OFF		0x000000	/* 4 KB header + bootloader */
#define	MRAM_BOOT_SIZE		0x001000
#define	MRAM_KERN_OFF		0x001000	/* netbsd.bin (text/rodata XIP + .data image) */
#define	MRAM_KERN_SIZE		0x17F000
/*
 * The initrd (a static rescue root) is shelved while the root is in
 * MRAM and the kernel grows by SCSI: its slot has no room.  The
 * bootloader and the kernel still know about it; give it room here
 * and pass --initrd to mkmram.py to have it back.
 */
#define	MRAM_INITRD_OFF		0x180000	/* initrd.fs (static rescue root) */
#define	MRAM_INITRD_SIZE	0x000000
#define	MRAM_ROOTFS_OFF		0x180000	/* rootfs.fs (normal root) */
#define	MRAM_ROOTFS_SIZE	0x600000
#define	MRAM_FREE_OFF		0x780000	/* residual MRAM, to end of MRAM */

/* Give residual MRAM (MRAM_FREE_OFF .. end of MRAM) to UVM as page memory */
#define	CMMC68_MRAM_FREE_TO_UVM	1

/* ------------------------------------------------------------------ */
/*
 * Virtual address spaces: the kernel has one of 16 MB (MMU context 0,
 * and context 1 for what it fetches) and every process another (its own context).
 *
 * Kernel:
 *   0x000000 - 0x00FFFF  nothing, so that a null pointer faults
 *   0x010000 - 0xEFFFFF  kernel, 15 MB.  The static image (text/rodata
 *                        in MRAM, data/bss in SRAM) is linked at
 *                        CMMC68_KERNBASE; dynamic KVA is the rest of
 *                        the range, above the image.
 *   0xF00000 - 0xFFFFFF  I/O, identity mapped
 *
 * Process:
 *   0x000000 - 0xFFEFFF  the program's (page 0 is left unmapped)
 *   0xFFF000 - 0xFFFFFF  the FPU card's registers, for the one LWP
 *                        that owns the MC68882 (cmmc68/fpu_periph.c)
 *
 * The root image in MRAM has no permanent mapping: md(4) reads it a
 * page at a time through the pmap's scratch slots (MEMORY_DISK_PHYS).
 */
#define	CMMC68_KVA_START	0x010000	/* == CMMC68_KERNBASE */
#define	CMMC68_KVA_VPN		0x010
#define	CMMC68_KERNBASE		0x010000
#define	CMMC68_KERN_VPN		0x010
#define	CMMC68_KVA_END		0xF00000
#define	CMMC68_USER_END		0xFFF000
#define	CMMC68_FPU_UVA		0xFFF000	/* the FPU's page in a process */
#define	CMMC68_FPU_UVPN		0xFFF

/*
 * Kernel physical placement: text+rodata stay in the MRAM kernel slot
 * (read-only mappings); .data/.bss and the boot-time allocations that
 * follow _end (lwp0 u-area, message buffer) live in SRAM starting at
 * CMMC68_KDATA_PA.  CMMC68_KSTATIC_EXTRA is how much the bootloader maps
 * past _end for those allocations; pmap_bootstrap panics if it is short.
 */
#define	CMMC68_KDATA_PA		0x800000	/* == CMMC68_SRAM_PA */
#define	CMMC68_KSTATIC_EXTRA	0x4000		/* USPACE (8K) + MSGBUFSIZE (<=8K) */

/* User stack guard gap below the stack reservation (kernel default 1 MB) */
#define	CMMC68_USER_STACK_GUARD	0x10000		/* 64 KB */

/*
 * Room left for a program's data+bss+brk heap before the first
 * mmap(2)/ld.elf_so placement (VM_DEFAULT_ADDRESS_BOTTOMUP).  The ELF
 * interpreter is mapped at exactly this offset from the data segment,
 * so it must exceed the largest data+bss of any dynamic program.
 * libc's malloc uses mmap, so brk growth beyond this is rarely needed.
 */
#define	CMMC68_MMAP_GAP		0x100000	/* 1 MB */

/* ------------------------------------------------------------------ */
/*
 * Bootloader -> kernel handoff, in registers at the jump to KERNBASE:
 *   %d1  MRAM image base PA
 *   %d2  boot flags (CMMC68_BOOT_*)
 *   %d3  root image size in bytes (0 = none)
 *   %d4  0 (reserved; was the root image VA)
 *   %d5  root image PA
 */
#define	CMMC68_BOOT_ROOT_INITRD	0x01		/* root is the initrd slot */
#define	CMMC68_BOOT_SINGLE	0x02		/* boot single user */
#define	CMMC68_BOOT_SELFTEST	0x04		/* run the crypto self-tests */
#define	CMMC68_BOOT_ROOT_DISK	0x08		/* root is the first SCSI disk (sd0a) */
#define	CMMC68_BOOT_NO_IMAGE	0x10		/* MRAM holds no root image: its slots are free memory */

/* ------------------------------------------------------------------ */
/*
 * Boot header, version 2 (docs/bootloader_image_format.md in the
 * hardware repo): a 512-byte description of the image, which is not
 * part of what is loaded.  The body, everything behind it, goes to
 * BH_LOAD and is started at the PC in the header with the header's
 * address in %a0.  0x034 is the table of cards the image needs, by
 * identifier, and 0x054 the address ranges it needs; a loader does not
 * start the image if one is missing.  0x098-0x1EF is the body's own:
 * 0x134-0x163 is the NetBSD MRAM descriptor.  0x1F0-0x1FF is what makes
 * the file a boot image to the monitor and the simulator: a magic, the
 * header version and two Fletcher-32 checksums.  A loader refuses an
 * image without them, checks the header before it uses any field in
 * it, and checks the body after loading it from a disk or the network.
 * Sizes, descriptor and checksums are filled in by stand/mkmram.py.
 */
#define	BH_LOAD			0x028	/* where the body goes */
#define	BH_BODY_OFF		0x02C	/* where the body is, from the header's start: 0x200 */
#define	BH_BODY_SIZE		0x030	/* bytes of body: the image less the header */
#define	BH_CARDS		0x034	/* 32 card identifiers, a byte each */
#define	BH_CARD_SERIAL		0x01
#define	BH_CARD_PIT		0x02
#define	BH_CARD_MMU		0x0A	/* CMMC68_ID_MMU */
#define	BH_RANGES		0x054	/* 8 address ranges: start, end */
#define	BH_BAUD			0x094	/* console baud rate, for a loader to show */
#define	BH_KERN_SIZE		0x134	/* bytes of netbsd.bin in the kernel slot */
#define	BH_RAMDISK_SIZE		0x138	/* bytes of initrd.fs (legacy field) */
#define	BH_MRAM_MAGIC		0x144	/* CMMC68_MRAM_MAGIC when the descriptor is valid */
#define	BH_DATA_OFF		0x148	/* __data_start - KERNBASE (page aligned) */
#define	BH_KERN_MEMSZ		0x14C	/* _end - KERNBASE (includes .bss) */
#define	BH_INITRD_SIZE		0x150	/* bytes of initrd.fs (0 = slot empty) */
#define	BH_ROOTFS_SIZE		0x154	/* bytes of rootfs.fs (0 = slot empty) */
#define	BH_FLAGS		0x158	/* default CMMC68_BOOT_* flags */
#define	BH_KERN_SUM		0x15C	/* 32-bit sum of netbsd.bin longwords (0 = skip) */
#define	BH_INITRD_SUM		0x160	/* same for initrd.fs */
#define	CMMC68_MRAM_MAGIC	0x4E424D52	/* "NBMR" */
#define	BH_MAGIC		0x1F0	/* CMMC68_BOOT_MAGIC: this is a boot image */
#define	BH_VERSION		0x1F4	/* header version (16 bits), then 16 zero bits */
#define	BH_BODY_SUM		0x1F8	/* Fletcher-32 of the body */
#define	BH_HEADER_SUM		0x1FC	/* Fletcher-32 of 0x000-0x1FB */
#define	CMMC68_BOOT_MAGIC	0x434D4D43	/* "CMMC" */
#define	CMMC68_BOOT_VERSION	2

#endif /* _CMMC68_MEM_H_ */

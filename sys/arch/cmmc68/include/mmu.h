/*	$NetBSD$	*/

/*
 * The CMMC-68 MMU card (hw/MMU/extended_address_plan.md in the
 * hardware repository).
 *
 * A complete table of 4096 entries for each of 128 contexts, in SRAM
 * on the card: there is no table walk and no TLB.  Supervisor cycles
 * are translated by context 0 (data) or 1 (program), user cycles by the context in the
 * control register.  The CPU reads and writes the table of the
 * register's context through the window at CMMC68_MMU_PTW, a long word
 * for each page.
 */

#ifndef _CMMC68_MMU_H_
#define _CMMC68_MMU_H_

#include <machine/cmmc68_mem.h>

/*
 * An entry as the window gives it: flags << 16 | page number.  The
 * top byte reads zero.  The flag byte is byte 1 of the long word, so
 * a byte write there changes the flags and leaves the page number.
 *
 * The card never writes an entry: it has no Referenced and no Modified
 * bit.  Flags 0x10 to 0x80 are storage, and the pmap keeps the two in
 * software with two of them (cmmc68/pmap.c).
 */
#define	PTE_WANTM	0x00200000	/* software: PTE_M at the next access */
#define	PTE_WANTW	0x00100000	/* software: PTE_RW at the first write */
#define	PTE_EX		0x00080000	/* program space cycles allowed */
#define	PTE_RW		0x00040000	/* writes allowed */
#define	PTE_U		0x00020000	/* user cycles allowed */
#define	PTE_M		0x00010000	/* mapped */
#define	PTE_PPN		0x0000FFFF	/* PA27-PA12 */
#define	PTE_INVALID	0x00000000

#define	PTE_FLAGS(pte)	((uint8_t)((pte) >> 16))	/* the flag byte */

#endif /* _CMMC68_MMU_H_ */

/*	$NetBSD$	*/

/*
 * CMMC-68 8" floppy disk controller card: a WD2793A-02 with a control,
 * a mode, a vector and a status register of the card's own.  The
 * hardware repository's docs/FLOPPY.md is the specification; this is
 * its revision D, which has no head load timer on the card.
 *
 * An 8-bit device on D0-D7, so every register is at an odd address.
 * Offsets are from the card's base, which mainbus finds.
 */

#ifndef _CMMC68_FDCREG_H_
#define _CMMC68_FDCREG_H_

#define	FDC_STATUS	0x01	/* r: card status */
#define	FDC_CTRL	0x01	/* w: drive select, side */
#define	FDC_MODE	0x03	/* w: reset, density, interrupt enable */
#define	FDC_VECTOR	0x05	/* w: interrupt vector number */
#define	FDC_WDSTAT	0x09	/* r: WD2793 status (clears INTRQ) */
#define	FDC_WDCMD	0x09	/* w: WD2793 command */
#define	FDC_WDTRACK	0x0B
#define	FDC_WDSECTOR	0x0D
#define	FDC_WDDATA	0x0F
/*
 * The data register again, but the bus cycle waits for DRQ (or INTRQ).
 * After 20 us without either the cycle ends with nothing transferred
 * and FDCS_TMO set.
 */
#define	FDC_WDSYNC	0x1F

/* CTRL */
#define	FDCC_DS(n)	(1 << (n))	/* drive select 1 to 4 */
#define	FDCC_DSMASK	0x0F
#define	FDCC_SIDE	0x10	/* side 1 */
#define	FDCC_INUSE	0x20	/* IN USE: door lock, activity LED */
#define	FDCC_LOWCUR	0x40	/* LOW CURRENT (only with J9 set 2-3) */
/*
 * The WD2793's HLT input, "head settled".  While it is 0, a read, a
 * write or a verifying seek stays busy without starting.  Nothing on
 * the card times the head load: software does, and says so here.
 * Cleared by bus reset.
 */
#define	FDCC_HLT	0x80

/* MODE.  Every write to it clears FDCS_TMO. */
#define	FDCM_FDCEN	0x01	/* 0: WD2793 held in reset */
#define	FDCM_DDEN	0x02	/* 0: FM, 1: MFM */
#define	FDCM_MINI	0x04	/* 5.25" data rates (250/125 kbit/s) */
#define	FDCM_PCOMP	0x08	/* precompensation (only with J5 set 2-3) */
#define	FDCM_DMAEN	0x10	/* DRQ to the DMA link */
#define	FDCM_DMARD	0x20	/* single-address DMA disk read (revision F):
				 * the card reads the WD2793 at each DRQ and
				 * a DMA acknowledge puts that byte on the
				 * bus.  While it is set the CPU must keep
				 * off the WD2793's registers. */
#define	FDCM_INTEN	0x80	/* INTRQ raises the interrupt */

/* STATUS.  Reading it has no side effects. */
#define	FDCS_INTRQ	0x80	/* WD2793 command complete */
#define	FDCS_DRQ	0x40	/* WD2793 wants a byte moved */
#define	FDCS_DSKCHG	0x20	/* disk change (optional in the drive) */
#define	FDCS_TWOSIDED	0x10	/* two-sided disk (optional in the drive) */
#define	FDCS_READY	0x08	/* selected drive ready */
#define	FDCS_TMO	0x04	/* a synchronous access gave up */
#define	FDCS_HLD	0x02	/* WD2793 HLD output: head load asked for */
#define	FDCS_INDEX	0x01	/* index pulse, now */

/*
 * WD2793 commands.  Step rates are for the 2 MHz clock the card gives
 * the chip.
 */
#define	WDC_RESTORE	0x00
#define	WDC_SEEK	0x10
#define	 WDC_HEADLOAD	 0x08	/* type I: load the head at the start */
#define	 WDC_VERIFY	 0x04	/* type I: check the track afterwards */
#define	 WDC_STEP_3MS	 0x00
#define	 WDC_STEP_6MS	 0x01
#define	 WDC_STEP_10MS	 0x02
#define	 WDC_STEP_15MS	 0x03
#define	WDC_READ	0x88	/* read sector, no side compare */
#define	WDC_WRITE	0xA8	/* write sector, no side compare */
#define	WDC_READADDR	0xC0	/* read the next ID field: 6 bytes */
#define	WDC_WRITETRACK	0xF0	/* format */
#define	 WDC_SETTLE	 0x04	/* types II and III: wait 15 ms first */
#define	 WDC_MULTI	 0x10	/* read, write: go on with the next sector */
#define	WDC_FORCEINT	0xD0	/* stop the command, no interrupt */

/* WD2793 status */
#define	WDS_NOTREADY	0x80
#define	WDS_WRPROT	0x40
#define	WDS_HEADLOADED	0x20	/* type I */
#define	WDS_WRFAULT	0x20	/* writes (reads: deleted data mark) */
#define	WDS_SEEKERR	0x10	/* type I */
#define	WDS_RNF		0x10	/* record not found */
#define	WDS_CRCERR	0x08
#define	WDS_TRACK0	0x04	/* type I */
#define	WDS_LOSTDATA	0x04
#define	WDS_INDEX	0x02	/* type I */
#define	WDS_DRQ		0x02
#define	WDS_BUSY	0x01

/* Interrupt vector the driver gives the card (level 3 or 2, jumper J4) */
#define	FDC_VEC		0x54

#endif /* _CMMC68_FDCREG_H_ */

/*	$NetBSD$	*/

/*
 * The CMMC-68 SCSI card (hw/SCSI, docs/SCSI.md revision C in the
 * hardware repository): an NCR 53C90A and three card registers in a
 * 4 KB slot, on odd bytes.  Offsets are from the card's base.
 */

#ifndef _CMMC68_ESPREG_H_
#define	_CMMC68_ESPREG_H_

#define	ESP_CARD_REG(n)	((n) * 2 + 1)	/* 53C90A register n */
#define	ESP_CARD_DMA	0x21	/* rw: a FIFO byte, with DACK */
#define	ESP_CARD_CTRL	0x41	/* w */
#define	ESP_CARD_STATUS	0x41	/* r; no side effects */
#define	ESP_CARD_VECTOR	0x43	/* w: interrupt vector number */

/* CTRL; all 0 after a reset */
#define	ESP_CTRL_INTEN	0x01	/* the 53C90A's interrupt to the backplane */
#define	ESP_CTRL_DMAEN	0x02	/* the 53C90A's DREQ to the DMA link */
#define	ESP_CTRL_RUN	0x04	/* 0 holds the 53C90A in reset */
#define	ESP_CTRL_AUX	0x08	/* no function; reads back */

/* STATUS: bits 0-3 are CTRL */
#define	ESP_STAT_IGS	0x10	/* connected to a device as initiator */
#define	ESP_STAT_TPWR	0x20	/* voltage on TERMPWR */
#define	ESP_STAT_DREQ	0x40	/* a byte is wanted through the DMA port */
#define	ESP_STAT_INT	0x80	/* the 53C90A has an interrupt pending */

#define	ESP_FREQ	20	/* MHz, the card's oscillator */
#define	ESP_VEC		0x6a	/* interrupt vector (level 3) */
#define	ESP_DMACHAN	1	/* DMA card port the link is cabled to */

#ifdef _KERNEL
void	esp_intr(void);
#endif

#endif /* _CMMC68_ESPREG_H_ */

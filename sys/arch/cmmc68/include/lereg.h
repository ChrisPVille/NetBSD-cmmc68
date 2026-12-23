/*	$NetBSD$	*/

/*
 * The Ethernet card (Am7990 LANCE with 64 KB of memory of its own):
 * its window in the I/O space.  See docs/ETHERNET.md in the hardware
 * repository; the LANCE's registers are in <dev/ic/lancereg.h>.
 */

#ifndef _CMMC68_LEREG_H_
#define	_CMMC68_LEREG_H_

/* Offsets from the card's base address (jumper J3) */
#define	LE_CARD_MEMSIZE	0xe000	/* packet memory the bus can see, 56 KB */
#define	LE_CARD_RDP	0xe000	/* rw word: LANCE register data port */
#define	LE_CARD_RAP	0xe002	/* rw word: LANCE register address port */
#define	LE_CARD_CTRL	0xf001	/* w byte */
#define	LE_CARD_STATUS	0xf001	/* r byte */
#define	LE_CARD_VECTOR	0xf801	/* w byte: interrupt vector number */
#define	LE_CARD_ID	0xffff	/* r byte: what the card is */
#define	LE_CARD_ID_LANCE	0x08

/* CTRL; all 0 after a reset */
#define	LE_CTRL_INTEN	0x01	/* LANCE interrupt to the backplane */
#define	LE_CTRL_DMAEN	0x02	/* LANCE interrupt to REQ of the DMA port */
#define	LE_CTRL_RUN	0x04	/* 0: LANCE held in reset */
#define	LE_CTRL_PHYOFF	0x08	/* transceiver in power-down/reset */

/* STATUS */
#define	LE_STAT_CTRL	0x0f	/* CTRL read back */
#define	LE_STAT_NOLINK	0x10	/* 0: link pulses seen */
#define	LE_STAT_RXPOL	0x20	/* 1: receive pair reversed (corrected) */
#define	LE_STAT_NOINTR	0x40	/* 0: LANCE interrupt pending */
#define	LE_STAT_ZERO	0x80	/* always 0 */

/* Transmit ring: what fits below LE_CARD_MEMSIZE (if_le.c) */
#define	LE_NTBUF	4

/* Interrupt vector: LE_VEC + unit */
#define	LE_VEC		0x68
#define	LE_NUNITS	2

#ifdef _KERNEL
void	le_intr(int);
#endif

#endif /* _CMMC68_LEREG_H_ */

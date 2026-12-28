/*	$NetBSD$	*/

/*
 * MC68681 DUART (Dual Universal Asynchronous Receiver/Transmitter)
 * register definitions for CMMC68.
 *
 * Active on LDS (odd bytes): register N is at base + N*2 + 1.
 * The DUART is at physical address 0xFD9000 on CMMC68.  Jumper J4 of
 * the serial card can move a further card, but the kernel looks for
 * one card only until cards are found by their identifiers.
 *
 * Read/Write aliasing: same offset may have different functions
 * depending on read vs. write.
 */

#ifndef _CMMC68_DUARTREG_H_
#define _CMMC68_DUARTREG_H_

#define DUART_BASE	0xFD9000
#define DUART_REGS	((volatile uint8_t *)DUART_BASE)

/*
 * Register offsets (odd byte offsets from base).
 * Chip register N is at offset N*2 + 1.
 */

/* Channel A registers */
#define DU_MRA		0x01	/* MR1A/MR2A (auto-pointer) */
#define DU_SRA		0x03	/* Status Register A (read) */
#define DU_CSRA		0x03	/* Clock Select Register A (write) */
#define DU_CRA		0x05	/* Command Register A (write) */
#define DU_RHRA		0x07	/* RX Holding Register A (read) */
#define DU_THRA		0x07	/* TX Holding Register A (write) */

/* DUART-wide registers */
#define DU_IPCR		0x09	/* Input Port Change (read) */
#define DU_ACR		0x09	/* Aux Control Register (write) */
#define DU_ISR		0x0B	/* Interrupt Status (read) */
#define DU_IMR		0x0B	/* Interrupt Mask (write) */
#define DU_CTUR		0x0D	/* Counter/Timer Upper (write) */
#define DU_CTLR		0x0F	/* Counter/Timer Lower (write) */

/* Channel B registers */
#define DU_MRB		0x11	/* MR1B/MR2B (auto-pointer) */
#define DU_SRB		0x13	/* Status Register B (read) */
#define DU_CSRB		0x13	/* Clock Select Register B (write) */
#define DU_CRB		0x15	/* Command Register B (write) */
#define DU_RHRB		0x17	/* RX Holding Register B (read) */
#define DU_THRB		0x17	/* TX Holding Register B (write) */

/* More DUART-wide registers */
#define DU_IVR		0x19	/* Interrupt Vector Register */
#define DU_IP		0x1B	/* Input Port (read) */
#define DU_OPCR		0x1B	/* Output Port Config (write) */
#define DU_SOPBC	0x1D	/* Set Output Port Bits (write) */
#define DU_ROPBC	0x1F	/* Reset Output Port Bits (write) */
#define DU_CT_START	0x1D	/* a read: start counter command */
#define DU_CT_STOP	0x1F	/* a read: stop counter command */

/* Status Register bits (SRA/SRB) */
#define SR_RXRDY	0x01	/* Receiver ready */
#define SR_FFULL	0x02	/* FIFO full */
#define SR_TXRDY	0x04	/* Transmitter ready */
#define SR_TXEMT	0x08	/* Transmitter empty */
#define SR_OE		0x10	/* Overrun error */
#define SR_PE		0x20	/* Parity error */
#define SR_FE		0x40	/* Framing error */
#define SR_BRK		0x80	/* Received break */

/* ISR/IMR bits */
#define INT_TXA		0x01	/* Channel A TX ready */
#define INT_RXA		0x02	/* Channel A RX ready */
#define INT_CT		0x08	/* Counter/timer ready */
#define INT_TXB		0x10	/* Channel B TX ready */
#define INT_RXB		0x20	/* Channel B RX ready */

/* Command Register (CRA/CRB) */
#define CR_DIS_TX	0x08	/* Disable transmitter */
#define CR_ENA_TX	0x04	/* Enable transmitter */
#define CR_DIS_RX	0x02	/* Disable receiver */
#define CR_ENA_RX	0x01	/* Enable receiver */
#define CR_RST_MR	0x10	/* Reset MR pointer */
#define CR_RST_RX	0x20	/* Reset receiver */
#define CR_RST_TX	0x30	/* Reset transmitter */
#define CR_RST_ERR	0x40	/* Reset error status */
#define CR_RST_BRK	0x50	/* Reset break change */
#define CR_START_BRK	0x60	/* Start break */
#define CR_STOP_BRK	0x70	/* Stop break */

/* Aux Control Register */
#define ACR_BRG_SET2	0x80	/* rate generator set 2 */
#define ACR_CT_MASK	0x70	/* counter/timer mode and clock source */
#define ACR_CT_TIMER_16	0x70	/* timer (square wave), crystal / 16 */

/*
 * The counter/timer as the system clock, when there is no PI/T card:
 * timer mode from the 3.6864 MHz crystal divided by 16.  The output is
 * a square wave of twice the preload and the chip interrupts once a
 * whole wave, so a tick is 2 * preload counts: 2304 for 50 Hz, exactly.
 */
#define DUART_CT_HZ	(3686400 / 16)
#define DUART_CT_PRELOAD(hz)	(DUART_CT_HZ / (2 * (hz)))

/* MR1 bits */
#define MR1_CS5		0x00	/* 5 data bits */
#define MR1_CS6		0x01	/* 6 data bits */
#define MR1_CS7		0x02	/* 7 data bits */
#define MR1_CS8		0x03	/* 8 data bits */
#define MR1_PNONE	0x10	/* No parity */
#define MR1_PEVEN	0x00	/* Even parity */
#define MR1_PODD	0x04	/* Odd parity */
#define MR1_RXRTS	0x80	/* RX RTS flow control */

/* MR2 bits */
#define MR2_STOP1	0x07	/* 1 stop bit */
#define MR2_STOP2	0x0F	/* 2 stop bits */
#define MR2_TXCTS	0x10	/* TX CTS flow control */

/*
 * Baud rate selection (3.6864 MHz crystal).
 * ACR[7] selects the BRG set: 0 = Set 1, 1 = Set 2.
 * CSR upper nibble = RX clock, lower nibble = TX clock.
 * (Matches the validated table in cmmc-68 examples/common/cmmc68.h.)
 *
 *   Baud   ACR[7]  CSR    Notes
 *   ----   ------  ---    -----
 *    300     0     0x44
 *    600     0     0x55
 *   1200     0     0x66
 *   2400     0     0x88
 *   4800     0     0x99
 *   9600     0     0xBB
 *  19200     1     0xCC   Set 2 only
 *  38400     0     0xCC   Set 1 only  <-- console default
 *
 * The console rate is set once, in <machine/cmmc68_mem.h>
 * (CMMC68_CONS_BAUD / CMMC68_DUART_ACR / CMMC68_DUART_CSR), and shared
 * with the bootloader.
 */
#include <machine/cmmc68_mem.h>

#define DUART_BAUD_ACR	CMMC68_DUART_ACR
#define DUART_BAUD_CSR	CMMC68_DUART_CSR
#define DUART_CONS_BAUD	CMMC68_CONS_BAUD

/*
 * Interrupt vectors: DUART_VEC + unit.  All cards interrupt at the
 * same level and are on the acknowledge daisy chain, so each chip
 * supplies its own vector.
 */
#define DUART_VEC	0x58
#define DUART_NUNITS	4	/* one per address the jumpers select */

/* RX ring buffer size (must be power of 2) */
#define DUART_RING_SIZE	256
#define DUART_RING_MASK	(DUART_RING_SIZE - 1)

#endif /* _CMMC68_DUARTREG_H_ */

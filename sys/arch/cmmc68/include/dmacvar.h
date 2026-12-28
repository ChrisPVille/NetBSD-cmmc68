/*	$NetBSD$	*/

/*
 * CMMC-68 DMA controller card (MC68450): what a driver whose device is
 * on one of the card's four ports needs.  The interface is the one of
 * the x68k port's HD63450 driver (arch/x68k/dev/dmacvar.h), from which
 * cmmc68/dmac.c is ported.  docs/DMA.md of the hardware repository
 * describes the card.
 *
 * A driver gives bus_dma(9) maps and physical addresses, whatever the
 * card: on one with the page map (revision I and later) dmac.c puts them where
 * the MC68450 can reach them.
 */

#ifndef _CMMC68_DMACVAR_H_
#define _CMMC68_DMACVAR_H_

#include <machine/bus.h>
#include <dev/ic/mc68450reg.h>

/*
 * Interrupt vectors: DMAC_VEC + channel when a transfer is complete,
 * DMAC_VEC + 4 + channel when it ended with an error.
 */
#define	DMAC_VEC	0x60

/* Most that one block can move (MTCR has 16 bits) */
#define	DMAC_MAXSEGSZ	0xff00
#define	DMAC_BOUNDARY	0

/* Blocks per start of a channel in array chaining mode */
#define	DMAC_MAPSIZE	16

/*
 * The page map (revision I and later): registers in the upper half of the
 * card's slot, and how this port lays out the 4096 pages the MC68450
 * addresses.  Besides its entry, a page has a flag word for each of
 * the eight function codes a cycle can carry.
 */
#define	DMAC_CARD_MAPIDX	0xff8	/* word, write: which entry, and
					   in bits 15-12 flags for MAPFLG */
#define	DMAC_CARD_MAPDAT	0xffa	/* word: the entry, PA27-PA12 */
#define	DMAC_CARD_MAPFLG(fc)	(0xfc4 + 8 * (fc))	/* word, write (the
					   data is ignored): the flags in
					   MAPIDX to that page and code */
#define	DMAC_MAPFLAG_DENY	0x1	/* no cycle with this code */
#define	DMAC_MAPFLAG_WP		0x8	/* no write cycle with this code */
#define	DMAC_MAPFLAG_SHIFT	12
#define	DMAC_MAP_ENTRIES	4096
#define	DMAC_MAP_IDENTITY	0xf00	/* from here on: mapped to itself */
#define	DMAC_WIN_PAGES		64	/* a channel's window: 256 KB */
#define	DMAC_WIN_FIRST(ch)	((ch) * DMAC_WIN_PAGES)
/*
 * What the entry of a page that is not in use holds.  Its flags refuse
 * every cycle, so this matters only on a card without flags (up to
 * revision G): a physical page at which no card answers, the last
 * below the SDRAM card's half of the 256 MB.
 */
#ifndef DMAC_HOLE_PAGE
#define	DMAC_HOLE_PAGE		0x7fff
#endif

typedef int (*dmac_intr_handler_t)(void *);

/*
 * A block in the table the MC68450 reads in array chaining mode: six
 * bytes.  (struct dmac_sg_array of mc68450reg.h is eight bytes with
 * this compiler, so it is not that table.)
 */
struct dmac_chain {
	uint32_t	dc_addr;
	uint16_t	dc_count;
} __packed;
__CTASSERT(sizeof(struct dmac_chain) == 6);

/*
 * A transfer.
 */
struct dmac_channel_stat;
struct dmac_dma_xfer {
	struct dmac_channel_stat *dx_channel;
	bus_dmamap_t	dx_dmamap;	/* what to move: a loaded map */
	bus_dma_tag_t	dx_tag;
	int		dx_ocr;		/* direction */
	int		dx_scr;		/* how MAR and DAR count */
	void		*dx_device;	/* (initial) device address */
	u_int		dx_offset;	/* in the map: next byte to hand
					   to the MC68450 */
	u_int		dx_resid;	/* bytes not yet handed to it */
};

/*
 * A channel.
 */
struct dmac_softc;
struct dmac_channel_stat {
	int			ch_channel;
	char			ch_name[8];	/* of its user; "" if free */
	volatile uint8_t	*ch_regs;
	int			ch_dcr;		/* device description */
	int			ch_ocr;		/* operand size, request mode */
	dmac_intr_handler_t	ch_normal;	/* transfer complete */
	dmac_intr_handler_t	ch_error;	/* transfer ended in error */
	void			*ch_normalarg;
	void			*ch_errorarg;
	struct dmac_dma_xfer	ch_xfer;
	struct dmac_chain	*ch_map;	/* table for array chaining */
	bus_addr_t		ch_mappa;	/*   and where the MC68450
						     finds it */
	uint8_t			ch_cer;		/* CER of the last error */
	uint8_t			ch_half;	/* half of the window the next
						   block takes */
	uint8_t			ch_nopen[2];	/* pages of each half that a
						   transfer has open */
	uint16_t		ch_win[DMAC_WIN_PAGES];	/* what the window
						   points at, page by page */
	uint8_t			ch_winflag[DMAC_WIN_PAGES]; /* ... and its
						   flags (DMAC_MAPFLAG_*) */
	struct dmac_softc	*ch_softc;
};

/* The tag for bus_dma(9): memory as the DMA card sees it, physical */
extern struct m68k_bus_dma_tag cmmc68_bus_dma_tag;

/*
 * A channel for a device: NULL if there is no working DMA card or the
 * channel is taken.  dcr and ocr describe the device (DMAC_DCR_*, and
 * of DMAC_OCR_* the operand size and the request mode).  The handlers
 * are called from the card's interrupt, at IPL_BIO.
 */
struct dmac_channel_stat *dmac_alloc_channel(int /* channel */,
	const char * /* name */,
	dmac_intr_handler_t, void *,	/* normal handler */
	dmac_intr_handler_t, void *,	/* error handler */
	uint8_t /* dcr */, uint8_t /* ocr */);
int dmac_free_channel(struct dmac_channel_stat *);
void dmac_set_dcr(struct dmac_channel_stat *, uint8_t /* dcr */);

/*
 * Memory to memory: a channel for it, and a copy of an even number of
 * bytes between even physical addresses, each end contiguous in
 * physical memory.  The copy is synchronous
 * (the CPU does not run during it); callers keep the blocks short.
 */
struct dmac_channel_stat *dmac_alloc_copy_channel(int /* channel */,
	const char * /* name */);
int dmac_copy(struct dmac_channel_stat *, paddr_t /* src */,
	paddr_t /* dst */, size_t);

/*
 * Per transfer: dmac_prepare_xfer() (or dmac_alloc_xfer(), filling in
 * dx_ocr, dx_scr and dx_device, and dmac_load_xfer()), then
 * dmac_start_xfer() for the whole map or dmac_start_xfer_offset() for
 * a part of it.  The channel must be started before the device can
 * make its first request: in cycle steal mode a request is an edge.
 */
struct dmac_dma_xfer *dmac_alloc_xfer(struct dmac_channel_stat *,
	bus_dma_tag_t, bus_dmamap_t);
int dmac_load_xfer(struct dmac_softc *, struct dmac_dma_xfer *);
struct dmac_dma_xfer *dmac_prepare_xfer(struct dmac_channel_stat *,
	bus_dma_tag_t, bus_dmamap_t,
	int /* dir: DMAC_OCR_DIR_* */, int /* scr */, void * /* dar */);
int dmac_start_xfer(struct dmac_softc *, struct dmac_dma_xfer *);
int dmac_start_xfer_offset(struct dmac_softc *, struct dmac_dma_xfer *,
	u_int /* offset */, u_int /* size */);

/*
 * Stop a transfer; no handler is called.  Returns the number of bytes
 * that were not moved (exact when the transfer was a single block,
 * which is what a map of one segment gives).
 */
u_int dmac_abort_xfer(struct dmac_softc *, struct dmac_dma_xfer *);

/*
 * True if the map is moved as a single block: one segment, or, on a
 * card with the page map, anything that was loaded as one buffer.
 */
bool dmac_one_block(struct dmac_channel_stat *, bus_dmamap_t);

/* True while the channel is moving its transfer */
bool dmac_xfer_active(struct dmac_dma_xfer *);

void dmac_intr(int);

#endif /* _CMMC68_DMACVAR_H_ */

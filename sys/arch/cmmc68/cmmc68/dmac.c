/*	$NetBSD$	*/

/*-
 * Copyright (c) 1997, 1998, 1999, 2000, 2001 The NetBSD Foundation, Inc.
 * All rights reserved.
 *
 * This code is derived from software contributed to The NetBSD Foundation
 * by Minoura Makoto.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY THE NETBSD FOUNDATION, INC. AND CONTRIBUTORS
 * ``AS IS'' AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED
 * TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR
 * PURPOSE ARE DISCLAIMED.  IN NO EVENT SHALL THE FOUNDATION OR CONTRIBUTORS
 * BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
 * CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
 * SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 * INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
 * CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
 * ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
 * POSSIBILITY OF SUCH DAMAGE.
 */

/*
 * Motorola MC68450 DMAC driver for the CMMC-68 DMA controller card
 * (docs/DMA.md of the hardware repository), ported from the x68k
 * port's HD63450 driver, arch/x68k/dev/intio_dmac.c.  What differs:
 *
 * - The card is found by mainbus and tried before it is used
 *   (dmac_selftest()): as the CPU card is drawn, no bus grant reaches
 *   the backplane, and a channel that is started then waits for ever.
 * - Registers are accessed directly; the interrupt vectors are this
 *   driver's (DMAC_VEC), not the caller's.  The level is the card's
 *   jumpers' (2 as it comes, up to 5); nothing here depends on it,
 *   and a caller's handlers must not either: lock at IPL_BIO or above.
 * - Array chaining is always there, and a transfer may be any part of
 *   a map with any number of segments.  One segment's worth is moved
 *   as a plain block.
 * - Aborting a transfer does not raise the error interrupt.
 *
 * The MC68450 is on the backplane side of the MMU, and bus_dma(9) maps
 * hold physical addresses here.  What the MC68450 is given depends on
 * the card:
 *
 * - Revision C and before: the physical address itself, 24 bits.  A
 *   buffer whose pages are not adjacent in memory is an array chain,
 *   one block for each run of pages.
 * - Revision I and later, the card with the page map: the MC68450's 16 MB is a
 *   space of its own, 4096 pages that the card's table points each at
 *   any page of the 256 MB of physical memory.  Every channel has
 *   DMAC_WIN_PAGES of them, its window; a transfer's pages are written
 *   into the window one after the other and the MC68450 gets one block
 *   at the window's address, wherever the pages are.  The last
 *   megabyte is mapped to itself, so the device registers and the
 *   Ethernet cards' memory keep their addresses.
 *
 *   Each page also has flags for each function code a cycle can carry.
 *   All channels use one code, DMAC_FC_KERNEL_DATA.  For every other
 *   code every page refuses the cycle.  For that one, the last megabyte
 *   is open, a page of a window is open while it holds a page of a
 *   transfer (to reads only, if the transfer is out of memory), and
 *   all else is refused: a channel that strays stops with a bus error
 *   before its cycle reaches the bus.  When a transfer is over, however
 *   it ended, its pages are closed again (dmac_win_close()).  The
 *   window of a copy channel is the exception: it keeps what it was
 *   given last, so that a run of copies to one page writes the map
 *   once.
 *
 *   docs/DMA.md opens the last megabyte for codes 4 to 6 and suggests
 *   a code for each owner.  Every channel here has the same owner, the
 *   kernel, so one code is open and the other two are refused as well.
 */

#include <sys/cdefs.h>
__KERNEL_RCSID(0, "$NetBSD$");

#define	_M68K_BUS_DMA_PRIVATE

#include <sys/param.h>
#include <sys/systm.h>
#include <sys/device.h>

#include <uvm/uvm_extern.h>

#include <m68k/m68k.h>
#include <machine/autoconf.h>
#include <machine/bus.h>
#include <machine/cpu.h>
#include <machine/dmacvar.h>
#include <machine/vectors.h>

struct dmac_softc {
	device_t		sc_dev;
	volatile uint8_t	*sc_regs;
	bool			sc_works;	/* passed dmac_selftest() */
	bool			sc_hasmap;	/* the card has the page map */
	bus_dma_segment_t	sc_seg;		/* a page: chain tables and
						   the self-test's data */
	uint8_t			*sc_page;
	struct dmac_channel_stat sc_channels[DMAC_NCHAN];
};

/* Where things are in the page */
#define	DMAC_PG_MAP(ch)	((ch) * DMAC_MAPSIZE * sizeof(struct dmac_chain))
#define	DMAC_PG_TEST	0x400
#define	DMAC_TESTSIZE	64

struct m68k_bus_dma_tag cmmc68_bus_dma_tag = {
	NULL,
	0,
	_bus_dmamap_create,
	_bus_dmamap_destroy,
	_bus_dmamap_load_direct,
	_bus_dmamap_load_mbuf_direct,
	_bus_dmamap_load_uio_direct,
	_bus_dmamap_load_raw_direct,
	_bus_dmamap_unload,
	_bus_dmamap_sync,
	_bus_dmamem_alloc,
	_bus_dmamem_free,
	_bus_dmamem_map,
	_bus_dmamem_unmap,
	_bus_dmamem_mmap
};

static int dmac_match(device_t, cfdata_t, void *);
static void dmac_attach(device_t, device_t, void *);

CFATTACH_DECL_NEW(dmac, sizeof(struct dmac_softc),
    dmac_match, dmac_attach, NULL, NULL);

extern struct cfdriver dmac_cd;

static void dmac_init_channels(struct dmac_softc *);
static bool dmac_map_probe(struct dmac_softc *);
static void dmac_map_init(struct dmac_softc *);
static u_int dmac_win_run(bus_dmamap_t, u_int, u_int);
static int dmac_program_window(struct dmac_dma_xfer *);
static bool dmac_selftest(struct dmac_softc *);
static int dmac_program_arraychain(struct dmac_dma_xfer *);
static void dmac_go(struct dmac_dma_xfer *);
static int dmac_done(struct dmac_channel_stat *);
static int dmac_error(struct dmac_channel_stat *);

/*
 * The MC68450 is a 16-bit device: word and long word registers are
 * read and written as such.
 */
static inline uint8_t
dmac_r1(struct dmac_channel_stat *chan, int reg)
{
	return chan->ch_regs[reg];
}

static inline void
dmac_w1(struct dmac_channel_stat *chan, int reg, uint8_t v)
{
	chan->ch_regs[reg] = v;
}

static inline uint16_t
dmac_r2(struct dmac_channel_stat *chan, int reg)
{
	return *(volatile uint16_t *)(chan->ch_regs + reg);
}

static inline void
dmac_w2(struct dmac_channel_stat *chan, int reg, uint16_t v)
{
	*(volatile uint16_t *)(chan->ch_regs + reg) = v;
}

static inline void
dmac_w4(struct dmac_channel_stat *chan, int reg, uint32_t v)
{
	*(volatile uint32_t *)(chan->ch_regs + reg) = v;
}

/*
 * The page map.  An entry and its flags are written with several
 * accesses, the first of them to the index register, and an interrupt
 * handler that writes an entry in between would leave that register
 * somewhere else: nothing may come between them.  (A DMA cycle may;
 * the MC68450 has an index of its own.)
 */
static inline void
dmac_map_idx(struct dmac_softc *sc, u_int dmapage, u_int flags)
{

	*(volatile uint16_t *)(sc->sc_regs + DMAC_CARD_MAPIDX) =
	    flags << DMAC_MAPFLAG_SHIFT | dmapage;
}

/* The flags in the index register to its page, for a function code */
static inline void
dmac_map_flg(struct dmac_softc *sc, u_int fc)
{

	*(volatile uint16_t *)(sc->sc_regs + DMAC_CARD_MAPFLG(fc)) = 0;
}

static void
dmac_map_write(struct dmac_softc *sc, u_int dmapage, u_int page)
{
	const int s = splhigh();

	dmac_map_idx(sc, dmapage, DMAC_MAPFLAG_DENY);
	*(volatile uint16_t *)(sc->sc_regs + DMAC_CARD_MAPDAT) = page;
	splx(s);
}

static u_int
dmac_map_read(struct dmac_softc *sc, u_int dmapage)
{
	const int s = splhigh();
	u_int page;

	dmac_map_idx(sc, dmapage, DMAC_MAPFLAG_DENY);
	page = *(volatile uint16_t *)(sc->sc_regs + DMAC_CARD_MAPDAT);
	splx(s);
	return page;
}

/*
 * A card without the map answers at the same place with the same
 * identifier.  Only one with the map gives back what two of its
 * entries were given.
 */
static bool
dmac_map_probe(struct dmac_softc *sc)
{

	dmac_map_write(sc, 0, 0x5aa5);
	dmac_map_write(sc, 1, 0xa55a);
	return dmac_map_read(sc, 0) == 0x5aa5 &&
	    dmac_map_read(sc, 1) == 0xa55a;
}

/*
 * The table and the flags hold anything after power-up: write all of
 * them, 4096 entries and eight flag words for each.
 */
static void
dmac_map_init(struct dmac_softc *sc)
{
	const bus_size_t dat = DMAC_CARD_MAPDAT;
	u_int i, fc;
	int s;

	for (i = 0; i < DMAC_MAP_ENTRIES; i++) {
		s = splhigh();
		dmac_map_idx(sc, i, DMAC_MAPFLAG_DENY);
		*(volatile uint16_t *)(sc->sc_regs + dat) =
		    i >= DMAC_MAP_IDENTITY ? i : DMAC_HOLE_PAGE;
		for (fc = 0; fc < 8; fc++)
			if (fc != DMAC_FC_KERNEL_DATA ||
			    i < DMAC_MAP_IDENTITY)
				dmac_map_flg(sc, fc);
		if (i >= DMAC_MAP_IDENTITY) {
			dmac_map_idx(sc, i, 0);
			dmac_map_flg(sc, DMAC_FC_KERNEL_DATA);
		}
		splx(s);
	}
}

/*
 * Have page n of a channel's window be the physical page there, with
 * the given flags for the channels' function code: 0 to read and
 * write it, DMAC_MAPFLAG_WP to read it.
 */
static inline void
dmac_win_set(struct dmac_channel_stat *chan, u_int n, u_int page,
    u_int flags)
{
	struct dmac_softc *sc = chan->ch_softc;
	const bool newpage = chan->ch_win[n] != page;
	const bool newflags = chan->ch_winflag[n] != flags;
	int s;

	KASSERT(n < DMAC_WIN_PAGES);
	if (!newpage && !newflags)
		return;
	chan->ch_win[n] = page;
	chan->ch_winflag[n] = flags;
	s = splhigh();
	dmac_map_idx(sc, DMAC_WIN_FIRST(chan->ch_channel) + n, flags);
	if (newpage)
		*(volatile uint16_t *)(sc->sc_regs + DMAC_CARD_MAPDAT) = page;
	if (newflags)
		dmac_map_flg(sc, DMAC_FC_KERNEL_DATA);
	splx(s);
}

/*
 * The transfer on this channel is over: refuse every cycle on the
 * pages of its window again.  What each page pointed at is kept, so
 * the next transfer from the same buffer writes the flags only.
 */
static void
dmac_win_close(struct dmac_channel_stat *chan)
{
	u_int h, n;

	for (h = 0; h < 2; h++) {
		n = h * (DMAC_WIN_PAGES / 2);
		for (; chan->ch_nopen[h] > 0; chan->ch_nopen[h]--, n++)
			dmac_win_set(chan, n, chan->ch_win[n],
			    DMAC_MAPFLAG_DENY);
	}
}

/* The address, for the MC68450, of a byte in page n of the window */
static inline uint32_t
dmac_win_addr(struct dmac_channel_stat *chan, u_int n, u_int off)
{

	return ((DMAC_WIN_FIRST(chan->ch_channel) + n) << PGSHIFT) | off;
}

static int
dmac_match(device_t parent, cfdata_t cf, void *aux)
{
	struct mainbus_attach_args *ma = aux;
	volatile uint8_t *r = (volatile uint8_t *)ma->ma_pa;

	if (cf->cf_unit != 0)
		return 0;
	/*
	 * Something answers there (mainbus looked).  An MC68450 has
	 * status bits that a write of ones clears, and a vector
	 * register that keeps what it is given.
	 */
	r[DMAC_REG_CCR] = DMAC_CCR_SAB;
	r[DMAC_REG_CSR] = 0xff;
	if ((r[DMAC_REG_CSR] & ~(DMAC_CSR_PCT | DMAC_CSR_PCS)) != 0)
		return 0;
	r[DMAC_REG_NIVR] = 0x5a;
	r[DMAC_REG_EIVR] = 0xa5;
	if (r[DMAC_REG_NIVR] != 0x5a || r[DMAC_REG_EIVR] != 0xa5)
		return 0;
	return 1;
}

static void
dmac_attach(device_t parent, device_t self, void *aux)
{
	struct dmac_softc *sc = device_private(self);
	struct mainbus_attach_args *ma = aux;
	extern char intrhand_autovec[];
	int i, rseg;

	sc->sc_dev = self;
	sc->sc_regs = (volatile uint8_t *)ma->ma_pa;

	sc->sc_hasmap = dmac_map_probe(sc);
	aprint_normal(": MC68450 DMA controller, 4 channels%s\n",
	    sc->sc_hasmap ? ", page map" : "");
	if (sc->sc_hasmap)
		dmac_map_init(sc);

	if (bus_dmamem_alloc(&cmmc68_bus_dma_tag, PAGE_SIZE, PAGE_SIZE, 0,
	    &sc->sc_seg, 1, &rseg, BUS_DMA_NOWAIT) != 0 ||
	    bus_dmamem_map(&cmmc68_bus_dma_tag, &sc->sc_seg, 1, PAGE_SIZE,
	    (void **)&sc->sc_page, BUS_DMA_NOWAIT | BUS_DMA_COHERENT) != 0) {
		aprint_error_dev(self, "no memory for the chain tables\n");
		return;
	}

	for (i = 0; i < 2 * DMAC_NCHAN; i++)
		vec_set_entry(DMAC_VEC + i, intrhand_autovec);
	dmac_init_channels(sc);

	sc->sc_works = dmac_selftest(sc);
	if (sc->sc_works)
		mainbus_note(self);
}

static void
dmac_init_channels(struct dmac_softc *sc)
{
	struct dmac_channel_stat *chan;
	int i, j;

	for (i = 0; i < DMAC_NCHAN; i++) {
		chan = &sc->sc_channels[i];
		chan->ch_channel = i;
		chan->ch_name[0] = 0;
		chan->ch_softc = sc;
		chan->ch_regs = sc->sc_regs + DMAC_CHAN_SIZE * i;
		chan->ch_map = (void *)(sc->sc_page + DMAC_PG_MAP(i));
		chan->ch_mappa = sc->sc_seg.ds_addr + DMAC_PG_MAP(i);
		chan->ch_xfer.dx_dmamap = NULL;
		chan->ch_half = 0;
		chan->ch_nopen[0] = chan->ch_nopen[1] = 0;
		for (j = 0; j < DMAC_WIN_PAGES; j++) {
			chan->ch_win[j] = DMAC_HOLE_PAGE;
			chan->ch_winflag[j] = DMAC_MAPFLAG_DENY;
		}
		/* stop it, whatever it was doing, and reset the status */
		dmac_w1(chan, DMAC_REG_CCR, DMAC_CCR_SAB);
		dmac_w1(chan, DMAC_REG_CSR, 0xff);
		dmac_w1(chan, DMAC_REG_CPR, 0);
		dmac_w1(chan, DMAC_REG_NIVR, DMAC_VEC + i);
		dmac_w1(chan, DMAC_REG_EIVR, DMAC_VEC + DMAC_NCHAN + i);
		/*
		 * The function code of a cycle picks the flag word of
		 * the page map that is looked at (one code for all
		 * channels, see the top of this file).  7 is the
		 * interrupt acknowledge and must not be used.
		 */
		dmac_w1(chan, DMAC_REG_MFCR, DMAC_FC_KERNEL_DATA);
		dmac_w1(chan, DMAC_REG_DFCR, DMAC_FC_KERNEL_DATA);
		dmac_w1(chan, DMAC_REG_BFCR, DMAC_FC_KERNEL_DATA);
	}
}

/*
 * Have channel 0 copy memory to memory, the two halves of it as two
 * blocks of an array chain.  This shows that the card gets the bus and
 * that what it is told are addresses it can use; it takes 0.1 ms.  On
 * a card with the page map the page is reached through the channel's
 * window, the chain table too, so it shows the same of the map.
 */
static bool
dmac_selftest(struct dmac_softc *sc)
{
	struct dmac_channel_stat *chan = &sc->sc_channels[0];
	uint8_t *src = sc->sc_page + DMAC_PG_TEST;
	uint8_t *dst = src + DMAC_TESTSIZE;
	bus_addr_t base = sc->sc_seg.ds_addr, pa;
	uint8_t csr = 0, cer;
	int i;

	if (sc->sc_hasmap) {
		dmac_win_set(chan, 0, sc->sc_seg.ds_addr >> PGSHIFT, 0);
		chan->ch_nopen[0] = 1;
		base = dmac_win_addr(chan, 0, 0);
	}
	pa = base + DMAC_PG_TEST;

	for (i = 0; i < DMAC_TESTSIZE; i++) {
		src[i] = 0xA5 ^ (i * 7);
		dst[i] = 0;
	}
	chan->ch_map[0].dc_addr = pa;
	chan->ch_map[0].dc_count = DMAC_TESTSIZE / 4;
	chan->ch_map[1].dc_addr = pa + DMAC_TESTSIZE / 2;
	chan->ch_map[1].dc_count = DMAC_TESTSIZE / 4;

	dmac_w1(chan, DMAC_REG_CSR, 0xff);
	dmac_w1(chan, DMAC_REG_DCR, DMAC_DCR_XRM_BURST |
	    DMAC_DCR_OTYP_EASYNC | DMAC_DCR_OPS_16BIT);
	dmac_w1(chan, DMAC_REG_OCR, DMAC_OCR_DIR_MTD | DMAC_OCR_SIZE_WORD |
	    DMAC_OCR_CHAIN_ARRAY | DMAC_OCR_REQG_MAXIMUM_RATE);
	dmac_w1(chan, DMAC_REG_SCR,
	    DMAC_SCR_MAC_COUNT_UP | DMAC_SCR_DAC_COUNT_UP);
	dmac_w4(chan, DMAC_REG_BAR, base + DMAC_PG_MAP(0));
	dmac_w2(chan, DMAC_REG_BTCR, 2);
	dmac_w4(chan, DMAC_REG_DAR, pa + DMAC_TESTSIZE);
	dmac_w1(chan, DMAC_REG_CCR, DMAC_CCR_STR);
	for (i = 0; i < 100; i++) {
		csr = dmac_r1(chan, DMAC_REG_CSR);
		if ((csr & DMAC_CSR_COC) != 0)
			break;
		delay(100);
	}
	cer = dmac_r1(chan, DMAC_REG_CER);
	dmac_w1(chan, DMAC_REG_CCR, DMAC_CCR_SAB);
	dmac_w1(chan, DMAC_REG_CSR, 0xff);
	dmac_win_close(chan);

	if ((csr & DMAC_CSR_COC) == 0) {
		aprint_error_dev(sc->sc_dev, "a channel that is started "
		    "does nothing: no bus grant?  Not used\n");
		return false;
	}
	if ((csr & DMAC_CSR_ERR) != 0) {
		aprint_error_dev(sc->sc_dev,
		    "test transfer: error %#x.  Not used\n", cer);
		return false;
	}
	if (memcmp(src, dst, DMAC_TESTSIZE) != 0) {
		aprint_error_dev(sc->sc_dev,
		    "test transfer: wrong data.  Not used\n");
		return false;
	}
	return true;
}

/*
 * Channel initialization/deinitialization per user device.
 */
struct dmac_channel_stat *
dmac_alloc_channel(int ch, const char *name,
    dmac_intr_handler_t normal, void *normalarg,
    dmac_intr_handler_t error, void *errorarg,
    uint8_t dcr, uint8_t ocr)
{
	struct dmac_softc *dmac = device_lookup_private(&dmac_cd, 0);
	struct dmac_channel_stat *chan;

	if (dmac == NULL || !dmac->sc_works)
		return NULL;
	if (ch < 0 || ch >= DMAC_NCHAN)
		return NULL;
	chan = &dmac->sc_channels[ch];
	if (chan->ch_name[0] != 0)
		return NULL;

	/* fill the channel status structure by the default values. */
	strlcpy(chan->ch_name, name, sizeof(chan->ch_name));
	chan->ch_dcr = dcr;
	chan->ch_ocr = ocr;
	chan->ch_normal = normal;
	chan->ch_error = error;
	chan->ch_normalarg = normalarg;
	chan->ch_errorarg = errorarg;
	chan->ch_xfer.dx_dmamap = NULL;
	chan->ch_xfer.dx_resid = 0;

	/* setup the device-specific registers */
	dmac_w1(chan, DMAC_REG_CSR, 0xff);
	dmac_w1(chan, DMAC_REG_DCR, chan->ch_dcr);
	dmac_w1(chan, DMAC_REG_CPR, 0);
	/* OCR will be written at dmac_start_xfer_offset() */

	return chan;
}

/*
 * A channel for memory-to-memory copies (dmac_copy()): no device, no
 * port, no interrupt.  The MC68450 moves words as fast as the two
 * memories allow, and the CPU does not get the bus until the block is
 * done.
 */
struct dmac_channel_stat *
dmac_alloc_copy_channel(int ch, const char *name)
{
	struct dmac_channel_stat *chan;

	chan = dmac_alloc_channel(ch, name, NULL, NULL, NULL, NULL,
	    DMAC_DCR_XRM_BURST | DMAC_DCR_OTYP_EASYNC | DMAC_DCR_OPS_16BIT,
	    DMAC_OCR_SIZE_WORD | DMAC_OCR_REQG_MAXIMUM_RATE);
	if (chan == NULL)
		return NULL;
	dmac_w1(chan, DMAC_REG_OCR, DMAC_OCR_DIR_MTD | chan->ch_ocr |
	    DMAC_OCR_CHAIN_DISABLED);
	dmac_w1(chan, DMAC_REG_SCR,
	    DMAC_SCR_MAC_COUNT_UP | DMAC_SCR_DAC_COUNT_UP);
	/* behind the channels that have a device waiting */
	dmac_w1(chan, DMAC_REG_CPR, 3);
	return chan;
}

/*
 * Where the MC68450 finds len bytes of physical memory at pa, for a
 * copy: there, on a card without the map and in the megabyte that is
 * mapped to itself; if not, in pages of the channel's window from the
 * given one on, with the given flags.  (The window keeps what it was
 * given last, so a run of copies to the same pages writes the map
 * once.)
 */
static uint32_t
dmac_copy_addr(struct dmac_channel_stat *chan, paddr_t pa, size_t len,
    u_int n, u_int flags)
{
	const u_int first = pa >> PGSHIFT, last = (pa + len - 1) >> PGSHIFT;
	u_int i;

	if (!chan->ch_softc->sc_hasmap ||
	    (first >= DMAC_MAP_IDENTITY && last < DMAC_MAP_ENTRIES))
		return pa;
	for (i = first; i <= last; i++)
		dmac_win_set(chan, n + i - first, i, flags);
	return dmac_win_addr(chan, n, pa & PGOFSET);
}

/*
 * Copy len bytes of physical memory from src to dst.  Both addresses
 * and the length must be even, and len at most DMAC_MAXSEGSZ.  The
 * copy is over when this returns: 0, or EIO if the MC68450 stopped
 * with an error (a bus error at one of the addresses), in which case
 * nothing is known about the destination.
 */
int
dmac_copy(struct dmac_channel_stat *chan, paddr_t src, paddr_t dst,
    size_t len)
{
	uint8_t csr;
	int i;

	KASSERT(((src | dst | len) & 1) == 0 && len <= DMAC_MAXSEGSZ);
	if (len == 0)
		return 0;
	/* the two halves of the window: each holds the longest block */
	dmac_w4(chan, DMAC_REG_MAR,
	    dmac_copy_addr(chan, src, len, 0, DMAC_MAPFLAG_WP));
	dmac_w4(chan, DMAC_REG_DAR,
	    dmac_copy_addr(chan, dst, len, DMAC_WIN_PAGES / 2, 0));
	dmac_w2(chan, DMAC_REG_MTCR, len / 2);
	dmac_w1(chan, DMAC_REG_CCR, DMAC_CCR_STR);
	/*
	 * The CPU is off the bus from the start to the end of the
	 * block, so the first look should do.
	 */
	for (i = 0; i < 1000; i++) {
		csr = dmac_r1(chan, DMAC_REG_CSR);
		if ((csr & DMAC_CSR_COC) != 0)
			break;
	}
	if ((csr & (DMAC_CSR_COC | DMAC_CSR_ERR)) != DMAC_CSR_COC) {
		chan->ch_cer = dmac_r1(chan, DMAC_REG_CER);
		dmac_w1(chan, DMAC_REG_CCR, DMAC_CCR_SAB);
		dmac_w1(chan, DMAC_REG_CSR, 0xff);
		return EIO;
	}
	dmac_w1(chan, DMAC_REG_CSR, 0xff);
	return 0;
}

/* Another description of the channel's device, for the next transfer */
void
dmac_set_dcr(struct dmac_channel_stat *chan, uint8_t dcr)
{

	if (chan->ch_dcr != dcr) {
		chan->ch_dcr = dcr;
		dmac_w1(chan, DMAC_REG_DCR, dcr);
	}
}

int
dmac_free_channel(struct dmac_channel_stat *chan)
{

	dmac_w1(chan, DMAC_REG_CCR, DMAC_CCR_SAB);
	dmac_w1(chan, DMAC_REG_CSR, 0xff);
	chan->ch_name[0] = 0;
	return 0;
}

/*
 * Initialization / deinitialization per transfer.
 */
struct dmac_dma_xfer *
dmac_alloc_xfer(struct dmac_channel_stat *chan, bus_dma_tag_t dmat,
    bus_dmamap_t dmamap)
{
	struct dmac_dma_xfer *xf = &chan->ch_xfer;

	xf->dx_channel = chan;
	xf->dx_dmamap = dmamap;
	xf->dx_tag = dmat;
	xf->dx_resid = 0;
	return xf;
}

int
dmac_load_xfer(struct dmac_softc *dmac, struct dmac_dma_xfer *xf)
{
	struct dmac_channel_stat *chan = xf->dx_channel;

	dmac_w1(chan, DMAC_REG_CSR, 0xff);
	dmac_w1(chan, DMAC_REG_SCR, xf->dx_scr);
	dmac_w4(chan, DMAC_REG_DAR, (uint32_t)xf->dx_device);

	return 0;
}

struct dmac_dma_xfer *
dmac_prepare_xfer(struct dmac_channel_stat *chan, bus_dma_tag_t dmat,
    bus_dmamap_t dmamap, int dir, int scr, void *dar)
{
	struct dmac_dma_xfer *xf;
	struct dmac_softc *dmac = chan->ch_softc;

	xf = dmac_alloc_xfer(chan, dmat, dmamap);

	xf->dx_ocr = dir & DMAC_OCR_DIR_MASK;
	xf->dx_scr = scr & (DMAC_SCR_MAC_MASK|DMAC_SCR_DAC_MASK);
	xf->dx_device = dar;

	dmac_load_xfer(dmac, xf);

	return xf;
}

/*
 * Do the actual transfer.
 */
int
dmac_start_xfer(struct dmac_softc *dmac, struct dmac_dma_xfer *xf)
{
	return dmac_start_xfer_offset(dmac, xf, 0, 0);
}

int
dmac_start_xfer_offset(struct dmac_softc *dmac, struct dmac_dma_xfer *xf,
    u_int offset, u_int size)
{
	struct dmac_channel_stat *chan = xf->dx_channel;
	bus_dmamap_t dmamap = xf->dx_dmamap;

	if (size == 0) {
		KASSERT(offset == 0);
		size = dmamap->dm_mapsize;
	}
	KASSERT(offset < dmamap->dm_mapsize);
	KASSERT(offset + size <= dmamap->dm_mapsize);
	KASSERT(xf->dx_resid == 0);

	xf->dx_offset = offset;
	xf->dx_resid = size;

	if ((dmac_r1(chan, DMAC_REG_CSR) & DMAC_CSR_ACT) != 0) {
		/*
		 * Use 'Continue Mode': the block that follows the one
		 * being moved.  Only for a block in one piece.
		 */
		if ((dmac->sc_hasmap ? dmac_program_window(xf) :
		    dmac_program_arraychain(xf)) != 1 || xf->dx_resid != 0)
			panic("%s: continue with more than a block",
			    device_xname(dmac->sc_dev));
		dmac_w4(chan, DMAC_REG_BAR, chan->ch_map[0].dc_addr);
		dmac_w2(chan, DMAC_REG_BTCR, chan->ch_map[0].dc_count);
		dmac_w1(chan, DMAC_REG_CCR, DMAC_CCR_CNT | DMAC_CCR_INT);
		return 0;
	}

	dmac_go(xf);
	return 0;
}

/*
 * Fill the channel's table with the blocks of what is left of the
 * transfer, as many as fit.  Returns how many those are.
 */
static int
dmac_program_arraychain(struct dmac_dma_xfer *xf)
{
	struct dmac_channel_stat *chan = xf->dx_channel;
	bus_dmamap_t map = xf->dx_dmamap;
	u_int pos = 0, skip, len;
	int i = 0, j;

	for (j = 0; j < map->dm_nsegs && i < DMAC_MAPSIZE &&
	    xf->dx_resid > 0; pos += map->dm_segs[j].ds_len, j++) {
		if (xf->dx_offset >= pos + map->dm_segs[j].ds_len)
			continue;
		skip = xf->dx_offset - pos;
		len = MIN(map->dm_segs[j].ds_len - skip, xf->dx_resid);
		KASSERT(len <= DMAC_MAXSEGSZ);
		chan->ch_map[i].dc_addr = map->dm_segs[j].ds_addr + skip;
		chan->ch_map[i].dc_count = len;
		i++;
		xf->dx_offset += len;
		xf->dx_resid -= len;
	}
	return i;
}

/*
 * How much of a map, from offset, the MC68450 can be given as one
 * block through a window: up to the first place where two segments
 * do not meet at a page boundary (in a buffer that was loaded as one
 * piece they all do), and no more than a block or half a window holds.
 */
static u_int
dmac_win_run(bus_dmamap_t map, u_int offset, u_int size)
{
	u_int pos = 0, skip, len, run = 0, room = 0;
	bus_addr_t addr;
	int j;

	for (j = 0; j < map->dm_nsegs && run < size;
	    pos += map->dm_segs[j].ds_len, j++) {
		if (offset >= pos + map->dm_segs[j].ds_len)
			continue;
		skip = offset + run - pos;
		addr = map->dm_segs[j].ds_addr + skip;
		len = MIN(map->dm_segs[j].ds_len - skip, size - run);
		if (run == 0)
			room = MIN(DMAC_MAXSEGSZ, (DMAC_WIN_PAGES / 2) *
			    PAGE_SIZE - (addr & PGOFSET));
		else if ((addr & PGOFSET) != 0)
			break;		/* not where the last one ended */
		if (len > room - run)
			len = room - run;
		run += len;
		if (run == room || ((addr + len) & PGOFSET) != 0)
			break;
	}
	return run;
}

/*
 * Point the half of the channel's window that the block before did not
 * use at the pages of the next block of the transfer, and leave that
 * block where dmac_program_arraychain() leaves its first: in entry 0
 * of the channel's table, the address being the one in the window.
 * The pages of a transfer out of memory are opened to reads only.
 * Returns 1.
 */
static int
dmac_program_window(struct dmac_dma_xfer *xf)
{
	struct dmac_channel_stat *chan = xf->dx_channel;
	bus_dmamap_t map = xf->dx_dmamap;
	const u_int run = dmac_win_run(map, xf->dx_offset, xf->dx_resid);
	const u_int half = chan->ch_half * (DMAC_WIN_PAGES / 2);
	const u_int flags = (xf->dx_ocr & DMAC_OCR_DIR_MASK) ==
	    DMAC_OCR_DIR_MTD ? DMAC_MAPFLAG_WP : 0;
	u_int pos = 0, skip, len, done = 0, n = 0, first = 0;
	bus_addr_t addr;
	int j;

	KASSERT(run > 0);
	for (j = 0; j < map->dm_nsegs && done < run;
	    pos += map->dm_segs[j].ds_len, j++) {
		if (xf->dx_offset >= pos + map->dm_segs[j].ds_len)
			continue;
		skip = xf->dx_offset + done - pos;
		addr = map->dm_segs[j].ds_addr + skip;
		len = MIN(map->dm_segs[j].ds_len - skip, run - done);
		if (done == 0)
			first = addr & PGOFSET;
		done += len;
		for (len += addr & PGOFSET, addr >>= PGSHIFT; ;
		    addr++, len -= PAGE_SIZE) {
			dmac_win_set(chan, half + n++, addr, flags);
			if (len <= PAGE_SIZE)
				break;
		}
	}
	if (chan->ch_nopen[chan->ch_half] < n)
		chan->ch_nopen[chan->ch_half] = n;
	chan->ch_map[0].dc_addr = dmac_win_addr(chan, half, first);
	chan->ch_map[0].dc_count = run;
	chan->ch_half ^= 1;
	xf->dx_offset += run;
	xf->dx_resid -= run;
	return 1;
}

/* Start the channel on what is left of its transfer */
static void
dmac_go(struct dmac_dma_xfer *xf)
{
	struct dmac_channel_stat *chan = xf->dx_channel;
	int ocr = (xf->dx_ocr | chan->ch_ocr) & ~DMAC_OCR_CHAIN_MASK;
	int c;

	c = chan->ch_softc->sc_hasmap ? dmac_program_window(xf) :
	    dmac_program_arraychain(xf);
	KASSERT(c > 0);

	dmac_w1(chan, DMAC_REG_CSR, 0xff);
	if (c == 1) {
		/* a block: no chaining */
		dmac_w1(chan, DMAC_REG_OCR, ocr | DMAC_OCR_CHAIN_DISABLED);
		dmac_w4(chan, DMAC_REG_MAR, chan->ch_map[0].dc_addr);
		dmac_w2(chan, DMAC_REG_MTCR, chan->ch_map[0].dc_count);
	} else {
		dmac_w1(chan, DMAC_REG_OCR, ocr | DMAC_OCR_CHAIN_ARRAY);
		dmac_w4(chan, DMAC_REG_BAR, chan->ch_mappa);
		dmac_w2(chan, DMAC_REG_BTCR, c);
	}

	/* START!!  (CCR is written as a byte when STR is set.) */
	dmac_w1(chan, DMAC_REG_CCR, DMAC_CCR_STR | DMAC_CCR_INT);
}

/*
 * interrupt handlers.
 */
void
dmac_intr(int which)
{
	struct dmac_softc *sc = device_lookup_private(&dmac_cd, 0);
	struct dmac_channel_stat *chan;

	if (sc == NULL)
		return;
	chan = &sc->sc_channels[which % DMAC_NCHAN];
	if (which < DMAC_NCHAN)
		(void)dmac_done(chan);
	else
		(void)dmac_error(chan);
}

static int
dmac_done(struct dmac_channel_stat *chan)
{
	struct dmac_dma_xfer *xf = &chan->ch_xfer;

	dmac_w1(chan, DMAC_REG_CSR, 0xff);

	if (xf->dx_resid > 0 && xf->dx_dmamap != NULL) {
		/* Continue transfer */
		dmac_w4(chan, DMAC_REG_DAR, (uint32_t)xf->dx_device);
		dmac_go(xf);
		return 1;
	}

	/* Done */
	dmac_win_close(chan);
	if (chan->ch_normal == NULL)
		return 0;
	return (*chan->ch_normal)(chan->ch_normalarg);
}

static int
dmac_error(struct dmac_channel_stat *chan)
{
	struct dmac_softc *sc = chan->ch_softc;
	uint8_t csr, cer;

	csr = dmac_r1(chan, DMAC_REG_CSR);
	cer = dmac_r1(chan, DMAC_REG_CER);
	chan->ch_cer = cer;

	/* Software abort (CER=0x11) is somebody's intention */
	if (cer != 0x11) {
		printf("%s: channel %d (%s) transfer error CSR=%02x, "
		    "CER=%02x\n", device_xname(sc->sc_dev), chan->ch_channel,
		    chan->ch_name, csr, cer);
	}

	/* Clear the status bits */
	dmac_w1(chan, DMAC_REG_CSR, 0xff);
	chan->ch_xfer.dx_resid = 0;
	dmac_win_close(chan);

	if (chan->ch_error == NULL)
		return 0;
	return (*chan->ch_error)(chan->ch_errorarg);
}

u_int
dmac_abort_xfer(struct dmac_softc *dmac, struct dmac_dma_xfer *xf)
{
	struct dmac_channel_stat *chan = xf->dx_channel;
	u_int resid;

	/* Without DMAC_CCR_INT: the caller knows already */
	dmac_w1(chan, DMAC_REG_CCR, DMAC_CCR_SAB);
	resid = dmac_r2(chan, DMAC_REG_MTCR) + xf->dx_resid;
	dmac_w1(chan, DMAC_REG_CSR, 0xff);
	xf->dx_resid = 0;
	dmac_win_close(chan);

	return resid;
}

/*
 * True if a map goes to the MC68450 as one block, so that the count
 * dmac_abort_xfer() returns is exact: a map of one segment, or any
 * that fits a window whole on a card with the page map.
 */
bool
dmac_one_block(struct dmac_channel_stat *chan, bus_dmamap_t map)
{

	if (map->dm_nsegs <= 1)
		return true;
	return chan->ch_softc->sc_hasmap &&
	    dmac_win_run(map, 0, map->dm_mapsize) == map->dm_mapsize;
}

bool
dmac_xfer_active(struct dmac_dma_xfer *xf)
{

	return xf->dx_resid > 0 ||
	    (dmac_r1(xf->dx_channel, DMAC_REG_CSR) & DMAC_CSR_ACT) != 0;
}

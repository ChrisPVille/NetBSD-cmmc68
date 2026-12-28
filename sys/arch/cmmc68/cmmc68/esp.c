/*	$NetBSD$	*/

/*
 * The CMMC-68 SCSI card: front end for the machine-independent
 * NCR 53C9x driver (sys/dev/ic/ncr53c9x.c), which does everything on
 * the SCSI bus.  This file has what the card is: where the 53C90A's
 * registers are, the card's own three registers, the interrupt, and
 * how the data of a transfer gets between the chip's FIFO and memory.
 *
 * Data goes one of two ways:
 *
 * - By the DMA card, when there is one that works and its port
 *   (ESP_DMACHAN, or the one in the configuration flags) is free: the
 *   card's J10 is cabled to that port.  Data in is a single-address
 *   transfer, one bus cycle a byte.  Data out is dual address through
 *   the card's DMA port at 0x21, two cycles a byte, because the memory
 *   cards drive both byte lanes in a read and the byte of an even
 *   address would collide with them on its way to an 8-bit device
 *   (hw/TODO.md SYS-8 in the hardware repository).  Flag 0x04 says the
 *   memory cards are fixed and data out may be single address too.
 *   A buffer whose pages are not adjacent in memory is a table of
 *   blocks for the MC68450 (array chaining), up to ESP_NSEGS of them;
 *   a transfer of more is cut there, and the chip driver asks again
 *   for the rest.  (A DMA card with the page map takes the same
 *   buffer as one block: dmac.c.)  If the DMA card does not answer the card's request
 *   (the link is not cabled, or has come off), the driver says so,
 *   finishes the transfer by the CPU and stays with the CPU: at once
 *   when the request is there as the transfer starts, else within
 *   two seconds (esp_watch()).
 *
 * - By the CPU, a byte at a time through the same port, when DREQ in
 *   the card's STATUS says the chip wants one, until the chip's
 *   interrupt.  That is done where the chip driver starts the
 *   transfer, with interrupts from disks off.
 *
 * Either way the 53C90A counts the bytes itself and its interrupt ends
 * the transfer.
 *
 * Configuration flags (in the low byte; the chip driver has the rest):
 *	0x01	no DMA: every byte by the CPU
 *	0x02	DMA port in bits 4-5 instead of ESP_DMACHAN
 *	0x04	data out by single-address DMA too
 */

#include <sys/cdefs.h>
__KERNEL_RCSID(0, "$NetBSD$");

#include <sys/param.h>
#include <sys/systm.h>
#include <sys/device.h>
#include <sys/buf.h>
#include <sys/callout.h>
#include <sys/evcnt.h>

#include <uvm/uvm_extern.h>

#include <dev/scsipi/scsi_all.h>
#include <dev/scsipi/scsipi_all.h>
#include <dev/scsipi/scsiconf.h>
#include <dev/scsipi/scsi_message.h>

#include <dev/ic/ncr53c9xreg.h>
#include <dev/ic/ncr53c9xvar.h>

#include <machine/autoconf.h>
#include <machine/cpu.h>
#include <machine/vectors.h>
#include <machine/cmmc68_mem.h>
#include <machine/espreg.h>
#include <machine/dmacvar.h>

#include "dmac.h"

#define	ESPF_NODMA	0x01
#define	ESPF_DMACHAN_P	0x02
#define	ESPF_DMACHAN(f)	(((f) >> 4) & 3)
#define	ESPF_OUT_SINGLE	0x04
#define	ESPF_MASK	0xff		/* ours, of cf_flags */

/* Blocks of memory in one transfer by DMA (at most DMAC_MAPSIZE) */
#define	ESP_NSEGS	16

/* When a transfer by the DMA card is looked at: ticks after its start */
#define	ESP_WATCH	(2 * hz)

/* How long the CPU waits for a byte before it gives a transfer up */
#define	ESP_PIO_WAIT	400000		/* loops; seconds at 8 MHz */

struct esp_softc {
	struct ncr53c9x_softc sc_ncr53c9x;	/* glue to MI code */
	volatile uint8_t *sc_regs;	/* the card */
	uint8_t		sc_ctrl;	/* what CTRL has */

	/* the transfer the chip driver has set up */
	bool		sc_active;
	bool		sc_datain;
	uint8_t		**sc_dmaaddr;
	size_t		*sc_dmalen;
	size_t		sc_dmasize;
	size_t		sc_piodone;	/* bytes the CPU moved */
	bool		sc_dmaerr;

	struct dmac_channel_stat *sc_dmachan;	/* NULL: by the CPU */
	bool		sc_nolink;	/* it does not get DREQ: by the CPU */
	struct callout	sc_watch;	/* looks at a transfer that takes long */
	bus_dmamap_t	sc_dmamap;
	bool		sc_loaded;
	bool		sc_bydma;	/* this transfer */
	bool		sc_chained;	/*   in more than one block */

	struct evcnt	sc_ev_dma;	/* transfers by the DMA card */
	struct evcnt	sc_ev_pio;	/*   and by the CPU */
	struct evcnt	sc_ev_short;	/* transfers cut short */
	struct evcnt	sc_ev_dmaerr;
};

static int	esp_match(device_t, cfdata_t, void *);
static void	esp_attach(device_t, device_t, void *);
static void	esp_dma_attach(device_t);
static void	esp_pio(struct esp_softc *, size_t);
/* duart.c: the clock without a PI/T card must not miss its ticks */
void		duart_clock_poll(void);
extern int	duart_is_clock;
static void	esp_watch(void *);

CFATTACH_DECL_NEW(esp, sizeof(struct esp_softc),
    esp_match, esp_attach, NULL, NULL);

extern struct cfdriver esp_cd;

static uint8_t	esp_read_reg(struct ncr53c9x_softc *, int);
static void	esp_write_reg(struct ncr53c9x_softc *, int, uint8_t);
static int	esp_dma_isintr(struct ncr53c9x_softc *);
static void	esp_dma_reset(struct ncr53c9x_softc *);
static int	esp_dma_intr(struct ncr53c9x_softc *);
static int	esp_dma_setup(struct ncr53c9x_softc *, uint8_t **,
		    size_t *, int, size_t *);
static void	esp_dma_go(struct ncr53c9x_softc *);
static void	esp_dma_stop(struct ncr53c9x_softc *);
static int	esp_dma_isactive(struct ncr53c9x_softc *);

static const struct ncr53c9x_glue esp_glue = {
	esp_read_reg,
	esp_write_reg,
	esp_dma_isintr,
	esp_dma_reset,
	esp_dma_intr,
	esp_dma_setup,
	esp_dma_go,
	esp_dma_stop,
	esp_dma_isactive,
	NULL,			/* gl_clear_latched_intr */
};

static inline void
esp_ctrl(struct esp_softc *esc, uint8_t set, uint8_t clear)
{
	esc->sc_ctrl = (esc->sc_ctrl & ~clear) | set;
	esc->sc_regs[ESP_CARD_CTRL] = esc->sc_ctrl;
}

/*
 * mainbus has read the card's identifier.  The card is there if CTRL
 * reads back in STATUS; this leaves the 53C90A in reset.
 */
static int
esp_match(device_t parent, cfdata_t cf, void *aux)
{
	struct mainbus_attach_args *ma = aux;
	volatile uint8_t *r = (volatile uint8_t *)ma->ma_pa;
	static const uint8_t pat[] = { ESP_CTRL_AUX, 0 };
	u_int i;

	for (i = 0; i < __arraycount(pat); i++) {
		r[ESP_CARD_CTRL] = pat[i];
		if ((r[ESP_CARD_STATUS] & 0x0f) != pat[i])
			return 0;
	}
	return 1;
}

static void
esp_attach(device_t parent, device_t self, void *aux)
{
	struct esp_softc *esc = device_private(self);
	struct ncr53c9x_softc *sc = &esc->sc_ncr53c9x;
	struct mainbus_attach_args *ma = aux;
	extern char intrhand_autovec[];
	uint8_t st;

	sc->sc_dev = self;
	sc->sc_glue = &esp_glue;
	esc->sc_regs = (volatile uint8_t *)ma->ma_pa;

	/* The chip out of reset; its interrupt stays off for now */
	esc->sc_regs[ESP_CARD_VECTOR] = ESP_VEC;
	esc->sc_ctrl = 0;
	esp_ctrl(esc, 0, 0);
	delay(100);
	esp_ctrl(esc, ESP_CTRL_RUN, 0);
	delay(100);
	st = esc->sc_regs[ESP_CARD_STATUS];

	sc->sc_id = 7;
	sc->sc_freq = ESP_FREQ;
	sc->sc_cfflags = device_cfdata(self)->cf_flags & ~ESPF_MASK;

	/*
	 * The card has a 53C90A (the driver's "ESP100A"): it has
	 * configuration register 2 and no register 3.  Look anyway, so
	 * that a card with something else in the socket says so.
	 */
	sc->sc_cfg1 = sc->sc_id | NCRCFG1_PARENB;
	sc->sc_cfg2 = NCRCFG2_SCSI2 | NCRCFG2_RPE;
	sc->sc_cfg3 = NCRCFG3_CDB;
	NCR_WRITE_REG(sc, NCR_CFG2, sc->sc_cfg2);
	if ((NCR_READ_REG(sc, NCR_CFG2) & ~NCRCFG2_RSVD) !=
	    (NCRCFG2_SCSI2 | NCRCFG2_RPE)) {
		sc->sc_rev = NCR_VARIANT_ESP100;
	} else {
		sc->sc_cfg2 = NCRCFG2_SCSI2;
		NCR_WRITE_REG(sc, NCR_CFG2, sc->sc_cfg2);
		sc->sc_cfg3 = 0;
		sc->sc_rev = NCR_VARIANT_ESP100A;
	}

	/*
	 * Synchronous transfers: five clocks a byte at best, 4 MB/s
	 * with the 20 MHz oscillator.  None with a plain 53C90.
	 */
	sc->sc_maxxfer = 64 * 1024;
	sc->sc_minsync = sc->sc_rev == NCR_VARIANT_ESP100 ? 0 :
	    ncr53c9x_cpb2stp(sc, 5);

	aprint_normal(": SCSI card%s", (st & ESP_STAT_TPWR) ? "" :
	    ", no terminator power");

	evcnt_attach_dynamic(&sc->sc_intrcnt, EVCNT_TYPE_INTR, NULL,
	    device_xname(self), "intr");
	callout_init(&esc->sc_watch, 0);
	callout_setfunc(&esc->sc_watch, esp_watch, esc);
	evcnt_attach_dynamic(&esc->sc_ev_dma, EVCNT_TYPE_MISC, NULL,
	    device_xname(self), "transfers by DMA");
	evcnt_attach_dynamic(&esc->sc_ev_pio, EVCNT_TYPE_MISC, NULL,
	    device_xname(self), "transfers by CPU");
	evcnt_attach_dynamic(&esc->sc_ev_short, EVCNT_TYPE_MISC, NULL,
	    device_xname(self), "transfers cut short");
	evcnt_attach_dynamic(&esc->sc_ev_dmaerr, EVCNT_TYPE_MISC, NULL,
	    device_xname(self), "DMA errors");

	/*
	 * The DMA card attaches after this one, and the bus is looked
	 * at with interrupts off in any case: the first transfers are
	 * by the CPU, and esp_dma_attach() runs when autoconfiguration
	 * has been through every device.
	 */
	vec_set_entry(ESP_VEC, intrhand_autovec);
	esp_ctrl(esc, ESP_CTRL_INTEN, 0);

	sc->sc_adapter.adapt_minphys = minphys;
	sc->sc_adapter.adapt_request = ncr53c9x_scsipi_request;
	ncr53c9x_attach(sc);
	mainbus_note(self);

	config_defer(self, esp_dma_attach);
}

/* The DMA card ended the block: the 53C90A's interrupt is what counts */
static int
esp_dmadone(void *arg)
{
	return 1;
}

static int
esp_dmaerror(void *arg)
{
	struct esp_softc *esc = arg;

	esc->sc_dmaerr = true;
	esc->sc_ev_dmaerr.ev_count++;
	return 1;
}

static void
esp_dma_attach(device_t self)
{
	struct esp_softc *esc = device_private(self);
	const int flags = device_cfdata(self)->cf_flags;
	struct dmac_channel_stat *chan = NULL;
	int s;

#if NDMAC > 0
	if ((flags & ESPF_NODMA) == 0) {
		chan = dmac_alloc_channel(
		    (flags & ESPF_DMACHAN_P) ? ESPF_DMACHAN(flags) :
		    ESP_DMACHAN, "esp",
		    esp_dmadone, esc, esp_dmaerror, esc,
		    DMAC_DCR_XRM_BURST | DMAC_DCR_OTYP_EASYNC |
		    DMAC_DCR_OPS_8BIT | DMAC_DCR_PCL_STATUS,
		    DMAC_OCR_SIZE_BYTE | DMAC_OCR_REQG_EXTERNAL);
		if (chan != NULL && bus_dmamap_create(&cmmc68_bus_dma_tag,
		    64 * 1024, ESP_NSEGS, DMAC_MAXSEGSZ, 0, BUS_DMA_NOWAIT,
		    &esc->sc_dmamap) != 0) {
			dmac_free_channel(chan);
			chan = NULL;
		}
	}
#endif
	s = splbio();
	esc->sc_dmachan = chan;
	splx(s);
	if (chan != NULL)
		aprint_normal_dev(self, "data by DMA, channel %d "
		    "(out: %s address)\n", chan->ch_channel,
		    (flags & ESPF_OUT_SINGLE) ? "single" : "dual");
	else
		aprint_normal_dev(self, "data by programmed I/O\n");
}

void
esp_intr(void)
{
	struct esp_softc *esc = device_lookup_private(&esp_cd, 0);

	if (esc != NULL)
		(void)ncr53c9x_intr(&esc->sc_ncr53c9x);
}

/*
 * Glue functions.
 */

static uint8_t
esp_read_reg(struct ncr53c9x_softc *sc, int reg)
{
	struct esp_softc *esc = (struct esp_softc *)sc;

	return esc->sc_regs[ESP_CARD_REG(reg)];
}

static void
esp_write_reg(struct ncr53c9x_softc *sc, int reg, uint8_t val)
{
	struct esp_softc *esc = (struct esp_softc *)sc;

	esc->sc_regs[ESP_CARD_REG(reg)] = val;
}

static int
esp_dma_isintr(struct ncr53c9x_softc *sc)
{
	struct esp_softc *esc = (struct esp_softc *)sc;

	return (esc->sc_regs[ESP_CARD_STATUS] & ESP_STAT_INT) != 0;
}

/* Take the DMA card off a transfer; how many bytes it had left */
static u_int
esp_dma_halt(struct esp_softc *esc)
{
	u_int resid = 0;

#if NDMAC > 0
	if (esc->sc_bydma) {
		struct dmac_channel_stat *chan = esc->sc_dmachan;

		callout_stop(&esc->sc_watch);
		esp_ctrl(esc, 0, ESP_CTRL_DMAEN);
		if (dmac_xfer_active(&chan->ch_xfer))
			resid = dmac_abort_xfer(chan->ch_softc,
			    &chan->ch_xfer);
		if (esc->sc_loaded) {
			bus_dmamap_sync(&cmmc68_bus_dma_tag, esc->sc_dmamap,
			    0, esc->sc_dmamap->dm_mapsize, esc->sc_datain ?
			    BUS_DMASYNC_POSTREAD : BUS_DMASYNC_POSTWRITE);
			bus_dmamap_unload(&cmmc68_bus_dma_tag,
			    esc->sc_dmamap);
			esc->sc_loaded = false;
		}
		esc->sc_bydma = false;
	}
#endif
	return resid;
}

/*
 * Is the DMA card not answering?  With its channel started and DMAEN
 * set it takes the bus within a few clocks of DREQ and keeps it while
 * DREQ is up (burst mode), so the CPU does not get to see DREQ up for
 * long: 200 looks running, a millisecond, are a request that the DMA
 * card does not get.
 */
static bool
esp_dma_stuck(struct esp_softc *esc)
{
#if NDMAC > 0
	volatile uint8_t * const stat = esc->sc_regs + ESP_CARD_STATUS;
	u_int n;

	if (!esc->sc_bydma || !dmac_xfer_active(&esc->sc_dmachan->ch_xfer))
		return false;
	for (n = 0; n < 200; n++) {
		if ((*stat & (ESP_STAT_DREQ | ESP_STAT_INT)) != ESP_STAT_DREQ)
			return false;
	}
	return true;
#else
	return false;
#endif
}

/*
 * The DMA card does not answer this card's DREQ: the link (J10) is not
 * cabled to the channel, or to another one than the configuration
 * says, or has come off.  The transfer under way and all later ones
 * go by the CPU.  Returns how much of this transfer the DMA card had
 * moved: the 53C90A knows, its counter is of the bytes it has still
 * to exchange with the DMA port (data in: less what waits in the
 * FIFO).
 */
static size_t
esp_dma_nolink(struct esp_softc *esc)
{
	struct ncr53c9x_softc *sc = &esc->sc_ncr53c9x;
	size_t left;

	if ((NCR_READ_REG(sc, NCR_STAT) & NCRSTAT_TC) != 0)
		left = 0;
	else {
		left = NCR_READ_REG(sc, NCR_TCL) |
		    (NCR_READ_REG(sc, NCR_TCM) << 8);
		if (left == 0 && esc->sc_dmasize == 65536)
			left = 65536;
	}
	if (esc->sc_datain)
		left += NCR_READ_REG(sc, NCR_FFLAG) & NCRFIFO_FF;
	if (left > esc->sc_dmasize)
		left = esc->sc_dmasize;

	(void)esp_dma_halt(esc);
	esc->sc_nolink = true;
#if NDMAC > 0
	printf("%s: DMA channel %d does not get this card's requests "
	    "(J10 not cabled to it?); using programmed I/O\n",
	    device_xname(sc->sc_dev), esc->sc_dmachan->ch_channel);
#endif
	return esc->sc_dmasize - left;
}

/*
 * A transfer by the DMA card has been under way for ESP_WATCH ticks.
 * Nothing wrong with that (a tape drive takes its time), unless the
 * DMA card has stopped answering: then nothing would end the transfer
 * but the SCSI layer's time-out, a minute on, and the same again for
 * every retry.
 */
static void
esp_watch(void *arg)
{
	struct esp_softc *esc = arg;
	struct ncr53c9x_softc *sc = &esc->sc_ncr53c9x;

	mutex_enter(&sc->sc_lock);
	if (esc->sc_active && esc->sc_bydma) {
		if (esp_dma_stuck(esc))
			esp_pio(esc, esp_dma_nolink(esc));
		else
			callout_schedule(&esc->sc_watch, ESP_WATCH);
	}
	mutex_exit(&sc->sc_lock);
}

static void
esp_dma_reset(struct ncr53c9x_softc *sc)
{
	struct esp_softc *esc = (struct esp_softc *)sc;

	(void)esp_dma_halt(esc);
	esc->sc_active = false;
}

/*
 * How much of a buffer, from va, the DMA card can take in one go: what
 * is in no more than ESP_NSEGS pages (fewer blocks, if some of the
 * pages are adjacent in memory).
 */
static size_t
esp_run(vaddr_t va, size_t len)
{
	const size_t most = ESP_NSEGS * PAGE_SIZE - (va & PAGE_MASK);

	return MIN(MIN(len, most), 64 * 1024);
}

static int
esp_dma_setup(struct ncr53c9x_softc *sc, uint8_t **addr, size_t *len,
    int datain, size_t *dmasize)
{
	struct esp_softc *esc = (struct esp_softc *)sc;

	KASSERT(!esc->sc_active);
	esc->sc_dmaaddr = addr;
	esc->sc_dmalen = len;
	esc->sc_datain = datain != 0;
	esc->sc_piodone = 0;
	esc->sc_dmaerr = false;
	esc->sc_bydma = false;

#if NDMAC > 0
	if (esc->sc_dmachan != NULL && !esc->sc_nolink && *dmasize > 0) {
		const int flags = device_cfdata(sc->sc_dev)->cf_flags;
		struct dmac_channel_stat *chan = esc->sc_dmachan;
		const bus_dma_tag_t t = &cmmc68_bus_dma_tag;
		const bool single = datain ||
		    (flags & ESPF_OUT_SINGLE) != 0;
		size_t run;

		run = esp_run((vaddr_t)*addr, *dmasize);
		if (run > 0 && bus_dmamap_load(t, esc->sc_dmamap, *addr,
		    run, NULL, BUS_DMA_NOWAIT) == 0) {
			if (run < *dmasize)
				esc->sc_ev_short.ev_count++;
			*dmasize = run;
			esc->sc_loaded = true;
			esc->sc_bydma = true;
			esc->sc_chained = !dmac_one_block(chan,
			    esc->sc_dmamap);
			bus_dmamap_sync(t, esc->sc_dmamap, 0, run, datain ?
			    BUS_DMASYNC_PREREAD : BUS_DMASYNC_PREWRITE);
			/*
			 * Single address: the device is not addressed,
			 * it answers ACK.  Dual: the port at 0x21.
			 */
			dmac_set_dcr(chan, DMAC_DCR_XRM_BURST |
			    (single ? DMAC_DCR_OTYP_IA :
			    DMAC_DCR_OTYP_EASYNC) |
			    DMAC_DCR_OPS_8BIT | DMAC_DCR_PCL_STATUS);
			(void)dmac_prepare_xfer(chan, t, esc->sc_dmamap,
			    datain ? DMAC_OCR_DIR_DTM : DMAC_OCR_DIR_MTD,
			    DMAC_SCR_MAC_COUNT_UP | DMAC_SCR_DAC_NO_COUNT,
			    __UNVOLATILE(esc->sc_regs + ESP_CARD_DMA));
		}
	}
#endif
	esc->sc_dmasize = *dmasize;
	esc->sc_active = true;
	return 0;
}

/*
 * The chip driver has loaded the 53C90A's counter and given it the
 * command: move the data.
 */
static void
esp_dma_go(struct ncr53c9x_softc *sc)
{
	struct esp_softc *esc = (struct esp_softc *)sc;
	size_t moved = 0;

#if NDMAC > 0
	if (esc->sc_bydma) {
		struct dmac_channel_stat *chan = esc->sc_dmachan;

		/* the channel first: DREQ is a level, and may be up */
		dmac_start_xfer(chan->ch_softc, &chan->ch_xfer);
		esp_ctrl(esc, ESP_CTRL_DMAEN, 0);
		/*
		 * See that the DMA card answers: it takes the bus
		 * within a few clocks of DREQ.  If the request comes
		 * later (data in from a device that takes its time),
		 * esp_watch() looks again.
		 */
		if (esp_dma_stuck(esc))
			moved = esp_dma_nolink(esc);
		if (esc->sc_bydma) {
			esc->sc_ev_dma.ev_count++;
			callout_schedule(&esc->sc_watch, ESP_WATCH);
			return;
		}
		/* by the CPU after all */
	}
#endif
	esp_pio(esc, moved);
}

/*
 * The data of a transfer by the CPU, from byte "done" on (what the DMA
 * card moved before it stopped answering; 0 as a rule).  STATUS bit 7
 * is the 53C90A's interrupt (the transfer is over, however it ended)
 * and bit 6 its DREQ.
 */
/*
 * The two loops, each made twice: as they are, and with a look at the
 * clock every 256 bytes for the machine whose clock is the serial
 * card's timer (duart.c).  That interrupt is at this card's level and
 * 16 KB here are ten ticks.  The look costs a tenth of the rate, so
 * the machine with a PI/T does not pay it.
 */
static __inline size_t __attribute__((__always_inline__))
esp_pio_in(volatile uint8_t *stat, volatile uint8_t *port, uint8_t *p,
    size_t n, const bool clock)
{
	u_int wait = ESP_PIO_WAIT;
	uint8_t st;

	for (;;) {
		st = *stat;
		if (st & ESP_STAT_DREQ) {
			if (n == 0)
				break;	/* more than was asked for */
			*p++ = *port;
			n--;
			if (clock && (n & 0xFF) == 0)
				duart_clock_poll();
			wait = ESP_PIO_WAIT;
		} else if ((st & ESP_STAT_INT) || --wait == 0)
			break;
	}
	return n;
}

static __inline size_t __attribute__((__always_inline__))
esp_pio_out(volatile uint8_t *stat, volatile uint8_t *port, uint8_t *p,
    size_t n, const bool clock)
{
	u_int wait = ESP_PIO_WAIT;
	uint8_t st;

	for (;;) {
		st = *stat;
		if (st & ESP_STAT_INT)
			break;
		if (st & ESP_STAT_DREQ) {
			if (n == 0)
				break;
			*port = *p++;
			n--;
			if (clock && (n & 0xFF) == 0)
				duart_clock_poll();
			wait = ESP_PIO_WAIT;
		} else if (--wait == 0)
			break;
	}
	return n;
}

static void
esp_pio(struct esp_softc *esc, size_t done)
{
	volatile uint8_t * const stat = esc->sc_regs + ESP_CARD_STATUS;
	volatile uint8_t * const port = esc->sc_regs + ESP_CARD_DMA;
	uint8_t *p;
	size_t n;

	esc->sc_ev_pio.ev_count++;
	p = *esc->sc_dmaaddr + done;
	n = esc->sc_dmasize - done;
	if (esc->sc_datain)
		n = duart_is_clock ? esp_pio_in(stat, port, p, n, true) :
		    esp_pio_in(stat, port, p, n, false);
	else
		n = duart_is_clock ? esp_pio_out(stat, port, p, n, true) :
		    esp_pio_out(stat, port, p, n, false);
	esc->sc_piodone = esc->sc_dmasize - n;
}

/*
 * The 53C90A has interrupted during a transfer: account for it.  The
 * chip driver has read the chip's status into sc_espstat.
 */
static int
esp_dma_intr(struct ncr53c9x_softc *sc)
{
	struct esp_softc *esc = (struct esp_softc *)sc;
	size_t resid, trans;
	u_int dmaresid = 0, n;
	const bool bydma = esc->sc_bydma;

	if (!esc->sc_active)
		return 0;

	if (bydma) {
		/*
		 * Data in: bytes that are in the FIFO still go to
		 * memory first.  The DMA card has the bus while DREQ is
		 * up, so this loop does not turn often.
		 */
		if (esc->sc_datain) {
			for (n = 1000; n > 0 &&
			    (esc->sc_regs[ESP_CARD_STATUS] & ESP_STAT_DREQ) &&
			    dmac_xfer_active(&esc->sc_dmachan->ch_xfer); n--)
				continue;
		}
		dmaresid = esp_dma_halt(esc);
	}
	esc->sc_active = false;

	if (esc->sc_dmaerr) {
		/* a bus error in the DMA card's cycle: the FIFO is suspect */
		NCRCMD(sc, NCRCMD_FLUSH);
		return -1;
	}
	if (esc->sc_dmasize == 0)
		return 0;		/* a transfer of nothing */

	/*
	 * What the 53C90A did not move: its counter, and for data out
	 * what is in the FIFO still, which the target did not take.
	 */
	resid = 0;
	if (!esc->sc_datain) {
		resid = NCR_READ_REG(sc, NCR_FFLAG) & NCRFIFO_FF;
		if (resid != 0) {
			NCRCMD(sc, NCRCMD_FLUSH);
			delay(1);
		}
	}
	if ((sc->sc_espstat & NCRSTAT_TC) == 0) {
		resid += NCR_READ_REG(sc, NCR_TCL) |
		    (NCR_READ_REG(sc, NCR_TCM) << 8);
		if (resid == 0 && esc->sc_dmasize == 65536)
			resid = 65536;
	}
	trans = esc->sc_dmasize - resid;
	if (trans > esc->sc_dmasize) {	/* resid > dmasize */
		printf("%s: transfer of %zu bytes left %zu\n",
		    device_xname(sc->sc_dev), esc->sc_dmasize, resid);
		trans = esc->sc_dmasize;
	}
	/*
	 * Data in is what reached memory, and whoever put it there
	 * knows best.  (The DMA card's count is of its current block
	 * only: of use when there was one block, or it finished.)
	 */
	if (esc->sc_datain && (!bydma || !esc->sc_chained ||
	    dmaresid == 0)) {
		size_t moved = bydma ? esc->sc_dmasize - dmaresid :
		    esc->sc_piodone;

		if (moved < trans)
			trans = moved;
	}

	*esc->sc_dmaaddr += trans;
	*esc->sc_dmalen -= trans;
	return 0;
}

static void
esp_dma_stop(struct ncr53c9x_softc *sc)
{
	struct esp_softc *esc = (struct esp_softc *)sc;

	(void)esp_dma_halt(esc);
	esc->sc_active = false;
}

static int
esp_dma_isactive(struct ncr53c9x_softc *sc)
{
	struct esp_softc *esc = (struct esp_softc *)sc;

	return esc->sc_active;
}

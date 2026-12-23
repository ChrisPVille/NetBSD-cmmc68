/*	$NetBSD$	*/

/*
 * le: the Ethernet card (Am7990 LANCE, Am7992B, Am79C98, 10BASE-T).
 * The card is described in docs/ETHERNET.md of the hardware repository.
 *
 * This is the front end only; the driver is the machine-independent
 * one in sys/dev/ic (lance.c, am7990.c), as on the other m68k ports.
 *
 * What is particular about this card:
 *
 *  - The LANCE is not a master of the system bus.  It has 64 KB of
 *    memory of its own, and the CPU sees the first 56 KB of that
 *    through the card's window, like the Amiga and Atari cards.  The
 *    initialization block, the rings and all buffers are there, and
 *    the addresses the LANCE is given are offsets into the window
 *    (sc_addr is 0, CSR2 is always 0).  A frame is copied once,
 *    between the window and an mbuf.
 *
 *  - 56 KB is not one of the sizes lance_config() knows, and the ring
 *    lengths must be powers of two.  We ask for the 64 KB layout (32
 *    receive buffers, 8 transmit buffers) and then use 4 of the
 *    transmit buffers only: what is left ends at offset 0xd6d0, below
 *    the registers at 0xe000.  See le_attach().
 *
 *  - The card has no address PROM.  Until the machine has somewhere to
 *    keep a station address, it is the locally administered
 *    02:43:4d:4d:43:01 that the monitor's network boot uses too, plus
 *    the unit number; "ifconfig le0 link <address> active" changes it.
 *
 *  - There can be two cards, 64 KB apart (jumper J3); the first that
 *    answers is le0.  Each has its own vector, LE_VEC + unit.
 *
 *  - The card's own registers: CTRL holds the LANCE in reset until RUN
 *    is set and has the gate (INTEN) between the LANCE's interrupt
 *    pin and the backplane; STATUS has the link state from the
 *    twisted pair transceiver; VECTOR is the interrupt vector, which
 *    a reset does not clear.
 *
 *  - Frames can be copied by the DMA card instead of the CPU: the
 *    window is memory to any bus master, and the MC68450 moves a word
 *    between it and main memory in two bus cycles.  See le_copy().
 *    This needs no cable: the card's DMA port (REQ) is not used.
 *
 * Kernel configuration flags: 0x02 do not use the DMA card; 0x30 the
 * channel of the DMA card to use (0 to 3).
 *
 * The card can interrupt at level 2 to 5 (jumper, 4 as built).  The
 * driver does not care: interrupts are dispatched by vector, and
 * IPL_NET masks up to level 5 here.
 */

#include <sys/cdefs.h>
__KERNEL_RCSID(0, "$NetBSD$");

#include <sys/param.h>
#include <sys/systm.h>
#include <sys/device.h>
#include <sys/mbuf.h>
#include <sys/socket.h>
#include <sys/syslog.h>
#include <sys/evcnt.h>

#include <uvm/uvm_extern.h>

#include <net/if.h>
#include <net/if_ether.h>
#include <net/if_media.h>

#include <machine/autoconf.h>
#include <machine/cpu.h>
#include <machine/dmacvar.h>
#include <machine/intr.h>
#include <machine/lereg.h>
#include <machine/vectors.h>

#include <dev/ic/lancereg.h>
#include <dev/ic/lancevar.h>
#include <dev/ic/am7990reg.h>
#include <dev/ic/am7990var.h>

#include "ioconf.h"

struct le_softc {
	struct am7990_softc sc_am7990;	/* must be first */
	volatile uint8_t *sc_base;	/* the card's window */
	bool sc_nolink;			/* "no link" has been said */
	struct dmac_channel_stat *sc_dma;	/* NULL: the CPU copies */
	paddr_t sc_pa;			/* the window, as the DMA card sees it */
	struct evcnt sc_ev_dma;		/* blocks copied by the DMA card */
	struct evcnt sc_ev_cpu;		/* pieces copied by the CPU */
};

#define	LEF_NODMA	0x02
#define	LEF_DMACHAN(f)	(((f) >> 4) & 3)

/*
 * Copies by the DMA card.  A block costs a dozen register accesses
 * and a look into the page table before it starts, so short pieces
 * are left to the CPU.  And nothing else gets the bus while a block
 * moves, not even an interrupt handler: a serial port at 38400 bit/s
 * has a character every 260 us and room for three, so a block is at
 * most 512 bytes (0.4 ms at 12 clocks a word), not a whole frame.
 */
#define	LE_DMA_MIN	128
#define	LE_DMA_BLOCK	512

static int	le_match(device_t, cfdata_t, void *);
static void	le_attach(device_t, device_t, void *);

CFATTACH_DECL_NEW(le, sizeof(struct le_softc),
    le_match, le_attach, NULL, NULL);

static uint16_t	le_rdcsr(struct lance_softc *, uint16_t);
static void	le_wrcsr(struct lance_softc *, uint16_t, uint16_t);
static void	le_hwreset(struct lance_softc *);
static void	le_nocarrier(struct lance_softc *);
static void	le_mediastatus(struct lance_softc *, struct ifmediareq *);

static bool	le_dmatest(struct le_softc *);
static void	le_copytobuf(struct lance_softc *, void *, int, int);
static void	le_copyfrombuf(struct lance_softc *, void *, int, int);

/* The channels of the DMA card that this driver has taken */
static struct dmac_channel_stat *le_dmachan[4];

static const int le_media[] = { IFM_ETHER | IFM_10_T };

static const uint8_t le_default_enaddr[ETHER_ADDR_LEN] = {
	0x02, 0x43, 0x4d, 0x4d, 0x43, 0x01
};

#define	LE_RDP(b)	(*(volatile uint16_t *)((b) + LE_CARD_RDP))
#define	LE_RAP(b)	(*(volatile uint16_t *)((b) + LE_CARD_RAP))

static inline uint8_t *
le_mem(struct le_softc *lesc)
{
	return __UNVOLATILE(lesc->sc_base);
}

static inline struct le_softc *
le_softc(struct lance_softc *sc)
{
	return (struct le_softc *)sc;
}

static uint16_t
le_rdcsr(struct lance_softc *sc, uint16_t port)
{
	volatile uint8_t *b = le_softc(sc)->sc_base;

	LE_RAP(b) = port;
	return LE_RDP(b);
}

static void
le_wrcsr(struct lance_softc *sc, uint16_t port, uint16_t val)
{
	volatile uint8_t *b = le_softc(sc)->sc_base;

	LE_RAP(b) = port;
	LE_RDP(b) = val;
}

/*
 * Copy between kernel memory and the packet memory, by the DMA card
 * where that is possible: both ends at even addresses (an mbuf's data
 * is, after the 14-byte Ethernet header has been taken off a buffer
 * that started 2 bytes into a word, and so is what TCP sends), a piece
 * that is within one page (kernel memory is not contiguous beyond
 * that; an mbuf or a cluster never crosses a page) and long enough.
 * The CPU does the rest: odd ends, short pieces, the last odd byte.
 */
static void
le_copy(struct le_softc *lesc, uint8_t *kva, int boff, int len, bool tocard)
{
	uint8_t *card = le_mem(lesc) + boff;
	paddr_t pa, cardpa = lesc->sc_pa + boff;
	int n;

	while (len > 0) {
		n = MIN(len, LE_DMA_BLOCK);
		n = MIN(n, PAGE_SIZE - ((vaddr_t)kva & PAGE_MASK));
		if (lesc->sc_dma != NULL && n >= LE_DMA_MIN &&
		    (((vaddr_t)kva | (vaddr_t)card) & 1) == 0 &&
		    pmap_extract(pmap_kernel(), (vaddr_t)kva, &pa)) {
			n &= ~1;
			if (dmac_copy(lesc->sc_dma, tocard ? pa : cardpa,
			    tocard ? cardpa : pa, n) == 0) {
				lesc->sc_ev_dma.ev_count++;
				goto next;
			}
			/* It has never happened: do without from now on. */
			printf("%s: DMA copy failed (CER %#x), "
			    "the CPU copies from now on\n",
			    device_xname(lesc->sc_am7990.lsc.sc_dev),
			    lesc->sc_dma->ch_cer);
			lesc->sc_dma = NULL;
		}
		if (tocard)
			memcpy(card, kva, n);
		else
			memcpy(kva, card, n);
		lesc->sc_ev_cpu.ev_count++;
 next:
		kva += n;
		card += n;
		cardpa += n;
		len -= n;
	}
}

static void
le_copytobuf(struct lance_softc *sc, void *from, int boff, int len)
{
	le_copy(le_softc(sc), from, boff, len, true);
}

static void
le_copyfrombuf(struct lance_softc *sc, void *to, int boff, int len)
{
	le_copy(le_softc(sc), to, boff, len, false);
}

/*
 * lance_init() calls this after it has stopped the LANCE and before
 * it writes CSR3.  A LANCE that is held in reset ignores all of that,
 * so make sure it runs, and that the vector register still has our
 * vector.  The interrupt gate stays open: the LANCE's own INEA bit is
 * in series with it.
 */
static void
le_hwreset(struct lance_softc *sc)
{
	volatile uint8_t *b = le_softc(sc)->sc_base;

	b[LE_CARD_VECTOR] = LE_VEC + device_unit(sc->sc_dev);
	if ((b[LE_CARD_STATUS] & LE_CTRL_RUN) == 0) {
		b[LE_CARD_CTRL] = LE_CTRL_RUN;
		delay(100);
		le_wrcsr(sc, LE_CSR0, LE_C0_STOP);
	}
	b[LE_CARD_CTRL] = LE_CTRL_RUN | LE_CTRL_INTEN;
}

static bool
le_link(struct le_softc *lesc)
{
	return (lesc->sc_base[LE_CARD_STATUS] & LE_STAT_NOLINK) == 0;
}

/*
 * The LANCE saw no carrier while it transmitted.  With a twisted pair
 * transceiver that means there is no link (the transceiver does not
 * loop the frame back then), and it happens for every frame as long
 * as the cable is out: say so once.
 */
static void
le_nocarrier(struct lance_softc *sc)
{
	struct le_softc *lesc = le_softc(sc);

	if (le_link(lesc)) {
		lesc->sc_nolink = false;
		log(LOG_ERR, "%s: lost carrier\n", device_xname(sc->sc_dev));
	} else if (!lesc->sc_nolink) {
		lesc->sc_nolink = true;
		log(LOG_ERR, "%s: no link\n", device_xname(sc->sc_dev));
	}
}

static void
le_mediastatus(struct lance_softc *sc, struct ifmediareq *ifmr)
{
	struct le_softc *lesc = le_softc(sc);

	ifmr->ifm_active = IFM_ETHER | IFM_10_T;
	ifmr->ifm_status = IFM_AVALID;
	if (le_link(lesc)) {
		ifmr->ifm_status |= IFM_ACTIVE;
		lesc->sc_nolink = false;
	}
}

/*
 * mainbus has seen that something answers at the STATUS register.
 * The card is there if CTRL reads back in STATUS (whose bit 7 is
 * always 0) and the vector register keeps what it is given.  This
 * leaves the LANCE in reset and the card's interrupt off.
 */
static int
le_match(device_t parent, cfdata_t cf, void *aux)
{
	struct mainbus_attach_args *ma = aux;
	volatile uint8_t *b = (volatile uint8_t *)ma->ma_pa;
	static const uint8_t pat[] = { LE_CTRL_PHYOFF, LE_CTRL_DMAEN, 0 };
	u_int i;

	for (i = 0; i < __arraycount(pat); i++) {
		b[LE_CARD_CTRL] = pat[i];
		if ((b[LE_CARD_STATUS] & (LE_STAT_CTRL | LE_STAT_ZERO)) !=
		    pat[i])
			return 0;
	}
	b[LE_CARD_VECTOR] = 0x5a;
	if (b[LE_CARD_VECTOR] != 0x5a)
		return 0;
	b[LE_CARD_VECTOR] = 0xa5;
	if (b[LE_CARD_VECTOR] != 0xa5)
		return 0;
	return 1;
}

/*
 * A word of the packet memory must read back, at both ends of what
 * the driver uses, and the LANCE must answer: after a reset its CSR0
 * is STOP and nothing else.
 */
static const char *
le_selftest(struct le_softc *lesc)
{
	struct lance_softc *sc = &lesc->sc_am7990.lsc;
	volatile uint16_t *m = (volatile uint16_t *)lesc->sc_base;
	static const u_int where[] = { 0, LE_CARD_MEMSIZE / 2 - 1 };
	u_int i;

	for (i = 0; i < __arraycount(where); i++) {
		m[where[i]] = 0x55aa;
		m[where[i] ^ 1] = 0xaa55;
		if (m[where[i]] != 0x55aa || m[where[i] ^ 1] != 0xaa55)
			return "packet memory";
	}

	lesc->sc_base[LE_CARD_CTRL] = 0;
	delay(100);
	lesc->sc_base[LE_CARD_CTRL] = LE_CTRL_RUN;
	delay(100);
	if (le_rdcsr(sc, LE_CSR0) != LE_C0_STOP)
		return "LANCE";
	/* CSR1 can be written while the LANCE is stopped. */
	le_wrcsr(sc, LE_CSR1, 0x5aa4);
	if (le_rdcsr(sc, LE_CSR1) != 0x5aa4)
		return "LANCE";
	le_wrcsr(sc, LE_CSR1, 0);
	return NULL;
}

/*
 * Have the DMA card copy a pattern into the packet memory and back
 * out, before a frame depends on it.  The last transmit buffer is
 * free for this: nothing has been sent yet.
 */
static bool
le_dmatest(struct le_softc *lesc)
{
	struct lance_softc *sc = &lesc->sc_am7990.lsc;
	const int boff = sc->sc_tbufaddr[LE_NTBUF - 1];
	static uint8_t buf[2 * LE_DMA_MIN] __aligned(2);
	bool ok = false;
	int i;

	for (i = 0; i < LE_DMA_MIN; i++)
		buf[i] = 0x3c ^ (i * 5);
	memset(buf + LE_DMA_MIN, 0, LE_DMA_MIN);
	memset(le_mem(lesc) + boff, 0, LE_DMA_MIN);
	le_copy(lesc, buf, boff, LE_DMA_MIN, true);
	if (lesc->sc_dma != NULL &&
	    memcmp(buf, le_mem(lesc) + boff, LE_DMA_MIN) == 0) {
		le_copy(lesc, buf + LE_DMA_MIN, boff, LE_DMA_MIN, false);
		ok = lesc->sc_dma != NULL &&
		    memcmp(buf, buf + LE_DMA_MIN, LE_DMA_MIN) == 0 &&
		    lesc->sc_ev_dma.ev_count == 2;
	}
	lesc->sc_ev_dma.ev_count = lesc->sc_ev_cpu.ev_count = 0;
	return ok;
}

/*
 * When all cards have attached: take the DMA channel, if there is a
 * DMA card and it can do what we want of it.
 */
static void
le_dma_attach(device_t self)
{
	struct le_softc *lesc = device_private(self);
	const int flags = device_cfdata(self)->cf_flags;
	int s;

	if ((flags & LEF_NODMA) != 0)
		return;
	/*
	 * A copy is over before le_copy() returns, and all of them are
	 * made at IPL_NET: the cards can share a channel.
	 */
	s = splnet();
	if (le_dmachan[LEF_DMACHAN(flags)] == NULL)
		le_dmachan[LEF_DMACHAN(flags)] =
		    dmac_alloc_copy_channel(LEF_DMACHAN(flags), "le");
	lesc->sc_dma = le_dmachan[LEF_DMACHAN(flags)];
	if (lesc->sc_dma != NULL && !le_dmatest(lesc)) {
		aprint_error_dev(self, "the DMA card does not copy "
		    "to and from the packet memory, not used\n");
		lesc->sc_dma = NULL;
	}
	splx(s);
	if (lesc->sc_dma != NULL)
		aprint_normal_dev(self, "frames copied by dmac0 channel %d\n",
		    LEF_DMACHAN(flags));
}

static void
le_attach(device_t parent, device_t self, void *aux)
{
	struct le_softc *lesc = device_private(self);
	struct lance_softc *sc = &lesc->sc_am7990.lsc;
	struct mainbus_attach_args *ma = aux;
	extern char intrhand_autovec[];
	const char *bad;

	sc->sc_dev = self;
	lesc->sc_base = (volatile uint8_t *)ma->ma_pa;

	if ((bad = le_selftest(lesc)) != NULL) {
		aprint_normal(": Am7990 Ethernet\n");
		aprint_error_dev(self, "%s does not answer, not used\n", bad);
		lesc->sc_base[LE_CARD_CTRL] = 0;
		return;
	}

	sc->sc_mem = __UNVOLATILE(lesc->sc_base);
	sc->sc_addr = 0;
	sc->sc_memsize = 65536;		/* 32 + 8 buffers, see below */
	/* 68000 byte order in the buffers; ALE and the BM pins as wired */
	sc->sc_conf3 = LE_C3_BSWP;

	memcpy(sc->sc_enaddr, le_default_enaddr, ETHER_ADDR_LEN);
	sc->sc_enaddr[ETHER_ADDR_LEN - 1] += device_unit(self);

	sc->sc_copytodesc = lance_copytobuf_contig;
	sc->sc_copyfromdesc = lance_copyfrombuf_contig;
	sc->sc_copytobuf = le_copytobuf;
	sc->sc_copyfrombuf = le_copyfrombuf;
	sc->sc_zerobuf = lance_zerobuf_contig;

	sc->sc_rdcsr = le_rdcsr;
	sc->sc_wrcsr = le_wrcsr;
	sc->sc_hwreset = le_hwreset;
	sc->sc_hwinit = NULL;
	sc->sc_nocarrier = le_nocarrier;
	sc->sc_mediastatus = le_mediastatus;
	sc->sc_supmedia = le_media;
	sc->sc_nsupmedia = __arraycount(le_media);
	sc->sc_defaultmedia = le_media[0];

	if (device_unit(self) >= LE_NUNITS) {
		aprint_normal(": no interrupt vector for it\n");
		return;
	}
	vec_set_entry(LE_VEC + device_unit(self), intrhand_autovec);
	lesc->sc_base[LE_CARD_VECTOR] = LE_VEC + device_unit(self);

	aprint_normal(": Am7990 Ethernet, 10BASE-T");
	am7990_config(&lesc->sc_am7990);

	/*
	 * am7990_config() has laid out the initialization block, 32
	 * receive and 8 transmit descriptors, 32 receive buffers and
	 * then the transmit buffers.  The last four transmit buffers
	 * would be behind the card's registers: a ring of four it is.
	 */
	sc->sc_ntbuf = LE_NTBUF;
	KASSERT(sc->sc_tbufaddr[LE_NTBUF - 1] + LEBLEN <= LE_CARD_MEMSIZE);
	aprint_normal_dev(self, "%d transmit buffers used, link %s\n",
	    sc->sc_ntbuf, le_link(lesc) ? "up" : "down");

	lesc->sc_pa = ma->ma_pa;
	evcnt_attach_dynamic(&lesc->sc_ev_dma, EVCNT_TYPE_MISC, NULL,
	    device_xname(self), "blocks copied by DMA");
	evcnt_attach_dynamic(&lesc->sc_ev_cpu, EVCNT_TYPE_MISC, NULL,
	    device_xname(self), "pieces copied by the CPU");
	/* the DMA card may attach after us */
	config_defer(self, le_dma_attach);

	lesc->sc_base[LE_CARD_CTRL] = LE_CTRL_RUN | LE_CTRL_INTEN;
	mainbus_note(self);
}

/*
 * Interrupt, from intr_dispatch() by vector.
 */
void
le_intr(int unit)
{
	struct le_softc *lesc = device_lookup_private(&le_cd, unit);

	if (lesc != NULL && lesc->sc_am7990.lsc.sc_rbufaddr != NULL)
		(void)am7990_intr(&lesc->sc_am7990.lsc);
}

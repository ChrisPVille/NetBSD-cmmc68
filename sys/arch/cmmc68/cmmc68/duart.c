/*	$NetBSD$	*/

/*
 * MC68681 DUART (Dual Universal Asynchronous Receiver/Transmitter)
 * driver for CMMC68.
 *
 * Two independent serial channels per chip with tty integration; one
 * chip per serial card.
 * Interrupt-driven RX with ring buffer (hard intr fills,
 * soft intr drains to line discipline).
 *
 * Based on sgimips scn.c patterns.
 */

#include <sys/param.h>
#include <sys/systm.h>
#include <sys/device.h>
#include <sys/kernel.h>
#include <sys/conf.h>
#include <sys/fcntl.h>
#include <sys/tty.h>
#include <sys/proc.h>
#include <sys/uio.h>
#include <sys/poll.h>
#include <sys/kauth.h>
#include <sys/timetc.h>

#include <m68k/m68k.h>
#include <machine/autoconf.h>
#include <machine/cpu.h>
#include <machine/vectors.h>
#include <machine/duartreg.h>

/*
 * Per-channel state
 */
struct duart_chan {
	struct tty *tty;
	volatile uint8_t *regs;		/* this channel's MR/SR/CR/data */
	uint8_t tx_int;			/* IMR bit for TX */
	uint8_t rx_int;			/* IMR bit for RX */
	uint8_t op_rts;			/* output port bit: RTS */
	uint8_t ip_cts;			/* input port bit: CTS */
	uint8_t rts;			/* RTS is asserted */
	uint8_t mr1, mr2, csr;		/* what the chip has now */
	uint8_t brgsets;		/* rate generator sets this
					   channel's speed is in; 0: closed */
	bool console;			/* the kernel console's channel */
	/* RX ring buffer: filled in hard intr, drained in soft intr */
	uint16_t rbuf[DUART_RING_SIZE];	/* (status << 8) | data */
	volatile u_int rbget;
	volatile u_int rbput;
	/*
	 * Output: the piece of the tty's output queue that is going
	 * out.  The interrupt sends from it and nothing else; the queue
	 * and the line discipline are touched once per piece and not
	 * once per character.
	 */
	struct duart_fasttx *tx;	/* next character, how many left */
};

/*
 * What the interrupt needs to send the next character, one per unit.
 * duart_fastintr0 to 3 in locore.s do just that when nothing else is
 * pending on the chip, and know this layout; everything else goes on
 * to duart_intr().
 */
struct duart_fasttx {
	const uint8_t *tba;		/* next character */
	u_int tbc;			/* characters left */
};
struct duart_fast {
	volatile uint8_t *regs;		/*  0: the chip */
	uint8_t imr;			/*  4: shadow of IMR */
	uint8_t pad[3];
	struct duart_fasttx ch[2];	/*  8: channel A, 16: channel B */
};
struct duart_fast duart_fast[DUART_NUNITS];
__CTASSERT(sizeof(struct duart_fast) == 24);
__CTASSERT(offsetof(struct duart_fast, ch[1].tbc) == 20);

/*
 * Softc: one per MC68681, two channels each.  The tty minor number is
 * unit * 2 + channel, so duart0 has ttyd0 and ttyd1 and a second card
 * has ttyd2 and ttyd3.
 */
struct duart_softc {
	device_t sc_dev;
	volatile uint8_t *sc_regs;
	struct duart_chan sc_chan[2];
	struct duart_fast *sc_fast;
#define	sc_imr	sc_fast->imr		/* shadow of IMR */
	uint8_t sc_acr;			/* shadow of ACR */
	void *sc_si;			/* softint cookie */
};

#define	DUART_UNIT(dev)	(minor(dev) >> 1)
#define	DUART_CHAN(dev)	(minor(dev) & 1)

/* The softcs by unit, for the interrupt: no lock, no lookup */
static struct duart_softc *duart_scs[DUART_NUNITS];

static int duart_match(device_t, cfdata_t, void *);
static void duart_attach(device_t, device_t, void *);
static void duart_soft(void *);
struct duart_chan;
static void duart_release_speed(struct duart_chan *);
void duart_intr(int, struct clockframe *);
int duart_clock_start(void);
void duart_clock_poll(void);

CFATTACH_DECL_NEW(duart, sizeof(struct duart_softc),
    duart_match, duart_attach, NULL, NULL);

extern struct cfdriver duart_cd;

/*
 * cdevsw functions
 */
dev_type_open(duartopen);
dev_type_close(duartclose);
dev_type_read(duartread);
dev_type_write(duartwrite);
dev_type_ioctl(duartioctl);
dev_type_stop(duartstop);
dev_type_tty(duarttty);
dev_type_poll(duartpoll);

const struct cdevsw duart_cdevsw = {
	.d_open = duartopen,
	.d_close = duartclose,
	.d_read = duartread,
	.d_write = duartwrite,
	.d_ioctl = duartioctl,
	.d_stop = duartstop,
	.d_tty = duarttty,
	.d_poll = duartpoll,
	.d_mmap = nommap,
	.d_kqfilter = ttykqfilter,
	.d_discard = nodiscard,
	.d_flag = D_TTY
};

static void duartstart(struct tty *);
static int duartparam(struct tty *, struct termios *);

/* Channel register offsets from the channel's base */
#define CH_MR	0x01	/* Mode Register (MR1/MR2 auto-pointer) */
#define CH_SR	0x03	/* Status Register (read) */
#define CH_CSR	0x03	/* Clock Select Register (write) */
#define CH_CR	0x05	/* Command Register (write) */
#define CH_RHR	0x07	/* RX Holding Register (read) */
#define CH_THR	0x07	/* TX Holding Register (write) */

/*
 * Speeds of the chip's rate generator with the 3.6864 MHz crystal.
 * ACR[7] selects one of two sets for both channels together, so two
 * channels of one chip can only run speeds that share a set: 38400
 * and 19200 exclude each other.
 */
static const struct {
	int speed;
	uint8_t csr;		/* code, the same for RX and TX */
	uint8_t sets;		/* 1: set 1 (ACR[7]=0), 2: set 2 */
} duart_speeds[] = {
	{ 38400, 0xCC, 1 },
	{ 19200, 0xCC, 2 },
	{ 9600, 0xBB, 3 },
	{ 4800, 0x99, 3 },
	{ 2400, 0x88, 3 },
	{ 1200, 0x66, 3 },
	{ 600, 0x55, 3 },
	{ 300, 0x44, 3 },
	{ 110, 0x11, 3 },
};
/* the set DUART_BAUD_ACR selects, which has the console's speed */
#define	DUART_CONS_BRGSET	((DUART_BAUD_ACR & ACR_BRG_SET2) ? 2 : 1)

/*
 * Program the chip and initialise the softc: 8N1 at DUART_CONS_BAUD on
 * both channels, the interrupt vector, all interrupts masked.  Unit 0
 * channel A is the polled kernel console and is already running, so it
 * is not reset (duart_cnputc spins on TxRDY, and a TX reset clears
 * TxRDY until TX is enabled again); the other channels are reset and
 * stay disabled until they are opened.
 */
static void
duart_setup(struct duart_softc *sc, int unit)
{
	volatile uint8_t *du = sc->sc_regs;
	volatile uint8_t *ch;
	extern char duart_fastintr0[], duart_fastintr1[];
	extern char duart_fastintr2[], duart_fastintr3[];
	static char * const fastintr[DUART_NUNITS] = {
		duart_fastintr0, duart_fastintr1,
		duart_fastintr2, duart_fastintr3
	};
	int i;

	sc->sc_fast = &duart_fast[unit];
	sc->sc_fast->regs = du;
	du[DU_IMR] = 0;
	sc->sc_imr = 0;
	sc->sc_acr = DUART_BAUD_ACR;
	du[DU_ACR] = sc->sc_acr;
	du[DU_OPCR] = 0;		/* OP0-OP7 are plain outputs */
	du[DU_ROPBC] = 0xff;		/* all high: RTS negated */

	for (i = 0; i < 2; i++) {
		struct duart_chan *dc = &sc->sc_chan[i];

		dc->regs = ch = du + (i ? 0x10 : 0x00);
		dc->tx = &sc->sc_fast->ch[i];
		dc->rbget = dc->rbput = 0;
		dc->tx_int = (i == 0) ? INT_TXA : INT_TXB;
		dc->rx_int = (i == 0) ? INT_RXA : INT_RXB;
		dc->op_rts = (i == 0) ? 0x01 : 0x02;	/* OP0, OP1 */
		dc->ip_cts = (i == 0) ? 0x01 : 0x02;	/* IP0, IP1 */
		dc->mr1 = MR1_CS8 | MR1_PNONE;
		dc->mr2 = MR2_STOP1;
		dc->csr = DUART_BAUD_CSR;
		dc->console = (unit == 0 && i == 0);
		duart_release_speed(dc);

		if (!dc->console) {
			ch[CH_CR] = CR_RST_RX;
			ch[CH_CR] = CR_RST_TX;
			ch[CH_CR] = CR_RST_ERR;
		}
		ch[CH_CR] = CR_RST_MR;		/* point to MR1 */
		ch[CH_MR] = dc->mr1;
		ch[CH_MR] = dc->mr2;
		ch[CH_CSR] = dc->csr;
	}

	/* Each chip answers the interrupt acknowledge with its own vector */
	du[DU_IVR] = DUART_VEC + unit;
	vec_set_entry(DUART_VEC + unit, fastintr[unit]);

	sc->sc_si = softint_establish(SOFTINT_SERIAL, duart_soft, sc);
	if (sc->sc_si != NULL)
		duart_scs[unit] = sc;
}

/* ------------------------------------------------------------------ */

/*
 * The first card is where the bootloader and the console expect it.
 * At the other addresses the card's jumpers can select, make sure that
 * what answers is a DUART: its interrupt vector register reads back
 * what was written.
 */
static int
duart_match(device_t parent, cfdata_t cf, void *aux)
{
	struct mainbus_attach_args *ma = aux;
	volatile uint8_t *du = (volatile uint8_t *)ma->ma_pa;

	if (ma->ma_pa == CMMC68_DUART_PA)
		return 1;
	du[DU_IVR] = 0x55;
	if (du[DU_IVR] != 0x55)
		return 0;
	du[DU_IVR] = 0xaa;
	return du[DU_IVR] == 0xaa;
}

static void
duart_attach(device_t parent, device_t self, void *aux)
{
	struct mainbus_attach_args *ma = aux;
	struct duart_softc *sc = device_private(self);
	int unit = device_unit(self);

	sc->sc_dev = self;
	sc->sc_regs = (volatile uint8_t *)ma->ma_pa;
	if (unit >= DUART_NUNITS) {
		aprint_normal(": no interrupt vector for this unit\n");
		return;
	}
	duart_setup(sc, unit);
	aprint_normal(": MC68681 DUART, ttyd%d and ttyd%d\n",
	    unit * 2, unit * 2 + 1);
	mainbus_note(self);
}

/* ------------------------------------------------------------------ */

/*
 * The system clock from duart0's counter/timer, for a machine without
 * the PI/T card: cpu_initclocks() calls this when no PI/T attached.
 *
 * The timecounter with it counts ticks, so the time of day moves in
 * steps of one tick (20 ms at 50 Hz).  The chip's counter cannot do
 * better: it runs down twice in a tick, once for each half of the
 * square wave, and nothing readable says which half it is in.  A tick
 * that is lost (the interrupt held off for more than a tick) is lost
 * to the time of day as well.  The PI/T has neither limit.
 */
static volatile u_int duart_ticks;
static volatile uint8_t *duart_clock_regs;	/* NULL: the PI/T is the clock */
int duart_is_clock;			/* the same, for esp.c */

static u_int
duart_get_timecount(struct timecounter *tc)
{
	return duart_ticks;
}

static struct timecounter duart_timecounter = {
	.tc_get_timecount = duart_get_timecount,
	.tc_counter_mask = ~0u,
	.tc_name = "duart",
	.tc_quality = 10,
};

/*
 * For code that keeps the card's interrupt level off for longer than a
 * tick (the SCSI driver moving data by the CPU: 16 KB is ten ticks):
 * called every so often from there, it takes the tick that has come
 * due, for the time of day only.  hardclock() does not hear of it, so
 * time-outs and the scheduler's clock stand still that long; the time
 * of day does not.  With the PI/T as the clock this does nothing, its
 * interrupt is a level higher.
 */
void
duart_clock_poll(void)
{
	volatile uint8_t *du = duart_clock_regs;

	if (du != NULL && (du[DU_ISR] & INT_CT) != 0) {
		(void)du[DU_CT_STOP];
		duart_ticks++;
	}
}

int
duart_clock_start(void)
{
	struct duart_softc *sc = device_lookup_private(&duart_cd, 0);
	const u_int preload = DUART_CT_PRELOAD(hz);
	volatile uint8_t *du;
	int s;

	if (sc == NULL || sc->sc_si == NULL)
		return 0;
	if (preload == 0 || preload > 0xFFFF ||
	    preload * 2 * hz != DUART_CT_HZ)
		panic("duart0: no counter/timer preload for %d Hz", hz);
	du = sc->sc_regs;

	s = splhigh();
	sc->sc_acr = (sc->sc_acr & ~ACR_CT_MASK) | ACR_CT_TIMER_16;
	du[DU_ACR] = sc->sc_acr;
	du[DU_CTUR] = preload >> 8;
	du[DU_CTLR] = preload & 0xFF;
	(void)du[DU_CT_START];		/* a new wave from the preload */
	(void)du[DU_CT_STOP];		/* and no request left over */
	sc->sc_imr |= INT_CT;
	du[DU_IMR] = sc->sc_imr;
	duart_clock_regs = du;
	duart_is_clock = 1;
	splx(s);

	duart_timecounter.tc_frequency = hz;
	tc_init(&duart_timecounter);
	return 1;
}

static inline struct duart_softc *
duart_getsc(dev_t dev)
{
	u_int unit = DUART_UNIT(dev);

	return unit < DUART_NUNITS ? duart_scs[unit] : NULL;
}

static inline struct duart_chan *
duart_getchan(dev_t dev)
{
	struct duart_softc *sc = duart_getsc(dev);

	return sc == NULL ? NULL : &sc->sc_chan[DUART_CHAN(dev)];
}

/*
 * A closed channel does not hold the card to a set of speeds, except
 * the console's: kernel messages go out at the console speed whether
 * anything has the line open or not.
 */
static void
duart_release_speed(struct duart_chan *dc)
{
	dc->brgsets = dc->console ? DUART_CONS_BRGSET : 0;
}

/* RTS: the output port pins are the complement of the register bits. */
static void
duart_rts(struct duart_softc *sc, struct duart_chan *dc, int on)
{
	sc->sc_regs[on ? DU_SOPBC : DU_ROPBC] = dc->op_rts;
	dc->rts = on;
}

int
duartopen(dev_t dev, int flags, int mode, struct lwp *l)
{
	struct duart_softc *sc = duart_getsc(dev);
	struct duart_chan *dc = duart_getchan(dev);
	volatile uint8_t *du;
	struct tty *tp;
	int error;

	if (dc == NULL)
		return ENXIO;
	du = sc->sc_regs;

	tp = dc->tty;
	if (tp == NULL) {
		tp = tty_alloc();
		dc->tty = tp;
		tty_attach(tp);
	}

	tp->t_oproc = duartstart;
	tp->t_param = duartparam;
	tp->t_dev = dev;

	if (kauth_authorize_device_tty(l->l_cred, KAUTH_DEVICE_TTY_OPEN, tp))
		return EBUSY;

	ttylock(tp);
	if ((tp->t_state & TS_ISOPEN) == 0 && tp->t_wopen == 0) {
		ttychars(tp);
		tp->t_iflag = TTYDEF_IFLAG;
		tp->t_oflag = TTYDEF_OFLAG;
		tp->t_cflag = CS8 | CREAD | CLOCAL | HUPCL;
		tp->t_lflag = TTYDEF_LFLAG;
		tp->t_ispeed = tp->t_ospeed = DUART_CONS_BAUD;
		tp->t_winsize.ws_row = 24;
		tp->t_winsize.ws_col = 80;

		duartparam(tp, &tp->t_termios);
		ttsetwater(tp);

		/* Enable TX and RX on this channel, assert RTS */
		dc->regs[CH_CR] = CR_ENA_TX | CR_ENA_RX;
		duart_rts(sc, dc, 1);

		/* Enable RX interrupt */
		sc->sc_imr |= dc->rx_int;
		du[DU_IMR] = sc->sc_imr;

		/*
		 * The card has no carrier detect or DTR lines, only RTS
		 * and CTS: carrier is always on.
		 */
		tp->t_state |= TS_CARR_ON;
	}
	ttyunlock(tp);

	error = ttyopen(tp, 0, flags & O_NONBLOCK);
	if (error)
		return error;

	error = (*tp->t_linesw->l_open)(dev, tp);
	if (error) {
		if ((tp->t_state & TS_ISOPEN) == 0 && tp->t_wopen == 0) {
			/* Disable RX interrupt if nobody else has it open */
			sc->sc_imr &= ~dc->rx_int;
			du[DU_IMR] = sc->sc_imr;
			duart_release_speed(dc);
		}
		return error;
	}

	return 0;
}

int
duartclose(dev_t dev, int flags, int mode, struct lwp *l)
{
	struct duart_softc *sc = duart_getsc(dev);
	struct duart_chan *dc = duart_getchan(dev);
	struct tty *tp;
	int s;

	if (dc == NULL)
		return ENXIO;

	tp = dc->tty;
	if (tp == NULL)
		return 0;

	(*tp->t_linesw->l_close)(tp, flags);

	/*
	 * Mask the channel's interrupts and negate RTS.  The receiver
	 * and transmitter stay enabled: unit 0 channel A is the kernel
	 * console, and the others are harmless with their interrupts
	 * masked.
	 */
	s = spltty();
	sc->sc_imr &= ~(dc->tx_int | dc->rx_int);
	sc->sc_regs[DU_IMR] = sc->sc_imr;
	dc->tx->tbc = 0;
	duart_release_speed(dc);
	splx(s);
	if (tp->t_cflag & HUPCL)
		duart_rts(sc, dc, 0);

	ttyclose(tp);

	return 0;
}

int
duartread(dev_t dev, struct uio *uio, int flags)
{
	struct duart_chan *dc = duart_getchan(dev);
	struct tty *tp;

	if (dc == NULL || dc->tty == NULL)
		return ENXIO;
	tp = dc->tty;
	return (*tp->t_linesw->l_read)(tp, uio, flags);
}

int
duartwrite(dev_t dev, struct uio *uio, int flags)
{
	struct duart_chan *dc = duart_getchan(dev);
	struct tty *tp;

	if (dc == NULL || dc->tty == NULL)
		return ENXIO;
	tp = dc->tty;
	return (*tp->t_linesw->l_write)(tp, uio, flags);
}

int
duartioctl(dev_t dev, u_long cmd, void *data, int flags, struct lwp *l)
{
	struct duart_chan *dc = duart_getchan(dev);
	struct duart_softc *sc;
	struct tty *tp;
	int error;

	if (dc == NULL || dc->tty == NULL)
		return ENXIO;
	tp = dc->tty;

	error = (*tp->t_linesw->l_ioctl)(tp, cmd, data, flags, l);
	if (error != EPASSTHROUGH)
		return error;

	error = ttioctl(tp, cmd, data, flags, l);
	if (error != EPASSTHROUGH)
		return error;

	/*
	 * Modem lines: the card has RTS and CTS.  DTR, DSR and carrier
	 * do not exist and read as on.
	 */
	sc = duart_getsc(dev);
	switch (cmd) {
	case TIOCSBRK:
		dc->regs[CH_CR] = CR_START_BRK;
		break;
	case TIOCCBRK:
		dc->regs[CH_CR] = CR_STOP_BRK;
		break;
	case TIOCSDTR:
	case TIOCCDTR:
		break;
	case TIOCMSET:
		duart_rts(sc, dc, (*(int *)data & TIOCM_RTS) != 0);
		break;
	case TIOCMBIS:
		if (*(int *)data & TIOCM_RTS)
			duart_rts(sc, dc, 1);
		break;
	case TIOCMBIC:
		if (*(int *)data & TIOCM_RTS)
			duart_rts(sc, dc, 0);
		break;
	case TIOCMGET:
		*(int *)data = TIOCM_LE | TIOCM_DTR | TIOCM_DSR | TIOCM_CAR |
		    (dc->rts ? TIOCM_RTS : 0) |
		    ((sc->sc_regs[DU_IP] & dc->ip_cts) ? 0 : TIOCM_CTS);
		break;
	default:
		return EPASSTHROUGH;
	}
	return 0;
}

void
duartstop(struct tty *tp, int flags)
{
	int s;

	struct duart_chan *dc = duart_getchan(tp->t_dev);

	s = spltty();
	if (tp->t_state & TS_BUSY) {
		/*
		 * No more of this piece.  The next transmitter interrupt
		 * finds nothing to send and takes what did go out off
		 * the queue (stopped) or leaves the queue alone
		 * (flushed: it is empty).
		 */
		if (dc != NULL)
			dc->tx->tbc = 0;
		if ((tp->t_state & TS_TTSTOP) == 0)
			tp->t_state |= TS_FLUSH;
	}
	splx(s);
}

struct tty *
duarttty(dev_t dev)
{
	struct duart_chan *dc = duart_getchan(dev);

	if (dc == NULL)
		return NULL;
	return dc->tty;
}

int
duartpoll(dev_t dev, int events, struct lwp *l)
{
	struct duart_chan *dc = duart_getchan(dev);
	struct tty *tp;

	if (dc == NULL || dc->tty == NULL)
		return POLLHUP;
	tp = dc->tty;
	return (*tp->t_linesw->l_poll)(tp, events, l);
}

/* ------------------------------------------------------------------ */

/*
 * Set speed, character size, parity, stop bits and RTS/CTS flow
 * control.  Called from the tty layer when termios changes.
 *
 * With CRTSCTS the chip does the flow control by itself: the receiver
 * negates RTS while its FIFO is full, and the transmitter waits for
 * CTS.
 */
static int
duartparam(struct tty *tp, struct termios *t)
{
	struct duart_softc *sc = duart_getsc(tp->t_dev);
	struct duart_chan *dc = &sc->sc_chan[DUART_CHAN(tp->t_dev)];
	struct duart_chan *other = &sc->sc_chan[!DUART_CHAN(tp->t_dev)];
	uint8_t mr1, mr2, acr, sets;
	u_int i;
	int s;

	if (t->c_ispeed != 0 && t->c_ispeed != t->c_ospeed)
		return EINVAL;
	if (t->c_ospeed == 0) {
		/* B0 means hang up; there is no line to do it with */
		i = 0;
		sets = dc->brgsets;
	} else {
		for (i = 0; i < __arraycount(duart_speeds); i++)
			if (duart_speeds[i].speed == t->c_ospeed)
				break;
		if (i == __arraycount(duart_speeds))
			return EINVAL;
		sets = duart_speeds[i].sets;
		/* the other channel's speed has to be in the same set */
		if (other->brgsets != 0 && (sets & other->brgsets) == 0)
			return EINVAL;
	}

	switch (t->c_cflag & CSIZE) {
	case CS5:	mr1 = MR1_CS5; break;
	case CS6:	mr1 = MR1_CS6; break;
	case CS7:	mr1 = MR1_CS7; break;
	default:	mr1 = MR1_CS8; break;
	}
	if ((t->c_cflag & PARENB) == 0)
		mr1 |= MR1_PNONE;
	else if (t->c_cflag & PARODD)
		mr1 |= MR1_PODD;
	mr2 = (t->c_cflag & CSTOPB) ? MR2_STOP2 : MR2_STOP1;
	if (t->c_cflag & CRTSCTS) {
		mr1 |= MR1_RXRTS;
		mr2 |= MR2_TXCTS;
	}

	s = spltty();
	if (t->c_ospeed != 0) {
		dc->brgsets = sets;
		if (other->brgsets != 0)
			sets &= other->brgsets;
		/* keep the set the chip is in if this speed is in it */
		acr = sc->sc_acr;
		if ((sets & ((acr & ACR_BRG_SET2) ? 2 : 1)) == 0)
			acr ^= ACR_BRG_SET2;
		if (acr != sc->sc_acr) {
			sc->sc_acr = acr;
			sc->sc_regs[DU_ACR] = acr;
		}
		if (dc->csr != duart_speeds[i].csr) {
			dc->csr = duart_speeds[i].csr;
			dc->regs[CH_CSR] = dc->csr;
		}
	}
	/* Only touch the mode registers when something changes */
	if (mr1 != dc->mr1 || mr2 != dc->mr2) {
		dc->mr1 = mr1;
		dc->mr2 = mr2;
		dc->regs[CH_CR] = CR_RST_MR;
		dc->regs[CH_MR] = mr1;
		dc->regs[CH_MR] = mr2;
	}
	splx(s);

	tp->t_ispeed = t->c_ispeed;
	tp->t_ospeed = t->c_ospeed;
	tp->t_cflag = t->c_cflag;
	return 0;
}

/*
 * Start output on a channel.
 * Called by the tty layer when there is data to send.
 */
static void
duartstart(struct tty *tp)
{
	struct duart_softc *sc = duart_getsc(tp->t_dev);
	struct duart_chan *dc;
	int s;

	if (sc == NULL)
		return;
	dc = &sc->sc_chan[DUART_CHAN(tp->t_dev)];

	s = spltty();

	if (tp->t_state & (TS_BUSY | TS_TIMEOUT | TS_TTSTOP))
		goto out;

	if (!ttypull(tp))
		goto out;

	/*
	 * The queue's first run of characters, where it lies.  They
	 * stay in the queue until they are out (duart_intr()).
	 */
	dc->tx->tba = tp->t_outq.c_cf;
	dc->tx->tbc = ndqb(&tp->t_outq, 0);
	tp->t_state |= TS_BUSY;

	/* The MC68681 has a 1-byte THR and no FIFO */
	if (dc->tx->tbc != 0 && (dc->regs[CH_SR] & SR_TXRDY) != 0) {
		dc->regs[CH_THR] = *dc->tx->tba++;
		dc->tx->tbc--;
	}

	/* Enable TX interrupt to continue sending */
	sc->sc_imr |= dc->tx_int;
	sc->sc_regs[DU_IMR] = sc->sc_imr;

out:
	splx(s);
}

/* ------------------------------------------------------------------ */

/*
 * Hardware interrupt handler, called from intr_dispatch() with the
 * unit whose vector (DUART_VEC + unit) was acknowledged.
 *
 * RX data is stored in the ring buffer; the softint processes it later.
 */
void
duart_intr(int unit, struct clockframe *cf)
{
	struct duart_softc *sc = duart_scs[unit];
	volatile uint8_t *du;
	uint8_t isr_val;
	int did_rx = 0;
	int i;

	if (sc == NULL)
		return;
	du = sc->sc_regs;
	/*
	 * The chip's ISR is not masked by its IMR: a channel that is
	 * not sending has its transmitter-ready bit set all the time.
	 */
	isr_val = du[DU_ISR] & sc->sc_imr;

	/*
	 * The system clock, when this chip's timer is it: the tick
	 * first, before the characters.  The stop command drops the
	 * request; in timer mode it stops nothing.  The card interrupts
	 * a level below the PI/T's, so hardclock() gets the level it is
	 * written for here.
	 */
	if ((isr_val & INT_CT) != 0) {
		int s;

		(void)du[DU_CT_STOP];
		duart_ticks++;
		s = splsched();
		hardclock(cf);
		splx(s);
	}

	for (i = 0; i < 2; i++) {
		struct duart_chan *dc = &sc->sc_chan[i];
		volatile uint8_t *ch = dc->regs;

		if (isr_val & dc->rx_int) {
			while (ch[CH_SR] & SR_RXRDY) {
				uint8_t sr = ch[CH_SR];
				uint8_t data = ch[CH_RHR];
				u_int put = dc->rbput;

				dc->rbuf[put & DUART_RING_MASK] =
				    ((uint16_t)sr << 8) | data;
				dc->rbput = put + 1;
				did_rx = 1;
			}
		}

		if ((isr_val & dc->tx_int) == 0)
			continue;
		if (dc->tx->tbc != 0) {
			ch[CH_THR] = *dc->tx->tba++;
			dc->tx->tbc--;
		} else {
			struct tty *tp = dc->tty;

			/*
			 * The piece is out, or nobody is sending.  Take
			 * what went out off the queue (after a flush it
			 * is empty already) and start the next piece.
			 * This level is spltty: the tty may be touched.
			 */
			sc->sc_imr &= ~dc->tx_int;
			du[DU_IMR] = sc->sc_imr;
			if (tp != NULL && (tp->t_state & TS_BUSY) != 0) {
				tp->t_state &= ~TS_BUSY;
				if (tp->t_state & TS_FLUSH)
					tp->t_state &= ~TS_FLUSH;
				else
					ndflush(&tp->t_outq,
					    dc->tx->tba - tp->t_outq.c_cf);
				(*tp->t_linesw->l_start)(tp);
			}
		}
	}

	/* Schedule softint to drain RX ring buffers */
	if (did_rx)
		softint_schedule(sc->sc_si);
}

/*
 * Software interrupt handler.
 * Drains RX ring buffers and feeds characters to line discipline.
 */
static void
duart_soft(void *arg)
{
	struct duart_softc *sc = arg;
	int i;

	for (i = 0; i < 2; i++) {
		struct duart_chan *dc = &sc->sc_chan[i];
		struct tty *tp = dc->tty;

		if (tp == NULL)
			continue;

		while (dc->rbget != dc->rbput) {
			uint16_t raw = dc->rbuf[dc->rbget & DUART_RING_MASK];
			dc->rbget++;

			int c = raw & 0xFF;
			int sr = (raw >> 8) & 0xFF;

			/* Map hardware errors to tty error flags */
			if (sr & SR_PE)
				c |= TTY_PE;
			if (sr & SR_FE)
				c |= TTY_FE;

			(*tp->t_linesw->l_rint)(c, tp);
		}
	}
}

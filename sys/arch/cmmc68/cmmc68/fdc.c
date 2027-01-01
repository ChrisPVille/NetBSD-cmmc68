/*	$NetBSD$	*/

/*
 * CMMC-68 floppy disk controller card (WD2793A-02) and its drives.
 * The card is described in docs/FLOPPY.md of the hardware repository;
 * the registers are in <machine/fdcreg.h>.
 *
 * fdc is the card, fd a drive: up to four 8" drives, single or double
 * sided, FM or MFM.
 *
 * Data transfer by the CPU is programmed I/O.  At 500 kbit/s a byte
 * comes every 16 us, so no interrupt may be taken from the moment a
 * read or write command is given until its last byte has been moved:
 * fdc_xfer_pio() runs at splhigh().  It is written so that this never lasts longer than a
 * clock tick (FDC_MASK_US), because a second tick in that time would
 * be lost:
 *
 * - One command moves one sector.
 * - While the WD2793 searches for the sector, interrupts are let in
 *   every few milliseconds.  If the sector's first byte arrives just
 *   then and is missed, the WD2793 says "lost data" and the sector is
 *   tried again (about one sector in twenty, at the cost of a turn of
 *   the disk); the last try keeps interrupts out for the whole
 *   search.
 * - The sectors of a request are done in two passes, every other
 *   sector each, so that what was held off during one sector (a clock
 *   tick takes 1.5 ms) is over before the next one wanted comes by.
 *   Taking them in order would miss the neighbour and wait a whole
 *   turn for it.
 *
 * Formatting a track is the exception: the WD2793 wants the whole
 * track in one piece, so interrupts are off for one to two turns of
 * the disk (up to a third of a second) and the clock loses that time.
 * Serial input is lost during any transfer.
 *
 * With the DMA card (dmac0, a channel of which the card's link J10 is
 * cabled to) none of that: MODE bit DMAEN passes the WD2793's data
 * requests to the MC68450, which moves the bytes between the data
 * register and the card's buffer while the process sleeps, interrupts
 * on.  Both directions are single-address transfers, one bus cycle a
 * byte (card revision F): a disk read with MODE bit DMARD, a disk
 * write with the card's READY on PCL holding the cycle until the
 * WD2793 has the byte.  (A write needs memory cards that drive one
 * byte lane in a byte read, hw/TODO.md SYS-8 in the hardware
 * repository.)  All the sectors that a request has on a track then go in one
 * command (the m flag), which the driver ends when the channel has
 * moved the last byte (fdc_dmadone()); a track is one command too.
 * The way above stays for a machine without the DMA card and for one
 * whose cable is missing (the driver notices that the channel does not
 * move anything).  A command for several sectors that fails is done
 * again one sector at a time, by DMA too, with the retries and the
 * messages of that path.
 *
 * Everything else happens with interrupts on: seeks sleep until the
 * WD2793's interrupt, and all drive work is done either by the
 * process that asked (raw device, open, ioctl) or by the card's kernel
 * thread (block device), one at a time (fdc_acquire()).
 *
 * The minor number is unit * 8 + format, so the partition letter picks
 * the format; see fd_types[].  "a" and "c" find the disk's format out
 * when the drive is opened.  There are no disklabels on the disks: the
 * label handed out describes the whole disk, in every partition.
 *
 * Head load.  The card has no timer for it (revision D): the WD2793's
 * HLT input is CTRL bit 7, which this driver sets once and leaves
 * set, and the driver itself waits the drive's head load time
 * (fd_position()) before the first read or write after the head came
 * down.  When that is depends on how the drive is strapped:
 * - on DRIVE SELECT (a QumeTrak 242 as shipped): when the drive is
 *   selected.  The driver deselects after FDC_IDLE_HZ without work.
 * - on HEAD LOAD, pin 18 (fd flags 0x04): when the WD2793 raises HLD,
 *   which the card shows in its status register.  The WD2793 drops it
 *   15 turns (2.5 s) after the last command; seeks and restores are
 *   given the h flag so that they raise and keep it.
 * Changing the side needs 100 us and no head load.
 *
 * Kernel configuration flags:
 *   fdc: 0x01	jumper J9 is set 2-3: the driver, not the WD2793's TG43
 *		output, drives LOW CURRENT (CTRL bit 6)
 *	  0x02	do not use the DMA card
 *	  0x30	the DMA channel that J10 is cabled to, 0 to 3
 *   fd:  0x03	step rate, 0-3 for 3/6/10/15 ms (3 ms suits a QumeTrak
 *		242, 10 ms a Shugart SA800)
 *	  0x04	the head is loaded by HEAD LOAD (pin 18), not by DRIVE
 *		SELECT
 *	  0xff00 head load time in ms; 0 means FD_HEADLOAD_MS
 */

#include <sys/param.h>
#include <sys/systm.h>
#include <sys/buf.h>
#include <sys/bufq.h>
#include <sys/callout.h>
#include <sys/condvar.h>
#include <sys/conf.h>
#include <sys/device.h>
#include <sys/disk.h>
#include <sys/disklabel.h>
#include <sys/fcntl.h>
#include <sys/fdio.h>
#include <sys/kernel.h>
#include <sys/kmem.h>
#include <sys/kthread.h>
#include <sys/mutex.h>
#include <sys/proc.h>
#include <sys/stat.h>
#include <sys/uio.h>

#include <m68k/m68k.h>
#include <machine/autoconf.h>
#include <machine/cmmc68_mem.h>
#include <machine/cpu.h>
#include <machine/fdcreg.h>
#include <machine/vectors.h>

#include "locators.h"
#include "dmac.h"

#if NDMAC > 0
#include <machine/dmacvar.h>
#endif

#define	FDC_NDRIVES	4

/*
 * One buffer per card: the sectors of the request being done (data is
 * never moved to or from the caller's memory with interrupts off, so
 * no fault of any kind can happen there), or the image of a track
 * being formatted.  A track is 10416 bytes at 500 kbit/s and 360 rpm;
 * the rest covers a drive that turns slowly.
 */
#define	FDC_BUFSIZE	11264
#define	FD_CHUNK	8192	/* most data moved per fd_rdwr() */

/*
 * Timing.  Waiting for the WD2793 is counted in reads of the card's
 * status register, FDC_POLL_US each (the register takes six wait
 * states), or in tries at the synchronous port, FDC_SYNC_US each; the
 * counts are limits, not measurements.
 */
#define	FDC_POLL_US	5
#define	FDC_POLLS(us)	((us) / FDC_POLL_US)
#define	FDC_SYNC_US	26	/* a synchronous access that gives up */
#define	FDC_MASK_US	19000	/* longest time without interrupts */
#define	FDC_FIND_US	2000000	/* sector search; the WD2793 gives up
				   after five turns, 0.83 s */
#define	FDC_BYTE_US	2000	/* next byte within a sector (the second
				   one written comes after 600 us) */
#define	FDC_INDEX_US	600000	/* next byte of a track: after the index */
#define	FDC_END_US	2000	/* last byte to command complete */
#define	FDC_SEEK_MS	2000	/* seek or restore */
#define	FDC_PROBE_MS	400	/* restore of a drive that may not exist */
/*
 * Deselect the drive (unload the head) after this long without work.
 * Less than the 2.5 s after which the WD2793 drops HLD, so that a head
 * loaded by pin 18 is never found down by a status that is about to
 * change.
 */
#define	FDC_IDLE_HZ	(2 * hz)
#define	FD_HEADLOAD_MS	50	/* QumeTrak 242; a Shugart SA800 needs 35 */
#define	FD_HEADSWITCH_US 100	/* after a change of side */

/* fd flags in the kernel configuration */
#define	FDF_STEP	0x0003
#define	FDF_PIN18	0x0004
#define	FDF_LOAD_MS(f)	(((f) >> 8) & 0xFF)

#define	FD_RETRIES	5
#define	FD_RECAL	3	/* the try before which to recalibrate */

/* A disk format */
struct fd_type {
	const char *ft_name;
	uint8_t	ft_mfm;		/* 0: FM, 250 kbit/s; 1: MFM, 500 kbit/s */
	uint8_t	ft_secshift;	/* log2 of the sector size, 7 to 10 */
	uint8_t	ft_nsect;	/* sectors per track */
	uint8_t	ft_heads;
	uint8_t	ft_cyls;
	uint8_t	ft_gap3;	/* gap after a sector when formatting */
	uint8_t	ft_fill;	/* data byte when formatting */
	uint8_t	ft_interleave;	/* when formatting */
};

/*
 * Formats by partition letter.  The ones without a name mean "what the
 * disk in the drive has": "a" because it is every program's default,
 * "c" because it is the raw partition (newfs fd0).
 */
static const struct fd_type fd_types[MAXPARTITIONS] = {
/* a */	{ NULL },
/* b */	{ "8in 1232KB 8x1024 MFM",	1, 10,  8, 2, 77, 116, 0xE5, 1 },
/* c */	{ NULL },
/* d */	{ "8in 1155KB 15x512 MFM",	1,  9, 15, 2, 77,  84, 0xE5, 1 },
/* e */	{ "8in 1001KB 26x256 MFM",	1,  8, 26, 2, 77,  54, 0xE5, 1 },
/* f */	{ "8in 500KB 26x256 MFM",	1,  8, 26, 1, 77,  54, 0xE5, 1 },
/* g */	{ "8in 250KB 26x128 FM",	0,  7, 26, 1, 77,  27, 0xE5, 1 },
/* h */	{ "5.25in 1200KB 15x512 MFM",	1,  9, 15, 2, 80,  84, 0xE5, 1 },
};
#define	FD_DEFTYPE	3	/* for a disk with no format found */

/* The usual sectors per track and gaps for a sector size, FM and MFM */
static const uint8_t fd_std_nsect[2][4] = {
	{ 26, 15, 8, 4 }, { 26, 26, 15, 8 }
};
static const uint8_t fd_std_gap3[2][4] = {
	{ 27, 42, 58, 138 }, { 54, 54, 84, 116 }
};

#define	FD_MAXSECT	32	/* sectors per track FDIOCSETFORMAT takes */
#define	FD_TRACKLEN_MFM	10416	/* bytes per track, 500 kbit/s, 360 rpm */
#define	FD_TRACKLEN_FM	5208

struct fdc_softc;

struct fd_softc {
	device_t sc_dev;
	struct fdc_softc *sc_fdc;
	struct disk sc_dk;
	int	sc_drive;		/* 0 to 3 */
	uint8_t	sc_step;		/* WDC_STEP_* */
	bool	sc_pin18;		/* head loads on HEAD LOAD, not select */
	int	sc_loadticks;		/* head load time, in clock ticks */
	struct fd_type sc_type;		/* format of the disk in the drive */
	int	sc_part;		/* partition that was opened first */
	int	sc_cyl;			/* where the head is; -1: unknown */
	int	sc_opts;		/* FDOPT_* */
	bool	sc_wprot;		/* disk is write protected */
};

struct fdc_softc {
	device_t sc_dev;
	volatile uint8_t *sc_regs;
	int	sc_flags;
#define	FDCF_LOWCUR	0x01		/* J9 2-3: CTRL bit 6 is LOW CURRENT */
#define	FDCF_NODMA	0x02		/* J10 is not cabled to the DMA card */
#define	FDCF_DMACHAN(f)	(((f) >> 4) & 3) /* the port it is cabled to */
	kmutex_t sc_mtx;		/* what the interrupt, the idle
					   timer and the thread share */
	kcondvar_t sc_cv;
	bool	sc_busy;		/* the drives are in use */
	bool	sc_done;		/* the interrupt took a command's end */
	uint8_t	sc_wdstat;		/*   and this was its status */
	uint8_t	sc_ctrl;		/* what CTRL and MODE hold */
	uint8_t	sc_mode;
	bool	sc_settle;		/* head moved or drive selected since
					   the last read or write */
	bool	sc_wrote;		/* last command wrote */
	bool	sc_loading;		/* a head came down at sc_loadtick */
	int	sc_loadtick;
	bool	sc_nointr;		/* said that interrupts are missing */
	struct bufq_state *sc_bufq;
	struct callout sc_idle;
	uint8_t	*sc_buf;		/* FDC_BUFSIZE */
#if NDMAC > 0
	bool	sc_dma;			/* the DMA card moves the data */
	bool	sc_dmatried;		/* looked for it after autoconf */
	bool	sc_dmaerr;		/* its channel reported an error */
	bool	sc_dmard;		/* MODE DMARD is set */
	int	sc_dmamiss;		/* transfers it took no part in */
	u_int	sc_multi;		/* a multiple sector command runs:
					   us from its last byte to its end */
	struct dmac_channel_stat *sc_dmachan;
	bus_dma_segment_t sc_dmaseg;	/* sc_buf, for it */
	bus_dmamap_t sc_dmamap;
#endif
};

struct fdc_attach_args {
	int	fa_drive;
};

#define	FDUNIT(dev)	DISKUNIT(dev)
#define	FDPART(dev)	DISKPART(dev)

static int fdc_match(device_t, cfdata_t, void *);
static void fdc_attach(device_t, device_t, void *);
static int fd_match(device_t, cfdata_t, void *);
static void fd_attach(device_t, device_t, void *);

CFATTACH_DECL_NEW(fdc, sizeof(struct fdc_softc),
    fdc_match, fdc_attach, NULL, NULL);
CFATTACH_DECL_NEW(fd, sizeof(struct fd_softc),
    fd_match, fd_attach, NULL, NULL);

extern struct cfdriver fdc_cd;
extern struct cfdriver fd_cd;

static dev_type_open(fdopen);
static dev_type_close(fdclose);
static dev_type_read(fdread);
static dev_type_write(fdwrite);
static dev_type_ioctl(fdioctl);
static dev_type_strategy(fdstrategy);
static dev_type_size(fdsize);

const struct bdevsw fd_bdevsw = {
	.d_open = fdopen,
	.d_close = fdclose,
	.d_strategy = fdstrategy,
	.d_ioctl = fdioctl,
	.d_dump = nodump,
	.d_psize = fdsize,
	.d_discard = nodiscard,
	.d_flag = D_DISK
};

const struct cdevsw fd_cdevsw = {
	.d_open = fdopen,
	.d_close = fdclose,
	.d_read = fdread,
	.d_write = fdwrite,
	.d_ioctl = fdioctl,
	.d_stop = nostop,
	.d_tty = notty,
	.d_poll = nopoll,
	.d_mmap = nommap,
	.d_kqfilter = nokqfilter,
	.d_discard = nodiscard,
	.d_flag = D_DISK
};

static const struct dkdriver fd_dkdriver = {
	.d_strategy = fdstrategy,
	.d_minphys = minphys,
};

void fdc_intr(void);
#if NDMAC > 0
static void fdc_dma_setup(struct fdc_softc *);
static void fdc_dma_report(struct fdc_softc *);
#endif
static void fdc_thread(void *);
static void fdc_idle(void *);

/* ------------------------------------------------------------------ */
/* The WD2793 */

/*
 * End a single-address read: the WD2793's registers are the CPU's
 * again.  Before anything touches them.
 */
static inline void
fdc_dmard_off(struct fdc_softc *sc)
{
#if NDMAC > 0
	if (sc->sc_dmard) {
		sc->sc_dmard = false;
		sc->sc_regs[FDC_MODE] = sc->sc_mode | FDCM_DMAEN;
	}
#endif
}

/*
 * The card's interrupt: a command has ended.  Only seeks and restores
 * are waited for this way.  A read or write that fails while
 * fdc_xfer() has interrupts open also ends here.  Reading the WD2793's
 * status is what takes the request away.
 */
void
fdc_intr(void)
{
	struct fdc_softc *sc = device_lookup_private(&fdc_cd, 0);
	volatile uint8_t *r;

	if (sc == NULL)
		return;
	r = sc->sc_regs;
	mutex_spin_enter(&sc->sc_mtx);
	if ((r[FDC_STATUS] & FDCS_INTRQ) != 0) {
		fdc_dmard_off(sc);
		sc->sc_wdstat = r[FDC_WDSTAT];
		sc->sc_done = true;
		cv_broadcast(&sc->sc_cv);
	}
	mutex_spin_exit(&sc->sc_mtx);
}

/* Stop whatever the WD2793 is doing. */
static void
fdc_abort(struct fdc_softc *sc)
{
	volatile uint8_t *r = sc->sc_regs;

	r[FDC_WDCMD] = WDC_FORCEINT;
	delay(100);
	(void)r[FDC_WDSTAT];
	r[FDC_MODE] = sc->sc_mode;	/* clears FDCS_TMO */
}

/*
 * Give a command that moves no data (seek, restore) and wait for its
 * end.  Returns the WD2793's status, or -1 when it did not finish
 * within ms milliseconds.
 */
static int
fdc_cmd(struct fdc_softc *sc, uint8_t cmd, int ms)
{
	volatile uint8_t *r = sc->sc_regs;
	int wd = -1;

	if (cold) {
		/* autoconfiguration: no interrupts, no sleeping */
		r[FDC_WDCMD] = cmd;
		for (ms *= 10; ms > 0; ms--) {
			delay(100);
			if ((r[FDC_STATUS] & FDCS_INTRQ) != 0)
				return r[FDC_WDSTAT];
		}
		fdc_abort(sc);
		return -1;
	}

	mutex_spin_enter(&sc->sc_mtx);
	sc->sc_done = false;
	r[FDC_WDCMD] = cmd;
	while (!sc->sc_done) {
		if (cv_timedwait(&sc->sc_cv, &sc->sc_mtx, mstohz(ms) + 1) ==
		    EWOULDBLOCK)
			break;
	}
	if (sc->sc_done)
		wd = sc->sc_wdstat;
	else if ((r[FDC_STATUS] & FDCS_INTRQ) != 0) {
		/*
		 * It has finished and nothing said so: the card's
		 * interrupt does not reach the CPU (jumper J4?).
		 * Everything still works, a timeout at a time.
		 */
		wd = r[FDC_WDSTAT];
		if (!sc->sc_nointr) {
			sc->sc_nointr = true;
			printf("%s: no interrupt from the card\n",
			    device_xname(sc->sc_dev));
		}
	} else
		fdc_abort(sc);
	mutex_spin_exit(&sc->sc_mtx);
	return wd;
}

#define	XF_WRITE	0x01
#define	XF_POLLED	0x02	/* 250 kbit/s: no synchronous port */
#define	XF_STRICT	0x04	/* no interrupts during the search either */
#define	XF_TRACK	0x08	/* write track */
#define	XF_MULTI	0x10	/* DMA: sectors until the count is out */

/*
 * Moving a byte that the WD2793 takes its time to ask for (the first
 * of a command, which comes when the sector has been found, and a few
 * more: see fdc_xfer()).  It must be moved within 13.5 us (read) or
 * 11.5 us (write) of DRQ at 500 kbit/s, and twice that at 250.
 *
 * At 500 kbit/s, through the synchronous port: an access waits up to
 * 20 us for DRQ and then gives up, having done nothing but set TMO, so
 * it is made again until it gets through, n times at most.  The time
 * between two tries is the longest that DRQ can go unanswered, and it
 * must be known, so these loops are not left to the compiler: a status
 * read, a branch, the MODE write that clears TMO and the loop, 64
 * clocks or 8 us with the six wait states of each register.  What
 * follows a byte moved this way has what is left of 16 us to get to
 * the next one, so it must be short too: fdc_xfer() is written for
 * that, and its object code is worth a look after any change.
 * They return false if every try gave up.  An access also gets through
 * when the command has ended (INTRQ); it then moves nothing.
 */
static __always_inline bool
fdc_sync_rd(volatile uint8_t *r, uint8_t *p, uint8_t mode, u_int n)
{
	volatile uint8_t *sync = &r[FDC_WDSYNC], *stat = &r[FDC_STATUS];
	volatile uint8_t *modep = &r[FDC_MODE];
	uint16_t cnt = n - 1;
	uint8_t b;

	__asm volatile(
	"1:	move.b	(%[sync]),%[b]	\n"
	"	btst	#2,(%[stat])	\n"	/* FDCS_TMO */
	"	jeq	2f		\n"
	"	move.b	%[mode],(%[modep]) \n"
	"	dbra	%[cnt],1b	\n"
	"2:"
	: [b] "=&d" (b), [cnt] "+d" (cnt)
	: [sync] "a" (sync), [stat] "a" (stat), [modep] "a" (modep),
	  [mode] "d" (mode)
	: "cc");
	*p = b;
	return cnt != 0xFFFF;
}

static __always_inline bool
fdc_sync_wr(volatile uint8_t *r, const uint8_t *p, uint8_t mode, u_int n)
{
	volatile uint8_t *sync = &r[FDC_WDSYNC], *stat = &r[FDC_STATUS];
	volatile uint8_t *modep = &r[FDC_MODE];
	uint16_t cnt = n - 1;
	uint8_t b = *p;

	__asm volatile(
	"1:	move.b	%[b],(%[sync])	\n"
	"	btst	#2,(%[stat])	\n"	/* FDCS_TMO */
	"	jeq	2f		\n"
	"	move.b	%[mode],(%[modep]) \n"
	"	dbra	%[cnt],1b	\n"
	"2:"
	: [cnt] "+d" (cnt)
	: [sync] "a" (sync), [stat] "a" (stat), [modep] "a" (modep),
	  [mode] "d" (mode), [b] "d" (b)
	: "cc");
	return cnt != 0xFFFF;
}

/*
 * At 250 kbit/s a byte takes 32 us and the port is of no use: read the
 * status until it shows DRQ, then move the byte.  That answers within
 * 12 us or so, which is enough here.  The move directly follows the
 * status read that shows DRQ; nothing may be put between them.
 * Afterwards, DRQ in st says that the byte was moved.
 */
#define	FDC_POLL_RD(r, st, n, p)					\
	do {								\
		(st) = (r)[FDC_STATUS];					\
		if (((st) & FDCS_DRQ) != 0) {				\
			*(p) = (r)[FDC_WDDATA];				\
			break;						\
		}							\
	} while (((st) & FDCS_INTRQ) == 0 && --(n) != 0)

#define	FDC_POLL_WR(r, st, n, p)					\
	do {								\
		(st) = (r)[FDC_STATUS];					\
		if (((st) & FDCS_DRQ) != 0) {				\
			(r)[FDC_WDDATA] = *(p);				\
			break;						\
		}							\
	} while (((st) & FDCS_INTRQ) == 0 && --(n) != 0)

#define	FDC_POLL_MOVED(st)	(((st) & FDCS_DRQ) != 0)

/*
 * Give a command that moves data and move it: len bytes (four at
 * least) to or from buf, which must be memory that cannot fault.
 * Returns the WD2793's status with WDS_LOSTDATA also set if the
 * synchronous port gave up on a byte it should not have, or -1 if the
 * command did not end.
 *
 * At 500 kbit/s the bytes go through the synchronous port, where each
 * bus cycle waits for the WD2793, but for no more than 20 us.  Where
 * the WD2793 pauses for longer, the next byte is moved with
 * fdc_sync_rd() or fdc_sync_wr():
 * - the first byte of a command;
 * - the second byte written: the WD2793 takes the first, then writes
 *   the gap and the address mark (a sector, 600 us) or waits for the
 *   index (a track);
 * - in a track, the second byte after each 0xF7: for that one the
 *   WD2793 writes the two CRC bytes, 32 us.  (No other byte of a
 *   track image is 0xF7.)
 *
 * At 250 kbit/s the port is of no use (a byte takes 32 us), and
 * every byte is polled for.
 */
static int
fdc_xfer_pio(struct fdc_softc *sc, uint8_t cmd, uint8_t *buf, size_t len,
    int flags)
{
	volatile uint8_t * const r = sc->sc_regs;
	const uint8_t mode = sc->sc_mode;
	const bool polled = (flags & XF_POLLED) != 0;
	const u_int byte_us = polled ? 32 : 16;
	const u_int try_us = polled ? FDC_POLL_US : FDC_SYNC_US;
	/*
	 * Constants, so that nothing is left to work out (a division is
	 * a subroutine here) once the bytes are coming.
	 */
	const u_int next = (flags & XF_TRACK) != 0 ?
	    (polled ? FDC_INDEX_US / FDC_POLL_US : FDC_INDEX_US / FDC_SYNC_US) :
	    (polled ? FDC_BYTE_US / FDC_POLL_US : FDC_BYTE_US / FDC_SYNC_US);
	uint8_t * const end = buf + len;
	u_int window, windows, n;
	uint8_t st, b;
	int s, wd;

	/*
	 * How long to try for the first byte before letting interrupts
	 * in for a moment: what the data itself leaves of FDC_MASK_US.
	 */
	if (len * byte_us + 2000 < FDC_MASK_US)
		window = MIN(FDC_MASK_US - len * byte_us, 10000);
	else
		window = 2000;
	windows = FDC_FIND_US / window;
	window /= try_us;

	s = splhigh();
	sc->sc_done = false;
	r[FDC_WDCMD] = cmd;
	/*
	 * The first byte.  If the command ends instead (an error), the
	 * synchronous port lets every access through at once: the rest
	 * of the transfer then runs empty, which costs 3 ms at most and
	 * keeps a test out of the way of the second byte.
	 */
	for (;;) {
		if (polled) {
			n = window;
			if ((flags & XF_WRITE) != 0)
				FDC_POLL_WR(r, st, n, buf);
			else
				FDC_POLL_RD(r, st, n, buf);
			if (FDC_POLL_MOVED(st))
				goto polled;
			if ((st & FDCS_INTRQ) != 0)
				goto end;
		} else if ((flags & XF_WRITE) != 0) {
			if (fdc_sync_wr(r, buf, mode, window))
				goto write;
		} else {
			if (fdc_sync_rd(r, buf, mode, window))
				goto read;
		}
		if (--windows == 0)
			goto timeout;
		if ((flags & XF_STRICT) == 0) {
			splx(s);
			s = splhigh();
			if (sc->sc_done) {
				/* it failed, and fdc_intr() saw it */
				wd = sc->sc_wdstat;
				goto out;
			}
		}
	}

 read:
	buf++;
	do {
		*buf++ = r[FDC_WDSYNC];
	} while (buf != end);
	goto end;

 write:
	buf++;
	if (!fdc_sync_wr(r, buf, mode, next))
		goto end;
	buf++;
	if ((flags & XF_TRACK) == 0) {
		do {
			r[FDC_WDSYNC] = *buf++;
		} while (buf != end);
		goto end;
	}
	/*
	 * A track.  At the index the command ends, and what is left of
	 * the buffer runs empty.
	 */
	while (buf != end) {
		b = *buf++;
		r[FDC_WDSYNC] = b;
		if (b == 0xF7 && end - buf >= 2) {
			r[FDC_WDSYNC] = *buf++;
			(void)fdc_sync_wr(r, buf, mode, next);
			buf++;
		}
	}
	goto end;

 polled:
	buf++;
	while (buf != end) {
		n = next;
		if ((flags & XF_WRITE) != 0)
			FDC_POLL_WR(r, st, n, buf);
		else
			FDC_POLL_RD(r, st, n, buf);
		if (!FDC_POLL_MOVED(st))
			break;		/* ended, or stuck */
		buf++;
	}

 end:
	n = FDC_POLLS(FDC_END_US);
	while (((st = r[FDC_STATUS]) & FDCS_INTRQ) == 0 && --n != 0)
		continue;
	if ((st & FDCS_INTRQ) == 0)
		goto timeout;
	wd = r[FDC_WDSTAT];
	if ((st & FDCS_TMO) != 0) {
		r[FDC_MODE] = mode;
		wd |= WDS_LOSTDATA;
	}
 out:
	splx(s);
	return wd;

 timeout:
	fdc_abort(sc);
	splx(s);
	return -1;
}

#if NDMAC > 0
/*
 * The DMA card.  J10 of this card carries the WD2793's DRQ, while MODE
 * DMAEN is set, to the REQ line of one of that card's ports, and the
 * MC68450 answers each request by moving a byte between the WD2793
 * and memory in one bus cycle of its own at the memory address: its
 * acknowledge makes the card put the byte on the bus (a disk read) or
 * take it from there (a disk write, where the card holds the cycle
 * with READY until the WD2793 has it).  The CPU
 * has no part in it, so interrupts stay on and the process sleeps
 * until the WD2793's interrupt says that the command is over.
 *
 * The data is always in sc_buf, which for this is memory in one
 * physical piece (the MC68450 knows nothing of the MMU), loaded into a
 * bus_dma map once.
 */
static int
fdc_dmadone(void *arg)
{
	struct fdc_softc *sc = arg;
	volatile uint8_t * const r = sc->sc_regs;

	/*
	 * The channel has moved all it was to.  With a command for one
	 * sector the WD2793's own interrupt comes next and is what is
	 * waited for.  One for several sectors (the m flag) would go on
	 * with the next sector of the track, and is ended here: not
	 * before the WD2793 is through with the CRC of the last sector
	 * (a write: has written it), and before the next sector's data,
	 * a good millisecond away.  Too late for that shows as lost
	 * data, and the sectors are then moved again one at a time.
	 */
	mutex_spin_enter(&sc->sc_mtx);
	/* before the read-ahead takes a byte nobody wants */
	fdc_dmard_off(sc);
	if (sc->sc_multi != 0 && !sc->sc_done) {
		delay(sc->sc_multi);
		if ((r[FDC_STATUS] & FDCS_INTRQ) == 0) {
			r[FDC_WDCMD] = WDC_FORCEINT;
			delay(100);
			sc->sc_wdstat = r[FDC_WDSTAT] & ~WDS_BUSY;
			sc->sc_done = true;
			cv_broadcast(&sc->sc_cv);
		}
		/* else it ended by itself, with an error: fdc_intr() */
	}
	mutex_spin_exit(&sc->sc_mtx);
	return 1;
}

static int
fdc_dmaerror(void *arg)
{
	struct fdc_softc *sc = arg;

	sc->sc_dmaerr = true;
	return 1;
}

/*
 * How the MC68450 is to treat the card (docs/FLOPPY.md section 8):
 * cycle steal, 8 bits, single address.  A disk read is a device with
 * ACK (0xA0); a disk write one with ACK and READY (0xB0).  Not the
 * other way round: a read would wait for a READY that never comes, and
 * a write would end before the WD2793 has taken the byte.
 */
#define	FDC_DCR_READ	(DMAC_DCR_XRM_CSWOH | DMAC_DCR_OTYP_IA | \
			 DMAC_DCR_OPS_8BIT | DMAC_DCR_PCL_STATUS)
#define	FDC_DCR_WRITE	(DMAC_DCR_XRM_CSWOH | DMAC_DCR_OTYP_IAR | \
			 DMAC_DCR_OPS_8BIT | DMAC_DCR_PCL_STATUS)

/*
 * Get the channel and the buffer.  Tried when the card attaches and,
 * if the DMA card had not attached by then, once more later.
 */
static void
fdc_dma_setup(struct fdc_softc *sc)
{
	const bus_dma_tag_t t = &cmmc68_bus_dma_tag;
	void *kva;
	int rseg;

	if (sc->sc_dma || (sc->sc_flags & FDCF_NODMA) != 0)
		return;
	if (sc->sc_dmachan == NULL)
		sc->sc_dmachan = dmac_alloc_channel(
		    FDCF_DMACHAN(sc->sc_flags), "fdc",
		    fdc_dmadone, sc, fdc_dmaerror, sc, FDC_DCR_READ,
		    DMAC_OCR_SIZE_BYTE | DMAC_OCR_REQG_EXTERNAL);
	if (sc->sc_dmachan == NULL)
		return;
	if (sc->sc_dmamap == NULL) {
		/* only where sc_buf is not in use: at attach */
		if (sc->sc_buf != NULL)
			return;
		if (bus_dmamem_alloc(t, FDC_BUFSIZE, PAGE_SIZE, 0,
		    &sc->sc_dmaseg, 1, &rseg, BUS_DMA_NOWAIT) != 0)
			return;
		if (bus_dmamem_map(t, &sc->sc_dmaseg, 1, FDC_BUFSIZE, &kva,
		    BUS_DMA_NOWAIT) != 0) {
			bus_dmamem_free(t, &sc->sc_dmaseg, 1);
			return;
		}
		sc->sc_buf = kva;
		memset(sc->sc_buf, 0, FDC_BUFSIZE);
		if (bus_dmamap_create(t, FDC_BUFSIZE, 1, DMAC_MAXSEGSZ, 0,
		    BUS_DMA_NOWAIT, &sc->sc_dmamap) != 0 ||
		    bus_dmamap_load(t, sc->sc_dmamap, sc->sc_buf,
		    FDC_BUFSIZE, NULL, BUS_DMA_NOWAIT) != 0) {
			sc->sc_dmamap = NULL;	/* sc_buf serves as it is */
			return;
		}
	}
	sc->sc_dma = true;
}

static void
fdc_dma_report(struct fdc_softc *sc)
{

	if (sc->sc_dma)
		aprint_normal_dev(sc->sc_dev, "data by DMA, channel %d\n",
		    sc->sc_dmachan->ch_channel);
	else
		aprint_normal_dev(sc->sc_dev, "data by programmed I/O\n");
}

/*
 * fdc_xfer() by DMA.  buf is in sc_buf.
 */
static int
fdc_xfer_dma(struct fdc_softc *sc, uint8_t cmd, uint8_t *buf, size_t len,
    int flags)
{
	volatile uint8_t * const r = sc->sc_regs;
	const bus_dma_tag_t t = &cmmc68_bus_dma_tag;
	struct dmac_softc *dmac = sc->sc_dmachan->ch_softc;
	struct dmac_dma_xfer *xf;
	const bool writing = (flags & XF_WRITE) != 0;
	const u_int offset = buf - sc->sc_buf;
	const int ticks = mstohz(((flags & XF_TRACK) != 0 ?
	    FDC_INDEX_US : FDC_FIND_US) / 1000) + 1;
	/* a byte on the disk: 16 us, or 32 us in single density */
	const u_int byte_us = (sc->sc_mode & FDCM_DDEN) != 0 ? 16 : 32;
	u_int resid = 0;
	int wd = -1;

	KASSERT(buf >= sc->sc_buf && buf + len <= sc->sc_buf + FDC_BUFSIZE);

	bus_dmamap_sync(t, sc->sc_dmamap, offset, len,
	    writing ? BUS_DMASYNC_PREWRITE : BUS_DMASYNC_PREREAD);
	dmac_set_dcr(sc->sc_dmachan, writing ? FDC_DCR_WRITE : FDC_DCR_READ);
	xf = dmac_prepare_xfer(sc->sc_dmachan, t, sc->sc_dmamap,
	    writing ? DMAC_OCR_DIR_MTD : DMAC_OCR_DIR_DTM,
	    DMAC_SCR_MAC_COUNT_UP | DMAC_SCR_DAC_NO_COUNT,
	    __UNVOLATILE(sc->sc_regs + FDC_WDDATA));

	mutex_spin_enter(&sc->sc_mtx);
	sc->sc_done = false;
	sc->sc_dmaerr = false;
	if ((flags & XF_MULTI) != 0) {
		/*
		 * After the last byte the channel moves: two bytes of
		 * CRC to read, or that byte, the CRC and one more to
		 * write.  Twice that.
		 */
		cmd |= WDC_MULTI;
		sc->sc_multi = (writing ? 8 : 4) * byte_us;
	}
	r[FDC_MODE] = sc->sc_mode | FDCM_DMAEN;
	/*
	 * The channel first, then the command: a write asks for its
	 * first byte at once, and a request to a channel that has not
	 * been started is lost.
	 */
	dmac_start_xfer_offset(dmac, xf, offset, len);
	r[FDC_WDCMD] = cmd;
	if (!writing) {
		/*
		 * Not before the command: DMARD takes the WD2793's
		 * register address away.  The first DRQ is at the
		 * sector's address mark, milliseconds from here.
		 */
		sc->sc_dmard = true;
		r[FDC_MODE] = sc->sc_mode | FDCM_DMAEN | FDCM_DMARD;
	}
	while (!sc->sc_done) {
		if (cv_timedwait(&sc->sc_cv, &sc->sc_mtx, ticks) ==
		    EWOULDBLOCK)
			break;
	}
	fdc_dmard_off(sc);
	if (sc->sc_done)
		wd = sc->sc_wdstat;
	else if ((r[FDC_STATUS] & FDCS_INTRQ) != 0)
		wd = r[FDC_WDSTAT];	/* see fdc_cmd() */
	else
		fdc_abort(sc);
	/*
	 * A track never takes all it is offered, and a command that
	 * failed took less than it was to: stop the channel.
	 */
	if (dmac_xfer_active(xf))
		resid = dmac_abort_xfer(dmac, xf);
	sc->sc_multi = 0;
	r[FDC_MODE] = sc->sc_mode;
	mutex_spin_exit(&sc->sc_mtx);

	bus_dmamap_sync(t, sc->sc_dmamap, offset, len,
	    writing ? BUS_DMASYNC_POSTWRITE : BUS_DMASYNC_POSTREAD);
	if (wd < 0)
		return wd;

	/*
	 * In a disk read the card takes every byte from the
	 * WD2793 itself, so that never sees one lost: the channel's
	 * count says it (the check below), and a sector that was found
	 * with no byte moved is what "lost data" is otherwise.
	 */
	if (resid == len && ((wd & WDS_LOSTDATA) != 0 ||
	    (!writing && (wd & (WDS_NOTREADY | WDS_RNF)) == 0))) {
		/*
		 * The WD2793 asked and nobody came.  Twice running
		 * means that its requests do not get to the MC68450.
		 */
		if (++sc->sc_dmamiss >= 2) {
			sc->sc_dma = false;
			printf("%s: DMA channel %d does not get this card's "
			    "requests (J10 not cabled to it?); using "
			    "programmed I/O\n", device_xname(sc->sc_dev),
			    sc->sc_dmachan->ch_channel);
		}
	} else if (resid != len)
		sc->sc_dmamiss = 0;
	/* short of what a sector has, or the channel met an error */
	if (sc->sc_dmaerr || ((flags & XF_TRACK) == 0 && resid != 0))
		wd |= WDS_LOSTDATA;
	return wd;
}
#else
#define	fdc_dma_setup(sc)	__nothing
#define	fdc_dma_report(sc)	__nothing
#endif /* NDMAC > 0 */

/*
 * Give a command that moves data and move it: len bytes to or from
 * buf.  Returns the WD2793's status (with WDS_LOSTDATA also for a
 * transfer that came short in another way), or -1 if the command did
 * not end.
 */
static int
fdc_xfer(struct fdc_softc *sc, uint8_t cmd, uint8_t *buf, size_t len,
    int flags)
{
#if NDMAC > 0
	int wd;

	if (sc->sc_dma && !cold) {
		if (buf >= sc->sc_buf && buf < sc->sc_buf + FDC_BUFSIZE)
			return fdc_xfer_dma(sc, cmd, buf, len, flags);
		/* a few bytes for the caller (a sector's ID) */
		KASSERT((flags & XF_WRITE) == 0 && len <= FDC_BUFSIZE);
		wd = fdc_xfer_dma(sc, cmd, sc->sc_buf, len, flags);
		memcpy(buf, sc->sc_buf, len);
		return wd;
	}
#endif
	return fdc_xfer_pio(sc, cmd, buf, len, flags);
}

/* One user of the drives at a time; the others sleep. */
static void
fdc_acquire(struct fdc_softc *sc)
{

	mutex_spin_enter(&sc->sc_mtx);
	while (sc->sc_busy)
		cv_wait(&sc->sc_cv, &sc->sc_mtx);
	sc->sc_busy = true;
	mutex_spin_exit(&sc->sc_mtx);
}

static void
fdc_release(struct fdc_softc *sc)
{

	mutex_spin_enter(&sc->sc_mtx);
	sc->sc_busy = false;
	cv_broadcast(&sc->sc_cv);
	mutex_spin_exit(&sc->sc_mtx);
	callout_schedule(&sc->sc_idle, FDC_IDLE_HZ);
}

/*
 * Nothing has used the drives for a while: deselect, which on most 8"
 * drives is what unloads the head from the disk.
 */
static void
fdc_idle(void *arg)
{
	struct fdc_softc *sc = arg;

	mutex_spin_enter(&sc->sc_mtx);
	if (!sc->sc_busy && sc->sc_ctrl != 0) {
		sc->sc_regs[FDC_CTRL] = 0;
		sc->sc_ctrl = 0;
	}
	mutex_spin_exit(&sc->sc_mtx);
}

/* ------------------------------------------------------------------ */
/* A drive.  All of this runs with the card acquired. */

/*
 * Select the drive and the side, set the density, put the head on the
 * cylinder, and wait until it has been on the disk for the drive's
 * head load time: what comes next is a read or a write.
 */
static int
fd_position(struct fd_softc *fd, int cyl, int head, bool writing)
{
	struct fdc_softc *sc = fd->sc_fdc;
	volatile uint8_t *r = sc->sc_regs;
	uint8_t ctrl, mode, changed;
	bool load = false, moved = false;
	int wd, left;

	ctrl = FDCC_DS(fd->sc_drive) | FDCC_INUSE | FDCC_HLT;
	if (head != 0)
		ctrl |= FDCC_SIDE;
	/*
	 * The drive wants LOW CURRENT from track 44 when it writes and
	 * (as SWITCH FILTER) from track 60 when it reads.
	 */
	if ((sc->sc_flags & FDCF_LOWCUR) != 0 && cyl >= (writing ? 44 : 60))
		ctrl |= FDCC_LOWCUR;
	mode = FDCM_FDCEN | FDCM_INTEN;
	if (fd->sc_type.ft_mfm) {
		mode |= FDCM_DDEN;
		if (cyl >= 44)
			mode |= FDCM_PCOMP;	/* used with J5 set 2-3 */
	}

	changed = ctrl ^ sc->sc_ctrl;
	if (changed != 0) {
		/*
		 * The drive is still erasing for 590 us after a write;
		 * the side and the selection must not change until then.
		 */
		if (sc->sc_wrote)
			delay(600);
		mutex_spin_enter(&sc->sc_mtx);
		r[FDC_CTRL] = ctrl;
		sc->sc_ctrl = ctrl;
		mutex_spin_exit(&sc->sc_mtx);
		if ((changed & FDCC_DSMASK) != 0)
			load = true;	/* another drive, another head */
		else if ((changed & FDCC_SIDE) != 0)
			delay(FD_HEADSWITCH_US);
	}
	sc->sc_wrote = false;
	if (mode != sc->sc_mode) {
		r[FDC_MODE] = mode;
		sc->sc_mode = mode;
	}
	if (fd->sc_pin18 && (r[FDC_STATUS] & FDCS_HLD) == 0)
		load = true;		/* the WD2793 has let the head go */
	if (load) {
		/*
		 * From here: the drive has just been selected, or the
		 * next command (they all have the h flag) raises HLD.
		 */
		sc->sc_loading = true;
		sc->sc_loadtick = getticks();
	}

	if (fd->sc_cyl < 0) {
		wd = fdc_cmd(sc, WDC_RESTORE | WDC_HEADLOAD | fd->sc_step,
		    FDC_SEEK_MS);
		if (wd < 0 || (wd & WDS_TRACK0) == 0)
			return EIO;
		fd->sc_wprot = (wd & WDS_WRPROT) != 0;
		fd->sc_cyl = 0;
		moved = true;
	}
	if (fd->sc_cyl != cyl || (load && fd->sc_pin18 && !moved)) {
		/*
		 * A seek; to the cylinder the head is on if all that is
		 * wanted is HLD.  The WD2793 has one track register for
		 * all four drives.
		 */
		r[FDC_WDTRACK] = fd->sc_cyl;
		r[FDC_WDDATA] = cyl;
		if (fd->sc_cyl != cyl)
			moved = true;
		fd->sc_cyl = -1;
		wd = fdc_cmd(sc, WDC_SEEK | WDC_HEADLOAD | fd->sc_step,
		    FDC_SEEK_MS);
		if (wd < 0)
			return EIO;
		fd->sc_wprot = (wd & WDS_WRPROT) != 0;
		fd->sc_cyl = cyl;
	}
	if (moved)
		sc->sc_settle = true;	/* 15 ms, by the next command */
	/* reads and writes compare this with the sector's ID */
	r[FDC_WDTRACK] = cyl;

	if (sc->sc_loading) {
		/* a tick more: the first one may be nearly over */
		left = fd->sc_loadticks + 1 - (getticks() - sc->sc_loadtick);
		if (left > 0)
			kpause("fdload", false, left, NULL);
		sc->sc_loading = false;
	}
	return 0;
}

/* A read, write or format command, with the 15 ms delay if it needs one */
static int
fd_xfer(struct fd_softc *fd, uint8_t cmd, uint8_t *buf, size_t len,
    int flags)
{
	struct fdc_softc *sc = fd->sc_fdc;
	int wd;

	if (sc->sc_settle)
		cmd |= WDC_SETTLE;
	if (!fd->sc_type.ft_mfm)
		flags |= XF_POLLED;
	wd = fdc_xfer(sc, cmd, buf, len, flags);
	if (wd >= 0)
		sc->sc_settle = false;
	if ((flags & XF_WRITE) != 0)
		sc->sc_wrote = true;
	return wd;
}

/* Read or write one sector, with retries. */
static int
fd_sector(struct fd_softc *fd, int cyl, int head, int sec, uint8_t *buf,
    bool writing)
{
	struct fdc_softc *sc = fd->sc_fdc;
	const uint8_t bad = WDS_RNF | WDS_CRCERR | WDS_LOSTDATA |
	    (writing ? WDS_WRFAULT : 0);
	int try, wd = -1, error;

	for (try = 0; try < FD_RETRIES; try++) {
		if (try == FD_RECAL) {
			fd->sc_cyl = -1;
			error = fd_position(fd, cyl, head, writing);
			if (error)
				return error;
		}
		sc->sc_regs[FDC_WDSECTOR] = sec;
		wd = fd_xfer(fd, writing ? WDC_WRITE : WDC_READ, buf,
		    1 << fd->sc_type.ft_secshift,
		    (writing ? XF_WRITE : 0) |
		    (try == FD_RETRIES - 1 ? XF_STRICT : 0));
		if (wd < 0)
			continue;
		if ((wd & WDS_NOTREADY) != 0)
			return EIO;	/* no disk, door open */
		if (writing && (wd & WDS_WRPROT) != 0)
			return EROFS;
		if ((wd & bad) == 0)
			return 0;
		/*
		 * Lost data is this driver's own doing (an interrupt at
		 * the wrong moment), so it is retried even when the
		 * disk's errors are not to be.
		 */
		if ((fd->sc_opts & FDOPT_NORETRY) != 0 &&
		    (wd & bad) != WDS_LOSTDATA)
			break;
	}
	if ((fd->sc_opts & FDOPT_SILENT) == 0) {
		if (wd < 0)
			printf("%s: %s cyl %d head %d sector %d: timeout\n",
			    device_xname(fd->sc_dev),
			    writing ? "write" : "read", cyl, head, sec);
		else
			printf("%s: %s cyl %d head %d sector %d: status %#x"
			    "%s%s%s%s\n", device_xname(fd->sc_dev),
			    writing ? "write" : "read", cyl, head, sec, wd,
			    (wd & WDS_RNF) ? " (sector not found)" : "",
			    (wd & WDS_CRCERR) ? " (CRC error)" : "",
			    (wd & WDS_LOSTDATA) ? " (lost data)" : "",
			    (wd & bad & WDS_WRFAULT) ? " (write fault)" : "");
	}
	return EIO;
}

/*
 * n sectors of the track the head is on, from sec on, in one command.
 * Only with DMA.  Says whether it did it; what went wrong otherwise is
 * for fd_sector() to find, to try again and to tell.
 */
static bool
fd_run(struct fd_softc *fd, int sec, u_int n, uint8_t *buf, bool writing)
{
#if NDMAC > 0
	struct fdc_softc *sc = fd->sc_fdc;
	const uint8_t bad = WDS_NOTREADY | WDS_RNF | WDS_CRCERR |
	    WDS_LOSTDATA | (writing ? WDS_WRPROT | WDS_WRFAULT : 0);
	int wd;

	if (!sc->sc_dma || cold)
		return false;
	sc->sc_regs[FDC_WDSECTOR] = sec;
	wd = fd_xfer(fd, writing ? WDC_WRITE : WDC_READ, buf,
	    n << fd->sc_type.ft_secshift,
	    (writing ? XF_WRITE : 0) | XF_MULTI);
	return wd >= 0 && (wd & bad) == 0;
#else
	return false;
#endif
}

/*
 * Read or write nsec sectors from sector lba on, to or from the card's
 * buffer.
 */
static int
fd_rdwr(struct fd_softc *fd, u_int lba, u_int nsec, bool writing)
{
	const struct fd_type *ft = &fd->sc_type;
	uint8_t *buf = fd->sc_fdc->sc_buf;
	u_int track, first, n, i, pass;
	int cyl, head, error;

	while (nsec > 0) {
		track = lba / ft->ft_nsect;
		first = lba % ft->ft_nsect;
		cyl = track / ft->ft_heads;
		head = track % ft->ft_heads;
		n = MIN(nsec, ft->ft_nsect - first);

		error = fd_position(fd, cyl, head, writing);
		if (error)
			return error;
		/*
		 * With DMA all of them in one command, as they come.
		 * If that fails, or without DMA, one at a time: every
		 * other sector, then the ones between, since the next
		 * command comes too late for a sector's neighbour.
		 * (With DMA too: the process has to be woken up first.)
		 */
		if (n > 1 && fd_run(fd, first + 1, n, buf, writing)) {
			buf += n << ft->ft_secshift;
			lba += n;
			nsec -= n;
			continue;
		}
		for (pass = 0; pass < 2; pass++) {
			for (i = pass; i < n; i += 2) {
				error = fd_sector(fd, cyl, head,
				    first + i + 1,
				    buf + (i << ft->ft_secshift), writing);
				if (error)
					return error;
			}
		}
		buf += n << ft->ft_secshift;
		lba += n;
		nsec -= n;
	}
	return 0;
}

static uint8_t *
fd_fill(uint8_t *p, int n, uint8_t byte)
{

	memset(p, byte, n);
	return p + n;
}

/*
 * The image of a track for the WD2793's write track command, IBM 3740
 * (FM) or System/34 (MFM) layout, into buf.  In it 0xF5 and 0xF6 stand
 * for the MFM marks with missing clocks, 0xFC, 0xFE and 0xFB are the
 * index, ID and data address marks, and 0xF7 becomes the two CRC
 * bytes.  Returns the length; with buf NULL only that.
 */
static size_t
fd_trackimage(const struct fd_type *ft, int cyl, int head, uint8_t *buf)
{
	const bool mfm = ft->ft_mfm;
	const uint8_t gap = mfm ? 0x4E : 0xFF;
	const int nsync = mfm ? 12 : 6;
	const int secsize = 1 << ft->ft_secshift;
	uint8_t order[FD_MAXSECT];
	uint8_t *p = buf;
	int i, pos;

	if (buf == NULL) {
		i = nsync + (mfm ? 3 : 0) + 1 + 4 + 1 + (mfm ? 22 : 11) +
		    nsync + (mfm ? 3 : 0) + 1 + secsize + 1 + ft->ft_gap3;
		return (mfm ? 80 + 12 + 3 + 1 + 50 : 40 + 6 + 1 + 26) +
		    ft->ft_nsect * i;
	}

	/* which sector goes where */
	memset(order, 0, sizeof(order));
	for (i = 0, pos = 0; i < ft->ft_nsect; i++) {
		while (order[pos] != 0)
			pos = (pos + 1) % ft->ft_nsect;
		order[pos] = i + 1;
		pos = (pos + ft->ft_interleave) % ft->ft_nsect;
	}

	p = fd_fill(p, mfm ? 80 : 40, gap);
	p = fd_fill(p, nsync, 0x00);
	if (mfm)
		p = fd_fill(p, 3, 0xF6);
	*p++ = 0xFC;
	p = fd_fill(p, mfm ? 50 : 26, gap);
	for (i = 0; i < ft->ft_nsect; i++) {
		p = fd_fill(p, nsync, 0x00);
		if (mfm)
			p = fd_fill(p, 3, 0xF5);
		*p++ = 0xFE;
		*p++ = cyl;
		*p++ = head;
		*p++ = order[i];
		*p++ = ft->ft_secshift - 7;
		*p++ = 0xF7;
		p = fd_fill(p, mfm ? 22 : 11, gap);
		p = fd_fill(p, nsync, 0x00);
		if (mfm)
			p = fd_fill(p, 3, 0xF5);
		*p++ = 0xFB;
		p = fd_fill(p, secsize, ft->ft_fill);
		*p++ = 0xF7;
		p = fd_fill(p, ft->ft_gap3, gap);
	}
	/* the WD2793 stops at the index; until then, gap */
	fd_fill(p, buf + FDC_BUFSIZE - p, gap);
	return p - buf;
}

static int
fd_format_track(struct fd_softc *fd, int cyl, int head)
{
	struct fdc_softc *sc = fd->sc_fdc;
	int error, wd;

	(void)fd_trackimage(&fd->sc_type, cyl, head, sc->sc_buf);
	error = fd_position(fd, cyl, head, true);
	if (error)
		return error;
	wd = fd_xfer(fd, WDC_WRITETRACK, sc->sc_buf, FDC_BUFSIZE,
	    XF_WRITE | XF_TRACK | XF_STRICT);
	if (wd < 0 || (wd & WDS_NOTREADY) != 0)
		return EIO;
	if ((wd & WDS_WRPROT) != 0)
		return EROFS;
	if ((wd & (WDS_WRFAULT | WDS_LOSTDATA)) != 0)
		return EIO;
	return 0;
}

/* Read the next sector ID under the head: cylinder, side, sector, size. */
static int
fd_readid(struct fd_softc *fd, uint8_t *id)
{
	int try, wd;

	for (try = 0; try < 3; try++) {
		wd = fd_xfer(fd, WDC_READADDR, id, 6, 0);
		if (wd < 0 || (wd & (WDS_NOTREADY | WDS_RNF)) != 0)
			return EIO;
		if ((wd & (WDS_CRCERR | WDS_LOSTDATA)) == 0)
			return 0;
	}
	return EIO;
}

/*
 * Find the format of the disk in the drive: the density and the sector
 * size from an ID on cylinder 1 (cylinder 0 of an IBM double density
 * disk is single density), the sides by trying the second one, and
 * the sectors per track that go with the sector size.  A disk without
 * a format gets the default one, for fdformat to change.
 */
static void
fd_autotype(struct fd_softc *fd)
{
	struct fd_type *ft = &fd->sc_type;
	uint8_t id[6], id1[6];
	int mfm, n;

	for (mfm = 1; mfm >= 0; mfm--) {
		ft->ft_mfm = mfm;
		if (fd_position(fd, 1, 0, false) != 0)
			break;
		if (fd_readid(fd, id) == 0)
			goto found;
	}
	*ft = fd_types[FD_DEFTYPE];
	ft->ft_name = "no format found";
	return;

 found:
	n = id[3] & 3;
	ft->ft_name = "found on the disk";
	ft->ft_secshift = 7 + n;
	ft->ft_nsect = fd_std_nsect[mfm][n];
	ft->ft_gap3 = fd_std_gap3[mfm][n];
	ft->ft_cyls = 77;
	ft->ft_fill = 0xE5;
	ft->ft_interleave = 1;
	ft->ft_heads = 1;
	if (fd_position(fd, 1, 1, false) == 0 && fd_readid(fd, id1) == 0 &&
	    (id1[3] & 3) == n)
		ft->ft_heads = 2;
}

/* The label and the geometry that go with the drive's format */
static void
fd_setgeom(struct fd_softc *fd)
{
	const struct fd_type *ft = &fd->sc_type;
	struct disklabel *lp = fd->sc_dk.dk_label;
	struct disk_geom *dg = &fd->sc_dk.dk_geom;
	int i;

	memset(lp, 0, sizeof(*lp));
	lp->d_type = DKTYPE_FLOPPY;
	strlcpy(lp->d_typename, "floppy", sizeof(lp->d_typename));
	strlcpy(lp->d_packname, "fictitious", sizeof(lp->d_packname));
	lp->d_secsize = 1 << ft->ft_secshift;
	lp->d_nsectors = ft->ft_nsect;
	lp->d_ntracks = ft->ft_heads;
	lp->d_ncylinders = ft->ft_cyls;
	lp->d_secpercyl = ft->ft_nsect * ft->ft_heads;
	lp->d_secperunit = lp->d_secpercyl * ft->ft_cyls;
	lp->d_rpm = 360;
	lp->d_interleave = 1;
	lp->d_npartitions = MAXPARTITIONS;
	for (i = 0; i < MAXPARTITIONS; i++) {
		lp->d_partitions[i].p_size = lp->d_secperunit;
		/* newfs(8) wants to see this */
		lp->d_partitions[i].p_fstype = FS_BSDFFS;
	}
	lp->d_magic = lp->d_magic2 = DISKMAGIC;
	lp->d_checksum = dkcksum(lp);

	memset(dg, 0, sizeof(*dg));
	dg->dg_secsize = lp->d_secsize;
	dg->dg_secperunit = lp->d_secperunit;
	dg->dg_nsectors = lp->d_nsectors;
	dg->dg_ntracks = lp->d_ntracks;
	dg->dg_ncylinders = lp->d_ncylinders;
	disk_set_info(fd->sc_dev, &fd->sc_dk, "floppy");
}

static off_t
fd_bytes(const struct fd_softc *fd)
{
	const struct fd_type *ft = &fd->sc_type;

	return (off_t)(ft->ft_cyls * ft->ft_heads * ft->ft_nsect) <<
	    ft->ft_secshift;
}

/* ------------------------------------------------------------------ */
/* Autoconfiguration */

static int
fdc_match(device_t parent, cfdata_t cf, void *aux)
{

	/* fdc_intr() knows of one card */
	return device_lookup(&fdc_cd, 0) == NULL;
}

static void
fdc_attach(device_t parent, device_t self, void *aux)
{
	struct fdc_softc *sc = device_private(self);
	struct mainbus_attach_args *ma = aux;
	struct fdc_attach_args fa;
	extern char intrhand_autovec[];
	volatile uint8_t *r;
	int locs[FDCCF_NLOCS];

	sc->sc_dev = self;
	sc->sc_regs = r = (volatile uint8_t *)ma->ma_pa;
	sc->sc_flags = device_cfdata(self)->cf_flags;
	mutex_init(&sc->sc_mtx, MUTEX_DEFAULT, IPL_BIO);
	cv_init(&sc->sc_cv, "fdc");
	callout_init(&sc->sc_idle, 0);
	callout_setfunc(&sc->sc_idle, fdc_idle, sc);
	bufq_alloc(&sc->sc_bufq, "fcfs", 0);
	fdc_dma_setup(sc);
	if (sc->sc_buf == NULL)
		sc->sc_buf = kmem_zalloc(FDC_BUFSIZE, KM_SLEEP);

	/*
	 * Reset the WD2793 (50 us at least).  Coming out of reset it
	 * starts a restore of its own, which with no drive selected
	 * would step 255 times; stop that.
	 */
	r[FDC_MODE] = 0;
	r[FDC_CTRL] = 0;
	r[FDC_VECTOR] = FDC_VEC;
	vec_set_entry(FDC_VEC, intrhand_autovec);
	delay(100);
	sc->sc_mode = FDCM_FDCEN | FDCM_DDEN | FDCM_INTEN;
	r[FDC_MODE] = sc->sc_mode;
	delay(100);
	fdc_abort(sc);

	aprint_normal(": WD2793 floppy disk controller\n");
	fdc_dma_report(sc);
	mainbus_note(self);

	for (fa.fa_drive = 0; fa.fa_drive < FDC_NDRIVES; fa.fa_drive++) {
		locs[FDCCF_DRIVE] = fa.fa_drive;
		config_found(self, &fa, NULL,
		    CFARGS(.submatch = config_stdsubmatch, .locators = locs));
	}
	r[FDC_CTRL] = 0;
	sc->sc_ctrl = 0;

	if (kthread_create(PRI_NONE, 0, NULL, fdc_thread, sc, NULL, "%s",
	    device_xname(self)) != 0)
		aprint_error_dev(self, "no thread: block devices will hang\n");
}

/*
 * Is there a drive?  One that is selected and has its head on track 0
 * says so, with or without a disk in it; any other reaches track 0
 * within a restore of 76 steps.  With no drive, nothing ever does.
 */
static int
fd_match(device_t parent, cfdata_t cf, void *aux)
{
	struct fdc_softc *sc = device_private(parent);
	struct fdc_attach_args *fa = aux;
	volatile uint8_t *r = sc->sc_regs;
	int wd;

	/* (a restore does not wait for HLT, but nothing else works without) */
	r[FDC_CTRL] = sc->sc_ctrl = FDCC_DS(fa->fa_drive) | FDCC_HLT;
	delay(100);
	r[FDC_WDCMD] = WDC_FORCEINT;	/* for the status of the drive */
	delay(100);
	if ((r[FDC_WDSTAT] & WDS_TRACK0) != 0)
		return 1;
	wd = fdc_cmd(sc, WDC_RESTORE | (cf->cf_flags & FDF_STEP), FDC_PROBE_MS);
	return wd >= 0 && (wd & WDS_TRACK0) != 0;
}

static void
fd_attach(device_t parent, device_t self, void *aux)
{
	struct fd_softc *fd = device_private(self);
	struct fdc_attach_args *fa = aux;
	static const uint8_t step_ms[] = { 3, 6, 10, 15 };
	const int flags = device_cfdata(self)->cf_flags;
	const int load_ms = FDF_LOAD_MS(flags) != 0 ? FDF_LOAD_MS(flags) :
	    FD_HEADLOAD_MS;

	fd->sc_dev = self;
	fd->sc_fdc = device_private(parent);
	fd->sc_drive = fa->fa_drive;
	fd->sc_step = flags & FDF_STEP;
	fd->sc_pin18 = (flags & FDF_PIN18) != 0;
	/* rounded up: mstohz() makes two ticks of 50 ms at 50 Hz */
	fd->sc_loadticks = howmany(load_ms * hz, 1000);
	fd->sc_cyl = -1;
	fd->sc_type = fd_types[FD_DEFTYPE];

	aprint_normal(" drive %d: 8\" floppy disk drive, %d ms steps, "
	    "head load %d ms after %s\n", fd->sc_drive,
	    step_ms[fd->sc_step], load_ms,
	    fd->sc_pin18 ? "HEAD LOAD" : "drive select");
	mainbus_note(self);

	disk_init(&fd->sc_dk, device_xname(self), &fd_dkdriver);
	disk_attach(&fd->sc_dk);
}

/* ------------------------------------------------------------------ */
/* The devices */

static int
fdopen(dev_t dev, int flag, int fmt, struct lwp *l)
{
	struct fd_softc *fd = device_lookup_private(&fd_cd, FDUNIT(dev));
	struct fdc_softc *sc;
	const int mask = 1 << FDPART(dev);
	int part, i, error = 0;

	if (fd == NULL)
		return ENXIO;
	sc = fd->sc_fdc;
	/* "a" and "c" are the same thing */
	part = fd_types[FDPART(dev)].ft_name == NULL ? 0 : FDPART(dev);

	fdc_acquire(sc);
	if (fd->sc_dk.dk_openmask == 0) {
		/*
		 * The first open: the disk may be another one.  A
		 * restore shows that the drive works and whether the
		 * disk is write protected.
		 */
		fd->sc_opts = 0;
		fd->sc_cyl = -1;
		fd->sc_type = fd_types[part == 0 ? FD_DEFTYPE : part];
		error = fd_position(fd, 0, 0, false);
		/* ready comes two turns after the door was closed */
		for (i = 0; error == 0; i++) {
			if ((sc->sc_regs[FDC_STATUS] & FDCS_READY) != 0)
				break;
			if (i == 10)
				error = ENODEV;	/* no disk */
			else
				kpause("fdready", false, hz / 10, NULL);
		}
		if (error == 0) {
			if (part == 0)
				fd_autotype(fd);
			fd->sc_part = part;
			fd_setgeom(fd);
		}
	} else if (part != fd->sc_part)
		error = EBUSY;		/* open with another format */
	if (error == 0 && (flag & FWRITE) != 0 && fd->sc_wprot)
		error = EROFS;
	if (error == 0) {
		if (fmt == S_IFCHR)
			fd->sc_dk.dk_copenmask |= mask;
		else
			fd->sc_dk.dk_bopenmask |= mask;
		fd->sc_dk.dk_openmask =
		    fd->sc_dk.dk_copenmask | fd->sc_dk.dk_bopenmask;
	}
	fdc_release(sc);
	return error;
}

static int
fdclose(dev_t dev, int flag, int fmt, struct lwp *l)
{
	struct fd_softc *fd = device_lookup_private(&fd_cd, FDUNIT(dev));
	const int mask = 1 << FDPART(dev);

	fdc_acquire(fd->sc_fdc);
	if (fmt == S_IFCHR)
		fd->sc_dk.dk_copenmask &= ~mask;
	else
		fd->sc_dk.dk_bopenmask &= ~mask;
	fd->sc_dk.dk_openmask =
	    fd->sc_dk.dk_copenmask | fd->sc_dk.dk_bopenmask;
	if (fd->sc_dk.dk_openmask == 0)
		fd->sc_opts = 0;
	fdc_release(fd->sc_fdc);
	return 0;
}

static int
fdsize(dev_t dev)
{

	return -1;		/* nothing dumps or swaps to a floppy */
}

/*
 * The block device.  Offsets and lengths are whole sectors: with
 * sectors of 1024 bytes, b_blkno has to be even.
 */
static void
fdstrategy(struct buf *bp)
{
	struct fd_softc *fd = device_lookup_private(&fd_cd,
	    FDUNIT(bp->b_dev));
	struct fdc_softc *sc;
	u_int secmask;
	off_t off, size;

	if (fd == NULL || fd->sc_dk.dk_openmask == 0) {
		bp->b_error = ENXIO;
		goto done;
	}
	sc = fd->sc_fdc;
	secmask = (1 << fd->sc_type.ft_secshift) - 1;
	off = dbtob((off_t)bp->b_blkno);
	size = fd_bytes(fd);
	if (bp->b_blkno < 0 || (off & secmask) != 0 ||
	    (bp->b_bcount & secmask) != 0 || off > size) {
		bp->b_error = EINVAL;
		goto done;
	}
	bp->b_resid = 0;
	if (off + bp->b_bcount > size) {
		/* cut short at the end of the disk; nothing there: EOF */
		bp->b_resid = off + bp->b_bcount - size;
		if (bp->b_resid == bp->b_bcount)
			goto out;
	}
	if (bp->b_bcount == 0)
		goto out;

	mutex_spin_enter(&sc->sc_mtx);
	bufq_put(sc->sc_bufq, bp);
	cv_broadcast(&sc->sc_cv);
	mutex_spin_exit(&sc->sc_mtx);
	return;

 done:
	bp->b_resid = bp->b_bcount;
 out:
	biodone(bp);
}

/* One request of the block device, in the card's thread. */
static void
fd_bio(struct fd_softc *fd, struct buf *bp)
{
	struct fdc_softc *sc = fd->sc_fdc;
	const int shift = fd->sc_type.ft_secshift;
	const bool writing = (bp->b_flags & B_READ) == 0;
	uint8_t *data = bp->b_data;
	size_t todo = bp->b_bcount - bp->b_resid, n;
	u_int lba = dbtob((off_t)bp->b_blkno) >> shift;
	int error = 0;

	disk_busy(&fd->sc_dk);
	while (todo > 0) {
		n = MIN(todo, FD_CHUNK);
		if (writing)
			memcpy(sc->sc_buf, data, n);
		error = fd_rdwr(fd, lba, n >> shift, writing);
		if (error)
			break;
		if (!writing)
			memcpy(data, sc->sc_buf, n);
		data += n;
		lba += n >> shift;
		todo -= n;
	}
	bp->b_resid += todo;
	bp->b_error = error;
	disk_unbusy(&fd->sc_dk, bp->b_bcount - bp->b_resid, !writing);
	biodone(bp);
}

static void
fdc_thread(void *arg)
{
	struct fdc_softc *sc = arg;
	struct fd_softc *fd;
	struct buf *bp;

	for (;;) {
		mutex_spin_enter(&sc->sc_mtx);
		while ((bp = bufq_get(sc->sc_bufq)) == NULL)
			cv_wait(&sc->sc_cv, &sc->sc_mtx);
		mutex_spin_exit(&sc->sc_mtx);

		fd = device_lookup_private(&fd_cd, FDUNIT(bp->b_dev));
		fdc_acquire(sc);
		fd_bio(fd, bp);
		fdc_release(sc);
	}
}

/*
 * The raw device.  Not physio(9): that counts in 512-byte blocks, and
 * a disk with 128-byte sectors is read and written a sector at a time
 * (a track of 26 of them is six and a half blocks).  Offsets and
 * lengths are whole sectors here too.
 */
static int
fd_rawio(dev_t dev, struct uio *uio, bool writing)
{
	struct fd_softc *fd = device_lookup_private(&fd_cd, FDUNIT(dev));
	struct fdc_softc *sc = fd->sc_fdc;
	const int shift = fd->sc_type.ft_secshift;
	const u_int secmask = (1 << shift) - 1;
	const off_t size = fd_bytes(fd);
	size_t n;
	u_int lba;
	int error = 0;

	if (uio->uio_offset < 0 || (uio->uio_offset & secmask) != 0 ||
	    (uio->uio_resid & secmask) != 0)
		return EINVAL;

	while (uio->uio_resid > 0 && error == 0) {
		if (uio->uio_offset >= size) {
			if (writing)
				error = ENOSPC;
			break;
		}
		n = MIN(uio->uio_resid, FD_CHUNK);
		if (n > size - uio->uio_offset)
			n = size - uio->uio_offset;
		lba = uio->uio_offset >> shift;

		fdc_acquire(sc);
		disk_busy(&fd->sc_dk);
		if (writing)
			error = uiomove(sc->sc_buf, n, uio);
		if (error == 0)
			error = fd_rdwr(fd, lba, n >> shift, writing);
		if (error == 0 && !writing)
			error = uiomove(sc->sc_buf, n, uio);
		disk_unbusy(&fd->sc_dk, error ? 0 : n, !writing);
		fdc_release(sc);
	}
	return error;
}

static int
fdread(dev_t dev, struct uio *uio, int flags)
{

	return fd_rawio(dev, uio, false);
}

static int
fdwrite(dev_t dev, struct uio *uio, int flags)
{

	return fd_rawio(dev, uio, true);
}

/* FDIOCSETFORMAT: can this be formatted, and does it fit on a track? */
static int
fd_setformat(struct fd_softc *fd, const struct fdformat_parms *fp)
{
	struct fd_type ft;

	if (fp->fdformat_version != FDFORMAT_VERSION)
		return EINVAL;
	memset(&ft, 0, sizeof(ft));
	ft.ft_name = "set by FDIOCSETFORMAT";
	switch (fp->xfer_rate) {
	case 500000:
		ft.ft_mfm = 1;
		break;
	case 250000:
		ft.ft_mfm = 0;
		break;
	default:
		return EINVAL;
	}
	if (fp->nbps < 128 || fp->nbps > 1024 || !powerof2(fp->nbps))
		return EINVAL;
	ft.ft_secshift = ffs(fp->nbps) - 1;
	if (fp->ncyl < 1 || fp->ncyl > 80 || fp->ntrk < 1 || fp->ntrk > 2 ||
	    fp->nspt < 1 || fp->nspt > FD_MAXSECT || fp->stepspercyl != 1 ||
	    fp->gaplen > 255 || fp->fillbyte >= 0xF5 ||
	    fp->interleave < 1 || fp->interleave > fp->nspt)
		return EINVAL;
	ft.ft_cyls = fp->ncyl;
	ft.ft_heads = fp->ntrk;
	ft.ft_nsect = fp->nspt;
	ft.ft_gap3 = fp->gaplen;
	ft.ft_fill = fp->fillbyte;
	ft.ft_interleave = fp->interleave;
	/* leave 2% for a drive that turns fast */
	if (fd_trackimage(&ft, 0, 0, NULL) >
	    (ft.ft_mfm ? FD_TRACKLEN_MFM : FD_TRACKLEN_FM) * 49 / 50)
		return EINVAL;

	fd->sc_type = ft;
	fd_setgeom(fd);
	return 0;
}

static int
fdioctl(dev_t dev, u_long cmd, void *addr, int flag, struct lwp *l)
{
	struct fd_softc *fd = device_lookup_private(&fd_cd, FDUNIT(dev));
	struct fdc_softc *sc = fd->sc_fdc;
	const struct fd_type *ft = &fd->sc_type;
	struct fdformat_parms *fp;
	struct fdformat_cmd *fc;
	int error;

	switch (cmd) {
	case FDIOCGETFORMAT:
		fp = addr;
		fp->fdformat_version = FDFORMAT_VERSION;
		fp->nbps = 1 << ft->ft_secshift;
		fp->ncyl = ft->ft_cyls;
		fp->nspt = ft->ft_nsect;
		fp->ntrk = ft->ft_heads;
		fp->stepspercyl = 1;
		fp->gaplen = ft->ft_gap3;
		fp->fillbyte = ft->ft_fill;
		fp->xfer_rate = ft->ft_mfm ? 500000 : 250000;
		fp->interleave = ft->ft_interleave;
		return 0;

	case FDIOCSETFORMAT:
		if ((flag & FWRITE) == 0)
			return EBADF;
		fdc_acquire(sc);
		error = fd_setformat(fd, addr);
		fdc_release(sc);
		return error;

	case FDIOCFORMAT_TRACK:
		if ((flag & FWRITE) == 0)
			return EBADF;
		fc = addr;
		if (fc->formatcmd_version != FDFORMAT_VERSION ||
		    fc->cylinder < 0 || fc->cylinder >= ft->ft_cyls ||
		    fc->head < 0 || fc->head >= ft->ft_heads)
			return EINVAL;
		fdc_acquire(sc);
		error = fd_format_track(fd, fc->cylinder, fc->head);
		fdc_release(sc);
		return error;

	case FDIOCGETOPTS:
		*(int *)addr = fd->sc_opts;
		return 0;

	case FDIOCSETOPTS:
		fd->sc_opts = *(int *)addr;
		return 0;
	}

	error = disk_ioctl(&fd->sc_dk, dev, cmd, addr, flag, l);
	return error == EPASSTHROUGH ? ENOTTY : error;
}

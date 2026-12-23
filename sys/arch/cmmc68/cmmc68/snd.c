/*	$NetBSD$	*/

/*
 * NES sound card (FPGA bridge to a 2A03, FDS and VRC6 with 512 KB of
 * SRAM for the 6502), in whichever 4 KB slot mainbus finds its
 * identifier (the card as built is strapped for 0xFD7000).
 *
 * The card is a chiptune player that one program drives directly, so
 * this driver only finds it and hands out its register page:
 * /dev/snd0 can be mapped with mmap(2), one page at offset 0, and the
 * program then has the card's 2 KB SRAM window and its registers at the
 * offsets they have on the bus.  There is no read, write or ioctl, and
 * nothing stops two programs from mapping it at once.  The 6502 is left
 * as it is on open and close, so a tune keeps playing after its loader
 * has exited.
 */

#include <sys/param.h>
#include <sys/systm.h>
#include <sys/conf.h>
#include <sys/device.h>

#include <m68k/m68k.h>
#include <machine/autoconf.h>
#include <machine/cmmc68_mem.h>

static int snd_match(device_t, cfdata_t, void *);
static void snd_attach(device_t, device_t, void *);

struct snd_softc {
	paddr_t sc_pa;		/* the card's slot */
};

CFATTACH_DECL_NEW(snd, sizeof(struct snd_softc),
    snd_match, snd_attach, NULL, NULL);

extern struct cfdriver snd_cd;

static dev_type_open(sndopen);
static dev_type_close(sndclose);
static dev_type_mmap(sndmmap);

const struct cdevsw snd_cdevsw = {
	.d_open = sndopen,
	.d_close = sndclose,
	.d_read = noread,
	.d_write = nowrite,
	.d_ioctl = noioctl,
	.d_stop = nostop,
	.d_tty = notty,
	.d_poll = nopoll,
	.d_mmap = sndmmap,
	.d_kqfilter = nokqfilter,
	.d_discard = nodiscard,
	.d_flag = D_OTHER
};

static int
snd_match(device_t parent, cfdata_t cf, void *aux)
{
	return 1;
}

static void
snd_attach(device_t parent, device_t self, void *aux)
{
	struct snd_softc *sc = device_private(self);
	struct mainbus_attach_args *ma = aux;

	sc->sc_pa = ma->ma_pa;
	aprint_normal(": NES sound card, mmap at %#lx\n", (u_long)sc->sc_pa);
	mainbus_note(self);
}

static int
sndopen(dev_t dev, int flags, int mode, struct lwp *l)
{
	if (device_lookup(&snd_cd, minor(dev)) == NULL)
		return ENXIO;
	return 0;
}

static int
sndclose(dev_t dev, int flags, int mode, struct lwp *l)
{
	return 0;
}

static paddr_t
sndmmap(dev_t dev, off_t off, int prot)
{
	struct snd_softc *sc = device_lookup_private(&snd_cd, minor(dev));

	if (sc == NULL || off != 0)
		return -1;
	return m68k_btop(sc->sc_pa);
}

/*	$NetBSD: mainbus.c,v 1.1 2024/01/01 00:00:00 cmmc68 Exp $ */

/*
 * mainbus: the on-board devices.  Each child in the kernel config is
 * matched and attached through config_search(); devices that sit on an
 * optional card are probed with badbaddr() first, so a missing card
 * just leaves the device unattached.
 */

#include <sys/param.h>
#include <sys/systm.h>
#include <sys/device.h>
#include <sys/reboot.h>

#include <machine/autoconf.h>
#include <machine/cpu.h>
#include <machine/cmmc68_mem.h>
#include <machine/pitreg.h>
#include <machine/duartreg.h>
#include <machine/fdcreg.h>
#include <machine/lereg.h>

static int mainbus_match(device_t, cfdata_t, void *);
static void mainbus_attach(device_t, device_t, void *);
static int mainbus_search(device_t, cfdata_t, const int *, void *);

CFATTACH_DECL_NEW(mainbus, 0,
    mainbus_match, mainbus_attach, NULL, NULL);

static int mainbus_found;

/*
 * Where each device is, and the register that is probed to see whether
 * it is there at all.  A name that is here more than once is a card
 * that can be fitted more than once, at the addresses its jumpers
 * select: every one that answers is attached, in this order.
 */
static const struct {
	const char *name;
	paddr_t pa;
	u_int probe;
} mainbus_devs[] = {
	{ "pit",	CMMC68_PIT_PA,		PIT_TIVR },
	{ "duart",	CMMC68_DUART_PA,	DU_SRA },
	{ "duart",	CMMC68_DUART1_PA,	DU_SRA },
	{ "duart",	CMMC68_DUART2_PA,	DU_SRA },
	{ "duart",	CMMC68_DUART3_PA,	DU_SRA },
	{ "dmac",	CMMC68_DMAC_PA,		0 },		/* CSR */
	{ "fdc",	CMMC68_FDC_PA,		FDC_STATUS },
	{ "le",		CMMC68_LE_PA,		LE_CARD_STATUS },
	{ "le",		CMMC68_LE1_PA,		LE_CARD_STATUS },
	{ "fpu",	CMMC68_FPU_PA,		0 },
	{ "snd",	CMMC68_SND_PA,		0x803 },	/* STATUS */
};

/*
 * The console gets the devices that work as "name@address" in fixed
 * columns, four to a line: each driver calls mainbus_note() at the end
 * of a successful attach.  See cpu_configure().  Nothing of this goes
 * to the message buffer, which has the usual line per device.
 */
#define	MAINBUS_NCOL	4
#define	MAINBUS_COLW	17

static paddr_t mainbus_pa;	/* of the device that is attaching */
static int mainbus_ncell;	/* cells printed so far */
static int mainbus_pad;		/* blanks owed before the next cell */

static bool
mainbus_packed(void)
{
	return (boothowto & (AB_SILENT|AB_VERBOSE)) == AB_SILENT;
}

void
mainbus_note(device_t dev)
{
	char buf[MAINBUS_COLW];

	if (!mainbus_packed())
		return;
	if (mainbus_ncell > 0 && mainbus_ncell % MAINBUS_NCOL == 0) {
		/* next line, under the first cell ("mainbus0: ") */
		printf_nolog("\n%*s", 10, "");
		mainbus_pad = 0;
	}
	snprintf(buf, sizeof(buf), "%s@%06lx", device_xname(dev),
	    (unsigned long)mainbus_pa);
	printf_nolog("%*s%s", mainbus_pad, "", buf);
	mainbus_pad = MAINBUS_COLW - strlen(buf);
	mainbus_ncell++;
}

static int
mainbus_match(device_t parent, cfdata_t cf, void *aux)
{
	return !mainbus_found;
}

static void
mainbus_attach(device_t parent, device_t self, void *aux)
{
	mainbus_found = 1;
	aprint_normal("\n");

	if (mainbus_packed())
		printf_nolog("%s: ", device_xname(self));
	config_search(self, NULL, CFARGS(.search = mainbus_search));
	if (mainbus_packed())
		printf_nolog("\n");
}

static int
mainbus_search(device_t parent, cfdata_t cf, const int *ldesc, void *aux)
{
	struct mainbus_attach_args ma;
	bool found = false;
	u_int i;

	for (i = 0; i < __arraycount(mainbus_devs); i++) {
		if (strcmp(cf->cf_name, mainbus_devs[i].name) != 0)
			continue;
		ma.ma_pa = mainbus_pa = mainbus_devs[i].pa;
		if (badbaddr((void *)(ma.ma_pa + mainbus_devs[i].probe)))
			continue;
		if (config_probe(parent, cf, &ma)) {
			config_attach(parent, cf, &ma, NULL, CFARGS_NONE);
			found = true;
		}
	}
	if (!found)
		aprint_normal("%s: not present\n", cf->cf_name);
	return 0;
}

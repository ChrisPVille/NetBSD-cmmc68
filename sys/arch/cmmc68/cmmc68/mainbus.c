/*	$NetBSD: mainbus.c,v 1.1 2024/01/01 00:00:00 cmmc68 Exp $ */

/*
 * mainbus: the on-board devices.  Each child in the kernel config is
 * matched and attached through config_search(); every device is on a
 * card, which is looked for first, so a missing card just leaves the
 * device unattached.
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

static int mainbus_match(device_t, cfdata_t, void *);
static void mainbus_attach(device_t, device_t, void *);
static int mainbus_search(device_t, cfdata_t, const int *, void *);

CFATTACH_DECL_NEW(mainbus, 0,
    mainbus_match, mainbus_attach, NULL, NULL);

static int mainbus_found;

/*
 * Cards sit in two pools of slots, at addresses their jumpers set:
 * sixteen of 4 KB at 0xFD0000-0xFDFFFF and four of 64 KB at
 * 0xF80000-0xFBFFFF.  A card says what it is with one read-only byte,
 * its identifier, at the last (odd) address of its slot (hw/TODO.md in
 * the hardware repository, SYS-3), and is attached wherever it is
 * found.  Two cards of one kind are units in order of rising address.
 *
 * Three cards have no identifier yet.  They are found as they always
 * were, at one address, when the register named here answers.  A slot
 * taken that way is never read for an identifier: the old card has a
 * register there (register 15 of the MC68681 stops its counter), and
 * what it returns could pass for another card's identifier.  So no
 * other card is found in one of those three slots.  When such a card
 * gets its identifier, its line moves to the second table.  This is
 * what the monitor does too (monitor/src/cards.c).
 */
static const struct {
	const char *name;
	paddr_t pa;
	u_int probe;
} mainbus_fixed[] = {
	{ "pit",	CMMC68_PIT_PA,		PIT_TIVR },
	{ "duart",	CMMC68_DUART_PA,	DU_SRA },
	{ "fpu",	CMMC68_FPU_PA,		0 },
};

static const struct {
	const char *name;
	uint8_t id;
} mainbus_ids[] = {
	{ "snd",	CMMC68_ID_SOUND },
	{ "dmac",	CMMC68_ID_DMA },
	{ "fdc",	CMMC68_ID_FLOPPY },
	{ "esp",	CMMC68_ID_SCSI },
	{ "le",		CMMC68_ID_ETHERNET },
};

/* What each slot holds, by rising address: an identifier, or 0 */
static uint8_t mainbus_slot[CMMC68_NSLOTS];

static paddr_t
mainbus_slot_pa(u_int s)
{
	return s < CMMC68_NSLOTS_64K ?
	    CMMC68_SLOT_64K_PA + ((paddr_t)s << 16) :
	    CMMC68_SLOT_4K_PA + ((paddr_t)(s - CMMC68_NSLOTS_64K) << 12);
}

static void
mainbus_scan(void)
{
	volatile uint8_t *idp;
	paddr_t pa;
	u_int s, i;
	uint8_t id;

	for (s = 0; s < CMMC68_NSLOTS; s++) {
		pa = mainbus_slot_pa(s);
		for (i = 0; i < __arraycount(mainbus_fixed); i++) {
			if (mainbus_fixed[i].pa == pa && !badbaddr(
			    (void *)(pa + mainbus_fixed[i].probe)))
				break;
		}
		if (i < __arraycount(mainbus_fixed))
			continue;	/* an old card: not read */
		idp = (volatile uint8_t *)(pa +
		    (s < CMMC68_NSLOTS_64K ? 0xffff : 0xfff));
		if (badbaddr(__UNVOLATILE(idp)))
			continue;
		id = *idp;
		if (id == 0xff)
			continue;	/* a bus that floated */
		mainbus_slot[s] = id;
		for (i = 0; i < __arraycount(mainbus_ids); i++) {
			if (mainbus_ids[i].id == id)
				break;
		}
		if (id != 0 && i == __arraycount(mainbus_ids))
			aprint_verbose("mainbus0: card with identifier "
			    "%#x at %#lx, no driver\n", id, (u_long)pa);
	}
}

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

	mainbus_scan();
	if (mainbus_packed())
		printf_nolog("%s: ", device_xname(self));
	config_search(self, NULL, CFARGS(.search = mainbus_search));
	if (mainbus_packed())
		printf_nolog("\n");
}

static bool
mainbus_try(device_t parent, cfdata_t cf, paddr_t pa)
{
	struct mainbus_attach_args ma;

	ma.ma_pa = mainbus_pa = pa;
	if (!config_probe(parent, cf, &ma))
		return false;
	config_attach(parent, cf, &ma, NULL, CFARGS_NONE);
	return true;
}

static int
mainbus_search(device_t parent, cfdata_t cf, const int *ldesc, void *aux)
{
	bool found = false;
	u_int i, s;

	for (i = 0; i < __arraycount(mainbus_fixed); i++) {
		if (strcmp(cf->cf_name, mainbus_fixed[i].name) != 0)
			continue;
		if (badbaddr((void *)(mainbus_fixed[i].pa +
		    mainbus_fixed[i].probe)))
			continue;
		found |= mainbus_try(parent, cf, mainbus_fixed[i].pa);
	}
	for (i = 0; i < __arraycount(mainbus_ids); i++) {
		if (strcmp(cf->cf_name, mainbus_ids[i].name) != 0)
			continue;
		for (s = 0; s < CMMC68_NSLOTS; s++) {
			if (mainbus_slot[s] == mainbus_ids[i].id)
				found |= mainbus_try(parent, cf,
				    mainbus_slot_pa(s));
		}
	}
	if (!found)
		aprint_normal("%s: not present\n", cf->cf_name);
	return 0;
}

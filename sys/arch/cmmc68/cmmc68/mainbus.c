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
 * its identifier, at the last (odd) address of its slot
 * (docs/SYSTEM_RULES.md in the hardware repository, section 1), and is
 * attached wherever it is found.  Two cards of one kind are units in
 * order of rising address.  No card is looked for at a fixed address:
 * a serial, PI/T or FPU card from before it had an identifier is not
 * found.
 */
static const struct {
	const char *name;
	uint8_t id;
} mainbus_ids[] = {
	{ "duart",	CMMC68_ID_SERIAL },
	{ "pit",	CMMC68_ID_PIT },
	{ "fpu",	CMMC68_ID_FPU },
	{ "snd",	CMMC68_ID_SOUND },
	{ "dmac",	CMMC68_ID_DMA },
	{ "fdc",	CMMC68_ID_FLOPPY },
	{ "esp",	CMMC68_ID_SCSI },
	{ "le",		CMMC68_ID_ETHERNET },
};

/* What each slot holds, by rising address: an identifier, or 0 */
static uint8_t mainbus_slot[CMMC68_NSLOTS];
static bool mainbus_scanned;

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
	u_int s;
	uint8_t id;

	if (mainbus_scanned)
		return;
	mainbus_scanned = true;
	for (s = 0; s < CMMC68_NSLOTS; s++) {
		pa = mainbus_slot_pa(s);
		idp = (volatile uint8_t *)(pa +
		    (s < CMMC68_NSLOTS_64K ? 0xffff : 0xfff));
		if (badbaddr(__UNVOLATILE(idp)))
			continue;
		id = *idp;
		if (id == 0xff)
			continue;	/* a bus that floated */
		mainbus_slot[s] = id;
	}
}

/*
 * Where the first card with this identifier is, or 0.  consinit() asks
 * for the serial card with it, long before autoconfiguration: the
 * slots are read the first time anybody asks (bus errors are caught
 * from vec_init() on).
 */
paddr_t
mainbus_card_pa(uint8_t id)
{
	u_int s;

	mainbus_scan();
	for (s = 0; s < CMMC68_NSLOTS; s++) {
		if (mainbus_slot[s] == id)
			return mainbus_slot_pa(s);
	}
	return 0;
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
	for (u_int s = 0; s < CMMC68_NSLOTS; s++) {
		u_int i;

		for (i = 0; i < __arraycount(mainbus_ids); i++) {
			if (mainbus_ids[i].id == mainbus_slot[s])
				break;
		}
		if (mainbus_slot[s] != 0 && i == __arraycount(mainbus_ids))
			aprint_verbose_dev(self, "card with identifier %#x "
			    "at %#lx, no driver\n", mainbus_slot[s],
			    (u_long)mainbus_slot_pa(s));
	}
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

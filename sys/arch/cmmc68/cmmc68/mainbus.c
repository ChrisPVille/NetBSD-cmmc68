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
#include <sys/stdarg.h>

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
 * Add to the one console line that lists all devices; see
 * cpu_configure().  Nothing goes to the message buffer, which has the
 * usual line per device.
 */
void
mainbus_note(const char *fmt, ...)
{
	char buf[64];
	va_list ap;

	if ((boothowto & (AB_SILENT|AB_VERBOSE)) != AB_SILENT)
		return;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	printf_nolog("%s", buf);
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

	mainbus_note("%s:", device_xname(self));
	config_search(self, NULL, CFARGS(.search = mainbus_search));
	mainbus_note("\n");
}

/*
 * Probe address of each optional device; NULL for devices that are
 * always present.
 */
static void *
mainbus_probe_addr(const char *name)
{
	if (strcmp(name, "pit") == 0)
		return (void *)(PIT_BASE + PIT_TIVR);
	if (strcmp(name, "duart") == 0)
		return (void *)(DUART_BASE + DU_SRA);
	if (strcmp(name, "fpu") == 0)
		return (void *)CMMC68_FPU_PA;
	return NULL;
}

static int
mainbus_search(device_t parent, cfdata_t cf, const int *ldesc, void *aux)
{
	void *pa = mainbus_probe_addr(cf->cf_name);

	if (pa != NULL && badbaddr(pa)) {
		aprint_normal("%s: not present\n", cf->cf_name);
		mainbus_note(" %s (absent)", cf->cf_name);
		return 0;
	}
	if (config_probe(parent, cf, NULL))
		config_attach(parent, cf, NULL, NULL, CFARGS_NONE);
	return 0;
}

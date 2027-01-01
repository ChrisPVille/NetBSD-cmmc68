/*	$NetBSD: machdep.c,v 1.1 2024/01/01 00:00:00 cmmc68 Exp $	*/

/*
 * Copyright (c) 2024 The NetBSD Foundation, Inc.
 * All rights reserved.
 *
 * Machine-dependent code for CMMC68 (MC68010 with custom MMU)
 */

#include <sys/param.h>
#include <sys/systm.h>
#include <sys/cpu.h>
#include <sys/reboot.h>
#include <sys/exec.h>
#include <sys/proc.h>
#include <sys/vnode.h>
#include <sys/device.h>
#include <sys/conf.h>
#include <sys/vmem.h>
#include <sys/sysctl.h>

#include <uvm/uvm_extern.h>
#include <uvm/uvm_map.h>

#include <machine/autoconf.h>
#include <machine/cmmc68_mem.h>
#include <machine/vmparam.h>
#include <machine/frame.h>

#include <machine/cpu.h>
#include <m68k/seglist.h>
#include <m68k/vectors.h>

#include <dev/cons.h>
#include <dev/md.h>
#include <dev/mm.h>

#include "opt_md.h"

#include <machine/duartreg.h>

/*
 * machine[], machine_arch[], setregs(), cpu_exec_aout_makecmds() and
 * mm_md_physacc() (which goes by phys_seg_list[], filled in by the RAM
 * probe in pmap.c) are in m68k/m68k/m68k_machdep.c.
 */

/*
 * DUART polled console, on the first serial card: mainbus finds it by
 * its identifier, as the bootloader did.  The bootloader has set
 * channel A to CMMC68_CONS_BAUD 8N1 with the transmitter and the receiver on, and
 * printed on it; duart_attach() sets both channels up again later.
 */
volatile uint8_t *cmmc68_cons_regs;	/* the first serial card */

static void
duart_cnputc(dev_t dev, int c)
{
	volatile uint8_t *du = cmmc68_cons_regs;

	if (du == NULL)
		return;

	/* Wait for TX ready */
	while ((du[DU_SRA] & SR_TXRDY) == 0)
		;
	du[DU_THRA] = c;
}

static int
duart_cngetc(dev_t dev)
{
	volatile uint8_t *du = cmmc68_cons_regs;

	if (du == NULL)
		return -1;
	/* Wait for RX ready */
	while ((du[DU_SRA] & SR_RXRDY) == 0)
		;
	return du[DU_RHRA];
}

static void
duart_cnpollc(dev_t dev, int on)
{
}

static struct consdev duart_consdev = {
	.cn_putc = duart_cnputc,
	.cn_getc = duart_cngetc,
	.cn_pollc = duart_cnpollc,
	.cn_dev = 0,	/* Initialized to makedev(14,0) in consinit */
	.cn_pri = CN_REMOTE,
};

/*
 * Function prototypes
 */
void cmmc68_monitor_vectors(void);
void machine_init(void);

/*
 * Bootloader handoff (saved in locore.s _start)
 */
extern volatile uint32_t cmmc68_image_pa;	/* MRAM image base */
extern volatile uint32_t cmmc68_boot_flags;	/* CMMC68_BOOT_* */

/*
 * The kernel's crypto self-tests (entropy pool, random generator,
 * BLAKE2s) take 10 s at 8 MHz.  With SELFTEST_ON_REQUEST they run
 * only when this is set, by the bootloader's [t]est key.
 */
int selftest_requested;
extern volatile uint32_t ramdisk_size;		/* root image size */
extern volatile uint32_t ramdisk_pa;		/* root image PA (MRAM) */

/* Kernel placement (pmap.c) */
extern paddr_t kernel_text_pa, kernel_data_pa;
extern vaddr_t kernel_static_end;

/* kernel_map counts the whole kmem arena as allocated */
static int
cmmc68_kva_free(void)
{
	return (vm_map_max(kernel_map) - vm_map_min(kernel_map) -
	    kernel_map->size) / 1024;
}

static int
cmmc68_kmem_free(void)
{
	return vmem_size(kmem_arena, VMEM_FREE) / 1024;
}

/* Stack guard size for exec (kern/exec_subr.c, sysctl vm.guard_size) */
extern unsigned int user_stack_guard_size;

/*
 * Kernel image boundaries (locore.s, kern.ldscript)
 */
extern char kernel_text[];
extern char etext[];
extern char edata[];
extern char end[];

/*
 * Halt the system (called from cpu_reboot_common() in m68k_machdep.c,
 * which does the sync, shutdown hooks and dump first).
 */
void
machine_halt(void)
{
        printf("System halted.\n");

        /* Disable interrupts and halt */
        __asm__ volatile("oriw #0x0700, %sr");
        for (;;)
                __asm__ volatile("stop #0x2700");
}

/*
 * Reboot (called from cpu_reboot_common()).
 *
 * The 'reset' instruction clears the MMU control register, putting
 * the MMU into bypass mode (VA = PA), so the kernel's own text is no
 * longer reachable once it has run.  It is therefore executed from a
 * small trampoline in the monitor's SRAM at 0xFF0000, which is
 * identity mapped (VA = PA with and without the MMU).
 */
void
machine_reboot(int howto, char *bootstr)
{
        volatile uint16_t *tramp;

        /*
         * The monitor reports on its own console (the MFP), not on the
         * DUART, and counts down for about 5 seconds before it autoboots,
         * so say what the silence on this console is.
         */
        printf("restarting through the ROM monitor; it autoboots after "
            "a few seconds\n");

        /* Disable interrupts */
        __asm__ volatile("oriw #0x0700, %%sr" ::: "cc");

        /*
         * Reboot through the ROM monitor: "reset" re-enables the ROM
         * overlay at 0x0, so the monitor's cold entry is the only sane
         * continuation; it autoboots the image resident in MRAM again,
         * so nothing has to be downloaded.  The trampoline is written
         * to the monitor's SRAM (identity mapped I/O range), which the
         * monitor reinitialises anyway.
         *   0x4E70       reset
         *   0x4EF9       jmp abs.l CMMC68_MON_ENTRY
         */
        tramp = (volatile uint16_t *)CMMC68_MON_SRAM_PA;
        tramp[0] = 0x4E70;     /* reset */
        tramp[1] = 0x4EF9;     /* jmp abs.l */
        tramp[2] = (uint16_t)(CMMC68_MON_ENTRY >> 16);
        tramp[3] = (uint16_t)CMMC68_MON_ENTRY;

        /* (The monitor's SRAM is executable: it has code of its own there) */

        /* Jump to trampoline */
        ((void (*)(void))CMMC68_MON_SRAM_PA)();

        /* NOTREACHED */
        for (;;);
}

/*
 * /dev/kmem access check.
 *
 * The static kernel image is decided here, because kernel_map only
 * holds a placeholder for it (uvm_km_bootstrap()): all of it may be read, and
 * all but rodata, which is a read-only mapping of MRAM, may be
 * written.  The image as /dev/kmem has it starts at etext: text is in
 * the context the kernel is fetched through and at no address a data
 * cycle reaches (/dev/mem has it, in the MRAM kernel slot).
 * Dynamic KVA is left to uvm_kernacc(), which also turns
 * down everything outside kernel_map: the pmap's scratch slots and
 * the I/O space, where a stray read could disturb a device.  (No
 * address here is a process's: the kernel has its own address space.)
 */
int
mm_md_kernacc(void *ptr, vm_prot_t prot, bool *handled)
{
	extern char __data_start[];
	vaddr_t va = (vaddr_t)ptr;

	/* below etext the addresses are dynamic KVA: text is not there */
	if (va < (vaddr_t)etext || va >= kernel_static_end) {
		*handled = false;
		return 0;
	}
	*handled = true;
	if ((prot & VM_PROT_WRITE) != 0 && va < (vaddr_t)__data_start)
		return EFAULT;
	return 0;
}

/*
 * Text of a process has been written (ptrace, exec): the MC68010 has
 * no cache to flush.
 */
void
pmap_procwr(struct proc *p, vaddr_t va, size_t len)
{
}

/*
 * CPU startup (called from init_main.c)
 */
void
cpu_startup(void)
{
	/*
	 * Reduce softint memory from 32KB to 8KB.
	 * Safe because cpu_startup() runs before softint_init().
	 */
	extern u_int softint_bytes, bufpages;
	softint_bytes = 8192;

	/*
	 * The MI default stack guard is 1 MB, a sixteenth of the user
	 * VA; one 64 KB guard below the stack is plenty here.
	 */
	user_stack_guard_size = CMMC68_USER_STACK_GUARD;

	/*
	 * What depends on the RAM found (13 MB, or 138 MB with the SDRAM
	 * card): at most one process for 128 KB, up to the NPROC of the
	 * configuration, and a 64th of it for the buffer cache, between
	 * 128 KB and 2 MB.  procinit() and bufinit() come after this.
	 */
	maxproc = MIN(maxproc, MAX(40, (int)(ctob(physmem) / (128 * 1024))));
	if (bufpages == 0)
		bufpages = MIN(MAX(physmem / 64, btoc(128 * 1024)),
		    btoc(2 * 1024 * 1024));

	/*
	 * The kernel's text is fetched through a context of its own
	 * (CMMC68_CTX_KTEXT) and is not mapped where data cycles go, so
	 * the addresses it has there are free.  uvm_km_bootstrap()
	 * reserved the whole image in kernel_map: let that part go.
	 * (The image's entry is a static one that cannot be freed.  Cut
	 * at etext first, it keeps what stays, and what goes is an
	 * entry from the pool.)
	 */
	{
		struct vm_map_entry *entry;

		vm_map_lock(kernel_map);
		if (!uvm_map_lookup_entry(kernel_map, VM_MIN_KERNEL_ADDRESS,
		    &entry))
			panic("cpu_startup: no map entry for the kernel");
		uvm_map_clip_start(kernel_map, entry, (vaddr_t)etext);
		vm_map_unlock(kernel_map);
		uvm_unmap(kernel_map, VM_MIN_KERNEL_ADDRESS, (vaddr_t)etext);
	}

	/*
	 * FPU, model, phys_map (arch/m68k/m68k/m68k_machdep.c); the banner
	 * comes from cpu_startup_print_banner() below.
	 */
	cpu_startup_common();
}

/*
 * The start-up banner, called from cpu_startup_common().  A whole boot
 * has to fit a 24 line terminal, so the console gets three packed
 * lines; the copyright and the details of the layout go to the message
 * buffer (dmesg) only, as would a boot -v put them on the console.
 */
void
cpu_startup_print_banner(void)
{
	const char *sep = "RAM ";

	aprint_verbose("%s", copyright);
	printf("%.*s\n", (int)strcspn(version, "\n"), version);
	aprint_verbose("%s", version + strcspn(version, "\n") + 1);

	printf("%s: MC68010 8 MHz, custom MMU, ", cpu_getmodel());
	/* What the RAM probe found (pmap_ram_init()) */
	for (int i = 0; i < VM_PHYSSEG_MAX; i++) {
		if (phys_seg_list[i].ps_start == phys_seg_list[i].ps_end)
			break;
		printf("%s%06lx-%06lx", sep,
		    (unsigned long)phys_seg_list[i].ps_start,
		    (unsigned long)phys_seg_list[i].ps_end - 1);
		sep = ", ";
	}
	printf(" (%luK, %luK free)\n",
	    (unsigned long)ctob(physmem) / 1024,
	    (unsigned long)ptoa(uvm_availmem(false)) / 1024);

	printf("kernel: text %luK data %luK bss %luK",
	    (unsigned long)(etext - kernel_text) / 1024,
	    (unsigned long)(edata - etext) / 1024,
	    (unsigned long)(end - edata) / 1024);
	if (ramdisk_size > 0)
		printf("; root image %luK at %06lx (read-only)",
		    (unsigned long)ramdisk_size / 1024,
		    (unsigned long)ramdisk_pa);
	printf("\n");

	aprint_verbose("image=0x%lx text_pa=0x%lx data_pa=0x%lx\n",
	    (unsigned long)cmmc68_image_pa,
	    (unsigned long)kernel_text_pa,
	    (unsigned long)kernel_data_pa);
	aprint_verbose("virtual_avail=0x%lx virtual_end=0x%lx\n",
	    (unsigned long)virtual_avail,
	    (unsigned long)virtual_end);
	aprint_verbose("free KVA: kernel_map %dKB, kmem arena %dKB\n",
	    cmmc68_kva_free(), cmmc68_kmem_free());
}

/*
 * Free kernel VA in KB, as sysctl machdep.kva_free and machdep.kmem_free.
 * Kernel VA is small (see the budget in <machine/param.h>) and
 * allocations sleep when it runs out, so it is worth being able to look.
 */
static int
sysctl_machdep_kvafree(SYSCTLFN_ARGS)
{
	struct sysctlnode node = *rnode;
	int kb = rnode->sysctl_data != NULL ?
	    cmmc68_kmem_free() : cmmc68_kva_free();

	node.sysctl_data = &kb;
	return sysctl_lookup(SYSCTLFN_CALL(&node));
}

SYSCTL_SETUP(sysctl_machdep_setup, "sysctl machdep subtree setup")
{
	static int kmem;	/* tells the two nodes apart */

	sysctl_createv(clog, 0, NULL, NULL, CTLFLAG_PERMANENT,
	    CTLTYPE_NODE, "machdep", NULL, NULL, 0, NULL, 0,
	    CTL_MACHDEP, CTL_EOL);
	sysctl_createv(clog, 0, NULL, NULL, CTLFLAG_PERMANENT,
	    CTLTYPE_INT, "kva_free",
	    SYSCTL_DESCR("Free kernel_map address space, KB"),
	    sysctl_machdep_kvafree, 0, NULL, 0,
	    CTL_MACHDEP, CTL_CREATE, CTL_EOL);
	sysctl_createv(clog, 0, NULL, NULL, CTLFLAG_PERMANENT,
	    CTLTYPE_INT, "kmem_free",
	    SYSCTL_DESCR("Free kmem arena address space, KB"),
	    sysctl_machdep_kvafree, 0, &kmem, 0,
	    CTL_MACHDEP, CTL_CREATE, CTL_EOL);
	/* rcinit(8) reads this: on a test boot /etc/rc runs /etc/rc.test */
	sysctl_createv(clog, 0, NULL, NULL, CTLFLAG_PERMANENT,
	    CTLTYPE_INT, "selftest",
	    SYSCTL_DESCR("Test boot (t at the bootloader's prompt)"),
	    NULL, 0, &selftest_requested, 0,
	    CTL_MACHDEP, CTL_CREATE, CTL_EOL);
}

/*
 * Model string for hw.model (called from cpu_startup_common()).
 */
void
machine_set_model(void)
{
	cpu_setmodel("CMMC-68");
}

/*
 * Initialize console (called from init_main.c)
 */
void
consinit(void)
{
	cmmc68_cons_regs =
	    (volatile uint8_t *)mainbus_card_pa(CMMC68_ID_SERIAL);
	duart_consdev.cn_dev = makedev(14, 0);	/* duart cdevsw, channel A */
	cn_set_tab(&duart_consdev);
}

/*
 * There is no dump device: nothing to configure, and a crash dump
 * (RB_DUMP from cpu_reboot_common()) is refused.
 */
void
cpu_dumpconf(void)
{
}

void
dumpsys(void)
{
	printf("dump: not supported\n");
}

/*
 * Forward the MFP interrupt vectors (64-79) to the ROM monitor.
 *
 * The MC68901 MFP is wired to IRQ 7 and belongs to the monitor: its Timer A
 * (cmm register sampler), TX-empty and RX handlers keep the monitor usable
 * while the kernel runs.  vec_init() has just replaced VBR with the kernel
 * table; copy the monitor's entries from the table that was active at entry
 * (saved_vbr, normally the monitor's SRAM copy at 0xFF0000).  Only entries
 * that point into the monitor ROM are taken, so a boot without the monitor
 * (simulator -boot, VBR=0) forwards nothing and the vectors stay on badtrap.
 *
 * Called from locore.s right after vec_init(), before any interrupt can
 * be delivered.
 */
void
cmmc68_monitor_vectors(void)
{
	void **oldtab = saved_vbr;
	uintptr_t tab = (uintptr_t)oldtab;
	int i;

	if (tab < CMMC68_MON_ROM_PA || tab > 0xFFFC00)
		return;

	for (i = VECI_USRVEC_START; i < VECI_USRVEC_START + 16; i++) {
		uintptr_t h = (uintptr_t)oldtab[i];
		if (h >= CMMC68_MON_ROM_PA && h < CMMC68_MON_SRAM_PA)
			vec_set_entry(i, (void *)h);
	}
}

/*
 * Machine-specific initialization, called from locore.s after the pmap
 * bootstrap and before main().
 */
void
machine_init(void)
{
	if (cmmc68_boot_flags & CMMC68_BOOT_SINGLE)
		boothowto |= RB_SINGLE;
	if (cmmc68_boot_flags & CMMC68_BOOT_SELFTEST)
		selftest_requested = 1;
	/*
	 * Root on the first SCSI disk: the bootloader was asked for it,
	 * or found no root image in MRAM.  cpu_rootconf() names it.
	 */
	if (cmmc68_boot_flags & CMMC68_BOOT_ROOT_DISK)
		md_is_root = 0;

#ifdef MEMORY_DISK_DYNAMIC
	/*
	 * Configure the md(4) root from the image the bootloader chose.
	 * The root image (initrd or rootfs) stays in MRAM and has no
	 * mapping: with MEMORY_DISK_PHYS, md(4) takes its physical
	 * address and reads it a page at a time through the pmap's
	 * scratch slots (pmap_copy_from_phys), so it costs no KVA.
	 */
	if (ramdisk_size > 0) {
		md_root_setconf((void *)(uintptr_t)ramdisk_pa,
		    (size_t)ramdisk_size);
	}
#endif
}

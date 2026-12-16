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

#include <uvm/uvm_extern.h>
#include <uvm/uvm_map.h>

#include <machine/bootinfo.h>
#include <machine/cmmc68_mem.h>
#include <machine/vmparam.h>
#include <machine/frame.h>

#include <machine/cpu.h>
#include <m68k/vectors.h>

#include <dev/cons.h>
#include <dev/md.h>

#include "opt_md.h"

#include <machine/duartreg.h>

/*
 * Global symbols for kernel
 */
char machine[] = "cmmc68";
/* machine_arch is defined in m68k/m68k/m68k_machdep.c */

/*
 * CPU/MMU/FPU types (m68k standard)
 * These are also defined in locore.s, so we use 'extern' here
 */
extern int cputype;
extern int mmutype;
extern int fputype;

/*
 * VM map for physical memory
 */
struct vm_map *phys_map = NULL;

/*
 * CPU information for primary CPU
 */
struct cpu_info cpu_info_store;

/*
 * Fault information (used by trap handler)
 */
vaddr_t fault_addr;
int fault_code;

/*
 * DUART polled console functions.
 * Minimal channel A setup — runs before duart_attach().
 * Later reinit by the attach routine is safe (full reset sequence).
 */
static void
duart_cons_init(void)
{
	volatile uint8_t *du = DUART_REGS;
	volatile uint8_t *ch = du;	/* Channel A at offset 0 */

	/* Reset channel A */
	ch[DU_CRA] = CR_RST_MR;
	ch[DU_CRA] = CR_RST_RX;
	ch[DU_CRA] = CR_RST_TX;
	ch[DU_CRA] = CR_RST_ERR;

	/* Configure CMMC68_CONS_BAUD 8N1 */
	ch[DU_CRA] = CR_RST_MR;		/* Point to MR1 */
	ch[DU_MRA] = MR1_CS8 | MR1_PNONE;	/* 8-bit, no parity */
	ch[DU_MRA] = MR2_STOP1;		/* 1 stop bit */

	/* Baud rate (ACR set / CSR code from cmmc68_mem.h) */
	du[DU_ACR] = DUART_BAUD_ACR;
	du[DU_CSRA] = DUART_BAUD_CSR;

	/* Disable all interrupts (polled mode) */
	du[DU_IMR] = 0;

	/* Enable TX and RX */
	ch[DU_CRA] = CR_ENA_TX | CR_ENA_RX;
}

static void
duart_cnputc(dev_t dev, int c)
{
	volatile uint8_t *du = DUART_REGS;

	/* Wait for TX ready */
	while ((du[DU_SRA] & SR_TXRDY) == 0)
		;
	du[DU_THRA] = c;
}

static int
duart_cngetc(dev_t dev)
{
	volatile uint8_t *du = DUART_REGS;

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
psize_t physmem_size(void);
void initcpu(void);
void identifycpu(void);
void cpu_halt(void);
void cpu_reboot(int, char *);
void setregs(struct lwp *, struct exec_package *, vaddr_t);
u_int cpu_frequency(void);
int mm_md_physacc(paddr_t, vm_prot_t);
int mm_md_kernacc(void *, vm_prot_t, bool *);
void cpu_startup(void);
void consinit(void);
void cpu_dumpconf(void);
int cpu_exec_aout_makecmds(struct lwp *, struct exec_package *);
void machine_userret(struct lwp *);
int sys_sysarch(struct lwp *, void *, register_t *);
void straytrap(int, u_short);
void cmmc68_monitor_vectors(void);
void machine_init(paddr_t);

/*
 * badaddr — probe a word (16-bit) address, return 1 if bus error.
 * Used to detect optional hardware before accessing registers.
 */
int
badaddr(void *addr)
{
	int i;
	label_t faultbuf;

	nofault = (int *)&faultbuf;
	if (setjmp((label_t *)nofault)) {
		nofault = NULL;
		return 1;
	}
	i = *(volatile short *)addr;
	__USE(i);
	nofault = NULL;
	return 0;
}

/*
 * badbaddr — probe a byte (8-bit) address, return 1 if bus error.
 */
int
badbaddr(void *addr)
{
	int i;
	label_t faultbuf;

	nofault = (int *)&faultbuf;
	if (setjmp((label_t *)nofault)) {
		nofault = NULL;
		return 1;
	}
	i = *(volatile char *)addr;
	__USE(i);
	nofault = NULL;
	return 0;
}

/*
 * Bootloader handoff (saved in locore.s _start)
 */
extern volatile uint32_t cmmc68_image_pa;	/* MRAM image base */
extern volatile uint32_t cmmc68_boot_flags;	/* CMMC68_BOOT_* */
extern volatile uint32_t ramdisk_size;		/* root image size */
extern volatile uint32_t ramdisk_pa;		/* root image PA (MRAM) */

/* Kernel placement (pmap.c) */
extern paddr_t kernel_text_pa, kernel_data_pa;

/* Stack guard size for exec (kern/exec_subr.c, sysctl vm.guard_size) */
extern unsigned int user_stack_guard_size;

/*
 * Boot information
 */
struct bootinfo bootinfo;

/*
 * CPU identification
 */
const char cpu_model[] = "MC68010";

/*
 * Startup data  
 */
extern char kernel_text[];
extern char etext[];
extern char edata[];
extern char end[];

/*
 * Available memory range
 */
int avail_start, avail_end;

/*
 * Initialize boot information
 */
void
bootinfo_init(void)
{
	bootinfo.bi_memsize = CMMC68_RAM_END;	/* 8 MB MRAM + 4 MB SRAM */
	bootinfo.bi_kernelstart = (uint32_t)kernel_text;
	bootinfo.bi_kernelend = (uint32_t)end;
	bootinfo.bi_ramdisk_pa = ramdisk_pa;
	bootinfo.bi_ramdisk_size = ramdisk_size;
}

/*
 * Stray trap handler
 */
void
straytrap(int pc, u_short evec)
{
        printf("unexpected trap (vector offset %x) from %x\n",
            evec & 0xFFF, pc);
}

/*
 * Identify CPU
 */
void
identifycpu(void)
{
        printf("CPU: %s\n", cpu_model);
        printf("  Clock: 8 MHz\n");
        printf("  MMU: Custom CMMC68 MMU\n");
}

/*
 * Halt the system
 */
void
cpu_halt(void)
{
        printf("System halted.\n");

        /* Disable interrupts and halt */
        __asm__ volatile("oriw #0x0700, %sr");
        for (;;)
                __asm__ volatile("stop #0x2700");
}

/*
 * System reboot
 *
 * The 'reset' instruction clears the MMU context register, putting
 * the MMU into bypass mode (VA = PA).  After that, code at kernel VA
 * (0xC0XXXX mapped to PA 0x400000+) is no longer reachable.
 *
 * Solution: write a small trampoline to monitor SRAM at 0xFF0000,
 * which is identity-mapped (VA = PA both with and without MMU).
 * The trampoline executes 'reset' then jumps to the bootloader
 * entry at PA 0xFE0200.
 */
void
cpu_reboot(int howto, char *bootstr)
{
        volatile uint16_t *tramp;

        if (howto & RB_HALT) {
                cpu_halt();
        }

        printf("Rebooting...\n");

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

        /* Jump to trampoline */
        ((void (*)(void))CMMC68_MON_SRAM_PA)();

        /* NOTREACHED */
        for (;;);
}

/*
 * Set up registers for exec
 * Note: This is implemented in m68k/m68k/m68k_machdep.c
 */

/*
 * CPU frequency
 */
u_int
cpu_frequency(void)
{
        return 8000000;  /* 8 MHz */
}

/*
 * Check physical memory access
 */
int
mm_md_physacc(paddr_t pa, vm_prot_t prot)
{
        /* Allow access to all physical memory for now */
        /* TODO: Add proper bounds checking */
        return 0;
}

/*
 * Check kernel memory access
 */
int
mm_md_kernacc(void *ptr, vm_prot_t prot, bool *handled)
{
        /* Allow access to all kernel memory for now */
        /* TODO: Add proper bounds checking */
        *handled = true;
        return 0;
}

/*
 * Write to process memory (for ptrace)
 */
void
pmap_procwr(struct proc *p, vaddr_t va, size_t len)
{
        /* TODO: Implement cache flush after write */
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
	extern u_int softint_bytes;
	softint_bytes = 8192;

        printf("cpu_startup: CMMC68 kernel starting\n");
        printf("  image=0x%lx text_pa=0x%lx data_pa=0x%lx\n",
            (unsigned long)cmmc68_image_pa,
            (unsigned long)kernel_text_pa,
            (unsigned long)kernel_data_pa);
        printf("  virtual_avail=0x%lx virtual_end=0x%lx\n",
            (unsigned long)virtual_avail,
            (unsigned long)virtual_end);
        printf("  physmem=%d avail=%d\n", (int)physmem, uvm_availmem(false));
        if (ramdisk_size > 0)
                printf("  root image: pa=0x%lx size=%lu (read-only, unmapped)\n",
                    (unsigned long)ramdisk_pa,
                    (unsigned long)ramdisk_size);

	/*
	 * The MI default stack guard (1 MB) would eat a seventh of the
	 * 7 MB user VA; one 64 KB guard below the stack is plenty here.
	 */
	user_stack_guard_size = CMMC68_USER_STACK_GUARD;

        identifycpu();

        /* HACK: MMU rev1 EX bit bug workaround active */
        printf("  HACK: MMU rev1 — PTE_EX forced on all pages (no NX)\n");

        printf("  text=%lu data=%lu bss=%lu\n",
            (unsigned long)(etext - kernel_text),
            (unsigned long)(edata - etext),
            (unsigned long)(end - edata));
        printf("Initializing kernel subsystems...\n");
        /* kernel_map counts the whole kmem arena as allocated */
        printf("  free KVA: kernel_map %luKB, kmem arena %luKB\n",
            (unsigned long)(vm_map_max(kernel_map) - vm_map_min(kernel_map) -
            kernel_map->size) / 1024,
            (unsigned long)vmem_size(kmem_arena, VMEM_FREE) / 1024);
}

/*
 * Initialize console (called from init_main.c)
 */
void
consinit(void)
{
	duart_cons_init();
	duart_consdev.cn_dev = makedev(14, 0);	/* duart cdevsw, channel A */
	cn_set_tab(&duart_consdev);
}

/*
 * Configure dump device
 */
void
cpu_dumpconf(void)
{
        /* TODO: Configure dump device */
}

/*
 * Execute a.out binary (legacy)
 */
int
cpu_exec_aout_makecmds(struct lwp *l, struct exec_package *e)
{
        /* Not supported */
        return ENOEXEC;
}

/*
 * Return to user mode
 */
void
machine_userret(struct lwp *l)
{
        /* Nothing needed for CMMC68 */
}

/*
 * Machine-specific initialization called from locore.s after MMU enabled
 * This is called with the next physical address after kernel
 */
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

void
machine_init(paddr_t nextpa)
{
	/* Initialize boot information */
	bootinfo_init();

	if (cmmc68_boot_flags & CMMC68_BOOT_SINGLE)
		boothowto |= RB_SINGLE;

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

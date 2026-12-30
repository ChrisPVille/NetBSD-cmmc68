/*      $NetBSD: locore.s,v 1.2 2024/01/01 00:00:00 cmmc68 Exp $      */

/*
 * Copyright (c) 1988 University of Utah.
 * Copyright (c) 1980, 1990, 1993
 *      The Regents of the University of California.  All rights reserved.
 *
 * This code is derived from software contributed to Berkeley by
 * the Systems Programming Group of the University of Utah Computer
 * Science Department.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 * 3. Neither the name of the University nor the names of its contributors
 *    may be used to endorse or promote products derived from this software
 *    without specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE REGENTS AND CONTRIBUTORS ``AS IS'' AND
 * ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED.  IN NO EVENT SHALL THE REGENTS OR CONTRIBUTORS BE LIABLE
 * FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 * DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS
 * OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
 * HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
 * LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
 * OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF
 * SUCH DAMAGE.
 *
 * from: Utah $Hdr: locore.s 1.66 92/12/22$
 *
 *      @(#)locore.s    8.6 (Berkeley) 5/27/94
 */

/*
 * Low-level startup code for CMMC68 (MC68010 with custom MMU)
 */

#include "opt_compat_netbsd.h"
#include "opt_compat_sunos.h"
#include "opt_ddb.h"
#include "opt_kgdb.h"
#include "opt_lockdebug.h"
#include "opt_m68k_arch.h"

#include "assym.h"
#include <machine/asm.h>
#include <machine/trap.h>
#include <machine/cmmc68_mem.h>

/*
 * CMMC68 memory map: see <machine/cmmc68_mem.h>.  The kernel has an
 * address space of its own (MMU context 0, and context 1 for what it
 * fetches: text is mapped there only, so no data in .text):
 *   VA 0x010000-0xEFFFFF  the static image at KERNBASE (text/rodata in
 *                         MRAM (RO), data/bss in SRAM), then dynamic KVA
 *   VA 0xF00000-0xFFFFFF  I/O, identity mapped
 *
 * The bootloader enters at KERNBASE with the MMU on (text and rodata
 * still in both contexts) and:
 *   %d1 = MRAM image base PA      %d2 = boot flags (CMMC68_BOOT_*)
 *   %d3 = root image size         %d5 = root image PA
 */

/*
 * The primary CPU's cpu_info and the temporary stack (tmpstk) share the
 * first page of .data; this must come before any other .data.
 */
#include <m68k/m68k/locore_data.s>

	.globl	_C_LABEL(edata)
	.globl	_C_LABEL(etext),_C_LABEL(end)

/*
 * This is for kvm_mkdb, and should be the address of the beginning
 * of the kernel text segment (not necessarily the same as kernbase).
 */
	.text
GLOBAL(kernel_text)

/*
 * start of kernel and .text!
 */
ASENTRY_NOPROFILE(start)
	movw	#PSL_HIGHIPL,%sr	| no interrupts

	/*
	 * The bootloader has already enabled the MMU, so the kernel is
	 * running at its linked address and nothing needs relocating.
	 * Text is read-only (MRAM); .data has been copied to SRAM.
	 *
	 * Save the bootloader handoff.  These globals are in .data, which
	 * the bootloader copied, so they survive the BSS clear below.
	 */
	movl	%d1, _C_LABEL(cmmc68_image_pa)
	movl	%d2, _C_LABEL(cmmc68_boot_flags)
	movl	%d3, _C_LABEL(ramdisk_size)
	movl	%d5, _C_LABEL(ramdisk_pa)

	lea	_ASM_LABEL(tmpstk),%sp	| give ourselves a temporary stack

	lea	_C_LABEL(edata),%a0	| clear out BSS
	movl	#_C_LABEL(end) - 4, %d0 | (must be <= 256 kB)
	subl	#_C_LABEL(edata), %d0
	lsrl	#2,%d0
1:	clrl	%a0@+
	dbra	%d0,1b

	/*
	 * pmap_bootstrap1(kernel_end_va) derives the kernel's physical
	 * placement from the bootloader's page table.
	 */
	pea	_C_LABEL(end)		| end of kernel VA
	jbsr	_C_LABEL(pmap_bootstrap1) | pmap_bootstrap1(end)
	addql	#4,%sp

	jbsr	_C_LABEL(vec_init)	| initialize the vector table

	jbsr	_C_LABEL(cmmc68_monitor_vectors) | forward MFP vectors to
					|   the ROM monitor

/*
 * phase 2 of pmap setup: probes for RAM (bus errors, so after vec_init),
 * returns pointer to lwp0 uarea in %a0
 */
	jbsr	_C_LABEL(pmap_bootstrap2)

/* set kernel stack, user SP */
	lea	%a0@(USPACE-4),%sp	| set kernel stack to end of area
	movl	#USRSTACK-4,%a2
	movl	%a2,%usp		| init user SP

/*
 * final setup for C code (the 68010 has no cache to turn on, and the
 * FPU card is found and set up by fpu_periph.c at autoconfiguration)
 */
	jbsr	_C_LABEL(machine_init)	| additional pre-main initialization
/*
 * Create a fake exception frame so that cpu_lwp_fork() can copy it.
 * main() never returns; we exit to user mode from a forked process
 * later on.
 */
	clrw	%sp@-			| vector offset/frame type
	clrl	%sp@-			| PC - filled in by "execve"
	movw	#PSL_USER,%sp@-		| in user mode
	clrl	%sp@-			| stack adjust count and padding
	lea	%sp@(-64),%sp		| construct space for D0-D7/A0-A7
	lea	_C_LABEL(lwp0),%a0	| save pointer to frame
	movl	%sp,%a0@(L_MD_REGS)	|   in lwp0.l_md.md_regs

	jra	_C_LABEL(main)		| main()

/*
 * MC68010 bus error and address error handlers (vectors.c expects the
 * names buserr10/addrerr10).  The 68010 always pushes a format 8 frame.
 *
 * The CMMC68 MMU has no bus error status register: a cycle it refuses
 * ends in a bus error like one that nothing answers.  What the frame
 * does say is the function code of the cycle, and that is whose
 * address the fault address is: the kernel and the process have an
 * address space each, so the number alone does not tell.
 *
 * A supervisor cycle (the kernel's own):
 *   - a program cycle (FC0 clear), a real bus error: the kernel's text
 *     is one fixed map in a context of its own (CMMC68_CTX_KTEXT), and
 *     an address that is not in it is not code;
 *   - in the identity-mapped I/O space, a real bus error (a badaddr()
 *     probe of a card that is not there): buserr_common in trap_subr.s,
 *     which honours nofault;
 *   - anywhere while nofault is set, the same: the kernel is probing
 *     physical memory through a mapping (pmap_ram_probe());
 *   - else a page fault on a kernel address: T_MMUFLT.
 *
 * A user cycle (a process, or the kernel's "moves" in copyin() and its
 * relatives, m68k/m68k/copy.s) is a page fault on a user address,
 * T_MMUFLT, which the shared trap() resolves in the process's map
 * because the function code in the SSW is a user one.  pmap_fault()
 * looks at the entry and finds the bus errors that were not the MMU's.
 *
 * One page of a process is special: CMMC68_FPU_UVA, where the LWP that
 * owns the 68882 has the FPU card's registers (see fpu_periph.c).  A
 * bus error there from user mode is first offered to fpu_fault(), which
 * switches the owner and has the access rerun.
 *
 * The SSW passed to trap() has DF (Data Fetch) cleared on writes.  DF
 * says software may complete a faulted read by filling the data input
 * buffer; it is undefined for writes, where RW alone identifies the
 * cycle.  The shared WRFAULT() nevertheless requires DF=0 for a write,
 * so with DF set write faults (copy-on-write) would be handled as
 * reads and loop forever.  Clearing it here keeps that test right
 * without changing shared code; the exception frame itself is left
 * alone.
 */
ENTRY_NOPROFILE(buserr10)
GLOBAL(addrerr10)
	clrl	%sp@-			| stack adjust count + pad word
	moveml	%d0-%d7/%a0-%a7,%sp@-	| save user registers
	movl	%usp,%a0		| save the user SP
	movl	%a0,%sp@(FR_SP)		|   in the savearea
	moveq	#0,%d0
	movw	%sp@(FR_FMT8_SSW),%d0	| grab SSW for fault processing
	btst	#8,%d0			| SSW1_RW: read?
	jne	1f
	bclr	#12,%d0			| write: clear SSW1_DF in trap()'s copy
1:	movl	%sp@(FR_FMT8_ACCADDR),%d1 | fault address is as given in frame
	movl	%d1,%sp@-		| push fault VA
	movl	%d0,%sp@-		| and padded SSW
	movw	%sp@(8+FR_FORVEC),%d2	| get frame format/vector offset
	andw	#0x0FFF,%d2		| clear out frame format
	cmpw	#12,%d2			| address error vector?
	jeq	Lisaerr			| yes, go to it
	andl	#0x00FFFFFF,%d1		| 24-bit address bus
	btst	#2,%d0			| FC2: a supervisor cycle?
	jeq	Luser			| no
	btst	#0,%d0			| FC0 clear: a fetch by the kernel?
	jeq	_ASM_LABEL(buserr_common) | no page fault brings text in
	cmpl	#CMMC68_IO_VA,%d1	| in the I/O space?
	jcc	_ASM_LABEL(buserr_common) | yes: real bus error
	tstl	_C_LABEL(nofault)	| kernel probing for a bus error?
	jne	_ASM_LABEL(buserr_common) | yes: real bus error
	jra	Lismmuflt		| a kernel page fault
Luser:
	btst	#5,%sp@(8+FR_HW)	| from supervisor mode (moves)?
	jne	Lismmuflt		| yes: a page fault on a user address
	andl	#0x00FFF000,%d1
	cmpl	#CMMC68_FPU_UVA,%d1	| the FPU page?
	jne	Lismmuflt		| no: a page fault
	pea	%sp@(8)			| trap frame
	jbsr	_C_LABEL(fpu_fault)	| make this LWP the FPU's owner
	addql	#4,%sp
	tstl	%d0			| done?
	jeq	_ASM_LABEL(buserr_common) | no: real bus error
	addql	#8,%sp			| pop SSW and fault VA
	movl	%sp@(FR_SP),%a0		| restore the user SP
	movl	%a0,%usp
	moveml	%sp@+,#0x7FFF		| and the user registers
	addql	#8,%sp			| toss SSP and stack adjust
	rte				| rerun the faulted bus cycle
Lismmuflt:
	movl	#T_MMUFLT,%sp@-		| MMU fault
	jra	_ASM_LABEL(faultstkadj)	| and deal with it
Lisaerr:
	movl	#T_ADDRERR,%sp@-	| mark address error
	jra	_ASM_LABEL(faultstkadj)	| and deal with it

/*
 * Trap/interrupt vector routines (the common ones are in trap_subr.s)
 */

/*
 * No FPU: unimplemented FP instructions are illegal instructions.
 * (fpfline, fpfault and the other common handlers are in trap_subr.s.)
 */
ENTRY_NOPROFILE(fpunsupp)
	jra	_C_LABEL(illinst)

/*
 * Auto-vectored interrupts (all CMMC68 interrupts).  INTERRUPT_ENTER
 * saves the scratch registers and bumps ci_idepth; INTERRUPT_EXIT undoes
 * that and takes pending ASTs through rte_ast (trap_subr.s).
 */
ENTRY_NOPROFILE(intrhand_autovec)
	INTERRUPT_ENTER
	movl	%sp,%sp@-		| clockframe * (saved regs + HW frame)
	jbsr	_C_LABEL(intr_dispatch)	| intr_dispatch(clockframe *)
	addql	#4,%sp			| pop argument
	INTERRUPT_EXIT

/*
 * A serial card's interrupt.  The MC68681 has no transmit FIFO: every
 * character sent is an interrupt, 3,840 of them a second at 38400
 * baud.  When a transmitter is all that asks (and it has characters
 * left), the next character goes out right here, with three registers
 * saved; anything else is intrhand_autovec's and duart_intr()'s.
 * struct duart_fast (duart.c): 0 chip, 4 IMR shadow, then next
 * character and count for channel A (8, 12) and channel B (16, 20).
 */
#define	DUART_FASTINTR(name, n)					  \
ENTRY_NOPROFILE(name)						; \
	movl	%a0,%sp@-						; \
	lea	_C_LABEL(duart_fast)+24*n,%a0				; \
	jra	Lduart_fast

DUART_FASTINTR(duart_fastintr0, 0)
DUART_FASTINTR(duart_fastintr1, 1)
DUART_FASTINTR(duart_fastintr2, 2)
DUART_FASTINTR(duart_fastintr3, 3)

Lduart_fast:
	movl	%a1,%sp@-
	movl	%d0,%sp@-
	movl	%a0@,%a1		| the chip
	movb	%a1@(0x0b),%d0		| ISR
	andb	%a0@(4),%d0		| of what is enabled
	cmpb	#0x01,%d0		| channel A's transmitter alone?
	jne	1f
	tstl	%a0@(12)
	jeq	9f			| nothing left: the piece is done
	subql	#1,%a0@(12)
	addql	#1,%a0@(8)
	movl	%a0@(8),%a0
	movb	%a0@(-1),%a1@(0x07)	| THR A
	jra	8f
1:	cmpb	#0x10,%d0		| channel B's?
	jne	9f
	tstl	%a0@(20)
	jeq	9f
	subql	#1,%a0@(20)
	addql	#1,%a0@(16)
	movl	%a0@(16),%a0
	movb	%a0@(-1),%a1@(0x17)	| THR B
8:	movl	%sp@+,%d0
	movl	%sp@+,%a1
	movl	%sp@+,%a0
	rte
9:	movl	%sp@+,%d0
	movl	%sp@+,%a1
	movl	%sp@+,%a0
	jra	_C_LABEL(intrhand_autovec)

/*
 * The process/lwp switch and context save primitives are the common
 * m68k ones (switch_subr.s).
 */

/*
 * Misc. global variables.
 */
	.data

GLOBAL(mmutype)
	.long	MMU_68851	| MC68010 with external MMU

GLOBAL(cputype)
	.long	CPU_68010	| MC68010

/*
 * Bootloader handoff (saved in _start before the BSS clear).
 * These are in .data (not .bss) so they survive the BSS clear loop.
 */
GLOBAL(cmmc68_image_pa)
	.long	0	| MRAM image base PA
GLOBAL(cmmc68_boot_flags)
	.long	0	| CMMC68_BOOT_* flags
GLOBAL(ramdisk_size)
	.long	0	| root image size in bytes (0 = none)
GLOBAL(ramdisk_pa)
	.long	0	| root image PA (in MRAM)

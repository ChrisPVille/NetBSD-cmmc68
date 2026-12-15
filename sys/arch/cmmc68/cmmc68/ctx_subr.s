/*	$NetBSD$	*/

/*
 * CMMC68 MMU context helpers.
 *
 * The MMU keeps a full 4096-entry page table for each of its 128
 * contexts, but the CPU can only reach the table of the context that is
 * selected in the (write-only) control register.  Touching another
 * context's table therefore means switching the hardware context while
 * the kernel keeps executing.  That is safe only because:
 *
 *   - the static kernel map (text, data, bss, I/O) was written into
 *     every context by the bootloader and never changes, and
 *   - these helpers run with all maskable interrupts blocked and on a
 *     small stack in .bss (static, so mapped in every context).  The
 *     MFP's level-7 interrupt (the ROM monitor) cannot be masked; it
 *     only touches the identity-mapped I/O range and pushes its frame
 *     on this stack, both of which are valid in every context.
 *
 * The dynamic part of kernel VA may be stale in a free context, so
 * nothing outside the static map is touched while switched away.
 *
 * mmu_ctrl mirrors the control register (ENABLE | current context);
 * every helper restores the hardware from it before unmasking.
 */

#include <machine/asm.h>
#include <machine/psl.h>
#include <machine/cmmc68_mem.h>

#define	CTX_STACK_SIZE	1024

	.data
GLOBAL(mmu_ctrl)
	.byte	CMMC68_MMU_ENABLE	| MMU on, context 0 (as left by the bootloader)
	.even

	.bss
	.even
	.space	CTX_STACK_SIZE
ASLOCAL(ctx_stack_top)

	.text

/*
 * void mmu_set_ctx(u_int ctx)
 *	Select ctx as the current hardware context.
 */
ENTRY(mmu_set_ctx)
	movl	%sp@(4),%d0
	orb	#CMMC68_MMU_ENABLE,%d0
	movw	%sr,%d1
	oriw	#PSL_IPL7,%sr
	movb	%d0,_C_LABEL(mmu_ctrl)
	movb	%d0,CMMC68_MMU_CTRL
	movw	%d1,%sr
	rts

/*
 * u_int mmu_ctx_read_pte(u_int ctx, u_int vpn)
 */
ENTRY(mmu_ctx_read_pte)
	movl	%a2,%sp@-
	movl	%sp@(8),%d0		| ctx
	movl	%sp@(12),%d1		| vpn
	addl	%d1,%d1
	movl	#CMMC68_MMU_PTW,%a0
	addl	%d1,%a0			| &window[vpn]
	orb	#CMMC68_MMU_ENABLE,%d0
	movl	%sp,%a2
	movw	%sr,%d1
	oriw	#PSL_IPL7,%sr
	lea	_ASM_LABEL(ctx_stack_top),%sp
	movb	%d0,CMMC68_MMU_CTRL
	movw	%a0@,%d0
	movb	_C_LABEL(mmu_ctrl),CMMC68_MMU_CTRL
	movl	%a2,%sp
	movw	%d1,%sr
	andl	#0xFFFF,%d0
	movl	%sp@+,%a2
	rts

/*
 * void mmu_ctx_write_pte(u_int ctx, u_int vpn, u_int pte)
 */
ENTRY(mmu_ctx_write_pte)
	moveml	%d2/%a2,%sp@-
	movl	%sp@(12),%d0		| ctx
	movl	%sp@(16),%d1		| vpn
	addl	%d1,%d1
	movl	#CMMC68_MMU_PTW,%a0
	addl	%d1,%a0
	movl	%sp@(20),%d2		| pte
	orb	#CMMC68_MMU_ENABLE,%d0
	movl	%sp,%a2
	movw	%sr,%d1
	oriw	#PSL_IPL7,%sr
	lea	_ASM_LABEL(ctx_stack_top),%sp
	movb	%d0,CMMC68_MMU_CTRL
	movw	%d2,%a0@
	movb	_C_LABEL(mmu_ctrl),CMMC68_MMU_CTRL
	movl	%a2,%sp
	movw	%d1,%sr
	moveml	%sp@+,%d2/%a2
	rts

/*
 * void mmu_ctx_copy(u_int ctx, u_int vpn, const uint16_t *src, u_int n)
 *	Copy n (1..65536) PTEs from src (which must be in static kernel
 *	memory, e.g. .bss) into context ctx starting at vpn.
 */
ENTRY(mmu_ctx_copy)
	moveml	%d2-%d3/%a2,%sp@-
	movl	%sp@(28),%d2		| n
	jeq	9f
	movl	%sp@(16),%d0		| ctx
	movl	%sp@(20),%d1		| vpn
	movl	%sp@(24),%a1		| src
	addl	%d1,%d1
	movl	#CMMC68_MMU_PTW,%a0
	addl	%d1,%a0
	orb	#CMMC68_MMU_ENABLE,%d0
	subql	#1,%d2
	movl	%sp,%a2
	movw	%sr,%d3
	oriw	#PSL_IPL7,%sr
	lea	_ASM_LABEL(ctx_stack_top),%sp
	movb	%d0,CMMC68_MMU_CTRL
1:	movw	%a1@+,%a0@+
	dbra	%d2,1b
	movb	_C_LABEL(mmu_ctrl),CMMC68_MMU_CTRL
	movl	%a2,%sp
	movw	%d3,%sr
9:	moveml	%sp@+,%d2-%d3/%a2
	rts

/*
 * void mmu_ctx_fill(u_int ctx, u_int vpn, u_int pte, u_int n)
 *	Write pte into n (1..65536) consecutive entries of context ctx.
 */
ENTRY(mmu_ctx_fill)
	moveml	%d2-%d3/%a2,%sp@-
	movl	%sp@(28),%d2		| n
	jeq	9f
	movl	%sp@(16),%d0		| ctx
	movl	%sp@(20),%d1		| vpn
	addl	%d1,%d1
	movl	#CMMC68_MMU_PTW,%a0
	addl	%d1,%a0
	movl	%sp@(24),%d1		| pte
	orb	#CMMC68_MMU_ENABLE,%d0
	subql	#1,%d2
	movl	%sp,%a2
	movw	%sr,%d3
	oriw	#PSL_IPL7,%sr
	lea	_ASM_LABEL(ctx_stack_top),%sp
	movb	%d0,CMMC68_MMU_CTRL
1:	movw	%d1,%a0@+
	dbra	%d2,1b
	movb	_C_LABEL(mmu_ctrl),CMMC68_MMU_CTRL
	movl	%a2,%sp
	movw	%d3,%sr
9:	moveml	%sp@+,%d2-%d3/%a2
	rts

/*
 * void mmu_bcast_pte(const uint8_t *ctxs, u_int nctx, u_int vpn, u_int pte)
 *	Write pte at vpn in every context listed in ctxs[0..nctx-1]
 *	(the list must be in static kernel memory).  Used for kernel VA,
 *	which must be identical in every live context.
 */
ENTRY(mmu_bcast_pte)
	moveml	%d2-%d3/%a2,%sp@-
	movl	%sp@(20),%d2		| nctx
	jeq	9f
	movl	%sp@(16),%a1		| ctxs
	movl	%sp@(24),%d1		| vpn
	addl	%d1,%d1
	movl	#CMMC68_MMU_PTW,%a0
	addl	%d1,%a0
	movl	%sp@(28),%d1		| pte
	subql	#1,%d2
	movl	%sp,%a2
	movw	%sr,%d3
	oriw	#PSL_IPL7,%sr
	lea	_ASM_LABEL(ctx_stack_top),%sp
1:	movb	%a1@+,%d0
	orb	#CMMC68_MMU_ENABLE,%d0
	movb	%d0,CMMC68_MMU_CTRL
	movw	%d1,%a0@
	dbra	%d2,1b
	movb	_C_LABEL(mmu_ctrl),CMMC68_MMU_CTRL
	movl	%a2,%sp
	movw	%d3,%sr
9:	moveml	%sp@+,%d2-%d3/%a2
	rts

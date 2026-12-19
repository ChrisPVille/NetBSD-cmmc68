/*	$NetBSD$	*/

/*
 * Atomic operations for CMMC68 (MC68010, uniprocessor).
 *
 * libkern builds these for m68k from the generic C versions
 * (common/lib/libc/atomic/atomic_*_cas.c): a loop around
 * atomic_cas_32(), about 200 cycles for an increment.  On a
 * uniprocessor an interrupt is the only thing that can come between a
 * read and a write, and interrupts are only taken between
 * instructions, so:
 *
 *  - an operation that returns nothing is one read-modify-write
 *    instruction on the memory operand;
 *  - one that returns the old or the new value is done with interrupts
 *    masked, like the mutex stubs.
 *
 * Kernel only, on wired memory: a bus fault in the middle of a
 * read-modify-write instruction is continued, not restarted, on the
 * 68010.
 *
 * This file is linked ahead of libkern.  Each function carries every
 * name its C version has, so that the C version is not pulled in as
 * well.  atomic_cas_32() itself stays in libkern (atomic_cas.S, a
 * restartable sequence).
 */

#include <machine/asm.h>

#include "assym.h"

	.file	"atomic_68010.s"
	.text

#define	ALIAS(a,s)	.globl a; .set a,s

/* The names of a 32-bit operation and of its uint and ulong forms. */
#define	NAMES3(op,sfx,x,y)						\
	ALIAS(_C_LABEL(atomic_##op##_32##sfx),_C_LABEL(_atomic_##op##_32##sfx)); \
	ALIAS(_C_LABEL(atomic_##op##_##x##sfx),_C_LABEL(_atomic_##op##_32##sfx)); \
	ALIAS(_C_LABEL(_atomic_##op##_##x##sfx),_C_LABEL(_atomic_##op##_32##sfx)); \
	ALIAS(_C_LABEL(atomic_##op##_##y##sfx),_C_LABEL(_atomic_##op##_32##sfx)); \
	ALIAS(_C_LABEL(_atomic_##op##_##y##sfx),_C_LABEL(_atomic_##op##_32##sfx))
#define	NAMESP(op,sfx)							\
	ALIAS(_C_LABEL(atomic_##op##_ptr##sfx),_C_LABEL(_atomic_##op##_32##sfx)); \
	ALIAS(_C_LABEL(_atomic_##op##_ptr##sfx),_C_LABEL(_atomic_##op##_32##sfx))

/*
 * void atomic_{add,and,or}_32(volatile uint32_t *p, uint32_t v)
 * void atomic_{inc,dec}_32(volatile uint32_t *p)
 */
ENTRY(_atomic_add_32)
	movl	4(%sp),%a0
	movl	8(%sp),%d0
	addl	%d0,(%a0)
	rts
NAMES3(add,,int,long)
NAMESP(add,)

ENTRY(_atomic_and_32)
	movl	4(%sp),%a0
	movl	8(%sp),%d0
	andl	%d0,(%a0)
	rts
NAMES3(and,,uint,ulong)

ENTRY(_atomic_or_32)
	movl	4(%sp),%a0
	movl	8(%sp),%d0
	orl	%d0,(%a0)
	rts
NAMES3(or,,uint,ulong)

ENTRY(_atomic_inc_32)
	movl	4(%sp),%a0
	addql	#1,(%a0)
	rts
NAMES3(inc,,uint,ulong)
NAMESP(inc,)

ENTRY(_atomic_dec_32)
	movl	4(%sp),%a0
	subql	#1,(%a0)
	rts
NAMES3(dec,,uint,ulong)
NAMESP(dec,)

/*
 * uint32_t fetch_and_{add,and,or}_4(volatile uint32_t *p, uint32_t v)
 * The old value.  The saved %sr is on the stack, so the arguments are
 * two bytes further up.
 */
ENTRY(fetch_and_add_4)
	movw	%sr,-(%sp)
	oriw	#PSL_HIGHIPL,%sr
	movl	6(%sp),%a0
	movl	(%a0),%d0
	movl	10(%sp),%d1
	addl	%d1,(%a0)
	movw	(%sp)+,%sr
	rts

ENTRY(fetch_and_and_4)
	movw	%sr,-(%sp)
	oriw	#PSL_HIGHIPL,%sr
	movl	6(%sp),%a0
	movl	(%a0),%d0
	movl	10(%sp),%d1
	andl	%d1,(%a0)
	movw	(%sp)+,%sr
	rts

ENTRY(fetch_and_or_4)
	movw	%sr,-(%sp)
	oriw	#PSL_HIGHIPL,%sr
	movl	6(%sp),%a0
	movl	(%a0),%d0
	movl	10(%sp),%d1
	orl	%d1,(%a0)
	movw	(%sp)+,%sr
	rts

/*
 * uint32_t atomic_{add,or}_32_nv(volatile uint32_t *p, uint32_t v)
 * uint32_t atomic_{inc,dec}_32_nv(volatile uint32_t *p)
 * The new value, also in %a0 for the pointer forms.
 */
ENTRY(_atomic_add_32_nv)
	movw	%sr,-(%sp)
	oriw	#PSL_HIGHIPL,%sr
	movl	6(%sp),%a0
	movl	10(%sp),%d0
	addl	(%a0),%d0
	movl	%d0,(%a0)
	movw	(%sp)+,%sr
	movl	%d0,%a0
	rts
NAMES3(add,_nv,int,long)
ALIAS(_C_LABEL(atomic_add_ptr_nv),_C_LABEL(_atomic_add_32_nv))
ALIAS(_C_LABEL(_atomic_add_ptr_nv),_C_LABEL(_atomic_add_32_nv))

ENTRY(_atomic_or_32_nv)
	movw	%sr,-(%sp)
	oriw	#PSL_HIGHIPL,%sr
	movl	6(%sp),%a0
	movl	10(%sp),%d0
	orl	(%a0),%d0
	movl	%d0,(%a0)
	movw	(%sp)+,%sr
	rts
NAMES3(or,_nv,uint,ulong)

ENTRY(_atomic_inc_32_nv)
	movw	%sr,-(%sp)
	oriw	#PSL_HIGHIPL,%sr
	movl	6(%sp),%a0
	movl	(%a0),%d0
	addql	#1,%d0
	movl	%d0,(%a0)
	movw	(%sp)+,%sr
	movl	%d0,%a0
	rts
NAMES3(inc,_nv,uint,ulong)
ALIAS(_C_LABEL(atomic_inc_ptr_nv),_C_LABEL(_atomic_inc_32_nv))
ALIAS(_C_LABEL(_atomic_inc_ptr_nv),_C_LABEL(_atomic_inc_32_nv))

ENTRY(_atomic_dec_32_nv)
	movw	%sr,-(%sp)
	oriw	#PSL_HIGHIPL,%sr
	movl	6(%sp),%a0
	movl	(%a0),%d0
	subql	#1,%d0
	movl	%d0,(%a0)
	movw	(%sp)+,%sr
	movl	%d0,%a0
	rts
NAMES3(dec,_nv,uint,ulong)
ALIAS(_C_LABEL(atomic_dec_ptr_nv),_C_LABEL(_atomic_dec_32_nv))
ALIAS(_C_LABEL(_atomic_dec_ptr_nv),_C_LABEL(_atomic_dec_32_nv))

/*
 * uint32_t atomic_swap_32(volatile uint32_t *p, uint32_t v)
 * The old value, also in %a0 for atomic_swap_ptr().
 */
ENTRY(_atomic_swap_32)
	movw	%sr,-(%sp)
	oriw	#PSL_HIGHIPL,%sr
	movl	6(%sp),%a0
	movl	(%a0),%d0
	movl	10(%sp),(%a0)
	movw	(%sp)+,%sr
	movl	%d0,%a0
	rts
NAMES3(swap,,uint,ulong)
NAMESP(swap,)

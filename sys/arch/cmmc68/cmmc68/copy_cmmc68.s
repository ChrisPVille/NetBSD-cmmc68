/*	$NetBSD$	*/

/*
 * copyin() and copyout() for the cmmc68, in place of the ones in
 * m68k/m68k/copy.s (which leaves them out under
 * __HAVE_M68K_MD_COPYINOUT, <machine/asm.h>).
 *
 * The shared routines reach user memory with "moves", one longword at
 * a time through a data register, because on most m68k MMUs that is
 * the only way supervisor code gets user-space protection checks.
 * This MMU has one map per context with the kernel and the current
 * process both in it, and its checks do not depend on who is asking,
 * except for the U bit:
 *
 *   - an unmapped page faults (M clear);
 *   - a write to a read-only page faults (RW clear), which is what
 *     copy-on-write and the modified bit need;
 *   - a page without U faults only in user mode.
 *
 * So a plain move in supervisor mode behaves like the user's own
 * access for everything but U, and the range check below stands in
 * for U: the user's buffer has to end at or below VM_MAXUSER_ADDRESS,
 * where every mapped page is the process's own.  Without the check a
 * program could pass a kernel address and have the kernel read or
 * write it on its behalf.
 *
 * A fault here is a supervisor data fault on a user address.  The
 * shared trap() would look for it in kernel_map; buserr10 (locore.s)
 * reports it as a user data fault instead when pcb_onfault is set.
 *
 * The longword loop is one instruction and a dbf, which a 68010 runs
 * in loop mode: 22 clocks a longword, against about 44 for the moves
 * pair.  (movem.l in 48 byte blocks would be 19, and needs twelve
 * registers saved and a second fault handler; not worth it.)
 *
 * copyinstr(), copyoutstr() and the ufetch/ustore functions are still
 * the shared ones, with moves.
 */

#include <machine/asm.h>
#include <machine/cmmc68_mem.h>

#include "assym.h"

	.file	"copy_cmmc68.s"
	.text

/*
 * int copyin(const void *uaddr, void *kaddr, size_t len);
 */
ENTRY(copyin)
	movl	12(%sp),%d0		| count
	jeq	.Lret			| nothing to do, return 0
	movl	4(%sp),%d1		| the user's buffer
	addl	%d0,%d1			| its end
	jcs	.Lefault		| wrapped
	cmpl	#CMMC68_USER_END,%d1
	jhi	.Lefault		| not all in user space
	GET_CURPCB(%a0)			| set fault handler
	movl	#.Lfault,PCB_ONFAULT(%a0)
	movl	4(%sp),%a0		| src
	movl	8(%sp),%a1		| dst
	jra	.Lcopy

/*
 * int copyout(const void *kaddr, void *uaddr, size_t len);
 */
ENTRY(copyout)
	movl	12(%sp),%d0		| count
	jeq	.Lret			| nothing to do, return 0
	movl	8(%sp),%d1		| the user's buffer
	addl	%d0,%d1			| its end
	jcs	.Lefault		| wrapped
	cmpl	#CMMC68_USER_END,%d1
	jhi	.Lefault		| not all in user space
	GET_CURPCB(%a0)			| set fault handler
	movl	#.Lfault,PCB_ONFAULT(%a0)
	movl	4(%sp),%a0		| src
	movl	8(%sp),%a1		| dst
	/* FALLTHROUGH */

/* %a0 = src, %a1 = dst, %d0 = count, not 0 */
.Lcopy:
	movl	%a0,%d1
	btst	#0,%d1			| src address odd?
	jeq	1f			| no, skip alignment
	movb	(%a0)+,(%a1)+		| yes, copy a byte
	subql	#1,%d0			| adjust count
	jeq	.Ldone			| count 0, all done
1:	movl	%a1,%d1
	btst	#0,%d1			| dst address odd?
	jne	.Lbytes			| yes, must copy bytes
	movl	%d0,%d1			| both even: count
	lsrl	#2,%d1			|   in longwords
	jeq	.Lbytes			| none
	subql	#1,%d1			| predecrement for dbf
2:	movl	(%a0)+,(%a1)+		| copy a longword (loop mode)
	dbf	%d1,2b			| decrement low word of count
	subil	#0x10000,%d1		| decrement high word of count
	jcc	2b
	andl	#3,%d0			| what remains
	jeq	.Ldone			| nothing, all done
.Lbytes:
	subql	#1,%d0			| predecrement for dbf
3:	movb	(%a0)+,(%a1)+		| copy a byte (loop mode)
	dbf	%d0,3b			| decrement low word of count
	subil	#0x10000,%d0		| decrement high word of count
	jcc	3b
.Ldone:
	moveq	#0,%d0			| no error
.Lfault:				| trap() comes here with the error in %d0
	GET_CURPCB(%a0)			| clear fault handler
	clrl	PCB_ONFAULT(%a0)
.Lret:
	rts
.Lefault:
	moveq	#EFAULT,%d0
	rts

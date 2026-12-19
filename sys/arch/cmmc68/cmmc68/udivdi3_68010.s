/*	$NetBSD$	*/

/*
 * __udivdi3 for CMMC68 (MC68010).
 *
 * uint64_t __udivdi3(uint64_t a, uint64_t b): a / b in %d0:%d1.
 *
 * libkern's generic C division (__udivmoddi4) takes about 21,000 cycles
 * for a 64 / 32 bit quotient, and tc_windup() needs one every second
 * for its scale factor (2^63 / the timecounter frequency).  With a
 * divisor that fits in 32 bits this is plain shift and subtract, one
 * quotient bit per pass, about 3,500 cycles for all 64.  A wider
 * divisor, or zero, goes to the C code.
 *
 * Linked into the kernel ahead of libkern, like muldi3_68010.s.
 */

#include <machine/asm.h>

#define	A_H32	4
#define	A_L32	8
#define	B_H32	12
#define	B_L32	16

ENTRY(__udivdi3)
	tstl	B_H32(%sp)
	jne	9f
	movl	B_L32(%sp),%d1
	jeq	9f
	movl	A_H32(%sp),%d0
	movl	A_L32(%sp),%a0
	moveml	%d2-%d4,-(%sp)
	movl	%d1,%d3			| divisor
	movl	%d0,%d1			| high half of the dividend
	clrl	%d2			| remainder
	cmpl	%d3,%d1
	jcc	1f
	movl	%d1,%d2			| smaller than the divisor: it is
	clrl	%d1			| the remainder, and the quotient 0
	jra	2f
1:	jbsr	div32
2:	movl	%d1,%d0			| high half of the quotient
	movl	%a0,%d1			| low half of the dividend
	jbsr	div32
	moveml	(%sp)+,%d2-%d4
	rts

9:	clrl	-(%sp)			| no remainder wanted
	movl	B_L32+4(%sp),-(%sp)
	movl	B_H32+8(%sp),-(%sp)
	movl	A_L32+12(%sp),-(%sp)
	movl	A_H32+16(%sp),-(%sp)
	jbsr	_C_LABEL(__udivmoddi4)
	lea	20(%sp),%sp
	rts
END(__udivdi3)

/*
 * Divide %d2:%d1 by %d3, where %d2 < %d3: quotient in %d1, remainder
 * in %d2.  Each pass shifts the next dividend bit into the remainder
 * and the quotient bit into the place it left.  The remainder can
 * need 33 bits before the subtraction; the carry is the 33rd.
 */
div32:
	moveq	#31,%d4
1:	addl	%d1,%d1
	addxl	%d2,%d2
	jcs	2f
	cmpl	%d3,%d2
	jcs	3f
2:	subl	%d3,%d2
	addqb	#1,%d1
3:	dbra	%d4,1b
	rts

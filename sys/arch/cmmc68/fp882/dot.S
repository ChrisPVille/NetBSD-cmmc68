/*
 * dot.S -- double fp882_dot(const double *a, const double *b, unsigned n)
 *
 * Sum of a[i] * b[i].  The running sum stays in FP0, so each element
 * costs two operand loads instead of the four loads and two stores of
 * a multiply call followed by an add call.  With FP882_FPCR_DEFAULT
 * every product and partial sum is rounded to double, so the result is
 * the same as the C loop's.
 */

#include "fp882asm.h"

FUNC(fp882_dot)
	move.l	%a2,-(%sp)
	move.l	8(%sp),%a1		| a
	move.l	12(%sp),%a2		| b
	move.l	16(%sp),%d0		| n
	FPSETUP
	FPCMD	FP882_CMD_MR(FP882_OP_MOVE, FP882_FMT_L, 0)
	FPWAIT
	move.l	#0,FP882_OPERAND(%a0)	| fp0 = 0
	tst.l	%d0
	beq.s	3f
2:	FPCMD	FP882_CMD_MR(FP882_OP_MOVE, FP882_FMT_D, 1)
	FPWAIT
	move.l	(%a1)+,FP882_OPERAND(%a0)
	move.l	(%a1)+,FP882_OPERAND(%a0)	| fp1 = a[i]
	FPCMD	FP882_CMD_MR(FP882_OP_MUL, FP882_FMT_D, 1)
	FPWAIT
	move.l	(%a2)+,FP882_OPERAND(%a0)
	move.l	(%a2)+,FP882_OPERAND(%a0)	| fp1 *= b[i]
	FPCMD	FP882_CMD_RR(FP882_OP_ADD, 1, 0)
	FPWAIT				| fp0 += fp1
	subq.l	#1,%d0
	bne.s	2b
3:	FPCMD	FP882_CMD_OUT(FP882_FMT_D, 0)
	FPWAIT
	move.l	FP882_OPERAND(%a0),%d0
	move.l	FP882_OPERAND(%a0),%d1
	move.l	(%sp)+,%a2
	rts
END(fp882_dot)

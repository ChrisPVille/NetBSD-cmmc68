/*
 * dyadic.S -- NAME(a, b) = a OP b, soft-float ABI.
 *
 * Built once per function with -DNAME=, -DOP= and optionally -DDOUBLE.
 *   double: a at 4(%sp), b at 12(%sp), result in %d0 (high) and %d1
 *   single: a at 4(%sp), b at 8(%sp), result in %d0
 *
 *	fmove	a,%fp0
 *	OP	b,%fp0
 *	fmove	%fp0,result
 */

#include "fp882asm.h"

#ifdef DOUBLE
#define	FMT	FP882_FMT_D
#else
#define	FMT	FP882_FMT_S
#endif

FUNC(NAME)
	FPSETUP
	FPCMD	FP882_CMD_MR(FP882_OP_MOVE, FMT, 0)
	FPWAIT
#ifdef DOUBLE
	move.l	4(%sp),FP882_OPERAND(%a0)
	move.l	8(%sp),FP882_OPERAND(%a0)
#else
	move.l	4(%sp),FP882_OPERAND(%a0)
#endif
	FPCMD	FP882_CMD_MR(OP, FMT, 0)
	FPWAIT
#ifdef DOUBLE
	move.l	12(%sp),FP882_OPERAND(%a0)
	move.l	16(%sp),FP882_OPERAND(%a0)
#else
	move.l	8(%sp),FP882_OPERAND(%a0)
#endif
	FPCMD	FP882_CMD_OUT(FMT, 0)
	FPWAIT
	move.l	FP882_OPERAND(%a0),%d0
#ifdef DOUBLE
	move.l	FP882_OPERAND(%a0),%d1
#endif
	rts
END(NAME)

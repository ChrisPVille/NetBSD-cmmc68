/*
 * monadic.S -- NAME(x) = OP x, soft-float ABI.
 *
 * Built once per function with -DNAME=, -DOP= and optionally -DDOUBLE.
 *   double: x at 4(%sp), result in %d0 (high) and %d1
 *   single: x at 4(%sp), result in %d0
 *
 *	OP	x,%fp0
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
	FPCMD	FP882_CMD_MR(OP, FMT, 0)
	FPWAIT
	move.l	4(%sp),FP882_OPERAND(%a0)
#ifdef DOUBLE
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

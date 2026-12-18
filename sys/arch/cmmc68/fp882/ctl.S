/*
 * ctl.S -- reset and control/status register access.
 *
 *	void     fp882_init(void);
 *	uint32_t fp882_getcr(void);	void fp882_setcr(uint32_t);
 *	uint32_t fp882_getsr(void);	void fp882_setsr(uint32_t);
 */

#include "fp882asm.h"

/*
 * Reset the 68882 (restore a null state frame: FP0-FP7 become NaN and
 * the control registers 0) and load FP882_FPCR_DEFAULT.  A bare-metal
 * program calls this once before any other routine.  Under NetBSD the
 * kernel does the same when a process first touches the FPU, so the
 * call is optional there.
 */
FUNC(fp882_init)
	lea	FP882_BASE,%a0
	move.w	#FP882_FMT_NULL,FP882_RESTORE(%a0)
	move.l	#FP882_FPCR_DEFAULT,%d0
	bra.s	Lsetcr
END(fp882_init)

FUNC(fp882_setcr)
	move.l	4(%sp),%d0
Lsetcr:
	FPSETUP
	FPCMD	FP882_CMD_CR_IN(FP882_CR_FPCR)
	FPWAIT
	move.l	%d0,FP882_OPERAND(%a0)
	rts
END(fp882_setcr)

FUNC(fp882_getcr)
	FPSETUP
	FPCMD	FP882_CMD_CR_OUT(FP882_CR_FPCR)
	FPWAIT
	move.l	FP882_OPERAND(%a0),%d0
	rts
END(fp882_getcr)

FUNC(fp882_setsr)
	move.l	4(%sp),%d0
	FPSETUP
	FPCMD	FP882_CMD_CR_IN(FP882_CR_FPSR)
	FPWAIT
	move.l	%d0,FP882_OPERAND(%a0)
	rts
END(fp882_setsr)

FUNC(fp882_getsr)
	FPSETUP
	FPCMD	FP882_CMD_CR_OUT(FP882_CR_FPSR)
	FPWAIT
	move.l	FP882_OPERAND(%a0),%d0
	rts
END(fp882_getsr)

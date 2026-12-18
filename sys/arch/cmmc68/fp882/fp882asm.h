/*
 * fp882asm.h -- conventions shared by the assembly routines.
 *
 * Every routine keeps the CIR base in %a0 and FP882_RESP_BUSY in %d1,
 * and uses only the registers the C ABI lets a function clobber
 * (%d0, %d1, %a0, %a1) unless it says otherwise.
 */

#include "fp882reg.h"

/* Load the two registers every dialog needs. */
	.macro	FPSETUP
	lea	FP882_BASE,%a0
	move.w	#FP882_RESP_BUSY,%d1
	.endm

/* Start an instruction. */
	.macro	FPCMD	cmd
	move.w	#\cmd,FP882_COMMAND(%a0)
	.endm

/*
 * Wait until the 68882 has taken the command: read the response CIR
 * until it is no longer "busy, come again".  The response is not
 * examined further.  The caller knows which dialog it started, and
 * with no exception enabled in the FPCR (FP882_FPCR_DEFAULT) the 68882
 * never answers "take exception" to a well-formed command.
 */
	.macro	FPWAIT
1:	cmp.w	(%a0),%d1
	beq.s	1b
	.endm

#define	FUNC(name)	.text; .even; .globl name; .type name,@function; name:
#define	END(name)	.size name,.-name

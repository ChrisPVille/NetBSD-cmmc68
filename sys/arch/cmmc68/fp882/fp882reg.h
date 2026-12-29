/*
 * fp882reg.h -- MC68881/MC68882 used as a memory-mapped peripheral.
 *
 * Register offsets (the coprocessor interface registers, CIRs), the
 * response values a 68010 has to interpret itself, and the command
 * words the library and the NetBSD/cmmc68 kernel issue.
 *
 * Plain #defines only: this file is included from C and from assembly.
 */

#ifndef _FP882REG_H_
#define _FP882REG_H_

/*
 * Where the CIRs are.  The CMMC-68 FPU card decodes them at 0xFD6000,
 * a 4 KB page of its own.  A NetBSD/cmmc68 process has that page at
 * the top of its address space instead (CMMC68_FPU_UVA in
 * <machine/cmmc68_mem.h>): the I/O space is the kernel's.
 */
#ifndef FP882_BASE
#ifdef __NetBSD__
#define	FP882_BASE		0xFFF000
#else
#define	FP882_BASE		0xFD6000
#endif
#endif

/* Coprocessor interface registers (16 bits unless noted) */
#define	FP882_RESPONSE		0x00	/* R   response primitive */
#define	FP882_CONTROL		0x02	/* W   abort / exception acknowledge */
#define	FP882_SAVE		0x04	/* R   state frame format word, starts a save */
#define	FP882_RESTORE		0x06	/* R/W state frame format word, starts a restore */
#define	FP882_OPWORD		0x08	/* W   F-line operation word (not needed) */
#define	FP882_COMMAND		0x0A	/* W   command word, starts an instruction */
#define	FP882_CONDITION		0x0E	/* W   condition to evaluate */
#define	FP882_OPERAND		0x10	/* R/W 32-bit data */
#define	FP882_REGSEL		0x14	/* R   register mask of an fmovem */
#define	FP882_INSTADDR		0x18	/* R/W 32-bit */
#define	FP882_OPADDR		0x1C	/* R/W 32-bit */

/* Control CIR */
#define	FP882_CTL_ABORT		0x0001
#define	FP882_CTL_XA		0x0002	/* exception acknowledge */

/*
 * Response CIR.  FP882_RESP_BUSY is the null primitive with "come
 * again": the 68882 is still working and the response must be read
 * again.  Anything else ends the wait.  Bit 0 of the answer to a
 * condition is the truth value.
 */
#define	FP882_RESP_BUSY		0x8900
#define	FP882_RESP_IDLE		0x0802	/* nothing in progress */
#define	FP882_RESP_TRUE		0x0001

/* State frame format words (save/restore CIR): version << 8 | size */
#define	FP882_FMT_NULL		0x0000	/* 68882 in its reset state */
#define	FP882_FMT_NOTREADY	0x0100	/* save: read the save CIR again */
#define	FP882_FMT_INVALID	0x0200	/* restore: format not accepted */
#define	FP882_FMT_VERSION(f)	(((f) >> 8) & 0xFF)
#define	FP882_FMT_SIZE(f)	((f) & 0xFF)	/* frame bytes that follow */
#define	FP882_FRAME_MAX		0xD4	/* 68882 busy frame */

/* Operand formats (source of an <ea>,FPn; destination of a move out) */
#define	FP882_FMT_L		0	/* 32-bit integer */
#define	FP882_FMT_S		1	/* single */
#define	FP882_FMT_X		2	/* extended (12 bytes) */
#define	FP882_FMT_W		4	/* 16-bit integer */
#define	FP882_FMT_D		5	/* double */
#define	FP882_FMT_B		6	/* 8-bit integer */

/* Operations (opmode field) */
#define	FP882_OP_MOVE		0x00
#define	FP882_OP_INT		0x01
#define	FP882_OP_SINH		0x02
#define	FP882_OP_INTRZ		0x03
#define	FP882_OP_SQRT		0x04
#define	FP882_OP_LOGNP1		0x06
#define	FP882_OP_ETOXM1		0x08
#define	FP882_OP_TANH		0x09
#define	FP882_OP_ATAN		0x0A
#define	FP882_OP_ASIN		0x0C
#define	FP882_OP_ATANH		0x0D
#define	FP882_OP_SIN		0x0E
#define	FP882_OP_TAN		0x0F
#define	FP882_OP_ETOX		0x10
#define	FP882_OP_TWOTOX		0x11
#define	FP882_OP_TENTOX		0x12
#define	FP882_OP_LOGN		0x14
#define	FP882_OP_LOG10		0x15
#define	FP882_OP_LOG2		0x16
#define	FP882_OP_ABS		0x18
#define	FP882_OP_COSH		0x19
#define	FP882_OP_NEG		0x1A
#define	FP882_OP_ACOS		0x1C
#define	FP882_OP_COS		0x1D
#define	FP882_OP_GETEXP		0x1E
#define	FP882_OP_GETMAN		0x1F
#define	FP882_OP_DIV		0x20
#define	FP882_OP_MOD		0x21
#define	FP882_OP_ADD		0x22
#define	FP882_OP_MUL		0x23
#define	FP882_OP_SGLDIV		0x24
#define	FP882_OP_REM		0x25
#define	FP882_OP_SCALE		0x26
#define	FP882_OP_SGLMUL		0x27
#define	FP882_OP_SUB		0x28
#define	FP882_OP_CMP		0x38
#define	FP882_OP_TST		0x3A

/*
 * Command words.  (Built with "+": "|" starts a comment in m68k gas.)
 *   FP882_CMD_RR(op, src, dst)   op   FPsrc,FPdst
 *   FP882_CMD_MR(op, fmt, dst)   op.fmt <operand CIR>,FPdst
 *   FP882_CMD_OUT(fmt, src)      fmove.fmt FPsrc,<operand CIR>
 */
#define	FP882_CMD_RR(op, src, dst)	(0x0000 + ((src) << 10) + ((dst) << 7) + (op))
#define	FP882_CMD_MR(op, fmt, dst)	(0x4000 + ((fmt) << 10) + ((dst) << 7) + (op))
#define	FP882_CMD_OUT(fmt, src)		(0x6000 + ((fmt) << 10) + ((src) << 7))

/* Control registers: one long each, in the order FPCR, FPSR, FPIAR */
#define	FP882_CR_FPCR		0x1000
#define	FP882_CR_FPSR		0x0800
#define	FP882_CR_FPIAR		0x0400
#define	FP882_CR_ALL		0x1C00
#define	FP882_CMD_CR_IN(regs)	(0x8000 + (regs))	/* <operand CIR> -> regs */
#define	FP882_CMD_CR_OUT(regs)	(0xA000 + (regs))	/* regs -> <operand CIR> */

/* fmovem FP0-FP7, three longs each, FP0 first */
#define	FP882_CMD_FPREGS_IN	0xD0FF
#define	FP882_CMD_FPREGS_OUT	0xF0FF

/* FPCR */
#define	FP882_FPCR_RN		0x0000	/* round to nearest */
#define	FP882_FPCR_RZ		0x0010	/* toward zero */
#define	FP882_FPCR_RM		0x0020	/* toward minus infinity */
#define	FP882_FPCR_RP		0x0030	/* toward plus infinity */
#define	FP882_FPCR_ROUND	0x0030
#define	FP882_FPCR_PX		0x0000	/* round results to extended */
#define	FP882_FPCR_PS		0x0040	/* to single */
#define	FP882_FPCR_PD		0x0080	/* to double */
#define	FP882_FPCR_PREC		0x00C0
#define	FP882_FPCR_ENABLES	0xFF00	/* exception enables: leave clear */

/*
 * The FPCR the library expects: results rounded once, to double, as
 * IEEE 754 arithmetic on doubles requires (single results stay
 * correctly rounded too), and no exception enabled, because nothing
 * here services a "take exception" response.
 */
#define	FP882_FPCR_DEFAULT	FP882_FPCR_PD

/* FPSR */
#define	FP882_FPSR_N		0x08000000
#define	FP882_FPSR_Z		0x04000000
#define	FP882_FPSR_I		0x02000000
#define	FP882_FPSR_NAN		0x01000000
#define	FP882_FPSR_AIOP		0x80	/* accrued: invalid operation */
#define	FP882_FPSR_AOVFL	0x40	/* overflow */
#define	FP882_FPSR_AUNFL	0x20	/* underflow */
#define	FP882_FPSR_ADZ		0x10	/* divide by zero */
#define	FP882_FPSR_AINEX	0x08	/* inexact */

#endif /* _FP882REG_H_ */

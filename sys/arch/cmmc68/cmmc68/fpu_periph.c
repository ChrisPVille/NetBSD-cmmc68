/*	$NetBSD$	*/

/*
 * MC68881/MC68882 on the CMMC-68 FPU card: a memory-mapped peripheral,
 * driven from user mode.
 *
 * The 68010 has no coprocessor interface, so nothing traps: a program
 * (through libfp882, arch/cmmc68/fp882) writes commands and operands
 * straight to the 68882's coprocessor interface registers (CIRs).  The
 * kernel's only job is to make that safe between processes:
 *
 *   - The CIRs sit alone in the 4 KB page at CMMC68_FPU_PA.  That page
 *     is mapped supervisor-only at the same address in every MMU
 *     context (the bootloader's identity I/O map).  User mode reaches
 *     it only in the context of the LWP that owns the 68882, where the
 *     pmap sets the PTE's user bit (pmap_fpu_grant()).
 *
 *   - Any other LWP that touches the page takes a bus error.
 *     buserr10 (locore.s) calls fpu_fault(), which saves the owner's
 *     state into its PCB, loads the faulting LWP's state, moves the
 *     user bit and returns; the faulted bus cycle is then rerun.
 *     Nothing happens on a context switch, so only programs that use
 *     the FPU pay, and only when the owner changes.
 *
 *   - State is saved and restored through the CIRs, the way a 68020
 *     executes fsave/fmovem/frestore.  The state frame carries an
 *     instruction that was in progress, so a program interrupted in
 *     the middle of a dialog with the 68882 resumes where it stopped.
 *
 *   - A load always starts by resetting the 68882, so nothing of the
 *     previous owner is ever visible to the next one.
 *
 * fpu_save() and fpu_restore() are the hooks the shared m68k signal
 * code calls (cpu_getmcontext()/cpu_setmcontext()): a handler runs
 * with an idle 68882 and the interrupted state comes back on return.
 * exec, fork and LWP exit are handled with the MI hook lists and LWP
 * specific data, so nothing else in shared code knows about this.
 *
 * The kernel itself never computes with the FPU.
 */

#include <sys/cdefs.h>
__KERNEL_RCSID(0, "$NetBSD$");

#include <sys/param.h>
#include <sys/systm.h>
#include <sys/device.h>
#include <sys/kernel.h>
#include <sys/lwp.h>
#include <sys/proc.h>

#include <uvm/uvm_extern.h>

#include <machine/autoconf.h>
#include <machine/cpu.h>
#include <machine/frame.h>
#include <machine/pcb.h>
#include <machine/cmmc68_mem.h>

#include <m68k/m68k.h>

#define	FP882_BASE	CMMC68_FPU_PA
#include <arch/cmmc68/fp882/fp882reg.h>

#define	CIR16(o)	(*(volatile uint16_t *)(CMMC68_FPU_PA + (o)))
#define	CIR32(o)	(*(volatile uint32_t *)(CMMC68_FPU_PA + (o)))

/* Polls before giving up on a 68882 that stays busy */
#define	FPU_SPIN	100000

/* LWP whose state is in the 68882; NULL if it holds nobody's. */
struct lwp *fpu_lwp;

static specificdata_key_t fpu_key;	/* marks LWPs to clean up at exit */

static int	fpu_match(device_t, cfdata_t, void *);
static void	fpu_attach(device_t, device_t, void *);

CFATTACH_DECL_NEW(fpu, 0, fpu_match, fpu_attach, NULL, NULL);

static inline struct fpframe *
fpu_frame(struct lwp *l)
{
	struct pcb *pcb = lwp_getpcb(l);

	return &pcb->pcb_fpregs;
}

/* ------------------------------------------------------------------ */
/* The 68882 itself.  Everything here runs at splhigh(). */

/* Read the response CIR until the 68882 stops answering "come again". */
static uint16_t
fpu_wait(void)
{
	u_int n = FPU_SPIN;
	uint16_t r;

	while ((r = CIR16(FP882_RESPONSE)) == FP882_RESP_BUSY && --n != 0)
		continue;
	return r;
}

static uint16_t
fpu_cmd(uint16_t cmd)
{
	CIR16(FP882_COMMAND) = cmd;
	return fpu_wait();
}

static inline bool
fpu_frame_ok(uint16_t fmt)
{
	u_int size = FP882_FMT_SIZE(fmt);

	return FP882_FMT_VERSION(fmt) != 0 && size != 0 &&
	    size <= FP882_FRAME_MAX && (size & 3) == 0;
}

/*
 * fsave + fmovem: move the 68882's state into *f.  The registers stay
 * in the 68882, but an instruction that was in progress is now only in
 * the frame.
 *
 * The frame arrives last long first, which lays it out in memory as
 * a 68020's "fsave -(An)" would.
 */
static void
fpu_hw_save(struct fpframe *f)
{
	u_int i, n = FPU_SPIN;
	uint32_t *p;
	uint16_t fmt;

	while ((fmt = CIR16(FP882_SAVE)) == FP882_FMT_NOTREADY && --n != 0)
		continue;
	if (!fpu_frame_ok(fmt)) {
		/* Reset state (never used since its last reset). */
		f->FPF_u1.FPF_null = 0;
		return;
	}
	f->FPF_u1.FPF_null = (uint32_t)fmt << 16;
	n = FP882_FMT_SIZE(fmt) / 4;
	p = (uint32_t *)&f->FPF_u2 + n;
	while (n-- != 0)
		*--p = CIR32(FP882_OPERAND);

	fpu_cmd(FP882_CMD_FPREGS_OUT);
	(void)CIR16(FP882_REGSEL);
	for (i = 0; i < __arraycount(f->fpf_regs); i++)
		f->fpf_regs[i] = CIR32(FP882_OPERAND);
	fpu_cmd(FP882_CMD_CR_OUT(FP882_CR_ALL));
	f->fpf_fpcr = CIR32(FP882_OPERAND);
	f->fpf_fpsr = CIR32(FP882_OPERAND);
	f->fpf_fpiar = CIR32(FP882_OPERAND);
}

/* Reset the 68882 and give it the FPCR that libfp882 expects. */
static void
fpu_hw_reset(void)
{
	CIR16(FP882_RESTORE) = FP882_FMT_NULL;
	fpu_cmd(FP882_CMD_CR_IN(FP882_CR_FPCR));
	CIR32(FP882_OPERAND) = FP882_FPCR_DEFAULT;
}

/* frestore: give the 68882 the state frame of *f, registers untouched. */
static bool
fpu_hw_frame(const struct fpframe *f)
{
	uint16_t fmt = f->FPF_u1.FPF_null >> 16;
	const uint32_t *p = (const uint32_t *)&f->FPF_u2;
	u_int n;

	CIR16(FP882_RESTORE) = fmt;
	if ((CIR16(FP882_RESTORE) & 0xFF00) == FP882_FMT_INVALID)
		return false;
	for (n = FP882_FMT_SIZE(fmt) / 4; n != 0; n--)
		CIR32(FP882_OPERAND) = *p++;
	return true;
}

/*
 * fmovem + frestore: replace the 68882's state with *f.  A null frame
 * (an LWP that has not used the FPU, or one that just exec'ed) and a
 * frame the 68882 will not take both give the reset state.
 */
static void
fpu_hw_load(const struct fpframe *f)
{
	uint16_t fmt = f->FPF_u1.FPF_null >> 16;
	u_int i;

	/* Nothing of the previous owner may survive. */
	CIR16(FP882_RESTORE) = FP882_FMT_NULL;
	if (!fpu_frame_ok(fmt)) {
		fpu_hw_reset();
		return;
	}

	fpu_cmd(FP882_CMD_CR_IN(FP882_CR_ALL));
	CIR32(FP882_OPERAND) = f->fpf_fpcr;
	CIR32(FP882_OPERAND) = f->fpf_fpsr;
	CIR32(FP882_OPERAND) = f->fpf_fpiar;
	fpu_cmd(FP882_CMD_FPREGS_IN);
	(void)CIR16(FP882_REGSEL);
	for (i = 0; i < __arraycount(f->fpf_regs); i++)
		CIR32(FP882_OPERAND) = f->fpf_regs[i];
	(void)fpu_wait();

	if (!fpu_hw_frame(f))
		fpu_hw_reset();
}

/* ------------------------------------------------------------------ */
/* Ownership */

/* l gives up the 68882 without saving anything (exec, exit). */
static void
fpu_discard(struct lwp *l)
{
	int s = splhigh();

	if (fpu_lwp == l) {
		fpu_lwp = NULL;
		pmap_fpu_revoke();
	}
	splx(s);
}

/*
 * Make the current LWP the owner: its state goes into the 68882, the
 * previous owner's into that LWP's PCB, and user mode gets the page.
 */
static void
fpu_own(struct lwp *l)
{
	if (fpu_lwp != l) {
		if (fpu_lwp != NULL)
			fpu_hw_save(fpu_frame(fpu_lwp));
		fpu_hw_load(fpu_frame(l));
		fpu_lwp = l;
	}
	pmap_fpu_grant();
}

/*
 * A user-mode bus error in the FPU page (called from buserr10 with the
 * trap frame).  Returns nonzero if the access should be retried, zero
 * if it is a real bus error.
 */
int
fpu_fault(struct frame *fp)
{
	struct lwp *l = curlwp;
	int s;

	if (fputype == FPU_NONE)
		return 0;
	/* l already had access: the 68882 itself did not answer. */
	if (fpu_lwp == l && pmap_fpu_granted())
		return 0;

	l->l_md.md_regs = fp->f_regs;
	if (lwp_getspecific(fpu_key) == NULL)
		lwp_setspecific(fpu_key, l);	/* fpu_lwp_exit() at exit */

	s = splhigh();
	fpu_own(l);
	splx(s);
	return 1;
}

/* Bring the current LWP's PCB up to date and return its FPU state. */
static struct fpframe *
fpu_sync(struct lwp *l)
{
	struct fpframe *pf = fpu_frame(l);

	if (fpu_lwp == l)
		fpu_hw_save(pf);
	return pf;
}

/*
 * Copy the current LWP's FPU state to *f, for cpu_getmcontext() (which
 * passes the PCB's own frame and copies from there).
 *
 * When this is for a signal, the handler must find an idle 68882 even
 * if the signal interrupted an instruction; the state frame then holds
 * the dialog.  So the saved state stays in the PCB and in *f, and the
 * 68882 goes on with its registers and the idle frame taken at attach.
 * That needs the 68882: an LWP that has FPU state but is not the owner
 * becomes the owner first.  (It has been through fpu_fault(), so it is
 * marked for fpu_lwp_exit().)  fpu_restore() brings the state back.
 */
void
fpu_save(struct fpframe *f)
{
	struct lwp *l = curlwp;
	struct fpframe *pf = fpu_frame(l);
	int s = splhigh();

	if (fpu_lwp != l && pf->FPF_u1.FPF_null != 0)
		fpu_own(l);
	if (fpu_lwp == l) {
		fpu_hw_save(pf);
		if (pf->FPF_u1.FPF_null != 0)
			(void)fpu_hw_frame(&fpu_idle_frame);
	}
	splx(s);
	if (f != pf)
		*f = *pf;
}

/* Make *f the current LWP's FPU state. */
void
fpu_restore(struct fpframe *f)
{
	struct lwp *l = curlwp;
	struct fpframe *pf = fpu_frame(l);
	int s;

	if (f != pf)
		*pf = *f;
	s = splhigh();
	if (fpu_lwp == l)
		fpu_hw_load(pf);
	splx(s);
}

/* exec: the new image starts without FPU state (setregs() nulls the PCB). */
static void
fpu_exechook(struct proc *p, void *arg)
{
	fpu_discard(curlwp);
}

/* fork: the child starts with a copy of the parent's state. */
static void
fpu_forkhook(struct proc *p2, struct proc *p1)
{
	struct lwp *l2 = LIST_FIRST(&p2->p_lwps);

	if (curlwp->l_proc == p1 && l2 != NULL) {
		int s = splhigh();

		*fpu_frame(l2) = *fpu_sync(curlwp);
		splx(s);
	}
}

/* LWP exit: destructor of the LWP specific data set in fpu_fault(). */
static void
fpu_lwp_exit(void *arg)
{
	fpu_discard(arg);
}

/* ------------------------------------------------------------------ */
/* Autoconfiguration */

static int fpu_attached;

static int
fpu_match(device_t parent, cfdata_t cf, void *aux)
{
	return !fpu_attached;
}

static void
fpu_attach(device_t parent, device_t self, void *aux)
{
	const char *name;
	int type;

	fpu_attached = 1;

	/*
	 * Reset it, run one instruction so that it is idle rather than in
	 * its reset state, and take a state frame: its size tells the
	 * 68881 from the 68882, and cpu_setmcontext() needs an idle frame
	 * for contexts made by userland.
	 */
	CIR16(FP882_CONTROL) = FP882_CTL_ABORT;
	CIR16(FP882_RESTORE) = FP882_FMT_NULL;
	if (fpu_wait() != FP882_RESP_IDLE) {
		aprint_error(": no MC68881/MC68882 response\n");
		mainbus_note(" %s (no response)", device_xname(self));
		return;
	}
	fpu_hw_reset();
	fpu_hw_save(&fpu_idle_frame);
	CIR16(FP882_RESTORE) = FP882_FMT_NULL;

	switch (fpu_idle_frame.FPF_u1.FPF_nonnull.FPF_fsize) {
	case 0x18:
		type = FPU_68881;
		name = "MC68881";
		break;
	case 0x38:
		type = FPU_68882;
		name = "MC68882";
		break;
	default:
		aprint_error(": unknown state frame %#x\n",
		    fpu_idle_frame.FPF_u1.FPF_null);
		mainbus_note(" %s (unknown type)", device_xname(self));
		return;
	}

	if (lwp_specific_key_create(&fpu_key, fpu_lwp_exit) != 0 ||
	    exechook_establish(fpu_exechook, NULL) == NULL ||
	    forkhook_establish(fpu_forkhook) == NULL) {
		aprint_error(": cannot establish hooks\n");
		mainbus_note(" %s (failed)", device_xname(self));
		return;
	}
	fputype = type;
	aprint_normal(": %s, user mode access at %#x\n", name, CMMC68_FPU_PA);
	mainbus_note(" %s (%s)", device_xname(self), name);
}

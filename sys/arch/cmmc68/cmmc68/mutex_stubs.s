/*	$NetBSD$	*/

/*
 * Mutex stubs for CMMC68 (MC68010, uniprocessor).
 *
 * The shared m68k stubs (arch/m68k/m68k/lock_stubs.s) use casl, which
 * the 68010 lacks, so on this CPU kernel mutexes would otherwise go
 * through the C paths in kern_mutex.c on every operation.  The 100 Hz
 * clock path alone takes several mutexes per tick.
 *
 * mutex_enter/mutex_exit: adaptive mutexes.  The 68010 is uniprocessor
 * only, so the owner word is tested and set with interrupts masked
 * instead of with casl; a waiter can only set MUTEX_BIT_WAITERS from
 * another LWP, which cannot run in between, so no wakeup is lost.
 * Anything but the uncontended case goes to mutex_vector_enter/exit,
 * except spin mutexes, which go straight to mutex_spin_enter/exit.
 *
 * mutex_spin_enter/mutex_spin_exit: without DIAGNOSTIC or LOCKDEBUG on
 * a uniprocessor, kern_mutex.c keeps no lock word for spin mutexes:
 * entering one only raises the IPL and counts the nesting in curcpu(),
 * and exiting the outermost one restores the saved IPL.
 *
 * <machine/mutex.h> defines __HAVE_MUTEX_STUBS and
 * __HAVE_SPIN_MUTEX_STUBS under the same conditions as below.
 */

#include "opt_lockdebug.h"

#include <machine/asm.h>

#include "assym.h"

	.file	"mutex_stubs.s"
	.text

#if !defined(LOCKDEBUG)

/*
 * mutex_enter(kmutex_t *mtx)
 */
ENTRY(mutex_enter)
	movl	4(%sp),%a0
	movw	%sr,%d1
	oriw	#PSL_HIGHIPL,%sr
	tstl	(%a0)			| unowned?
	jne	1f
	movl	_C_LABEL(cpuinfo)+CI_CURLWP,(%a0) | curlwp
	movw	%d1,%sr
	rts
1:	movw	%d1,%sr
	btst	#0,3(%a0)		| MUTEX_BIT_SPIN
	jne	_C_LABEL(mutex_spin_enter)
	jra	_C_LABEL(mutex_vector_enter)

/*
 * mutex_exit(kmutex_t *mtx)
 */
ENTRY(mutex_exit)
	movl	4(%sp),%a0
	movl	_C_LABEL(cpuinfo)+CI_CURLWP,%d0 | curlwp
	movw	%sr,%d1
	oriw	#PSL_HIGHIPL,%sr
	cmpl	(%a0),%d0		| owned by us, no waiters?
	jne	1f
	clrl	(%a0)
	movw	%d1,%sr
	rts
1:	movw	%d1,%sr
	btst	#0,3(%a0)		| MUTEX_BIT_SPIN
	jne	_C_LABEL(mutex_spin_exit)
	jra	_C_LABEL(mutex_vector_exit)

#endif /* !LOCKDEBUG */

#if !defined(LOCKDEBUG) && !defined(DIAGNOSTIC)

/*
 * mutex_spin_enter(kmutex_t *mtx)
 *	s = splraiseipl(mtx->mtx_ipl);
 *	if (curcpu()->ci_mtx_count-- == 0)
 *		curcpu()->ci_mtx_oldspl = s;
 */
ENTRY(mutex_spin_enter)
	movl	4(%sp),%a0
	moveq	#0,%d1
	movw	%sr,%d1			| s
	movw	MTX_IPL(%a0),%d0	| PSL value of the mutex's IPL
	cmpw	#PSL_HIGHIPL,%d0	| _splraise(): raise if level >= HIGHIPL
	jcc	1f
	cmpw	%d1,%d0			| ... or level > s (unsigned)
	jls	2f
1:	movw	%d0,%sr
2:	lea	_C_LABEL(cpuinfo),%a0
	tstl	CI_MTX_COUNT(%a0)
	jne	3f
	movl	%d1,CI_MTX_OLDSPL(%a0)
3:	subql	#1,CI_MTX_COUNT(%a0)
	rts

/*
 * mutex_spin_exit(kmutex_t *mtx)
 *	s = curcpu()->ci_mtx_oldspl;
 *	if (++curcpu()->ci_mtx_count == 0)
 *		splx(s);
 */
ENTRY(mutex_spin_exit)
	lea	_C_LABEL(cpuinfo),%a0
	movl	CI_MTX_OLDSPL(%a0),%d0
	addql	#1,CI_MTX_COUNT(%a0)
	jne	1f
	movw	%d0,%sr
1:	rts

#endif /* !LOCKDEBUG && !DIAGNOSTIC */

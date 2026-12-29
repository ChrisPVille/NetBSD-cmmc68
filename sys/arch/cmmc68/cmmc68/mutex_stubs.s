/*	$NetBSD$	*/

/*
 * Mutex and reader/writer lock stubs for CMMC68 (MC68010, uniprocessor).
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
 *
 * rw_enter/rw_exit/rw_tryenter: the same for reader/writer locks, whose
 * owner word kern_rwlock.c otherwise changes with a compare-and-swap
 * built from a restartable sequence, in rw_vector_enter() and
 * rw_vector_exit(), on every operation; a page fault takes four.  The
 * word is read and written with interrupts masked.  A lock that is
 * held the other way, wanted by a writer, or has waiters goes to the
 * rw_vector functions, which see the word as it was.
 * <machine/rwlock.h> defines __HAVE_RW_STUBS; kern_rwlock.c takes it
 * away again under LOCKDEBUG.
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

/*
 * rw_enter(krwlock_t *rw, krw_t op)		RW_READER is 0
 */
ENTRY(rw_enter)
	movl	4(%sp),%a0
	movw	%sr,%d1
	oriw	#PSL_HIGHIPL,%sr
	tstl	8(%sp)
	jne	1f
	moveq	#RW_WRITE_LOCKED+RW_WRITE_WANTED,%d0
	andb	3(%a0),%d0
	jne	2f
	addl	#RW_READ_INCR,(%a0)	| one reader more
	movw	%d1,%sr
	rts
1:	tstl	(%a0)			| unowned, nobody waiting?
	jne	2f
	movl	_C_LABEL(cpuinfo)+CI_CURLWP,%d0
	addql	#RW_WRITE_LOCKED,%d0
	movl	%d0,(%a0)
	movw	%d1,%sr
	rts
2:	movw	%d1,%sr
	jra	_C_LABEL(rw_vector_enter)

/*
 * int rw_tryenter(krwlock_t *rw, krw_t op)
 */
ENTRY(rw_tryenter)
	movl	4(%sp),%a0
	movw	%sr,%d1
	oriw	#PSL_HIGHIPL,%sr
	tstl	8(%sp)
	jne	1f
	moveq	#RW_WRITE_LOCKED+RW_WRITE_WANTED,%d0
	andb	3(%a0),%d0
	jne	2f
	addl	#RW_READ_INCR,(%a0)
	movw	%d1,%sr
	moveq	#1,%d0
	rts
1:	tstl	(%a0)
	jne	2f
	movl	_C_LABEL(cpuinfo)+CI_CURLWP,%d0
	addql	#RW_WRITE_LOCKED,%d0
	movl	%d0,(%a0)
	movw	%d1,%sr
	moveq	#1,%d0
	rts
2:	movw	%d1,%sr
	jra	_C_LABEL(rw_vector_tryenter)

/*
 * rw_exit(krwlock_t *rw)
 */
ENTRY(rw_exit)
	movl	4(%sp),%a0
	movw	%sr,%d1
	oriw	#PSL_HIGHIPL,%sr
	movl	(%a0),%d0
	btst	#RW_WRITE_LOCKED_BIT,%d0
	jne	1f
	btst	#RW_HAS_WAITERS_BIT,%d0
	jne	2f
	subl	#RW_READ_INCR,(%a0)	| one reader fewer
	movw	%d1,%sr
	rts
1:	subl	_C_LABEL(cpuinfo)+CI_CURLWP,%d0
	subql	#RW_WRITE_LOCKED,%d0	| ours, and nobody waiting?
	jne	2f
	clrl	(%a0)
	movw	%d1,%sr
	rts
2:	movw	%d1,%sr
	jra	_C_LABEL(rw_vector_exit)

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

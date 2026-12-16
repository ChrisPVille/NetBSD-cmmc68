/*	$NetBSD$	*/

/*
 * Spin mutex stubs for CMMC68 (MC68010, uniprocessor).
 *
 * Without DIAGNOSTIC or LOCKDEBUG on a uniprocessor, kern_mutex.c keeps
 * no lock word for spin mutexes: entering one only raises the IPL and
 * counts the nesting in curcpu(), and exiting the outermost one restores
 * the saved IPL.  These do exactly that without the C call chain
 * (mutex_vector_enter), which the 100 Hz clock path hits constantly.
 * <machine/mutex.h> defines __HAVE_SPIN_MUTEX_STUBS under the same
 * condition.
 */

#include "opt_lockdebug.h"

#include <machine/asm.h>
#include <machine/psl.h>

#include "assym.h"

	.file	"mutex_stubs.s"
	.text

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
2:	lea	_C_LABEL(cpu_info_store),%a0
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
	lea	_C_LABEL(cpu_info_store),%a0
	movl	CI_MTX_OLDSPL(%a0),%d0
	addql	#1,CI_MTX_COUNT(%a0)
	jne	1f
	movw	%d0,%sr
1:	rts

#endif /* !LOCKDEBUG && !DIAGNOSTIC */

#include <m68k/mutex.h>

/*
 * cmmc68/mutex_stubs.s provides the mutex fast paths; the shared m68k
 * ones need casl, which the 68010 lacks.  kern_mutex.c ignores both
 * under LOCKDEBUG, and the spin stubs assume a uniprocessor kernel
 * without DIAGNOSTIC (no spin lock word).
 */
#ifdef __MUTEX_PRIVATE
#define	__HAVE_MUTEX_STUBS		1
#if !defined(DIAGNOSTIC) && !defined(MULTIPROCESSOR)
#define	__HAVE_SPIN_MUTEX_STUBS		1
#endif
#endif

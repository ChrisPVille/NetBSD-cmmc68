#include <m68k/mutex.h>

/*
 * Uniprocessor spin mutexes need no lock word without DIAGNOSTIC or
 * LOCKDEBUG; cmmc68/mutex_stubs.s then provides mutex_spin_enter/exit
 * (kern_mutex.c drops the stubs itself under LOCKDEBUG).
 */
#if defined(__MUTEX_PRIVATE) && !defined(DIAGNOSTIC) && !defined(MULTIPROCESSOR)
#define	__HAVE_SPIN_MUTEX_STUBS		1
#endif

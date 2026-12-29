#include <m68k/rwlock.h>

/*
 * cmmc68/mutex_stubs.s provides rw_enter, rw_exit and rw_tryenter for
 * the uncontended cases.  kern_rwlock.c undefines this under LOCKDEBUG.
 */
#ifdef __RWLOCK_PRIVATE
#define	__HAVE_RW_STUBS			1
#endif

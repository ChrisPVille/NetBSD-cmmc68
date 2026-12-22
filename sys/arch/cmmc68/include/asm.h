/*	$NetBSD$	*/

#include <m68k/asm.h>

#ifdef _KERNEL
/*
 * copyin() and copyout() are the port's own (cmmc68/copy_cmmc68.s);
 * m68k/m68k/copy.s leaves its versions out.
 */
#define	__HAVE_M68K_MD_COPYINOUT
#endif

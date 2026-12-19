/*	$NetBSD$	*/

#ifndef _CMMC68_AUTOCONF_H_
#define _CMMC68_AUTOCONF_H_

#ifdef _KERNEL
/* cmmc68/mainbus.c: add to the console's one line of devices */
void	mainbus_note(const char *, ...) __printflike(1, 2);
#endif

#endif /* _CMMC68_AUTOCONF_H_ */

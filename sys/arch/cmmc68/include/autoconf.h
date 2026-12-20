/*	$NetBSD$	*/

#ifndef _CMMC68_AUTOCONF_H_
#define _CMMC68_AUTOCONF_H_

#ifdef _KERNEL
/* cmmc68/mainbus.c: a device attached and works; list it on the console */
void	mainbus_note(device_t);
void	cmmc68_seed_entropy(void);
#endif

#endif /* _CMMC68_AUTOCONF_H_ */

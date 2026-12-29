/*	$NetBSD$	*/

/*
 * Read before every source file of sc.  sc.h makes an attr_get() of
 * its own, from the insides of an old ncurses, unless one is a macro:
 * NetBSD's curses has the function.
 */
#include <curses.h>
#define	attr_get(a, p, o)	wattr_get(stdscr, a, p, o)
/* the System V names of these two */
#define	resetterm()		reset_shell_mode()
#define	fixterm()		reset_prog_mode()

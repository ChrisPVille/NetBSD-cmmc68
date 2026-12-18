/*
 * selftest.h -- libfp882 self-test, shared by the bare-metal example
 * and the NetBSD kernel test.  Freestanding: needs only a character
 * output routine.
 */

#ifndef _FP882_SELFTEST_H_
#define _FP882_SELFTEST_H_

/* Run every check, report through putc, return the number of failures. */
int	fp882_selftest(void (*putc)(int));

#endif

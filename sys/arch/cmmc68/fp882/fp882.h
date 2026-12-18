/*
 * fp882.h -- C interface of libfp882, the MC68882 peripheral library.
 *
 * Most of the library needs no header: it defines the functions the
 * compiler and <math.h> already declare (__adddf3, sqrt, sin, ...).
 * This header covers the rest.
 */

#ifndef _FP882_H_
#define _FP882_H_

#include "fp882reg.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Reset the 68882 and load FP882_FPCR_DEFAULT.  Call once at startup on
 * bare metal.  Optional under NetBSD/cmmc68: the kernel gives a process
 * a reset 68882 with that FPCR on its first access.
 */
void		fp882_init(void);

/* FPCR (rounding mode and precision) and FPSR (exception flags). */
unsigned long	fp882_getcr(void);
void		fp882_setcr(unsigned long);
unsigned long	fp882_getsr(void);
void		fp882_setsr(unsigned long);

/* Sum of a[i] * b[i] for i < n, keeping the sum in the 68882. */
double		fp882_dot(const double *a, const double *b, unsigned n);

#ifdef __cplusplus
}
#endif

#endif /* _FP882_H_ */

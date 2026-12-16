/*	$NetBSD$	*/

/*
 * Copyright (c) 2020 The NetBSD Foundation, Inc.
 * All rights reserved.
 *
 * This code is derived from software contributed to The NetBSD Foundation
 * by Rin Okuyama.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY THE NETBSD FOUNDATION, INC. AND CONTRIBUTORS
 * ``AS IS'' AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED
 * TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR
 * PURPOSE ARE DISCLAIMED.  IN NO EVENT SHALL THE FOUNDATION OR CONTRIBUTORS
 * BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
 * CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
 * SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 * INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
 * CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
 * ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
 * POSSIBILITY OF SUCH DAMAGE.
 */

/*
 * __muldi3 for CMMC68 (MC68010).
 *
 * Derived from common/lib/libc/arch/m68k/gen/muldi3.S (rin), which is
 * for the 68060 and has no 68010 path: the 68010 has neither mulul nor
 * mulsl, so the cross terms are also built from 16 * 16 --> 32 muluw.
 * It is linked into the kernel ahead of libkern, so libkern's generic
 * C __muldi3 (quad/muldi3.c) is not pulled in.  The timecounter
 * (tc_windup, bintime2timespec/timeval) calls it several times per
 * clock tick.
 *
 * int64_t __muldi3(int64_t X, int64_t Y): low 64 bits of X * Y in
 * %d0:%d1.  Notation: H32:L32 = high:low 32 bits of a variable,
 * H:L = high:low 16 bits of a variable/register.
 */

#include <machine/asm.h>

#define NSAVED	4		/* %d2-%d5 */

#define X_H32 ((NSAVED + 1) * 4)
#define X_L32 (X_H32 + 4)
#define Y_H32 (X_L32 + 4)
#define Y_L32 (Y_H32 + 4)

ENTRY(__muldi3)
	moveml	%d2-%d5, -(%sp)	| push %d2-%d5

| First, calculate (X_L32 * Y_L32) as a 64bit integer.

	movel	X_L32(%sp), %a0	| save X_L32
	movel	Y_L32(%sp), %a1	| save Y_L32

	movel	%a0, %d2	| prepare for X_L32(H) in L
	movel	%a1, %d3	| prepare for Y_L32(H) in L

	movel	%a0, %d4	| X_L32(L) in L
	movel	%a1, %d1	| Y_L32(L) in L
	movel	%a0, %d0	| X_L32(L) in L

	swap	%d2		| X_L32(H) in L
	swap	%d3 		| Y_L32(H) in L

	muluw	%d1, %d4	| A = X_L32(L) * Y_L32(L)
	muluw	%d2, %d1	| B = X_L32(H) * Y_L32(L)
	muluw	%d3, %d2	| C = X_L32(H) * Y_L32(H)
	muluw	%d0, %d3	| D = X_L32(L) * Y_L32(H)

	movel	%d4, %d0	| extract A(H)
	clrw	%d0
	swap	%d0

	addl	%d0, %d1	| B += A(H) (no carry; max 0xffff0000)

	addl	%d3, %d1	| B += D
	bccs	1f		| if (carry)
	addil	#0x10000, %d2	| 	C += 0x10000

1:	swap	%d1		| B(H) <--> B(L)

| (%d0), (%d1), %d2 = C, %d3 = free, %d4 = A

	clrl	%d3		| extract B(H)
	movew	%d1, %d3

	movew	%d4, %d1	| %d1 = (B(L) << 16) + A(L)

	addl	%d3, %d2	| C += B(H)

| We have (X_L32 * Y_L32) in %d2:%d1. Lower 32bit was completed.
| Add (X_L32 * Y_H32 + X_H32 * Y_L32) to higher 32bit.
|
| (%d0), (%d1), %d2 = C, %d3 = free, %d4 = free

| Low 32bit of a 32 * 32 product from 16 * 16 --> 32 muluw:
|   a * b = a(L) * b(L) + ((a(H) * b(L) + a(L) * b(H)) << 16)
|
| (%d0), (%d1), %d2 = C, %d3-%d5 = free

| A zero high word skips its cross term: GCC has no 32 * 32 --> 64
| pattern here, so 32 * 32 and 64 * 32 products come through here too.

	movel	Y_H32(%sp), %d3	| b = Y_H32
	jeq	2f		| E = 0
	movel	%a0, %d0	| a = X_L32
	movel	%d0, %d4
	muluw	%d3, %d4	| a(L) * b(L)
	movel	%d0, %d5
	swap	%d5
	muluw	%d3, %d5	| a(H) * b(L)
	swap	%d3
	muluw	%d0, %d3	| a(L) * b(H)
	addw	%d3, %d5
	swap	%d5
	clrw	%d5
	addl	%d5, %d4	| E = X_L32 * Y_H32
	addl	%d4, %d2	| C += E

2:	movel	X_H32(%sp), %d3	| b = X_H32
	jeq	3f		| F = 0
	movel	%a1, %d0	| a = Y_L32
	movel	%d0, %d4
	muluw	%d3, %d4	| a(L) * b(L)
	movel	%d0, %d5
	swap	%d5
	muluw	%d3, %d5	| a(H) * b(L)
	swap	%d3
	muluw	%d0, %d3	| a(L) * b(H)
	addw	%d3, %d5
	swap	%d5
	clrw	%d5
	addl	%d5, %d4	| F = X_H32 * Y_L32
	addl	%d4, %d2	| C += F
3:	movel	%d2, %d0	| %d0 = C + E + F

	moveml	(%sp)+, %d2-%d5	| pop %d2-%d5
	rts
END(__muldi3)

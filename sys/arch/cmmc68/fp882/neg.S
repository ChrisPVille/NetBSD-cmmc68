/*
 * neg.S -- __negdf2 and __negsf2: flip the sign bit.  No FPU access.
 *
 * They are here because libgcc keeps them in the same objects as its
 * add/subtract/multiply/divide, so leaving them out would pull those
 * objects into the link and clash with the routines in this library.
 */

#include "fp882asm.h"

FUNC(__negdf2)
	move.l	4(%sp),%d0
	move.l	8(%sp),%d1
	bchg	#31,%d0
	rts
END(__negdf2)

FUNC(__negsf2)
	move.l	4(%sp),%d0
	bchg	#31,%d0
	rts
END(__negsf2)

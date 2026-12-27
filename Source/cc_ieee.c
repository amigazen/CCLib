/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 amigazen project
 */

/*
 * cc_ieee.c - IEEEDP* calls through SetupSTDIO's per-task mathbase
 *
 * No C floating-point operators - only pass DOUBLE bits to mathieeedoubbas.
 * LVO jumpers live in cc_ieee_lvo.asm; C uses __ASM__/__REG__ prototypes
 * from <clib/compiler-specific.h> (CLib39x style).
 */

#include <exec/types.h>
#include <clib/compiler-specific.h>

#include <proto/exec.h>

#include "private/cc_internal.h"
#include "private/cc_ieee.h"

/* Defined in cc_ieee_lvo.asm - base in A6, IEEE args in d0/d1[/d2/d3]. */
DOUBLE __ASM__ cc_ieeedp_flt_raw(
	__REG__(a6, APTR base), __REG__(d0, LONG v));

APTR
cc_get_mathbase(void)
{
	cc_task_UserData *ud;

	ud = cc_get_ud();
	if (ud == (cc_task_UserData *)NULL)
		return (APTR)NULL;
	return ud->mathbase;
}

DOUBLE
cc_ieeedp_zero(void)
{
	union {
		DOUBLE d;
		ULONG w[2];
	} u;

	u.w[0] = 0;
	u.w[1] = 0;
	return u.d;
}

DOUBLE
cc_ieeedp_flt(APTR base, LONG v)
{
	if (base == (APTR)NULL)
		return cc_ieeedp_zero();
	return cc_ieeedp_flt_raw(base, v);
}

/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 amigazen project
 */

/*
 * private/cc_ieee.h - mathieeedoubbas.library via per-task mathbase
 *
 * CClib.Doc: the shared library uses only IEEE doubles through the base
 * passed to SetupSTDIO.  Never use C `double` arithmetic here (that pulls
 * SAS/C softfloat / sc.lib).  Call IEEEDP* with the task's mathbase in A6.
 */

#ifndef CCLIB_PRIVATE_CC_IEEE_H
#define CCLIB_PRIVATE_CC_IEEE_H

#include <exec/types.h>

/* mathieeedoubbas LVOs (bias from library base) */
#define CC_LVO_IEEEDPFix   (-30)
#define CC_LVO_IEEEDPFlt   (-36)
#define CC_LVO_IEEEDPCmp   (-42)
#define CC_LVO_IEEEDPTst   (-48)
#define CC_LVO_IEEEDPAbs   (-54)
#define CC_LVO_IEEEDPNeg   (-60)
#define CC_LVO_IEEEDPAdd   (-66)
#define CC_LVO_IEEEDPSub   (-72)
#define CC_LVO_IEEEDPMul   (-78)
#define CC_LVO_IEEEDPDiv   (-84)
#define CC_LVO_IEEEDPFloor (-90)
#define CC_LVO_IEEEDPCeil  (-96)

APTR cc_get_mathbase(void);

DOUBLE cc_ieeedp_flt(APTR base, LONG v);

DOUBLE cc_ieeedp_zero(void);

#endif /* CCLIB_PRIVATE_CC_IEEE_H */

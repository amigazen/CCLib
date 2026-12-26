/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 amigazen project
 */

/*
 * Private companion LVOs for AmigaDOS break flow control.
 *
 * Not in public pragmas (SFD ==private).  Static libs and CRT include this
 * for parm=r libcalls to CheckBreak / SignalBreak.  Requires CCLibBase
 * (include <proto/cclib.h> first).
 */

#ifndef CC_BREAK_H
#define CC_BREAK_H

#ifndef EXEC_TYPES_H
#include <exec/types.h>
#endif

#ifndef PROTO_CCLIB_H
#include <proto/cclib.h>
#endif

/*
 * Poll Ctrl-C.  If SetAbortFunc is armed, clear the signal and invoke the
 * hook (may not return); if not, the signal stays pending.  Returns
 * SIGBREAKF_CTRL_C if it was set, else 0.  Ctrl-D, E and F are left to the
 * application.
 */
ULONG CheckBreak(void);

/* Assert break bits on this task (mask clipped to Ctrl-C..F). */
void SignalBreak(ULONG mask);

#if defined(__SASC) || defined(LATTICE) || defined(_DCC)
#pragma libcall CCLibBase CheckBreak 594 00
#pragma libcall CCLibBase SignalBreak 59A 001
#endif

#if defined(AZTEC_C) || defined(__MAXON__) || defined(__STORM__)
#pragma amicall(CCLibBase, 0x594, CheckBreak())
#pragma amicall(CCLibBase, 0x59A, SignalBreak(d0))
#endif

#endif /* CC_BREAK_H */

* SPDX-License-Identifier: BSD-2-Clause
* Copyright (c) 2026 amigazen project
*
*
* cc_heap_lvo.asm - library vectors of the functions that allocate memory
*
* On entry the return address on the stack is the place in the program that
* asked for the memory.  It is stored with the block, so that a panic or the
* leak report (variable CCLIB, see heap.c) can name it.  C cannot get at it,
* therefore these stubs pass it on, in A1 or D0, whichever the function does
* not use for an argument.  Both are scratch registers for the caller.  The
* C function returns directly to the program.
*
* The C functions are __asm with register arguments, and __saveds: they load
* A4 themselves.
*
* Assemble with SAS/C:  asm -u cc_heap_lvo.asm
* (-u prepends '_' to XDEF and XREF names so they match C symbols.)
*

	csect	text

	xdef	cc_lvo_malloc
	xdef	cc_lvo_calloc
	xdef	cc_lvo_realloc
	xdef	cc_lvo_reallocarray
	xdef	cc_lvo_heap_alloc
	xdef	cc_lvo_strdup
	xdef	cc_lvo_strndup
	xdef	cc_lvo_vasprintf

	xref	cc_malloc_from
	xref	cc_calloc_from
	xref	cc_realloc_from
	xref	cc_reallocarray_from
	xref	cc_heap_alloc_from
	xref	cc_strdup_from
	xref	cc_strndup_from
	xref	cc_vasprintf_from

cc_lvo_malloc:
	move.l	(a7),a1
	jmp	cc_malloc_from

cc_lvo_calloc:
	move.l	(a7),a1
	jmp	cc_calloc_from

cc_lvo_realloc:
	move.l	(a7),a1
	jmp	cc_realloc_from

cc_lvo_reallocarray:
	move.l	(a7),a1
	jmp	cc_reallocarray_from

cc_lvo_heap_alloc:
	move.l	(a7),a1
	jmp	cc_heap_alloc_from

cc_lvo_strdup:
	move.l	(a7),a1
	jmp	cc_strdup_from

cc_lvo_strndup:
	move.l	(a7),a1
	jmp	cc_strndup_from

* a0, a1 and a2 are taken here
cc_lvo_vasprintf:
	move.l	(a7),d0
	jmp	cc_vasprintf_from

	end

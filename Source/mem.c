/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 amigazen project
 */

/*
 * mem.c - memory block LVOs for cclib.library
 */

#include <proto/exec.h>

#include "private/cc_internal.h"
#include "cclib_funcs.h"

/*
 * memchr() and memccpy() may stop before n bytes, and programs rely on it
 * by passing a large n.  So a heap block that is smaller than n is an error
 * only when the function gets to its end.  Returns n, or the size of the
 * block if that is less.
 */
static LONG cc_mem_limit(APTR p, LONG n)
{
	ULONG room;

	room = cc_block_room(p);
	/* Freed blocks are refused by the caller's own check. */
	if (room < CC_ROOM_FREED && room < (ULONG)n)
		return (LONG)room;
	return n;
}

LONG __ASM__ __SAVE_DS__ bcmp(
	__REG__(a0, APTR b1),
	__REG__(a1, APTR b2),
	__REG__(d0, LONG len))
{
	/* BSD name; same ordered compare as memcmp. */

	return memcmp(b1, b2, len);
}

void __ASM__ __SAVE_DS__ bcopy(
	__REG__(a0, APTR src),
	__REG__(a1, APTR dst),
	__REG__(d0, LONG len))
{
	/* BSD arg order (src, dst); overlap-safe via memmove. */

	(void)memmove(dst, src, len);
}

void __ASM__ __SAVE_DS__ bzero(
	__REG__(a0, APTR b),
	__REG__(d0, LONG len))
{
	(void)memset(b, 0, len);
}

APTR __ASM__ __SAVE_DS__ memmove(
	__REG__(a0, APTR dst),
	__REG__(a1, APTR src),
	__REG__(d0, LONG n))
{
	UBYTE *s;
	UBYTE *d;
	LONG i;

	/* C89 memmove: overlap-safe; CopyMem when regions do not overlap. */
	if (n > 0L && (!cc_buf_arg((STRPTR)"memmove", dst, (ULONG)n) || !cc_buf_arg((STRPTR)"memmove", src, (ULONG)n)))
		return dst;

	s = (UBYTE *)src;
	d = (UBYTE *)dst;
	if (n <= 0 || s == d)
		return dst;
	if (d > s && d < s + n) {
		for (i = n - 1; i >= 0; i--)
			d[i] = s[i];
		return dst;
	}
	if (s > d && s < d + n) {
		for (i = 0; i < n; i++)
			d[i] = s[i];
		return dst;
	}
	if (((((ULONG)dst) | ((ULONG)src) | (ULONG)n) & 3UL) == 0UL)
		CopyMemQuick(src, dst, (ULONG)n);
	else
		CopyMem(src, dst, (ULONG)n);
	return dst;
}

APTR __ASM__ __SAVE_DS__ memccpy(
	__REG__(a0, APTR dst),
	__REG__(a1, APTR src),
	__REG__(d0, ULONG c),
	__REG__(d1, LONG n))
{
	UBYTE *d;
	UBYTE *s;
	UBYTE stop;
	LONG lim;
	LONG i;

	if (n <= 0L)
		return (APTR)NULL;
	if (dst == (APTR)NULL || src == (APTR)NULL)
	{
		cc_set_errno(CC_EINVAL);
		return (APTR)NULL;
	}
	lim = cc_mem_limit(src, cc_mem_limit(dst, n));
	if (!cc_buf_arg((STRPTR)"memccpy", dst, (ULONG)lim) || !cc_buf_arg((STRPTR)"memccpy", src, (ULONG)lim))
		return (APTR)NULL;

	d = (UBYTE *)dst;
	s = (UBYTE *)src;
	stop = (UBYTE)c;
	for (i = 0; i < lim; i++) {
		d[i] = s[i];
		if (d[i] == stop)
			return (APTR)(d + i + 1);
	}
	/* One of these reports the block that was too small. */
	if (lim < n && cc_buf_arg((STRPTR)"memccpy", dst, (ULONG)n))
		(void)cc_buf_arg((STRPTR)"memccpy", src, (ULONG)n);
	return NULL;
}

APTR __ASM__ __SAVE_DS__ memchr(
	__REG__(a0, APTR b),
	__REG__(d0, ULONG c),
	__REG__(d1, LONG n))
{
	UBYTE *p;
	UBYTE ch;
	LONG lim;
	LONG i;

	if (n <= 0L)
		return (APTR)NULL;
	lim = n;
	if (b != (APTR)NULL)
		lim = cc_mem_limit(b, n);
	if (!cc_buf_arg((STRPTR)"memchr", b, lim > 0L ? (ULONG)lim : (ULONG)n))
		return (APTR)NULL;

	p = (UBYTE *)b;
	ch = (UBYTE)c;
	for (i = 0; i < lim; i++) {
		if (p[i] == ch)
			return (APTR)(p + i);
	}
	if (lim < n)
		(void)cc_buf_arg((STRPTR)"memchr", b, (ULONG)n);
	return NULL;
}

LONG __ASM__ __SAVE_DS__ memcmp(
	__REG__(a0, APTR b1),
	__REG__(a1, APTR b2),
	__REG__(d0, LONG n))
{
	UBYTE *p1;
	UBYTE *p2;
	LONG i;
	LONG c1;
	LONG c2;

	if (n > 0L && (!cc_buf_arg((STRPTR)"memcmp", b1, (ULONG)n) || !cc_buf_arg((STRPTR)"memcmp", b2, (ULONG)n)))
		return 0L;

	p1 = (UBYTE *)b1;
	p2 = (UBYTE *)b2;
	if (n <= 0 || p1 == p2)
		return 0;
	for (i = 0; i < n; i++) {
		c1 = (LONG)p1[i];
		c2 = (LONG)p2[i];
		if (c1 != c2)
			return c1 - c2;
	}
	return 0;
}

APTR __ASM__ __SAVE_DS__ memcpy(
	__REG__(a0, APTR dst),
	__REG__(a1, APTR src),
	__REG__(d0, LONG n))
{
	if (n > 0L && (!cc_buf_arg((STRPTR)"memcpy", dst, (ULONG)n) || !cc_buf_arg((STRPTR)"memcpy", src, (ULONG)n)))
		return dst;
	if (n > 0 && dst != src) {
		/* CopyMemQuick when src, dst, and size are all longword-aligned. */
		if (((((ULONG)dst) | ((ULONG)src) | (ULONG)n) & 3UL) == 0UL)
			CopyMemQuick(src, dst, (ULONG)n);
		else
			CopyMem(src, dst, (ULONG)n);
	}
	return dst;
}

APTR __ASM__ __SAVE_DS__ memmem(
	__REG__(a0, APTR haystack),
	__REG__(d0, LONG hlen),
	__REG__(a1, APTR needle),
	__REG__(d1, LONG nlen))
{
	UBYTE *h;
	UBYTE *n;
	LONG i;
	LONG j;

	/* Pure C byte search (like strstr over a counted region). */

	if (haystack == (APTR)NULL || needle == (APTR)NULL
	    || hlen < 0L || nlen < 0L)
	{
		cc_set_errno(CC_EINVAL);
		return (APTR)NULL;
	}
	if ((hlen > 0L && !cc_buf_mapped((STRPTR)"memmem", haystack, (ULONG)hlen))
	    || (nlen > 0L && !cc_buf_mapped((STRPTR)"memmem", needle, (ULONG)nlen)))
		return (APTR)NULL;
	if (nlen == 0L)
		return haystack;
	if (nlen > hlen)
		return (APTR)NULL;

	h = (UBYTE *)haystack;
	n = (UBYTE *)needle;
	i = 0L;
	while (i <= hlen - nlen)
	{
		j = 0L;
		while (j < nlen && h[i + j] == n[j])
			j++;
		if (j == nlen)
			return (APTR)(h + i);
		i++;
	}
	return (APTR)NULL;
}

APTR __ASM__ __SAVE_DS__ memset(
	__REG__(a0, APTR b),
	__REG__(d0, ULONG c),
	__REG__(d1, LONG n))
{
	UBYTE *p;
	UBYTE ch;
	ULONG fill;
	ULONG seed;
	ULONG left;
	ULONG half;

	/*
	 * Fast paths (see docs/LIBC_TO_AMIGA.md - memset strategies):
	 *   align + ULONG stores for small/medium blocks;
	 *   seed one longword then CopyMemQuick/CopyMem doubling for large fills.
	 * BltClear is chip/blitter-only and needs graphics.library - not used
	 * in general libc; call BltClear directly for large chip buffers.
	 */
	if (n > 0L && !cc_buf_arg((STRPTR)"memset", b, (ULONG)n))
		return b;

	if (n <= 0L)
		return b;

	p = (UBYTE *)b;
	ch = (UBYTE)c;

	while (n > 0L && (((ULONG)p) & 3UL) != 0UL) {
		*p = ch;
		p++;
		n--;
	}

	if (n >= 4L) {
		fill = (ULONG)ch;
		fill |= (fill << 8);
		fill |= (fill << 16);

		if (n >= 64L) {
			*(ULONG *)p = fill;
			seed = 4UL;
			left = (ULONG)n;
			/* p is long-aligned; seed doubles from 4 -> always CopyMemQuick-legal. */
			while ((seed << 1) <= left) {
				half = seed;
				CopyMemQuick(p, p + half, half);
				seed = half << 1;
			}
			if (seed < left) {
				left -= seed;
				if ((left & 3UL) == 0UL)
					CopyMemQuick(p, p + seed, left);
				else
					CopyMem(p, p + seed, left);
			}
			return b;
		}

		while (n >= 4L) {
			*(ULONG *)p = fill;
			p += 4;
			n -= 4L;
		}
	}

	while (n > 0L) {
		*p = ch;
		p++;
		n--;
	}
	return b;
}

void __ASM__ __SAVE_DS__ memswap(
	__REG__(a0, APTR b1),
	__REG__(a1, APTR b2),
	__REG__(d0, LONG n))
{
	UBYTE *p1;
	UBYTE *p2;
	UBYTE tmp;
	LONG i;

	if (n > 0L && (!cc_buf_arg((STRPTR)"memswap", b1, (ULONG)n) || !cc_buf_arg((STRPTR)"memswap", b2, (ULONG)n)))
		return;

	p1 = (UBYTE *)b1;
	p2 = (UBYTE *)b2;
	for (i = 0; i < n; i++) {
		tmp = p1[i];
		p1[i] = p2[i];
		p2[i] = tmp;
	}
}

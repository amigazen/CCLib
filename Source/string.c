/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 amigazen project
 */

/*
 * string.c - string LVOs for cclib.library
 *
 * Target: latest AmigaOS 3.x utility.library (V47+, opened in LibInit).
 * Prefer OS APIs per LIBC_TO_AMIGA.md and
 * https://developer.amigaos3.net/autodocs/utility.library/
 *
 * Stricmp  -> strcasecmp
 * ToUpper  -> strupr (and toupper in conv.c)
 * ToLower  -> tolower in conv.c
 * CopyMem  -> strcpy / strcat / strdup, whose arguments are measured anyway
 * Strnicmp -> no CClib LVO (would map to strncasecmp, not strncmp)
 *
 * Strncpy/Strncat take a destination *buffer size*, not C's "max chars
 * from src", so strncpy/strncat LVOs stay Pure C to keep C/CClib ABI.
 * Search helpers (strchr, strstr, ...) have no utility equivalent.
 * Memory copies live in mem.c (exec CopyMem / memmove when overlapping).
 */

#include <proto/exec.h>
#include <proto/utility.h>

#include "private/cc_internal.h"
#include "cclib_funcs.h"

/* ---- shared Pure C helpers (one implementation for aliases) --------- */

/*
 * Copy n bytes whose length is known already.  Both ranges have been
 * checked.  They may overlap: strcpy(p, p + 1) is not allowed, but old
 * programs do it, so it goes on working.
 */
static void cc_str_move(STRPTR dst, STRPTR src, ULONG n)
{
	UBYTE *d;
	UBYTE *s;

	d = (UBYTE *)dst;
	s = (UBYTE *)src;
	if (n >= 16UL && (d + n <= s || s + n <= d))
	{
		CopyMem((APTR)s, (APTR)d, n);
		return;
	}
	if (d <= s)
	{
		while (n > 0UL)
		{
			*d++ = *s++;
			n--;
		}
		return;
	}
	while (n > 0UL)
	{
		n--;
		d[n] = s[n];
	}
}

static STRPTR cc_strchr(STRPTR s, LONG c)
{
	UBYTE *p;
	UBYTE ch;

	p = (UBYTE *)s;
	ch = (UBYTE)c;
	if (p == (UBYTE *)NULL)
		return (STRPTR)NULL;
	for (;;)
	{
		if (*p == ch)
			return (STRPTR)p;
		if (*p == 0)
			return (STRPTR)NULL;
		p++;
	}
}

static STRPTR cc_strrchr(STRPTR s, LONG c)
{
	UBYTE *p;
	UBYTE *last;
	UBYTE ch;

	p = (UBYTE *)s;
	ch = (UBYTE)c;
	last = (UBYTE *)NULL;
	if (p == (UBYTE *)NULL)
		return (STRPTR)NULL;
	for (;;)
	{
		if (*p == ch)
			last = p;
		if (*p == 0)
			return (STRPTR)last;
		p++;
	}
}

/* ---- LVOs ----------------------------------------------------------- */

STRPTR __ASM__ __SAVE_DS__ index(
	__REG__(a0, STRPTR s),
	__REG__(d0, LONG c))
{
	/* BSD name; same as strchr. */
	if (!cc_str_arg((STRPTR)"index", s))
		return (STRPTR)NULL;
	return cc_strchr(s, c);
}

STRPTR __ASM__ __SAVE_DS__ rindex(
	__REG__(a0, STRPTR s),
	__REG__(d0, LONG c))
{
	/* BSD name; same as strrchr. */
	if (!cc_str_arg((STRPTR)"rindex", s))
		return (STRPTR)NULL;
	return cc_strrchr(s, c);
}

STRPTR __ASM__ __SAVE_DS__ strupr(
	__REG__(a0, STRPTR s))
{
	UBYTE *p;

	cc_task_UserData *ud;

	if (!cc_str_arg((STRPTR)"strupr", s))
		return s;

	p = (UBYTE *)s;

	/* Case fold via cc_toupper_ch (utility today; locale.library later). */
	ud = cc_get_ud();
	while (*p)
	{
		*p = (UBYTE)cc_toupper_ch(ud, (LONG)*p);
		p++;
	}
	return s;
}

STRPTR __ASM__ __SAVE_DS__ stpcrlf(
	__REG__(a0, STRPTR s))
{
	UBYTE *p;

	/* CClib extension: truncate at first CR or LF (Pure C). */
	if (!cc_str_arg((STRPTR)"stpcrlf", s))
		return s;

	p = (UBYTE *)s;
	while (*p)
	{
		if (*p == (UBYTE)'\r' || *p == (UBYTE)'\n')
		{
			*p = 0;
			break;
		}
		p++;
	}
	return s;
}

STRPTR __ASM__ __SAVE_DS__ strcat(
	__REG__(a0, STRPTR dst),
	__REG__(a1, STRPTR src))
{
	LONG have;
	LONG n;

	have = cc_str_len((STRPTR)"strcat", dst);
	if (have < 0L)
		return dst;
	n = cc_str_len((STRPTR)"strcat", src);
	if (n < 0L || !cc_buf_arg((STRPTR)"strcat", (APTR)dst, (ULONG)have + (ULONG)n + 1UL))
		return dst;
	cc_str_move(dst + have, src, (ULONG)n);
	dst[have + n] = '\0';
	return dst;
}

STRPTR __ASM__ __SAVE_DS__ strchr(
	__REG__(a0, STRPTR s),
	__REG__(d0, LONG c))
{
	if (!cc_str_arg((STRPTR)"strchr", s))
		return (STRPTR)NULL;
	return cc_strchr(s, c);
}

LONG __ASM__ __SAVE_DS__ strcmp(
	__REG__(a0, STRPTR s1),
	__REG__(a1, STRPTR s2))
{
	UBYTE *p1;
	UBYTE *p2;

	/* Pure C (case-sensitive; Stricmp is case-insensitive only). */
	if (!cc_str_arg((STRPTR)"strcmp", s1) || !cc_str_arg((STRPTR)"strcmp", s2))
		return 0L;

	p1 = (UBYTE *)s1;
	p2 = (UBYTE *)s2;
	if (p1 == p2)
		return 0;
	while (*p1 && *p1 == *p2)
	{
		p1++;
		p2++;
	}
	return (LONG)*p1 - (LONG)*p2;
}

STRPTR __ASM__ __SAVE_DS__ strcpy(
	__REG__(a0, STRPTR dst),
	__REG__(a1, STRPTR src))
{
	LONG n;

	n = cc_str_len((STRPTR)"strcpy", src);
	if (n < 0L || !cc_buf_arg((STRPTR)"strcpy", (APTR)dst, (ULONG)n + 1UL))
		return dst;
	cc_str_move(dst, src, (ULONG)n + 1UL);
	return dst;
}

LONG __ASM__ __SAVE_DS__ strcspn(
	__REG__(a0, STRPTR s),
	__REG__(a1, STRPTR reject))
{
	UBYTE *p;
	UBYTE *r;
	LONG n;
	UBYTE found;

	if (!cc_str_arg((STRPTR)"strcspn", s) || !cc_str_arg((STRPTR)"strcspn", reject))
		return 0L;

	p = (UBYTE *)s;
	n = 0;
	while (*p)
	{
		found = 0;
		r = (UBYTE *)reject;
		if (r != (UBYTE *)NULL)
		{
			while (*r)
			{
				if (*p == *r)
				{
					found = 1;
					break;
				}
				r++;
			}
		}
		if (found)
			break;
		n++;
		p++;
	}
	return n;
}

LONG __ASM__ __SAVE_DS__ strlen(
	__REG__(a0, STRPTR s))
{
	LONG n;

	n = cc_str_len((STRPTR)"strlen", s);
	return n < 0L ? 0L : n;
}

STRPTR __ASM__ __SAVE_DS__ strncat(
	__REG__(a0, STRPTR dst),
	__REG__(a1, STRPTR src),
	__REG__(d0, LONG n))
{
	LONG have;
	LONG len;

	/*
	 * utility Strncat (V47) takes the full destination buffer size, not
	 * C's "append at most n chars from src".
	 * See https://developer.amigaos3.net/autodocs/utility.library/Strncat.html
	 */
	have = cc_str_len((STRPTR)"strncat", dst);
	if (have < 0L)
		return dst;
	len = 0L;
	if (n > 0L)
		len = cc_strn_len((STRPTR)"strncat", src, (ULONG)n);
	if (len < 0L || !cc_buf_arg((STRPTR)"strncat", (APTR)dst, (ULONG)have + (ULONG)len + 1UL))
		return dst;
	cc_str_move(dst + have, src, (ULONG)len);
	dst[have + len] = '\0';
	return dst;
}

LONG __ASM__ __SAVE_DS__ strcasecmp(
	__REG__(a0, STRPTR s1),
	__REG__(a1, STRPTR s2))
{
	/* Case-insensitive compare via helper (Stricmp / locale ctype later). */
	if (!cc_str_arg((STRPTR)"strcasecmp", s1) || !cc_str_arg((STRPTR)"strcasecmp", s2))
		return 0L;

	return cc_str_casecmp(cc_get_ud(), s1, s2);
}

LONG __ASM__ __SAVE_DS__ strncasecmp(
	__REG__(a0, STRPTR s1),
	__REG__(a1, STRPTR s2),
	__REG__(d0, LONG n))
{
	if (n <= 0L)
		return 0L;
	if (!cc_strn_arg((STRPTR)"strncasecmp", s1, (ULONG)n) || !cc_strn_arg((STRPTR)"strncasecmp", s2, (ULONG)n))
		return 0L;
	return cc_str_ncasecmp(cc_get_ud(), s1, s2, n);
}

/* The vectors are in cc_heap_lvo.asm, see heap.c. */
STRPTR __ASM__ __SAVE_DS__ cc_strdup_from(
	__REG__(a0, STRPTR s),
	__REG__(a1, APTR caller))
{
	LONG len;
	STRPTR d;

	len = cc_str_len((STRPTR)"strdup", s);
	if (len < 0L)
		return (STRPTR)NULL;
	d = (STRPTR)cc_malloc_from((ULONG)len + 1UL, caller);
	if (d != (STRPTR)NULL)
		cc_str_move(d, s, (ULONG)len + 1UL);
	return d;
}

STRPTR __ASM__ __SAVE_DS__ strdup(
	__REG__(a0, STRPTR s))
{
	return cc_strdup_from(s, (APTR)NULL);
}

STRPTR __ASM__ __SAVE_DS__ cc_strndup_from(
	__REG__(a0, STRPTR s),
	__REG__(d0, LONG n),
	__REG__(a1, APTR caller))
{
	LONG len;
	STRPTR d;

	if (s == (STRPTR)NULL || n < 0L)
	{
		cc_set_errno(CC_EINVAL);
		return (STRPTR)NULL;
	}
	len = 0L;
	if (n > 0L)
		len = cc_strn_len((STRPTR)"strndup", s, (ULONG)n);
	if (len < 0L)
		return (STRPTR)NULL;
	d = (STRPTR)cc_malloc_from((ULONG)len + 1UL, caller);
	if (d == (STRPTR)NULL)
		return (STRPTR)NULL;
	cc_str_move(d, s, (ULONG)len);
	d[len] = '\0';
	return d;
}

STRPTR __ASM__ __SAVE_DS__ strndup(
	__REG__(a0, STRPTR s),
	__REG__(d0, LONG n))
{
	return cc_strndup_from(s, n, (APTR)NULL);
}

LONG __ASM__ __SAVE_DS__ strnlen(
	__REG__(a0, STRPTR s),
	__REG__(d0, LONG maxlen))
{
	LONG n;

	if (maxlen <= 0L)
		return 0L;
	n = cc_strn_len((STRPTR)"strnlen", s, (ULONG)maxlen);
	return n < 0L ? 0L : n;
}

STRPTR __ASM__ __SAVE_DS__ stpcpy(
	__REG__(a0, STRPTR dst),
	__REG__(a1, STRPTR src))
{
	LONG n;

	/* Like strcpy but returns pointer to the terminating NUL. */
	n = cc_str_len((STRPTR)"stpcpy", src);
	if (n < 0L || !cc_buf_arg((STRPTR)"stpcpy", (APTR)dst, (ULONG)n + 1UL))
		return (STRPTR)NULL;
	cc_str_move(dst, src, (ULONG)n + 1UL);
	return dst + n;
}

STRPTR __ASM__ __SAVE_DS__ stpncpy(
	__REG__(a0, STRPTR dst),
	__REG__(a1, STRPTR src),
	__REG__(d0, LONG n))
{
	UBYTE *d;
	UBYTE *s;
	LONG i;

	/*

	 * Copy at most n bytes; pad with NULs like strncpy when src is
	 * short.  Return pointer to the last written byte (NUL if padded
	 * or if a terminator was stored within n).
	 */
	if (n < 0L)
	{
		cc_set_errno(CC_EINVAL);
		return (STRPTR)NULL;
	}
	if (n > 0L && (!cc_buf_arg((STRPTR)"stpncpy", (APTR)dst, (ULONG)n)
	    || !cc_strn_arg((STRPTR)"stpncpy", src, (ULONG)n)))
		return (STRPTR)NULL;
	if (n == 0L)
		return dst;
	d = (UBYTE *)dst;
	s = (UBYTE *)src;
	i = 0L;
	while (i < n && s[i] != 0)
	{
		d[i] = s[i];
		i++;
	}
	while (i < n)
	{
		d[i] = 0;
		i++;
	}
	if (n <= 0L)
		return dst;
	/* Point at the last byte written (index n-1). */
	return (STRPTR)(d + (n - 1L));
}

LONG __ASM__ __SAVE_DS__ strncmp(
	__REG__(a0, STRPTR s1),
	__REG__(a1, STRPTR s2),
	__REG__(d0, LONG n))
{
	UBYTE *p1;
	UBYTE *p2;
	LONG i;

	/*

	 * Pure C for case-sensitive compare.  utility Strnicmp is
	 * case-insensitive (maps to strncasecmp, not strncmp).
	 */
	if (n > 0L && (!cc_strn_arg((STRPTR)"strncmp", s1, (ULONG)n)
	    || !cc_strn_arg((STRPTR)"strncmp", s2, (ULONG)n)))
		return 0L;
	p1 = (UBYTE *)s1;
	p2 = (UBYTE *)s2;
	if (n <= 0 || p1 == p2)
		return 0;
	if (p1 == (UBYTE *)NULL)
		return -1;
	if (p2 == (UBYTE *)NULL)
		return 1;
	for (i = 0; i < n; i++)
	{
		if (p1[i] != p2[i])
			return (LONG)p1[i] - (LONG)p2[i];
		if (p1[i] == 0)
			return 0;
	}
	return 0;
}

STRPTR __ASM__ __SAVE_DS__ strncpy(
	__REG__(a0, STRPTR dst),
	__REG__(a1, STRPTR src),
	__REG__(d0, LONG n))
{
	UBYTE *d;
	UBYTE *s;
	LONG i;

	/*

	 * Pure C (ANSI strncpy + CClib n==0).  Do not call utility Strncpy:
	 * that API's third argument is destination buffer size and always
	 * NUL-terminates inside the buffer; C strncpy copies exactly n bytes
	 * (no forced NUL when src is longer) and zero-pads when src is shorter.
	 * See https://developer.amigaos3.net/autodocs/utility.library/Strncpy.html
	 */
	if (n == 0L)
	{
		if (dst != (STRPTR)NULL && !cc_buf_mapped((STRPTR)"strncpy", (APTR)dst, 1UL))
			return dst;
	}
	else if (!cc_buf_arg((STRPTR)"strncpy", (APTR)dst, (ULONG)n)
	    || !cc_strn_arg((STRPTR)"strncpy", src, n > 0L ? (ULONG)n : 1UL))
		return dst;
	d = (UBYTE *)dst;
	s = (UBYTE *)src;
	if (n <= 0)
	{
		/* Historic CClib: n==0 still writes a terminating NUL. */
		if (n == 0 && d != (UBYTE *)NULL)
			d[0] = 0;
		return dst;
	}
	i = 0;
	while (i < n && s != (UBYTE *)NULL && s[i])
	{
		d[i] = s[i];
		i++;
	}
	while (i < n)
	{
		d[i] = 0;
		i++;
	}
	return dst;
}

STRPTR __ASM__ __SAVE_DS__ strpbrk(
	__REG__(a0, STRPTR s),
	__REG__(a1, STRPTR accept))
{
	UBYTE *p;
	UBYTE *a;

	if (!cc_str_arg((STRPTR)"strpbrk", s) || !cc_str_arg((STRPTR)"strpbrk", accept))
		return (STRPTR)NULL;

	p = (UBYTE *)s;
	while (*p)
	{
		a = (UBYTE *)accept;
		while (*a)
		{
			if (*p == *a)
				return (STRPTR)p;
			a++;
		}
		p++;
	}
	return (STRPTR)NULL;
}

STRPTR __ASM__ __SAVE_DS__ strrchr(
	__REG__(a0, STRPTR s),
	__REG__(d0, LONG c))
{
	if (!cc_str_arg((STRPTR)"strrchr", s))
		return (STRPTR)NULL;
	return cc_strrchr(s, c);
}

LONG __ASM__ __SAVE_DS__ strspn(
	__REG__(a0, STRPTR s),
	__REG__(a1, STRPTR accept))
{
	UBYTE *p;
	UBYTE *a;
	LONG n;
	UBYTE found;

	if (!cc_str_arg((STRPTR)"strspn", s) || !cc_str_arg((STRPTR)"strspn", accept))
		return 0L;

	p = (UBYTE *)s;
	n = 0;
	while (*p)
	{
		found = 0;
		a = (UBYTE *)accept;
		if (a != (UBYTE *)NULL)
		{
			while (*a)
			{
				if (*p == *a)
				{
					found = 1;
					break;
				}
				a++;
			}
		}
		if (!found)
			break;
		n++;
		p++;
	}
	return n;
}

STRPTR __ASM__ __SAVE_DS__ strstr(
	__REG__(a0, STRPTR haystack),
	__REG__(a1, STRPTR needle))
{
	UBYTE *h;
	UBYTE *n;
	UBYTE *p;
	UBYTE *q;

	if (!cc_str_arg((STRPTR)"strstr", haystack) || !cc_str_arg((STRPTR)"strstr", needle))
		return (STRPTR)NULL;

	h = (UBYTE *)haystack;
	n = (UBYTE *)needle;
	if (h == (UBYTE *)NULL)
		return (STRPTR)NULL;
	if (n == (UBYTE *)NULL || *n == 0)
		return haystack;
	while (*h)
	{
		p = h;
		q = n;
		while (*p && *q && *p == *q)
		{
			p++;
			q++;
		}
		if (*q == 0)
			return (STRPTR)h;
		h++;
	}
	return (STRPTR)NULL;
}

STRPTR __ASM__ __SAVE_DS__ strtok(
	__REG__(a0, STRPTR s),
	__REG__(a1, STRPTR delim))
{
	cc_task_UserData *ud;
	UBYTE *p;
	UBYTE *start;
	UBYTE *d;
	UBYTE found;

	/* Pure C; continuation pointer lives in per-task task_UserData. */
	if (!cc_str_arg((STRPTR)"strtok", delim))
		return (STRPTR)NULL;
	if (s != (STRPTR)NULL && !cc_str_arg((STRPTR)"strtok", s))
		return (STRPTR)NULL;
	ud = cc_get_ud();
	if (ud == (cc_task_UserData *)NULL)
		return (STRPTR)NULL;

	if (s != (STRPTR)NULL)
		ud->scanpoint = (char *)s;
	p = (UBYTE *)ud->scanpoint;
	if (p == (UBYTE *)NULL || *p == 0)
		return (STRPTR)NULL;

	while (*p)
	{
		found = 0;
		d = (UBYTE *)delim;
		if (d != (UBYTE *)NULL)
		{
			while (*d)
			{
				if (*p == *d)
				{
					found = 1;
					break;
				}
				d++;
			}
		}
		if (!found)
			break;
		p++;
	}
	if (*p == 0)
	{
		ud->scanpoint = (char *)p;
		return (STRPTR)NULL;
	}

	start = p;
	while (*p)
	{
		found = 0;
		d = (UBYTE *)delim;
		if (d != (UBYTE *)NULL)
		{
			while (*d)
			{
				if (*p == *d)
				{
					found = 1;
					break;
				}
				d++;
			}
		}
		if (found)
		{
			*p = 0;
			ud->scanpoint = (char *)(p + 1);
			return (STRPTR)start;
		}
		p++;
	}
	ud->scanpoint = (char *)p;
	return (STRPTR)start;
}

STRPTR __ASM__ __SAVE_DS__ strrv(
	__REG__(a0, STRPTR s))
{
	UBYTE *left;
	UBYTE *right;
	UBYTE tmp;

	/* CClib extension (Pure C). */
	if (!cc_str_arg((STRPTR)"strrv", s))
		return s;
	if (*s == 0)
		return s;
	left = (UBYTE *)s;
	right = left;
	while (right[1])
		right++;
	while (left < right)
	{
		tmp = *left;
		*left = *right;
		*right = tmp;
		left++;
		right--;
	}
	return s;
}

STRPTR __ASM__ __SAVE_DS__ strnrv(
	__REG__(a0, STRPTR s),
	__REG__(d0, LONG n))
{
	UBYTE *left;
	UBYTE *right;
	UBYTE tmp;
	LONG len;

	/* CClib extension: reverse first n bytes (Pure C). */
	if (n <= 0)
		return s;
	len = cc_str_len((STRPTR)"strnrv", s);
	if (len < 0L)
		return s;
	if (n > len)
		n = len;
	if (n <= 1)
		return s;
	left = (UBYTE *)s;
	right = left + n - 1;
	while (left < right)
	{
		tmp = *left;
		*left = *right;
		*right = tmp;
		left++;
		right--;
	}
	return s;
}

STRPTR __ASM__ __SAVE_DS__ bcpl_strcpy(
	__REG__(a0, STRPTR dst),
	__REG__(a1, BPTR src))
{
	UBYTE *d;
	UBYTE *b;
	UBYTE len;
	UBYTE i;

	/* BCPL BSTR (BPTR) to C string via exec BADDR (Pure C over OS types). */
	if (!cc_buf_arg((STRPTR)"bcpl_strcpy", (APTR)dst, 1UL))
		return dst;

	d = (UBYTE *)dst;
	if (src == (BPTR)NULL)
	{
		*d = 0;
		return dst;
	}
	b = (UBYTE *)BADDR(src);
	if (!cc_addr_readable((APTR)b))
	{
		cc_set_errno(CC_EINVAL);
		cc_panic((STRPTR)"bcpl_strcpy", (APTR)b,
			(STRPTR)"this is not an address of memory");
		return dst;
	}
	len = b[0];
	if (!cc_buf_arg((STRPTR)"bcpl_strcpy", (APTR)dst, (ULONG)len + 1UL))
		return dst;
	for (i = 0; i < len; i++)
		d[i] = b[i + 1];
	d[len] = 0;
	return dst;
}

ULONG __ASM__ __SAVE_DS__ strlcpy(
	__REG__(a0, STRPTR dst),
	__REG__(a1, STRPTR src),
	__REG__(d0, ULONG size))
{
	LONG len;
	ULONG n;

	/* BSD strlcpy: size is the whole buffer, NUL-terminate if size > 0. */
	len = cc_str_len((STRPTR)"strlcpy", src);
	if (len < 0L || (size > 0UL && !cc_buf_arg((STRPTR)"strlcpy", (APTR)dst, size)))
		return 0UL;
	if (dst == (STRPTR)NULL || size == 0UL)
		return (ULONG)len;

	n = size - 1UL;
	if (n > (ULONG)len)
		n = (ULONG)len;
	cc_str_move(dst, src, n);
	dst[n] = '\0';
	return (ULONG)len;
}

ULONG __ASM__ __SAVE_DS__ strlcat(
	__REG__(a0, STRPTR dst),
	__REG__(a1, STRPTR src),
	__REG__(d0, ULONG size))
{
	LONG len;
	ULONG dlen;
	ULONG n;

	len = cc_str_len((STRPTR)"strlcat", src);
	if (len < 0L || (size > 0UL && !cc_buf_arg((STRPTR)"strlcat", (APTR)dst, size)))
		return 0UL;
	if (dst == (STRPTR)NULL || size == 0UL)
		return (ULONG)len;

	dlen = 0UL;
	while (dlen < size && dst[dlen] != '\0')
		dlen++;
	if (dlen == size)
		return size + (ULONG)len;

	n = size - dlen - 1UL;
	if (n > (ULONG)len)
		n = (ULONG)len;
	cc_str_move(dst + dlen, src, n);
	dst[dlen + n] = '\0';
	return dlen + (ULONG)len;
}

STRPTR __ASM__ __SAVE_DS__ strtok_r(
	__REG__(a0, STRPTR s),
	__REG__(a1, STRPTR delim),
	__REG__(a2, char ** saveptr))
{
	char **sp;
	UBYTE *p;
	UBYTE *start;
	UBYTE *d;
	UBYTE found;

	if (!cc_str_arg((STRPTR)"strtok_r", delim))
		return (STRPTR)NULL;
	if (saveptr == (char **)NULL)
	{
		cc_set_errno(CC_EINVAL);
		return (STRPTR)NULL;
	}
	if (!cc_buf_mapped((STRPTR)"strtok_r", (APTR)saveptr, sizeof(char *)))
		return (STRPTR)NULL;
	if (s != (STRPTR)NULL && !cc_str_arg((STRPTR)"strtok_r", s))
		return (STRPTR)NULL;

	sp = saveptr;

	if (s != (STRPTR)NULL)
		*sp = (char *)s;
	p = (UBYTE *)*sp;
	if (p == (UBYTE *)NULL || *p == 0)
		return (STRPTR)NULL;

	while (*p)
	{
		found = 0;
		d = (UBYTE *)delim;
		if (d != (UBYTE *)NULL)
		{
			while (*d)
			{
				if (*p == *d)
				{
					found = 1;
					break;
				}
				d++;
			}
		}
		if (!found)
			break;
		p++;
	}
	if (*p == 0)
	{
		*sp = (char *)p;
		return (STRPTR)NULL;
	}

	start = p;
	while (*p)
	{
		found = 0;
		d = (UBYTE *)delim;
		if (d != (UBYTE *)NULL)
		{
			while (*d)
			{
				if (*p == *d)
				{
					found = 1;
					break;
				}
				d++;
			}
		}
		if (found)
		{
			*p = 0;
			*sp = (char *)(p + 1);
			return (STRPTR)start;
		}
		p++;
	}
	*sp = (char *)p;
	return (STRPTR)start;
}

STRPTR __ASM__ __SAVE_DS__ strlwr(
	__REG__(a0, STRPTR s))
{
	UBYTE *p;

	cc_task_UserData *ud;

	if (!cc_str_arg((STRPTR)"strlwr", s))
		return s;

	p = (UBYTE *)s;

	ud = cc_get_ud();
	while (*p)
	{
		*p = (UBYTE)cc_tolower_ch(ud, (LONG)*p);
		p++;
	}
	return s;
}

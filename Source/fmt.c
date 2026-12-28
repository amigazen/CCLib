/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 amigazen project
 */

/*
 * fmt.c - printf/scanf family for cclib.library
 *
 * Integer/string formats match RawDoFmt-style APTR arg arrays.
 * %e/%f/%g work on the IEEE bits with integer arithmetic: no C `double`
 * operations (sc.lib), and no mathbase needed.
 */

#include <exec/types.h>

#include <proto/exec.h>

#include "private/cc_internal.h"
#include "cclib_funcs.h"

/*
 * cc_dofmt() result for a %s or %n argument that cannot be used.  The caller
 * reports it with fmt_bad_arg() after letting go of the stream: a panic may
 * end the task, and the stream must not stay locked.
 */
#define CC_FMT_BAD_S (-2L)

/*
 * Where the output goes.  Every character is passed on, also a 0 from %c; the
 * strings are terminated by the callers of cc_dofmt().  Both contexts begin
 * with this: %n reads count, and cc_dofmt() leaves here what was wrong.
 */
typedef struct
{
	LONG count;   /* would-be length excluding NUL */
	APTR bad;
	STRPTR why;
} fmt_head;

typedef void (*fmt_put_t)(UBYTE ch, APTR data);

static void fmt_bad_arg(STRPTR fn, APTR bad, STRPTR why)
{
	cc_set_errno(CC_EINVAL);
	cc_panic(fn, bad, why);
}

/* Bounded string sink: C99 truncation, or the end of a heap block. */
typedef struct
{
	fmt_head h;
	STRPTR buf;
	ULONG size;   /* 0 means do not store */
	ULONG stored; /* payload chars written (excludes NUL) */
} fmt_strn_ctx;

typedef struct
{
	fmt_head h;
	cc_task_UserData *ud;
	cc_FILE *fp; /* entered */
	LONG err;
} fmt_file_ctx;

/*
 * Store at most size-1 characters, which leaves room for the NUL.
 * count still tracks the full untruncated length (C99 snprintf return).
 */
static void fmt_put_strn(UBYTE ch, APTR data)
{
	fmt_strn_ctx *ctx;

	ctx = (fmt_strn_ctx *)data;
	ctx->h.count++;
	if (ctx->stored + 1UL < ctx->size)
	{
		ctx->buf[ctx->stored] = (char)ch;
		ctx->stored++;
	}
}

static void fmt_put_file(UBYTE ch, APTR data)
{
	fmt_file_ctx *ctx;

	ctx = (fmt_file_ctx *)data;
	if (ctx->err)
		return;
	if (cc_putc_fp(ctx->ud, ctx->fp, (LONG)ch) == (LONG)CC_EOF)
	{
		ctx->err = 1;
		return;
	}
	ctx->h.count++;
}

static void fmt_puts(fmt_put_t put, APTR data, STRPTR s)
{
	if (s == (STRPTR)NULL)
		s = (STRPTR)"(null)";
	while (*s)
	{
		put((UBYTE)*s, data);
		s++;
	}
}

static APTR fmt_arg_long(APTR *argp, LONG *out)
{
	LONG *p;

	p = (LONG *)*argp;
	*out = *p;
	*argp = (APTR)(p + 1);
	return (APTR)p;
}

static void fmt_put_pad(fmt_put_t put, APTR data, LONG n, UBYTE ch)
{
	while (n > 0)
	{
		put(ch, data);
		n--;
	}
}

/*
 * An integer: blanks, prefix (sign or 0x), zeros, digits, blanks.
 * prec is the least number of digits, or negative if there is none; with one
 * the 0 flag does not count, and with a precision of 0 the number 0 has no
 * digits.  octal (%#o) sees to it that the first digit is a 0.
 */
static void fmt_put_int(fmt_put_t put, APTR data, STRPTR prefix, STRPTR digits,
	LONG width, LONG prec, LONG left, LONG zpad, LONG octal)
{
	LONG len;
	LONG zeros;

	if (prec == 0L && digits[0] == '0')
		digits++;
	len = 0L;
	while (digits[len] != '\0')
		len++;
	zeros = 0L;
	if (prec > len)
		zeros = prec - len;
	if (octal && zeros == 0L && digits[0] != '0')
		zeros = 1L;

	width -= zeros + len;
	for (len = 0L; prefix[len] != '\0'; len++)
		width--;
	if (zpad && !left && prec < 0L && width > 0L)
	{
		zeros += width;
		width = 0L;
	}

	if (!left)
		fmt_put_pad(put, data, width, (UBYTE)' ');
	fmt_puts(put, data, prefix);
	fmt_put_pad(put, data, zeros, (UBYTE)'0');
	fmt_puts(put, data, digits);
	if (left)
		fmt_put_pad(put, data, width, (UBYTE)' ');
}

static void fmt_ltoa_u(ULONG v, LONG base, LONG upper, STRPTR out)
{
	char tmp[34];
	LONG i;
	LONG d;
	char *digs;
	static char digs_u[] = "0123456789ABCDEF";
	static char digs_l[] = "0123456789abcdef";

	digs = upper ? digs_u : digs_l;
	if (v == 0)
	{
		out[0] = '0';
		out[1] = '\0';
		return;
	}
	i = 0;
	while (v != 0)
	{
		d = (LONG)(v % (ULONG)base);
		tmp[i++] = digs[d];
		v = v / (ULONG)base;
	}
	while (i > 0)
	{
		i--;
		*out++ = tmp[i];
	}
	*out = '\0';
}

/*
 * A double in decimal: 0.DDD * 10^point.  There are nd digits, the last one
 * not 0; all others, before and after them, are 0.
 *
 * CC_FMT_DIGITS is the number of digits that are worked out.  The largest
 * double has 309 before the point, so only digits far behind the 17 that a
 * double can hold are ever left out, and those print as 0.
 *
 * CC_FMT_LIMBS: up to 65 for the largest double, 69 for the smallest.
 */
#define CC_FMT_DIGITS 340L
#define CC_FMT_LIMBS 72

typedef struct
{
	LONG nd;
	LONG point;
	char dig[CC_FMT_DIGITS + 8L];
} fmt_dec;

/*
 * Convert a finite double, sign ignored, and round it to prec digits after
 * the point (fixed) or to prec digits in all.  The digits are exact, so this
 * rounds only once: to nearest, and to even if it lies exactly in the middle.
 */
static void fmt_decimal(fmt_dec *d, ULONG hi, ULONG lo, LONG prec, LONG fixed)
{
	UWORD big[CC_FMT_LIMBS];
	UWORD m[5];
	ULONG t;
	LONG exp2;
	LONG pt;
	LONG n;
	LONG nd;
	LONG want;
	LONG low;
	LONG up;
	LONG i;
	LONG k;

	d->nd = 0L;
	d->point = 1L;

	/* The double is hi:lo * 2^exp2. */
	exp2 = (LONG)((hi >> 20) & 0x7FFUL);
	hi &= 0xFFFFFUL;
	if (exp2 != 0L)
		hi |= 0x100000UL;
	else
		exp2 = 1L;
	exp2 -= 1075L;
	if ((hi | lo) == 0UL)
		return;

	/* As limbs: the integer part begins at big[pt], the fraction is below. */
	pt = 0L;
	if (exp2 < 0L)
		pt = (15L - exp2) / 16L;
	exp2 += pt * 16L;
	k = exp2 >> 4;
	n = k + 5L;
	if (n < pt + 1L)
		n = pt + 1L;
	for (i = 0L; i < n; i++)
		big[i] = 0;
	m[0] = (UWORD)(lo & 0xFFFFUL);
	m[1] = (UWORD)(lo >> 16);
	m[2] = (UWORD)(hi & 0xFFFFUL);
	m[3] = (UWORD)(hi >> 16);
	m[4] = 0;
	t = 0UL;
	for (i = 0L; i < 5L; i++)
	{
		t |= (ULONG)m[i] << (exp2 & 15L);
		big[k + i] = (UWORD)(t & 0xFFFFUL);
		t >>= 16;
	}

	/* Integer part: four digits at a time from the right. */
	n -= pt;
	while (n > 0L && big[pt + n - 1L] == 0)
		n--;
	i = (LONG)sizeof(d->dig);
	while (n > 0L)
	{
		t = cc_big_div(big + pt, &n, 10000UL);
		for (k = 0L; k < 4L; k++)
		{
			i--;
			d->dig[i] = (char)('0' + (LONG)(t % 10UL));
			t /= 10UL;
		}
	}
	while (i < (LONG)sizeof(d->dig) && d->dig[i] == '0')
		i++;
	nd = 0L;
	while (i < (LONG)sizeof(d->dig))
		d->dig[nd++] = d->dig[i++];
	d->point = nd;

	/*
	 * Fraction: times 10000, the next four digits move up into big[pt].
	 * Stop one digit behind the last one wanted, or if nothing is left.
	 */
	if (prec > 2000L)
		prec = 2000L;
	low = 0L;
	for (;;)
	{
		want = prec;
		if (fixed)
			want += d->point;
		if (want < 0L)
		{
			/* Below a tenth of the last place. */
			d->point = 0L;
			return;
		}
		if (want > CC_FMT_DIGITS)
			want = CC_FMT_DIGITS;
		while (low < pt && big[low] == 0)
			low++;
		if (low == pt || nd > want)
			break;

		big[pt] = 0;
		(void)cc_big_mul(big + low, pt - low, 10000UL, 0UL);
		t = (ULONG)big[pt];
		for (k = 1000L; k > 0L; k /= 10L)
		{
			i = (LONG)(t / (ULONG)k) % 10L;
			if (nd == 0L && i == 0L)
				d->point--;
			else
				d->dig[nd++] = (char)('0' + i);
		}
	}

	if (nd > want)
	{
		up = 0L;
		if (d->dig[want] > '5')
			up = 1L;
		else if (d->dig[want] == '5')
		{
			if (low < pt || (want > 0L && (d->dig[want - 1L] & 1)))
				up = 1L;
			for (i = want + 1L; i < nd && !up; i++)
			{
				if (d->dig[i] != '0')
					up = 1L;
			}
		}
		nd = want;
		if (up)
		{
			while (nd > 0L && d->dig[nd - 1L] == '9')
				nd--;
			if (nd > 0L)
				d->dig[nd - 1L]++;
			else
			{
				d->dig[0] = '1';
				nd = 1L;
				d->point++;
			}
		}
	}
	while (nd > 0L && d->dig[nd - 1L] == '0')
		nd--;
	d->nd = nd;
}

/* n digits of d from index i on, which may lie outside of those stored. */
static void fmt_put_digits(fmt_put_t put, APTR data, fmt_dec *d, LONG i, LONG n)
{
	while (n > 0L)
	{
		put((UBYTE)((i >= 0L && i < d->nd) ? d->dig[i] : '0'), data);
		i++;
		n--;
	}
}

/*
 * %e %f %g.  sign is the character for a number that is not negative, or 0.
 * alt (#) keeps the point, and with %g the zeros at the end.
 */
static void fmt_put_double(fmt_put_t put, APTR data, ULONG hi, ULONG lo,
	LONG c, LONG width, LONG prec, LONG left, LONG zpad, UBYTE sign,
	LONG alt)
{
	fmt_dec d;
	STRPTR name;
	UBYTE letter;
	LONG sci;
	LONG exp10;
	LONG len;
	LONG n;

	if ((hi & 0x80000000UL) != 0UL)
		sign = (UBYTE)'-';
	hi &= 0x7FFFFFFFUL;
	letter = (UBYTE)((c == (LONG)'E' || c == (LONG)'G') ? 'E' : 'e');
	name = (STRPTR)NULL;
	sci = 0L;
	exp10 = 0L;

	if (hi >= 0x7FF00000UL)
	{
		zpad = 0L;
		if (hi > 0x7FF00000UL || lo != 0UL)
		{
			name = (STRPTR)(letter == 'E' ? "NAN" : "nan");
			sign = 0;
		}
		else
			name = (STRPTR)(letter == 'E' ? "INF" : "inf");
		len = 3L;
	}
	else
	{
		if (prec < 0L)
			prec = 6L;
		if (c == (LONG)'f')
			fmt_decimal(&d, hi, lo, prec, 1L);
		else if (c == (LONG)'e' || c == (LONG)'E')
		{
			sci = 1L;
			fmt_decimal(&d, hi, lo, prec + 1L, 0L);
		}
		else
		{
			/* prec counts all digits; the exponent after rounding
			 * decides on the style.
			 */
			if (prec == 0L)
				prec = 1L;
			fmt_decimal(&d, hi, lo, prec, 0L);
			if (d.point < -3L || d.point > prec)
				sci = 1L;
			if (!alt && prec > d.nd)
				prec = d.nd;
			prec -= sci ? 1L : d.point;
			if (prec < 0L)
				prec = 0L;
		}

		len = prec;
		if (prec > 0L || alt)
			len++;
		if (sci)
		{
			exp10 = d.point - 1L;
			len += 5L;	/* digit, e, sign, two digits */
			if (exp10 >= 100L || exp10 <= -100L)
				len++;
		}
		else
			len += d.point > 0L ? d.point : 1L;
	}

	if (sign != 0)
		len++;
	width -= len;
	if (!left && !zpad)
		fmt_put_pad(put, data, width, (UBYTE)' ');
	if (sign != 0)
		put(sign, data);
	if (!left && zpad)
		fmt_put_pad(put, data, width, (UBYTE)'0');

	if (name != (STRPTR)NULL)
		fmt_puts(put, data, name);
	else
	{
		n = sci ? 1L : d.point;
		if (n > 0L)
			fmt_put_digits(put, data, &d, 0L, n);
		else
			put((UBYTE)'0', data);
		if (prec > 0L || alt)
			put((UBYTE)'.', data);
		fmt_put_digits(put, data, &d, n, prec);
		if (sci)
		{
			put(letter, data);
			put((UBYTE)(exp10 < 0L ? '-' : '+'), data);
			if (exp10 < 0L)
				exp10 = -exp10;
			if (exp10 >= 100L)
				put((UBYTE)('0' + exp10 / 100L), data);
			put((UBYTE)('0' + exp10 / 10L % 10L), data);
			put((UBYTE)('0' + exp10 % 10L), data);
		}
	}
	if (left)
		fmt_put_pad(put, data, width, (UBYTE)' ');
}

static LONG cc_dofmt(fmt_put_t put, APTR data, STRPTR format, APTR args)
{
	STRPTR fmt;
	APTR argp;
	LONG width;
	LONG prec;
	LONG left;
	LONG zpad;
	LONG isshort;
	LONG c;
	LONG n;
	LONG val;
	STRPTR sp;
	STRPTR prefix;
	fmt_head *head;
	APTR dest;
	ULONG room;
	ULONG uval;
	LONG base;
	char numbuf[16];	/* 11 octal digits */
	ULONG *dp;
	UBYTE sign;
	LONG alt;

	fmt = format;
	argp = args;
	head = (fmt_head *)data;

	while (*fmt)
	{
		if (*fmt != '%')
		{
			put((UBYTE)*fmt, data);
			fmt++;
			continue;
		}
		fmt++;
		if (*fmt == '%')
		{
			put((UBYTE)'%', data);
			fmt++;
			continue;
		}

		left = 0;
		zpad = 0;
		width = 0;
		prec = -1;
		isshort = 0;
		sign = 0;
		alt = 0;

		while (*fmt == '-' || *fmt == '0' || *fmt == '+' || *fmt == ' ' || *fmt == '#')
		{
			if (*fmt == '-')
				left = 1;
			if (*fmt == '0')
				zpad = 1;
			if (*fmt == '+')
				sign = (UBYTE)'+';
			if (*fmt == ' ' && sign == 0)
				sign = (UBYTE)' ';
			if (*fmt == '#')
				alt = 1;
			fmt++;
		}

		if (*fmt == '*')
		{
			fmt_arg_long(&argp, &width);
			fmt++;
			if (width < 0)
			{
				left = 1;
				width = -width;
			}
		}
		else
		{
			while (*fmt >= '0' && *fmt <= '9')
			{
				width = width * 10 + (LONG)(*fmt - '0');
				fmt++;
			}
		}

		if (*fmt == '.')
		{
			fmt++;
			prec = 0;
			if (*fmt == '*')
			{
				fmt_arg_long(&argp, &prec);
				fmt++;
			}
			else
			{
				while (*fmt >= '0' && *fmt <= '9')
				{
					prec = prec * 10 + (LONG)(*fmt - '0');
					fmt++;
				}
			}
		}

		/* int is long: only h makes a difference. */
		if (*fmt == 'l' || *fmt == 'L')
			fmt++;
		else if (*fmt == 'h')
		{
			isshort = 1;
			fmt++;
		}

		c = (LONG)(UBYTE)*fmt;
		if (c == 0)
			break;
		fmt++;

		if (c == (LONG)'c')
		{
			fmt_arg_long(&argp, &val);
			if (!left)
				fmt_put_pad(put, data, width - 1L, (UBYTE)' ');
			put((UBYTE)val, data);
			if (left)
				fmt_put_pad(put, data, width - 1L, (UBYTE)' ');
			continue;
		}

		if (c == (LONG)'s')
		{
			LONG pad;
			LONG i;

			fmt_arg_long(&argp, &val);
			sp = (STRPTR)val;

			if (sp == (STRPTR)NULL)
			{
				cc_set_errno(CC_EINVAL);
				sp = (STRPTR)"(null)";
				n = 6;
			}
			else
			{
				/*
				 * With a precision the argument need not be
				 * terminated: read no further than allowed.
				 */
				n = cc_str_probe(sp, prec < 0
					? CC_STR_ALL : (ULONG)prec,
					&head->why);
				if (n < 0L)
				{
					head->bad = (APTR)sp;
					return CC_FMT_BAD_S;
				}
			}

			pad = width - n;
			if (pad < 0)
				pad = 0;
			if (!left)
				fmt_put_pad(put, data, pad, (UBYTE)' ');
			i = 0;
			while (i < n)
			{
				put((UBYTE)sp[i], data);
				i++;
			}
			if (left)
				fmt_put_pad(put, data, pad, (UBYTE)' ');
			continue;
		}

		if (c == (LONG)'d' || c == (LONG)'i')
		{
			fmt_arg_long(&argp, &val);
			if (isshort)
				val = (LONG)(SHORT)val;
			uval = (ULONG)val;
			prefix = (STRPTR)"";
			if (val < 0)
			{
				uval = 0UL - uval;
				prefix = (STRPTR)"-";
			}
			else if (sign == (UBYTE)'+')
				prefix = (STRPTR)"+";
			else if (sign != 0)
				prefix = (STRPTR)" ";
			fmt_ltoa_u(uval, 10, 0, numbuf);
			fmt_put_int(put, data, prefix, numbuf, width, prec,
				left, zpad, 0L);
			continue;
		}

		if (c == (LONG)'u' || c == (LONG)'o' || c == (LONG)'x'
		    || c == (LONG)'X' || c == (LONG)'p')
		{
			fmt_arg_long(&argp, &val);
			uval = (ULONG)val;
			if (isshort && c != (LONG)'p')
				uval &= 0xFFFFUL;
			base = 16L;
			if (c == (LONG)'u')
				base = 10L;
			else if (c == (LONG)'o')
				base = 8L;

			/* Pointers always have the 0x, a number 0 never. */
			prefix = (STRPTR)"";
			if (c == (LONG)'p')
			{
				prefix = (STRPTR)"0x";
				zpad = 0;
			}
			else if (base == 16L && alt && uval != 0UL)
				prefix = (STRPTR)(c == (LONG)'X' ? "0X" : "0x");
			fmt_ltoa_u(uval, base, c == (LONG)'X', numbuf);
			fmt_put_int(put, data, prefix, numbuf, width, prec,
				left, zpad, base == 8L && alt);
			continue;
		}

		if (c == (LONG)'n')
		{
			/* The number of characters so far; prints nothing. */
			fmt_arg_long(&argp, &val);
			dest = (APTR)val;
			if (dest == (APTR)NULL)
			{
				cc_set_errno(CC_EINVAL);
				continue;
			}
			room = CC_ROOM_FREED;
			if (cc_buf_ok(dest, isshort ? 2UL : 4UL))
				room = cc_block_room(dest);
			if (room == CC_ROOM_FREED || room < (isshort ? 2UL : 4UL))
			{
				head->bad = dest;
				head->why = (STRPTR)
					"there is no room for the result of %n";
				return CC_FMT_BAD_S;
			}
			if (isshort)
				*(SHORT *)dest = (SHORT)head->count;
			else
				*(LONG *)dest = head->count;
			continue;
		}

		if (c == (LONG)'f' || c == (LONG)'e' || c == (LONG)'E' ||
		    c == (LONG)'g' || c == (LONG)'G')
		{
			/* Two ULONGs in the argument array, the high one first. */
			dp = (ULONG *)argp;
			argp = (APTR)(dp + 2);
			fmt_put_double(put, data, dp[0], dp[1], c, width, prec,
				left, zpad, sign, alt);
			continue;
		}

		/* Unknown conversion - emit literally */
		put((UBYTE)'%', data);
		put((UBYTE)c, data);
	}

	return 0;
}

/*
 * The body of all functions that print into a string.  size is that of the
 * buffer as told by the caller, CC_ROOM_ANY for sprintf().  If s is the start
 * of a heap block nothing is stored behind it, and it is an error if that
 * would have been necessary.  A size that is too large but not used up is
 * tolerated: some programs pass an invented one.
 */
static LONG fmt_string(STRPTR fn, STRPTR s, ULONG size, STRPTR format,
	APTR args)
{
	fmt_strn_ctx ctx;
	ULONG room;
	ULONG need;
	LONG rc;

	if (!cc_str_arg(fn, format) || !cc_buf_arg(fn, (APTR)s,
	    size > 0UL ? 1UL : 0UL))
		return -1L;

	room = CC_ROOM_ANY;
	if (size > 0UL)
		room = cc_block_room((APTR)s);
	ctx.buf = s;
	ctx.size = size < room ? size : room;
	ctx.stored = 0UL;
	ctx.h.count = 0L;
	rc = cc_dofmt(fmt_put_strn, (APTR)&ctx, format, args);
	if (size > 0UL)
		s[ctx.stored] = '\0';
	if (rc < 0L)
	{
		fmt_bad_arg(fn, ctx.h.bad, ctx.h.why);
		return -1L;
	}
	need = (ULONG)ctx.h.count + 1UL;
	if (need > size)
		need = size;
	if (need > room)
	{
		cc_set_errno(CC_EINVAL);
		cc_panic_room(fn, (APTR)s, need, room);
		return -1L;
	}
	return ctx.h.count;
}

LONG __ASM__ __SAVE_DS__ vsprintf(
	__REG__(a0, STRPTR s),
	__REG__(a1, STRPTR format),
	__REG__(a2, APTR args))
{
	return fmt_string((STRPTR)"vsprintf", s, CC_ROOM_ANY, format, args);
}

/*
 * Client tagcall puts &first stack vararg in A2; otherwise as vsprintf.
 * Prefer vsprintf when the caller already has an APTR arg block.
 */
LONG __ASM__ __SAVE_DS__ sprintf(
	__REG__(a0, STRPTR s),
	__REG__(a1, STRPTR format),
	__REG__(a2, APTR args))
{
	return fmt_string((STRPTR)"sprintf", s, CC_ROOM_ANY, format, args);
}

/*
 * C99 vsnprintf LVO (CClib formatter, not utility VSNPrintf - keep
 * %e/%f/%g and APTR-arg semantics identical to sprintf).
 * SFD ==varargs alias snprintf shares this bias: client tagcall/stub
 * passes a pointer to the first stack vararg in a2 (FPrintf pattern).
 */
LONG __ASM__ __SAVE_DS__ cc_vsnprintf(
	__REG__(a0, STRPTR s),
	__REG__(d0, ULONG n),
	__REG__(a1, STRPTR format),
	__REG__(a2, APTR args))
{
	return fmt_string((STRPTR)"snprintf", s, n, format, args);
}

/*
 * vasprintf: like vsprintf into a new block that is just large enough.  The
 * text is worked out twice, first to measure it.  *sp is NULL after an error.
 * asprintf shares the vector in the same way as snprintf above; that is in
 * cc_heap_lvo.asm and passes the place of the call for the leak report.
 */
LONG __ASM__ __SAVE_DS__ cc_vasprintf_from(
	__REG__(a0, STRPTR *sp),
	__REG__(a1, STRPTR format),
	__REG__(a2, APTR args),
	__REG__(d0, APTR caller))
{
	STRPTR s;
	LONG n;

	if (!cc_buf_arg((STRPTR)"asprintf", (APTR)sp, sizeof(STRPTR)))
		return -1L;
	*sp = (STRPTR)NULL;
	n = fmt_string((STRPTR)"asprintf", (STRPTR)NULL, 0UL, format, args);
	if (n < 0L)
		return -1L;
	s = (STRPTR)cc_malloc_from((ULONG)n + 1UL, caller);
	if (s == (STRPTR)NULL)
		return -1L;
	n = fmt_string((STRPTR)"asprintf", s, (ULONG)n + 1UL, format, args);
	if (n < 0L)
	{
		free((APTR)s);
		return -1L;
	}
	*sp = s;
	return n;
}

LONG __ASM__ __SAVE_DS__ vasprintf(
	__REG__(a0, STRPTR *sp),
	__REG__(a1, STRPTR format),
	__REG__(a2, APTR args))
{
	return cc_vasprintf_from(sp, format, args, (APTR)NULL);
}

/* The body of all functions that print to a stream. */
static LONG fmt_stream(STRPTR fn, APTR stream, STRPTR format, APTR args)
{
	fmt_file_ctx ctx;
	cc_task_UserData *ud;
	cc_FILE *fp;
	LONG rc;

	cc_check_break();

	if (!cc_str_arg(fn, format))
		return -1L;
	ud = cc_get_ud();
	fp = cc_file_enter(fn, ud, stream);
	if (fp == (cc_FILE *)NULL)
		return -1L;

	/* The stream stays ours for the whole call, so that output from two
	 * threads does not mix inside a line.
	 */
	ctx.ud = ud;
	ctx.fp = fp;
	ctx.h.count = 0L;
	ctx.err = 0L;
	rc = cc_dofmt(fmt_put_file, (APTR)&ctx, format, args);
	cc_file_leave(ud, fp);
	if (rc < 0L)
	{
		fmt_bad_arg(fn, ctx.h.bad, ctx.h.why);
		return -1L;
	}
	if (ctx.err)
		return -1L;
	return ctx.h.count;
}

static LONG fmt_stdout(STRPTR fn, STRPTR format, APTR args)
{
	cc_FILE *fp;

	fp = cc_std_stream(cc_get_ud(), CC_STD_OUT);
	if (fp == (cc_FILE *)NULL)
		return -1L;
	return fmt_stream(fn, (APTR)fp, format, args);
}

LONG __ASM__ __SAVE_DS__ vfprintf(
	__REG__(a0, APTR stream),
	__REG__(a1, STRPTR format),
	__REG__(a2, APTR args))
{
	return fmt_stream((STRPTR)"vfprintf", stream, format, args);
}

LONG __ASM__ __SAVE_DS__ fprintf(
	__REG__(a0, APTR stream),
	__REG__(a1, STRPTR format),
	__REG__(a2, APTR args))
{
	/* Client tagcall: A2 = &first stack vararg. */
	return fmt_stream((STRPTR)"fprintf", stream, format, args);
}

LONG __ASM__ __SAVE_DS__ vprintf(
	__REG__(a0, STRPTR format),
	__REG__(a1, APTR args))
{
	return fmt_stdout((STRPTR)"vprintf", format, args);
}

LONG __ASM__ __SAVE_DS__ printf(
	__REG__(a0, STRPTR format),
	__REG__(a1, APTR args))
{
	/* Client tagcall: A1 = &first stack vararg. */
	return fmt_stdout((STRPTR)"printf", format, args);
}

/* ---- scanf family --------------------------------------------------- */

typedef struct
{
	STRPTR sp;
	cc_task_UserData *ud;
	cc_FILE *fp; /* entered, or NULL for sscanf */
	LONG chars;
	LONG room;   /* characters the current field may still take */
	LONG ungot;
	LONG bad;    /* unusable destination: panic once unlocked */
	APTR badp;
	STRPTR why;
} scan_ctx;

static LONG scan_getc(scan_ctx *sc)
{
	LONG c;

	if (sc->ungot >= 0L)
	{
		c = sc->ungot;
		sc->ungot = -1L;
		sc->chars++;
		return c;
	}

	if (sc->sp != (STRPTR)NULL)
	{
		c = (LONG)(UBYTE)*sc->sp;
		if (c == 0L)
			return (LONG)CC_EOF;
		sc->sp++;
		sc->chars++;
		return c;
	}

	if (sc->fp == (cc_FILE *)NULL)
		return (LONG)CC_EOF;
	c = cc_getc_fp(sc->ud, sc->fp);
	if (c != (LONG)CC_EOF)
		sc->chars++;
	return c;
}

/* Not a character and not CC_EOF: the field has reached its width. */
#define CC_SCAN_FULL (-2L)

/* The next character of a field.  Every one counts, a sign and 0x too. */
static LONG scan_field(scan_ctx *sc)
{
	if (sc->room <= 0L)
		return CC_SCAN_FULL;
	sc->room--;
	return scan_getc(sc);
}

/* Put back what ended a field; CC_EOF and CC_SCAN_FULL took nothing. */
static void scan_ungetc(scan_ctx *sc, LONG c)
{
	if (c < 0L)
		return;
	sc->ungot = c;
	if (sc->chars > 0L)
		sc->chars--;
}

static LONG scan_isspace(LONG c)
{
	if (c == (LONG)' ' || c == (LONG)'\t' || c == (LONG)'\n' ||
	    c == (LONG)'\r' || c == (LONG)'\f' || c == (LONG)'\v')
		return 1L;
	return 0L;
}

static void scan_skip_ws(scan_ctx *sc)
{
	LONG c;

	for (;;)
	{
		c = scan_getc(sc);
		if (c == (LONG)CC_EOF)
			return;
		if (!scan_isspace(c))
		{
			scan_ungetc(sc, c);
			return;
		}
	}
}

static APTR scan_arg(APTR *argp)
{
	APTR *p;
	APTR v;

	p = (APTR *)*argp;
	v = *p;
	*argp = (APTR)(p + 1);
	return v;
}

static void scan_bad(scan_ctx *sc, APTR dest, STRPTR why)
{
	sc->bad = 1L;
	sc->badp = dest;
	sc->why = why;
}

static LONG scan_dest_ok(scan_ctx *sc, APTR dest, ULONG size)
{
	ULONG room;

	if (dest == (APTR)NULL)
	{
		cc_set_errno(CC_EINVAL);
		return 0L;
	}
	if (!cc_buf_ok(dest, size))
	{
		scan_bad(sc, dest, (STRPTR)"this is not an address of memory");
		return 0L;
	}
	room = cc_block_room(dest);
	if (room == CC_ROOM_FREED)
	{
		scan_bad(sc, dest, (STRPTR)"this block has been freed");
		return 0L;
	}
	if (size > room)
	{
		scan_bad(sc, dest,
			(STRPTR)"the result does not fit into this block");
		return 0L;
	}
	return 1L;
}

/*
 * %[: one bit in set for each character that the field may have.  fmt is
 * behind the [.  A ] is part of the set if it comes first, also after ^;
 * a-z is a range, but a - at either end stands for itself.  Returns the
 * address behind the closing ], or NULL if there is none.
 */
static STRPTR scan_set(STRPTR fmt, UBYTE *set)
{
	LONG c;
	LONG last;
	LONG i;
	LONG negate;
	LONG first;

	negate = 0L;
	if (*fmt == '^')
	{
		negate = 1L;
		fmt++;
	}
	for (i = 0L; i < 32L; i++)
		set[i] = 0;

	first = 1L;
	while (first || *fmt != ']')
	{
		c = (LONG)(UBYTE)*fmt;
		if (c == 0L)
			return (STRPTR)NULL;
		first = 0L;
		fmt++;
		last = c;
		if (fmt[0] == '-' && fmt[1] != ']'
		    && (LONG)(UBYTE)fmt[1] >= c)
		{
			last = (LONG)(UBYTE)fmt[1];
			fmt += 2;
		}
		while (c <= last)
		{
			set[c >> 3] |= (UBYTE)(1L << (c & 7L));
			c++;
		}
	}

	if (negate)
		for (i = 0L; i < 32L; i++)
			set[i] = (UBYTE)(set[i] ^ 0xFF);
	return fmt + 1;
}

/*
 * %d %i %u %o %x %p.  base 0 is %i: 0x means 16, 0 means 8, otherwise 10.
 * Returns 1 and the number, 0 if the field is not one, CC_EOF if the input
 * had ended before it.  A 0x without a digit is not a number: only one
 * character can be put back, and ANSI C asks for no more.
 */
static LONG scan_int(scan_ctx *sc, LONG base, LONG *out)
{
	ULONG val;
	LONG c;
	LONG digv;
	LONG digits;
	LONG neg;

	c = scan_field(sc);
	if (c == (LONG)CC_EOF)
		return (LONG)CC_EOF;
	neg = 0L;
	if (c == (LONG)'+' || c == (LONG)'-')
	{
		if (c == (LONG)'-')
			neg = 1L;
		c = scan_field(sc);
	}

	digits = 0L;
	if (c == (LONG)'0' && (base == 16L || base == 0L))
	{
		digits = 1L;
		c = scan_field(sc);
		if (c == (LONG)'x' || c == (LONG)'X')
		{
			base = 16L;
			digits = 0L;
			c = scan_field(sc);
		}
		else if (base == 0L)
			base = 8L;
	}
	if (base == 0L)
		base = 10L;

	val = 0UL;
	for (;;)
	{
		if (c >= (LONG)'0' && c <= (LONG)'9')
			digv = c - (LONG)'0';
		else if (c >= (LONG)'a' && c <= (LONG)'f')
			digv = c - (LONG)'a' + 10L;
		else if (c >= (LONG)'A' && c <= (LONG)'F')
			digv = c - (LONG)'A' + 10L;
		else
			break;
		if (digv >= base)
			break;
		val = val * (ULONG)base + (ULONG)digv;
		digits = 1L;
		c = scan_field(sc);
	}
	scan_ungetc(sc, c);

	if (neg)
		val = 0UL - val;
	*out = (LONG)val;
	return digits;
}

/* Sign, digits and a last one for the rest, e, sign, 10 digits, NUL. */
#define CC_SCAN_FLT ((LONG)CC_DEC_DIGITS + 15L)

/*
 * %e %f %g.  The number may have any length, so it is not copied but written
 * to out as DDDe[-]N, with no more digits than cc_dec_store() looks at.
 * Returns as scan_int().  An e without a number behind it makes the field
 * invalid: the example in the standard has "100ergs" fail for %f.
 */
static LONG scan_float(scan_ctx *sc, STRPTR out)
{
	LONG c;
	LONG nd;
	LONG exp10;
	LONG expv;
	LONG any;
	LONG dot;
	LONG rest;
	LONG neg;

	c = scan_field(sc);
	if (c == (LONG)CC_EOF)
		return (LONG)CC_EOF;
	if (c == (LONG)'+' || c == (LONG)'-')
	{
		if (c == (LONG)'-')
			*out++ = '-';
		c = scan_field(sc);
	}

	nd = 0L;
	exp10 = 0L;
	any = 0L;
	dot = 0L;
	rest = 0L;
	for (;;)
	{
		if (c == (LONG)'.' && !dot)
			dot = 1L;
		else if (c >= (LONG)'0' && c <= (LONG)'9')
		{
			any = 1L;
			if (nd < CC_DEC_DIGITS)
			{
				/* Zeros in front do not count. */
				if (nd > 0L || c != (LONG)'0')
				{
					*out++ = (char)c;
					nd++;
				}
				if (dot)
					exp10--;
			}
			else
			{
				if (c != (LONG)'0')
					rest = 1L;
				if (!dot)
					exp10++;
			}
		}
		else
			break;
		c = scan_field(sc);
	}

	if (any && (c == (LONG)'e' || c == (LONG)'E'))
	{
		any = 0L;
		neg = 0L;
		expv = 0L;
		c = scan_field(sc);
		if (c == (LONG)'+' || c == (LONG)'-')
		{
			if (c == (LONG)'-')
				neg = 1L;
			c = scan_field(sc);
		}
		while (c >= (LONG)'0' && c <= (LONG)'9')
		{
			any = 1L;
			if (expv < 100000000L)
				expv = expv * 10L + (c - (LONG)'0');
			c = scan_field(sc);
		}
		if (neg)
			exp10 -= expv;
		else
			exp10 += expv;
	}
	scan_ungetc(sc, c);

	if (nd == 0L)
		*out++ = '0';
	if (rest)
	{
		*out++ = '1';
		exp10--;
	}
	*out++ = 'e';
	if (exp10 < 0L)
	{
		*out++ = '-';
		exp10 = -exp10;
	}
	fmt_ltoa_u((ULONG)exp10, 10L, 0L, out);
	return any;
}

/*
 * Returns the number of items stored, or CC_EOF if the input ends before the
 * first conversion is done.  Input that does not match is not an error: the
 * character stays where it is and the items so far are returned.
 */
static LONG cc_doscan(scan_ctx *sc, STRPTR format, APTR args)
{
	STRPTR fmt;
	APTR argp;
	LONG assigned;
	LONG done;	/* conversions, those with * too */
	LONG c;
	LONG fc;
	LONG width;
	LONG isshort;
	LONG islong;
	LONG suppress;
	LONG val;
	LONG n;
	LONG base;
	STRPTR dp;
	APTR dest;
	ULONG room;
	UBYTE set[32];
	char nbuf[CC_SCAN_FLT];

	fmt = format;
	argp = args;
	assigned = 0L;
	done = 0L;

	while (*fmt)
	{
		fc = (LONG)(UBYTE)*fmt;

		if (scan_isspace(fc))
		{
			while (scan_isspace((LONG)(UBYTE)*fmt))
				fmt++;
			scan_skip_ws(sc);
			continue;
		}

		if (fc != (LONG)'%')
		{
			c = scan_getc(sc);
			if (c == (LONG)CC_EOF)
				return done > 0L ? assigned : (LONG)CC_EOF;
			if (c != fc)
			{
				scan_ungetc(sc, c);
				return assigned;
			}
			fmt++;
			continue;
		}

		fmt++;
		suppress = 0L;
		width = 0L;
		/*
		 * int is 32 bits, so for integers only h makes a difference.
		 * For %e %f %g it is l: a double, otherwise a float.
		 */
		isshort = 0L;
		islong = 0L;

		if (*fmt == '*')
		{
			suppress = 1L;
			fmt++;
		}

		while (*fmt >= '0' && *fmt <= '9')
		{
			width = width * 10L + (LONG)(*fmt - '0');
			fmt++;
		}

		if (*fmt == 'l' || *fmt == 'L')
		{
			islong = 1L;
			fmt++;
		}
		else if (*fmt == 'h')
		{
			isshort = 1L;
			fmt++;
		}

		fc = (LONG)(UBYTE)*fmt;
		if (fc == 0L)
			break;
		fmt++;

		if (fc != (LONG)'c' && fc != (LONG)'[' && fc != (LONG)'n')
			scan_skip_ws(sc);
		sc->room = width > 0L ? width : 0x7FFFFFFFL;

		if (fc == (LONG)'%')
		{
			c = scan_getc(sc);
			if (c == (LONG)CC_EOF)
				return done > 0L ? assigned : (LONG)CC_EOF;
			if (c != (LONG)'%')
			{
				scan_ungetc(sc, c);
				return assigned;
			}
			continue;
		}

		if (fc == (LONG)'n')
		{
			if (!suppress)
			{
				dest = scan_arg(&argp);
				if (!scan_dest_ok(sc, dest,
						isshort ? 2UL : 4UL))
					return (LONG)CC_EOF;
				if (isshort)
					*(SHORT *)dest = (SHORT)sc->chars;
				else
					*(LONG *)dest = sc->chars;
			}
			continue;
		}

		if (fc == (LONG)'c' || fc == (LONG)'s' || fc == (LONG)'[')
		{
			if (fc == (LONG)'c' && width <= 0L)
				sc->room = 1L;
			if (fc == (LONG)'[')
			{
				fmt = scan_set(fmt, set);
				if (fmt == (STRPTR)NULL)
					return assigned;
			}
			dest = (APTR)NULL;
			if (!suppress)
			{
				dest = scan_arg(&argp);
				if (!scan_dest_ok(sc, dest, 1UL))
					return (LONG)CC_EOF;
			}

			/* What a heap block can take, less one for the NUL. */
			room = CC_ROOM_ANY;
			if (dest != (APTR)NULL)
				room = cc_block_room(dest);
			if (fc != (LONG)'c')
				room--;

			dp = (STRPTR)dest;
			n = 0L;
			for (;;)
			{
				c = scan_field(sc);
				if (c < 0L)
					break;
				if (fc == (LONG)'s' && scan_isspace(c))
					break;
				if (fc == (LONG)'[' && (set[c >> 3]
				    & (1L << (c & 7L))) == 0L)
					break;
				if (dp != (STRPTR)NULL)
				{
					if ((ULONG)n >= room)
					{
						if (fc != (LONG)'c')
							*dp = '\0';
						scan_ungetc(sc, c);
						scan_bad(sc, dest, (STRPTR)
				"the input does not fit into this block");
						return (LONG)CC_EOF;
					}
					*dp++ = (char)c;
				}
				n++;
			}
			scan_ungetc(sc, c);

			/* Nothing matched: the destination is left alone. */
			if (n == 0L)
			{
				if (c == (LONG)CC_EOF && done == 0L)
					return (LONG)CC_EOF;
				return assigned;
			}
			if (dp != (STRPTR)NULL)
			{
				if (fc != (LONG)'c')
					*dp = '\0';
				assigned++;
			}
			done++;
			continue;
		}

		if (fc == (LONG)'d' || fc == (LONG)'i' || fc == (LONG)'u' ||
		    fc == (LONG)'x' || fc == (LONG)'X' || fc == (LONG)'o' ||
		    fc == (LONG)'p')
		{
			base = 10L;
			if (fc == (LONG)'i')
				base = 0L;
			else if (fc == (LONG)'o')
				base = 8L;
			else if (fc == (LONG)'x' || fc == (LONG)'X' ||
				 fc == (LONG)'p')
				base = 16L;

			n = scan_int(sc, base, &val);
			if (n == (LONG)CC_EOF && done == 0L)
				return (LONG)CC_EOF;
			if (n <= 0L)
				return assigned;
			if (!suppress)
			{
				dest = scan_arg(&argp);
				if (!scan_dest_ok(sc, dest,
						isshort ? 2UL : 4UL))
					return (LONG)CC_EOF;
				if (isshort)
					*(SHORT *)dest = (SHORT)val;
				else
					*(LONG *)dest = val;
				assigned++;
			}
			done++;
			continue;
		}

		if (fc == (LONG)'f' || fc == (LONG)'e' || fc == (LONG)'g' ||
		    fc == (LONG)'E' || fc == (LONG)'G')
		{
			n = scan_float(sc, (STRPTR)nbuf);
			if (n == (LONG)CC_EOF && done == 0L)
				return (LONG)CC_EOF;
			if (n <= 0L)
				return assigned;
			if (!suppress)
			{
				dest = scan_arg(&argp);
				if (!scan_dest_ok(sc, dest,
						islong ? 8UL : 4UL))
					return (LONG)CC_EOF;
				cc_dec_store((STRPTR)nbuf, dest,
					islong ? 0L : 1L);
				assigned++;
			}
			done++;
			continue;
		}

		return assigned;
	}

	return assigned;
}

/* The body of the functions that read from a string. */
static LONG scan_string(STRPTR fn, STRPTR s, STRPTR format, APTR args)
{
	scan_ctx sc;
	LONG rc;

	if (!cc_str_arg(fn, s) || !cc_str_arg(fn, format))
		return (LONG)CC_EOF;

	sc.sp = s;
	sc.ud = (cc_task_UserData *)NULL;
	sc.fp = (cc_FILE *)NULL;
	sc.chars = 0L;
	sc.ungot = -1L;
	sc.bad = 0L;
	rc = cc_doscan(&sc, format, args);
	if (sc.bad)
		fmt_bad_arg(fn, sc.badp, sc.why);
	return rc;
}

/* The body of the functions that read from a stream. */
static LONG scan_stream(STRPTR fn, APTR stream, STRPTR format, APTR args)
{
	scan_ctx sc;
	cc_task_UserData *ud;
	cc_FILE *fp;
	LONG rc;

	cc_check_break();
	if (!cc_str_arg(fn, format))
		return (LONG)CC_EOF;

	ud = cc_get_ud();
	fp = cc_file_enter(fn, ud, stream);
	if (fp == (cc_FILE *)NULL)
		return (LONG)CC_EOF;

	sc.sp = (STRPTR)NULL;
	sc.ud = ud;
	sc.fp = fp;
	sc.chars = 0L;
	sc.ungot = -1L;
	sc.bad = 0L;
	rc = cc_doscan(&sc, format, args);
	/*
	 * The character that ended the last field belongs to whoever reads
	 * next.  It came from this buffer, so there is room to put it back.
	 */
	if (sc.ungot >= 0L)
		(void)cc_ungetc_fp(fp, sc.ungot);
	cc_file_leave(ud, fp);
	if (sc.bad)
		fmt_bad_arg(fn, sc.badp, sc.why);
	return rc;
}

static LONG scan_stdin(STRPTR fn, STRPTR format, APTR args)
{
	cc_FILE *fp;

	fp = cc_std_stream(cc_get_ud(), CC_STD_IN);
	if (fp == (cc_FILE *)NULL)
		return (LONG)CC_EOF;
	return scan_stream(fn, (APTR)fp, format, args);
}

LONG __ASM__ __SAVE_DS__ sscanf(
	__REG__(a0, STRPTR s),
	__REG__(a1, STRPTR format),
	__REG__(a2, APTR args))
{
	return scan_string((STRPTR)"sscanf", s, format, args);
}

LONG __ASM__ __SAVE_DS__ fscanf(
	__REG__(a0, APTR stream),
	__REG__(a1, STRPTR format),
	__REG__(a2, APTR args))
{
	return scan_stream((STRPTR)"fscanf", stream, format, args);
}

LONG __ASM__ __SAVE_DS__ scanf(
	__REG__(a0, STRPTR format),
	__REG__(a1, APTR args))
{
	return scan_stdin((STRPTR)"scanf", format, args);
}

LONG __ASM__ __SAVE_DS__ vscanf(
	__REG__(a0, STRPTR format),
	__REG__(a1, APTR args))
{
	return scan_stdin((STRPTR)"vscanf", format, args);
}

LONG __ASM__ __SAVE_DS__ vfscanf(
	__REG__(a0, APTR stream),
	__REG__(a1, STRPTR format),
	__REG__(a2, APTR args))
{
	return scan_stream((STRPTR)"vfscanf", stream, format, args);
}

LONG __ASM__ __SAVE_DS__ vsscanf(
	__REG__(a0, STRPTR s),
	__REG__(a1, STRPTR format),
	__REG__(a2, APTR args))
{
	return scan_string((STRPTR)"vsscanf", s, format, args);
}

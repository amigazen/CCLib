/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 amigazen project
 */

/*
 * conv.c - numeric and case conversion LVOs for cclib.library
 *
 * atof and strtod build the IEEE bits with integer arithmetic only: no C
 * `double` operations (sc.lib), and no mathbase needed.
 */

#include <exec/types.h>
#include <sys/types.h>

#include <proto/exec.h>

#include "private/cc_internal.h"
#include "cclib_funcs.h"

static STRPTR cc_skip_space(STRPTR s)
{
	if (s == (STRPTR)NULL)
		return s;
	while (*s == ' ' || *s == '\t' || *s == '\n' || *s == '\r' ||
	       *s == '\f' || *s == '\v')
		s++;
	return s;
}

static DOUBLE cc_dp_words(ULONG hi, ULONG lo)
{
	union {
		DOUBLE d;
		ULONG w[2];
	} u;

	u.w[0] = hi;
	u.w[1] = lo;
	return u.d;
}

static DOUBLE cc_dp_zero(void)
{
	return cc_dp_words(0, 0);
}

/*
 * Decimal to double.  The number is held as an integer of 16-bit limbs, the
 * lowest first, so nothing overflows or is rounded on the way; the result is
 * rounded once, to nearest or even.  Doing this with IEEEDPMul/Div went wrong
 * near the limits: 0.001e310 became infinity, 1000e-310 zero and 0e400 NaN.
 *
 * CC_DEC_DIGITS (cc_internal.h) significant digits count.  Of the others only whether one is
 * not 0 is used, which matters if the first ones lie just between two doubles.
 *
 * CC_DEC_LIMBS: 40 digits take 9 limbs.  The largest power of 10 to divide by
 * is 365 (see the range check), for which 81 limbs are put below them.
 * Multiplying ends below 10^310, which takes 65.
 */
#define CC_DEC_LIMBS 96

/*
 * Integers of n 16-bit limbs, the lowest first; fmt.c uses them as well.
 * big = big * m + add, for m up to 10000.  Returns the new length.
 */
LONG cc_big_mul(UWORD *big, LONG n, ULONG m, ULONG add)
{
	ULONG t;
	LONG i;

	t = add;
	for (i = 0L; i < n; i++) {
		t += (ULONG)big[i] * m;
		big[i] = (UWORD)(t & 0xFFFFUL);
		t >>= 16;
	}
	if (t != 0UL)
		big[n++] = (UWORD)t;
	return n;
}

/* big = big / d, for d up to 10000.  Returns the remainder. */
ULONG cc_big_div(UWORD *big, LONG *np, ULONG d)
{
	ULONG t;
	ULONG q;
	LONG i;

	t = 0UL;
	for (i = *np - 1L; i >= 0L; i--) {
		t = (t << 16) | (ULONG)big[i];
		q = t / d;
		t -= q * d;
		big[i] = (UWORD)q;
	}
	while (*np > 0L && big[*np - 1L] == 0)
		(*np)--;
	return t;
}

/*
 * *end: the first character not used, s if there is no number.
 * *range: 1 if the number is too large (the result is infinity) or so small
 * that it became 0.  Smaller than DBL_MIN is not an error in itself.
 * odd: do not round, but set the last bit if anything is left out.  Such a
 * double can be rounded once more, to a float, with the correct result.
 */
static DOUBLE cc_dec_to_dp(STRPTR s, STRPTR *end, LONG *range, LONG odd)
{
	UWORD big[CC_DEC_LIMBS];
	STRPTR p;
	STRPTR q;
	ULONG sign;
	ULONG hi;
	ULONG lo;
	ULONG half;
	LONG n;
	LONG nd;
	LONG exp10;
	LONG expv;
	LONG exp2;
	LONG bits;
	LONG keep;
	LONG limbs;
	LONG any;
	LONG dot;
	LONG rest;
	LONG i;

	*end = s;
	*range = 0L;
	if (s == (STRPTR)NULL)
		return cc_dp_zero();

	p = cc_skip_space(s);
	sign = 0UL;
	if (*p == '-') {
		sign = 0x80000000UL;
		p++;
	} else if (*p == '+')
		p++;

	/* The number is big * 10^exp10, and a little more if rest is set. */
	n = 0L;
	nd = 0L;
	exp10 = 0L;
	any = 0L;
	dot = 0L;
	rest = 0L;
	for (;;) {
		if (*p == '.' && !dot)
			dot = 1L;
		else if (*p >= '0' && *p <= '9') {
			any = 1L;
			if (nd < CC_DEC_DIGITS) {
				if (nd > 0L || *p != '0') {
					n = cc_big_mul(big, n, 10UL,
						(ULONG)(*p - '0'));
					nd++;
				}
				if (dot)
					exp10--;
			} else {
				if (*p != '0')
					rest = 1L;
				if (!dot)
					exp10++;
			}
		} else
			break;
		p++;
	}
	if (!any)
		return cc_dp_zero();

	/*
	 * An e belongs to the number only if digits follow: "1e" and "1e+"
	 * are the number 1, and *end is the address of the e.
	 */
	if (*p == 'e' || *p == 'E') {
		q = p + 1;
		if (*q == '-' || *q == '+')
			q++;
		if (*q >= '0' && *q <= '9') {
			expv = 0L;
			while (*q >= '0' && *q <= '9') {
				if (expv < 100000000L)
					expv = expv * 10L + (LONG)(*q - '0');
				q++;
			}
			if (p[1] == '-')
				exp10 -= expv;
			else
				exp10 += expv;
			p = q;
		}
	}
	*end = p;

	if (nd == 0L)
		return cc_dp_words(sign, 0UL);

	/* The number is below 10^(nd + exp10), and at least a tenth of it. */
	if (nd + exp10 > 310L) {
		*range = 1L;
		return cc_dp_words(sign | 0x7FF00000UL, 0UL);
	}
	if (nd + exp10 < -325L) {
		*range = 1L;
		return cc_dp_words(sign, 0UL);
	}

	limbs = 0L;
	while (exp10 >= 4L) {
		n = cc_big_mul(big, n, 10000UL, 0UL);
		exp10 -= 4L;
	}
	while (exp10 > 0L) {
		n = cc_big_mul(big, n, 10UL, 0UL);
		exp10--;
	}
	if (exp10 < 0L) {
		/*
		 * Shift left first, so that at least 64 bits are left after
		 * the division: a power of 10 takes less than 10/3 bits.
		 */
		limbs = (-exp10 * 10L / 3L + 64L) / 16L + 1L;
		for (i = n - 1L; i >= 0L; i--)
			big[i + limbs] = big[i];
		for (i = 0L; i < limbs; i++)
			big[i] = 0;
		n += limbs;
		while (exp10 <= -4L) {
			if (cc_big_div(big, &n, 10000UL) != 0UL)
				rest = 1L;
			exp10 += 4L;
		}
		while (exp10 < 0L) {
			if (cc_big_div(big, &n, 10UL) != 0UL)
				rest = 1L;
			exp10++;
		}
	}

	/* exp2: the highest bit is worth 2^exp2. */
	bits = n * 16L;
	while ((big[(bits - 1L) >> 4] & (1UL << ((bits - 1L) & 15L))) == 0)
		bits--;
	exp2 = bits - 1L - limbs * 16L;

	/* 53 bits fit, fewer below 2^-1022, where the exponent stays put. */
	keep = 53L;
	if (exp2 < -1022L)
		keep = exp2 + 1075L;
	if (exp2 > 1023L) {
		*range = 1L;
		return cc_dp_words(sign | 0x7FF00000UL, 0UL);
	}
	if (keep < 0L) {
		*range = 1L;
		return cc_dp_words(sign, 0UL);
	}

	hi = 0UL;
	lo = 0UL;
	i = bits - 1L;
	while (keep > 0L) {
		hi = (hi << 1) | (lo >> 31);
		lo <<= 1;
		if (i >= 0L && (big[i >> 4] & (1UL << (i & 15L))) != 0)
			lo |= 1UL;
		i--;
		keep--;
	}

	/* i is the first bit left out: half of the last one kept. */
	half = 0UL;
	if (i >= 0L && (big[i >> 4] & (1UL << (i & 15L))) != 0)
		half = 1UL;
	i--;
	while (!rest && i >= 0L) {
		if ((big[i >> 4] & (1UL << (i & 15L))) != 0)
			rest = 1L;
		i--;
	}
	if (odd) {
		if (half || rest)
			lo |= 1UL;
	} else if (half && (rest || (lo & 1UL) != 0UL)) {
		lo++;
		if (lo == 0UL)
			hi++;
	}

	/*
	 * The highest of 53 bits is not stored but adds 1 to the exponent
	 * field, as does a carry out of them.  A carry may give infinity.
	 */
	if (exp2 >= -1022L)
		hi += (ULONG)(exp2 + 1022L) << 20;
	if (hi >= 0x7FF00000UL || (hi | lo) == 0UL)
		*range = 1L;
	return cc_dp_words(sign | hi, lo);
}

/* The bits of a double as those of a float, to nearest or even. */
static ULONG cc_dp_to_sp(ULONG hi, ULONG lo)
{
	ULONG sign;
	ULONG bits;
	ULONG half;
	ULONG rest;
	LONG expv;
	LONG shift;

	sign = hi & 0x80000000UL;
	expv = (LONG)((hi >> 20) & 0x7FFUL) - 1023L;
	if (expv > 127L)
		return sign | 0x7F800000UL;

	/* 24 bits stay, 29 go.  Below 2^-126 a float has fewer than 24. */
	bits = (((hi & 0xFFFFFUL) | 0x100000UL) << 3) | (lo >> 29);
	half = (lo >> 28) & 1UL;
	rest = lo & 0x0FFFFFFFUL;
	if (expv >= -126L)
		bits += (ULONG)(expv + 126L) << 23;
	else {
		shift = -126L - expv;
		if (shift > 24L)
			return sign;
		rest |= half | (bits & ((1UL << (shift - 1L)) - 1UL));
		half = (bits >> (shift - 1L)) & 1UL;
		bits >>= shift;
	}
	/* A carry goes into the exponent, which is what it should do. */
	if (half && (rest != 0UL || (bits & 1UL) != 0UL))
		bits++;
	return sign | bits;
}

void cc_dec_store(STRPTR s, APTR dest, LONG single)
{
	union {
		DOUBLE d;
		ULONG w[2];
	} u;
	STRPTR end;
	LONG range;

	u.d = cc_dec_to_dp(s, &end, &range, single);
	if (single)
		*(ULONG *)dest = cc_dp_to_sp(u.w[0], u.w[1]);
	else
		*(DOUBLE *)dest = u.d;
}

LONG __ASM__ __SAVE_DS__ atoi(
	__REG__(a0, STRPTR s))
{
	return atol(s);
}

LONG __ASM__ __SAVE_DS__ atol(
	__REG__(a0, STRPTR s))
{
	STRPTR p;
	LONG sign;
	LONG n;
	LONG digit;
	LONG any;

	if (s == (STRPTR)NULL)
		return 0;

	p = cc_skip_space(s);
	sign = 1;
	if (*p == '-') {
		sign = -1;
		p++;
	} else if (*p == '+') {
		p++;
	}

	n = 0;
	any = 0;
	while (*p >= '0' && *p <= '9') {
		digit = (LONG)(*p - '0');
		n = n * 10 + digit;
		any = 1;
		p++;
	}

	if (!any)
		return 0;
	if (sign < 0)
		n = -n;
	return n;
}

DOUBLE __ASM__ __SAVE_DS__ atof(
	__REG__(a0, STRPTR s))
{
	STRPTR end;
	LONG range;

	return cc_dec_to_dp(s, &end, &range, 0L);
}

/* n in decimal at s, at most 12 bytes.  Returns the length. */
static LONG cc_ltoa(LONG n, STRPTR s)
{
	char tmp[12];
	ULONG v;
	LONG i;
	LONG j;

	/* Unsigned, because the most negative number has no counterpart. */
	v = (ULONG)n;
	j = 0L;
	if (n < 0L)
	{
		v = 0UL - v;
		s[j] = '-';
		j++;
	}
	i = 0L;
	do
	{
		tmp[i] = (char)('0' + (LONG)(v % 10UL));
		i++;
		v /= 10UL;
	} while (v > 0UL);
	while (i > 0L)
	{
		i--;
		s[j] = tmp[i];
		j++;
	}
	s[j] = '\0';
	return j;
}

static void cc_ltoa_arg(STRPTR fn, LONG n, STRPTR s)
{
	char tmp[12];
	LONG len;

	len = cc_ltoa(n, (STRPTR)tmp);
	if (!cc_buf_arg(fn, (APTR)s, (ULONG)len + 1UL))
		return;
	while (len >= 0L)
	{
		s[len] = tmp[len];
		len--;
	}
}

void __ASM__ __SAVE_DS__ ltoa(
	__REG__(d0, LONG n),
	__REG__(a0, STRPTR s))
{
	cc_ltoa_arg((STRPTR)"ltoa", n, s);
}

void __ASM__ __SAVE_DS__ stoa(
	__REG__(d0, LONG n),
	__REG__(a0, STRPTR s))
{
	cc_ltoa_arg((STRPTR)"stoa", (LONG)(SHORT)n, s);
}

LONG __ASM__ __SAVE_DS__ toupper(
	__REG__(d0, LONG c))
{
	return cc_toupper_ch(cc_get_ud(), c);
}

LONG __ASM__ __SAVE_DS__ tolower(
	__REG__(d0, LONG c))
{
	return cc_tolower_ch(cc_get_ud(), c);
}

LONG __ASM__ __SAVE_DS__ isalnum(
	__REG__(d0, LONG c))
{
	return cc_isalnum_ch(cc_get_ud(), c);
}

LONG __ASM__ __SAVE_DS__ isalpha(
	__REG__(d0, LONG c))
{
	return cc_isalpha_ch(cc_get_ud(), c);
}

LONG __ASM__ __SAVE_DS__ iscntrl(
	__REG__(d0, LONG c))
{
	return cc_iscntrl_ch(cc_get_ud(), c);
}

LONG __ASM__ __SAVE_DS__ isdigit(
	__REG__(d0, LONG c))
{
	return cc_isdigit_ch(cc_get_ud(), c);
}

LONG __ASM__ __SAVE_DS__ isgraph(
	__REG__(d0, LONG c))
{
	return cc_isgraph_ch(cc_get_ud(), c);
}

LONG __ASM__ __SAVE_DS__ islower(
	__REG__(d0, LONG c))
{
	return cc_islower_ch(cc_get_ud(), c);
}

LONG __ASM__ __SAVE_DS__ isprint(
	__REG__(d0, LONG c))
{
	return cc_isprint_ch(cc_get_ud(), c);
}

LONG __ASM__ __SAVE_DS__ ispunct(
	__REG__(d0, LONG c))
{
	return cc_ispunct_ch(cc_get_ud(), c);
}

LONG __ASM__ __SAVE_DS__ isspace(
	__REG__(d0, LONG c))
{
	return cc_isspace_ch(cc_get_ud(), c);
}

LONG __ASM__ __SAVE_DS__ isupper(
	__REG__(d0, LONG c))
{
	return cc_isupper_ch(cc_get_ud(), c);
}

LONG __ASM__ __SAVE_DS__ isxdigit(
	__REG__(d0, LONG c))
{
	return cc_isxdigit_ch(cc_get_ud(), c);
}

LONG __ASM__ __SAVE_DS__ isblank(
	__REG__(d0, LONG c))
{
	return cc_isblank_ch(cc_get_ud(), c);
}

LONG __ASM__ __SAVE_DS__ isascii(
	__REG__(d0, LONG c))
{
	return cc_isascii_ch(c);
}

/* Digit value for bases 2..36; -1 if not a digit in that base. */
static LONG cc_digit_val(LONG ch, LONG base)
{
	LONG v;

	if (ch >= '0' && ch <= '9')
		v = ch - '0';
	else if (ch >= 'a' && ch <= 'z')
		v = ch - 'a' + 10;
	else if (ch >= 'A' && ch <= 'Z')
		v = ch - 'A' + 10;
	else
		return -1L;
	if (v >= base)
		return -1L;
	return v;
}

/*
 * Shared unsigned parser for strtol/strtoul.  Writes *out, *end_out,
 * *overflow, *any.  Returns 0 always (status via outs).
 */
static void cc_parse_ulong(
	STRPTR s,
	LONG base,
	ULONG *out,
	STRPTR *end_out,
	LONG *overflow,
	LONG *any,
	LONG *neg_out)
{
	STRPTR p;
	STRPTR start;
	LONG sign;
	LONG b;
	LONG digit;
	ULONG lim;
	ULONG acc;
	LONG ov;

	*out = 0UL;
	*end_out = s;
	*overflow = 0;
	*any = 0;
	*neg_out = 0;

	if (s == (STRPTR)NULL)
		return;

	p = cc_skip_space(s);
	sign = 0;
	if (*p == '-') {
		sign = 1;
		p++;
	} else if (*p == '+') {
		p++;
	}

	b = base;
	if (b == 0L) {
		if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
			b = 16L;
			p += 2;
		} else if (p[0] == '0') {
			b = 8L;
			p++;
			*any = 1;
			*end_out = p;
		} else {
			b = 10L;
		}
	} else if (b == 16L && p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
		p += 2;
	}

	if (b < 2L || b > 36L) {
		cc_set_errno(CC_EINVAL);
		*end_out = s;
		return;
	}

	start = p;
	acc = 0UL;
	ov = 0;
	lim = 0xFFFFFFFFUL / (ULONG)b;

	for (;;) {
		digit = cc_digit_val((LONG)(UBYTE)*p, b);
		if (digit < 0L)
			break;
		*any = 1;
		if (acc > lim ||
		    (acc == lim && (ULONG)digit > (0xFFFFFFFFUL % (ULONG)b)))
			ov = 1;
		else
			acc = acc * (ULONG)b + (ULONG)digit;
		p++;
	}

	if (!*any) {
		*end_out = s;
		return;
	}

	*out = acc;
	*end_out = p;
	*overflow = ov;
	*neg_out = sign;
	(void)start;
}

LONG __ASM__ __SAVE_DS__ strtol(
	__REG__(a0, STRPTR s),
	__REG__(a1, STRPTR * endp),
	__REG__(d0, LONG base))
{
	ULONG acc;
	STRPTR end;
	LONG ov;
	LONG any;
	LONG neg;
	LONG v;

	cc_parse_ulong(s, base, &acc, &end, &ov, &any, &neg);

	if (endp != (STRPTR *)NULL)
		*endp = any ? end : s;

	if (!any)
		return 0L;

	if (ov) {
		cc_set_errno(CC_ERANGE);
		return neg ? (LONG)0x80000000L : (LONG)0x7FFFFFFFL;
	}

	if (neg) {
		if (acc > 0x80000000UL) {
			cc_set_errno(CC_ERANGE);
			return (LONG)0x80000000L;
		}
		if (acc == 0x80000000UL)
			return (LONG)0x80000000L;
		v = -(LONG)acc;
		return v;
	}

	if (acc > 0x7FFFFFFFUL) {
		cc_set_errno(CC_ERANGE);
		return (LONG)0x7FFFFFFFL;
	}
	return (LONG)acc;
}

ULONG __ASM__ __SAVE_DS__ strtoul(
	__REG__(a0, STRPTR s),
	__REG__(a1, STRPTR * endp),
	__REG__(d0, LONG base))
{
	ULONG acc;
	STRPTR end;
	LONG ov;
	LONG any;
	LONG neg;

	cc_parse_ulong(s, base, &acc, &end, &ov, &any, &neg);

	if (endp != (STRPTR *)NULL)
		*endp = any ? end : s;

	if (!any)
		return 0UL;

	if (ov) {
		cc_set_errno(CC_ERANGE);
		return 0xFFFFFFFFUL;
	}

	/* POSIX: negative subject sequence wraps through unsigned. */
	if (neg)
		return (ULONG)(-(LONG)acc);
	return acc;
}

DOUBLE __ASM__ __SAVE_DS__ strtod(
	__REG__(a0, STRPTR s),
	__REG__(a1, STRPTR * endp))
{
	STRPTR end;
	LONG range;
	DOUBLE v;

	/* HUGE_VAL is infinity in the math.h of the Amiga compilers. */
	v = cc_dec_to_dp(s, &end, &range, 0L);
	if (range)
		cc_set_errno(CC_ERANGE);
	if (endp != (STRPTR *)NULL)
		*endp = end;
	return v;
}

LONG __ASM__ __SAVE_DS__ atoll(
	__REG__(a0, STRPTR s))
{
	/* 32-bit Amiga: atoll is an alias of strtol(..., 10). */

	return strtol(s, (APTR)NULL, 10L);
}

/*
 * 32x32 -> 64 unsigned multiply (no long long; SAS/C int64 is hi/lo).
 */
static void cc_umul32(ULONG a, ULONG b, ULONG *hi, ULONG *lo)
{
	ULONG a0;
	ULONG a1;
	ULONG b0;
	ULONG b1;
	ULONG p0;
	ULONG p1;
	ULONG p2;
	ULONG p3;
	ULONG mid;

	a0 = a & 0xFFFFUL;
	a1 = a >> 16;
	b0 = b & 0xFFFFUL;
	b1 = b >> 16;
	p0 = a0 * b0;
	p1 = a0 * b1;
	p2 = a1 * b0;
	p3 = a1 * b1;
	mid = (p0 >> 16) + (p1 & 0xFFFFUL) + (p2 & 0xFFFFUL);
	*lo = (p0 & 0xFFFFUL) | ((mid & 0xFFFFUL) << 16);
	*hi = p3 + (p1 >> 16) + (p2 >> 16) + (mid >> 16);
}

/* *phi:*plo = *phi:*plo * base + digit; returns 1 on overflow. */
static LONG cc_u64_muladd(ULONG *phi, ULONG *plo, ULONG base, ULONG digit)
{
	ULONG lo_hi;
	ULONG lo_lo;
	ULONG hi_hi;
	ULONG hi_lo;
	ULONG sum_lo;
	ULONG sum_hi;
	ULONG t;

	cc_umul32(*plo, base, &lo_hi, &lo_lo);
	cc_umul32(*phi, base, &hi_hi, &hi_lo);

	sum_lo = lo_lo;
	sum_hi = lo_hi + hi_lo;
	if (sum_hi < lo_hi)
		return 1L;
	if (hi_hi != 0UL)
		return 1L;

	t = sum_lo + digit;
	if (t < sum_lo)
	{
		sum_hi++;
		if (sum_hi == 0UL)
			return 1L;
	}
	sum_lo = t;

	*plo = sum_lo;
	*phi = sum_hi;
	return 0L;
}

static void cc_u64_neg(ULONG *phi, ULONG *plo)
{
	ULONG nlo;
	ULONG nhi;

	nlo = (~*plo) + 1UL;
	nhi = ~*phi;
	if (nlo == 0UL)
		nhi++;
	*plo = nlo;
	*phi = nhi;
}

/*
 * Parse unsigned 64-bit magnitude; writes hi/lo limbs.
 * Same shape as cc_parse_u32 used by strtoul.
 */
static void cc_parse_u64(
	STRPTR s,
	LONG base,
	ULONG *hi_out,
	ULONG *lo_out,
	STRPTR *end_out,
	LONG *overflow,
	LONG *any,
	LONG *neg_out)
{
	STRPTR p;
	LONG sign;
	LONG b;
	LONG digit;
	ULONG hi;
	ULONG lo;
	LONG ov;

	*hi_out = 0UL;
	*lo_out = 0UL;
	*end_out = s;
	*overflow = 0;
	*any = 0;
	*neg_out = 0;

	if (s == (STRPTR)NULL)
		return;

	p = cc_skip_space(s);
	sign = 0;
	if (*p == '-')
	{
		sign = 1;
		p++;
	}
	else if (*p == '+')
	{
		p++;
	}

	b = base;
	if (b == 0L)
	{
		if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X'))
		{
			b = 16L;
			p += 2;
		}
		else if (p[0] == '0')
		{
			b = 8L;
			p++;
			*any = 1;
			*end_out = p;
		}
		else
		{
			b = 10L;
		}
	}
	else if (b == 16L && p[0] == '0' && (p[1] == 'x' || p[1] == 'X'))
	{
		p += 2;
	}

	if (b < 2L || b > 36L)
	{
		cc_set_errno(CC_EINVAL);
		*end_out = s;
		return;
	}

	hi = 0UL;
	lo = 0UL;
	ov = 0;
	for (;;)
	{
		digit = cc_digit_val((LONG)(UBYTE)*p, b);
		if (digit < 0L)
			break;
		*any = 1;
		if (!ov && cc_u64_muladd(&hi, &lo, (ULONG)b, (ULONG)digit))
			ov = 1;
		p++;
	}

	if (!*any)
	{
		*end_out = s;
		return;
	}

	*hi_out = hi;
	*lo_out = lo;
	*end_out = p;
	*overflow = ov;
	*neg_out = sign;
}

void __ASM__ __SAVE_DS__ strtoull(
	__REG__(a0, APTR result),
	__REG__(a1, STRPTR s),
	__REG__(a2, APTR endp),
	__REG__(d0, LONG base))
{
	uint64 *r;
	ULONG hi;
	ULONG lo;
	STRPTR end;
	LONG ov;
	LONG any;
	LONG neg;
	union {
		uint64 v;
		struct {
			uint32 hi;
			uint32 lo;
		} w;
	} u;

	r = (uint64 *)result;
	if (r == (uint64 *)NULL)
		return;

	cc_parse_u64(s, base, &hi, &lo, &end, &ov, &any, &neg);

	if (endp != (APTR)NULL)
		*((STRPTR *)endp) = end;

	if (!any)
	{
		u.w.hi = 0UL;
		u.w.lo = 0UL;
		*r = u.v;
		return;
	}

	if (ov)
	{
		cc_set_errno(CC_ERANGE);
		u.w.hi = 0xFFFFFFFFUL;
		u.w.lo = 0xFFFFFFFFUL;
		*r = u.v;
		return;
	}

	/* Unsigned conversion: a leading '-' still yields the bit pattern. */
	if (neg)
		cc_u64_neg(&hi, &lo);

	u.w.hi = hi;
	u.w.lo = lo;
	*r = u.v;
}

void __ASM__ __SAVE_DS__ strtoll(
	__REG__(a0, APTR result),
	__REG__(a1, STRPTR s),
	__REG__(a2, APTR endp),
	__REG__(d0, LONG base))
{
	int64 *r;
	ULONG hi;
	ULONG lo;
	STRPTR end;
	LONG ov;
	LONG any;
	LONG neg;
	union {
		int64 v;
		struct {
			uint32 hi;
			uint32 lo;
		} w;
	} u;

	r = (int64 *)result;
	if (r == (int64 *)NULL)
		return;

	cc_parse_u64(s, base, &hi, &lo, &end, &ov, &any, &neg);

	if (endp != (APTR)NULL)
		*((STRPTR *)endp) = end;

	if (!any)
	{
		u.w.hi = 0UL;
		u.w.lo = 0UL;
		*r = u.v;
		return;
	}

	/*
	 * Signed range: [−2^63, 2^63−1]. Magnitude limits:
	 *   positive: hi <= 0x7FFFFFFF
	 *   negative: hi:lo <= 0x8000000000000000
	 */
	if (ov ||
	    (!neg && hi > 0x7FFFFFFFUL) ||
	    (neg && (hi > 0x80000000UL ||
		     (hi == 0x80000000UL && lo != 0UL))))
	{
		cc_set_errno(CC_ERANGE);
		if (neg)
		{
			u.w.hi = 0x80000000UL;
			u.w.lo = 0UL;
		}
		else
		{
			u.w.hi = 0x7FFFFFFFUL;
			u.w.lo = 0xFFFFFFFFUL;
		}
		*r = u.v;
		return;
	}

	if (neg)
		cc_u64_neg(&hi, &lo);

	u.w.hi = hi;
	u.w.lo = lo;
	*r = u.v;
}

void __ASM__ __SAVE_DS__ srand(
	__REG__(d0, ULONG seed))
{
	cc_task_UserData *ud;

	ud = cc_get_ud();
	if (ud == (cc_task_UserData *)NULL)
		return;
	ud->rand_seed = seed;
}

LONG __ASM__ __SAVE_DS__ rand(void)
{
	cc_task_UserData *ud;
	ULONG s;

	ud = cc_get_ud();
	if (ud == (cc_task_UserData *)NULL)
		return 0L;

	/* Historic ANSI LCG (RAND_MAX 32767). */
	s = ud->rand_seed;
	s = s * 1103515245UL + 12345UL;
	ud->rand_seed = s;
	return (LONG)((s >> 16) & 0x7FFFUL);
}

/*
 * div/ldiv LVO: result via A0 (SAS/C libcall cannot return 8-byte structs).
 */
static void cc_div_body(LONG numer, LONG denom, LONG *q_out, LONG *rem_out)
{
	LONG q;
	LONG rem;

	if (denom == 0L) {
		cc_set_errno(CC_EDOM);
		*q_out = 0L;
		*rem_out = 0L;
		return;
	}

	/*
	 * ISO C toward-zero division.  SAS/C emits utility SDivMod32 for
	 * the / and % operators (see cc_cxutil / SCOPTIONS utillib).
	 */
	q = numer / denom;
	rem = numer % denom;
	*q_out = q;
	*rem_out = rem;
}

/*
 * Named cc_div/cc_ldiv for FuncTab (same idea as cc_abs / cc_vsnprintf):
 * a library symbol literally called div/ldiv can be mislinked by SAS/C.
 * Client calls stay div()/ldiv() via #pragma libcall at these biases.
 */
void __ASM__ __SAVE_DS__ cc_div(
	__REG__(a0, APTR result),
	__REG__(d0, LONG numer),
	__REG__(d1, LONG denom))
{
	div_t *r;
	LONG q;
	LONG rem;

	r = (div_t *)result;

	if (r == (div_t *)NULL)
		return;
	cc_div_body(numer, denom, &q, &rem);
	r->quot = (int)q;
	r->rem = (int)rem;
}

void __ASM__ __SAVE_DS__ cc_ldiv(
	__REG__(a0, APTR result),
	__REG__(d0, LONG numer),
	__REG__(d1, LONG denom))
{
	ldiv_t *r;
	LONG q;
	LONG rem;

	r = (ldiv_t *)result;

	if (r == (ldiv_t *)NULL)
		return;
	cc_div_body(numer, denom, &q, &rem);
	r->quot = q;
	r->rem = rem;
}

LONG __ASM__ __SAVE_DS__ cc_abs(
	__REG__(d0, LONG n))
{
	/*
	 * FuncTab uses cc_abs: stdlib.h #define abs(X) would break a symbol
	 * named abs if that header is ever pulled into library TUs.
	 */
	if (n < 0L)
	{
		if (n == (LONG)0x80000000L)
			return n;
		return -n;
	}
	return n;
}

LONG __ASM__ __SAVE_DS__ labs(
	__REG__(d0, LONG n))
{
	if (n < 0L) {
		if (n == (LONG)0x80000000L)
			return n;
		return -n;
	}
	return n;
}

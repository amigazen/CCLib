/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 amigazen project
 */

/*
 * cctest_locale.c - setlocale / localeconv / strcoll / strxfrm / FormatDate
 */

#include <exec/types.h>
#include <proto/cclib.h>
#include <libraries/cclib.h>
#include "cctest_util.h"

/* Category constants match <locale.h>; avoid including it beside pragmas. */
#define CT_LC_ALL  0
#define CT_LC_COLLATE 1
#define CT_LC_TIME 5

struct ct_lconv {
	char *decimal_point;
	char *thousands_sep;
	char *grouping;
	char *int_curr_symbol;
	char *currency_symbol;
	char *mon_decimal_point;
	char *mon_thousands_sep;
	char *mon_grouping;
	char *positive_sign;
	char *negative_sign;
	char int_frac_digits;
	char frac_digits;
	char p_cs_precedes;
	char p_sep_by_space;
	char n_cs_precedes;
	char n_sep_by_space;
	char p_sign_posn;
	char n_sign_posn;
};

/* Prefixes, case, Latin-1 accents and the bytes strxfrm uses itself. */
static char *ct_coll_words[] = {
	"", "a", "A", "ab", "aB", "Ab", "abc", "b", "pere", "p\350re",
	"p\350r", "Pere", "teSt", "test", "tess", "a\001", "a\002",
	"a\001a", "a a", "Z", "\344", "zz", "10", "9"
};
#define CT_NCOLL ((LONG)(sizeof(ct_coll_words) / sizeof(ct_coll_words[0])))

static LONG
ct_sign(LONG n)
{
	return n < 0L ? -1L : (n > 0L ? 1L : 0L);
}

/* strcmp() of two strxfrm() results must agree with strcoll(), always. */
static void
ct_check_collate(STRPTR name)
{
	char x1[64];
	char x2[64];
	LONG i;
	LONG j;
	LONG bad;
	ULONG n;

	bad = 0L;
	for (i = 0L; i < CT_NCOLL; i++)
	{
		n = strxfrm(x1, (STRPTR)ct_coll_words[i], (ULONG)sizeof(x1));
		if (n != (ULONG)strlen(x1)
		    || n != strxfrm((STRPTR)NULL, (STRPTR)ct_coll_words[i], 0UL))
			bad++;
		for (j = 0L; j < CT_NCOLL; j++)
		{
			(void)strxfrm(x2, (STRPTR)ct_coll_words[j],
				(ULONG)sizeof(x2));
			if (ct_sign((LONG)strcmp(x1, x2)) != ct_sign((LONG)strcoll(
			    (STRPTR)ct_coll_words[i], (STRPTR)ct_coll_words[j])))
				bad++;
		}
	}
	ct_check_long((STRPTR)"locale", name,
		(STRPTR)"sign of strcmp(strxfrm(a), strxfrm(b)) and strcoll(a, b)",
		(STRPTR)"both must give the same order for every pair of words",
		0L, bad);
}

void
ct_suite_locale(void)
{
	STRPTR name;
	APTR lc;
	char buf[64];
	ULONG n;
	LONG c;
	LONG tloc;
	struct tm *tm;

	ct_suite_begin((STRPTR)"locale",
		(STRPTR)"setlocale localeconv strcoll strxfrm FormatDate");

	name = setlocale(CT_LC_ALL, (STRPTR)NULL);
	ct_check_string((STRPTR)"locale",
		(STRPTR)"query_default",
		(STRPTR)"setlocale(LC_ALL, NULL)",
		(STRPTR)"default locale name must be \"C\"",
		(STRPTR)"C",
		name);

	name = setlocale(CT_LC_ALL, (STRPTR)"C");
	ct_check_string((STRPTR)"locale",
		(STRPTR)"set_C",
		(STRPTR)"setlocale(LC_ALL, \"C\")",
		(STRPTR)"setting \"C\" must succeed and report \"C\"",
		(STRPTR)"C",
		name);

	lc = localeconv();
	ct_check_ptr_nonnull((STRPTR)"locale", (STRPTR)"localeconv_ptr",
		(STRPTR)"localeconv()",
		(STRPTR)"localeconv must return a non-NULL lconv pointer",
		lc);
	if (lc != (APTR)NULL)
	{
		ct_check_string((STRPTR)"locale",
			(STRPTR)"localeconv_dot",
			(STRPTR)"localeconv()->decimal_point",
			(STRPTR)"\"C\" locale decimal_point must be \".\"",
			(STRPTR)".",
			((struct ct_lconv *)lc)->decimal_point);
	}

	c = strcoll((STRPTR)"abc", (STRPTR)"abd");
	ct_check_true((STRPTR)"locale", (STRPTR)"strcoll_order",
		(STRPTR)"strcoll(\"abc\",\"abd\")",
		(STRPTR)"strcoll in \"C\" must order like strcmp",
		c < 0);

	n = strxfrm(buf, (STRPTR)"hi", 32UL);
	ct_check_ulong((STRPTR)"locale", (STRPTR)"strxfrm_len",
		(STRPTR)"strxfrm(\"hi\", 32)",
		(STRPTR)"strxfrm must return the source length",
		2UL, n);
	ct_check_string((STRPTR)"locale",
		(STRPTR)"strxfrm_copy",
		(STRPTR)"strxfrm result",
		(STRPTR)"\"C\" strxfrm must copy the source",
		(STRPTR)"hi",
		buf);

	n = strxfrm(buf, (STRPTR)"abcdef", 4UL);
	ct_check_true((STRPTR)"locale", (STRPTR)"strxfrm_cut",
		(STRPTR)"strxfrm(\"abcdef\", 4)",
		(STRPTR)"strxfrm must end a cut result with a NUL and return the full length",
		n == 6UL && strcmp(buf, (STRPTR)"abc") == 0);

	ct_check_collate((STRPTR)"collate_C");

	/* The order of the system locale, if there is one. */
	name = setlocale(CT_LC_COLLATE, (STRPTR)"");
	if (name != (STRPTR)NULL)
	{
		ct_check_collate((STRPTR)"collate_system");
		ct_check_true((STRPTR)"locale", (STRPTR)"collate_case",
			(STRPTR)"strcoll(\"a\", \"B\") in the system locale",
			(STRPTR)"letters must sort before their case is looked at",
			strcoll((STRPTR)"a", (STRPTR)"B") < 0
			&& strcoll((STRPTR)"A", (STRPTR)"b") < 0);
		n = strxfrm(buf, (STRPTR)"abcdef", 4UL);
		ct_check_true((STRPTR)"locale", (STRPTR)"strxfrm_cut_system",
			(STRPTR)"strxfrm(\"abcdef\", 4) in the system locale",
			(STRPTR)"a cut result must have 3 characters, the return value the full length",
			n == strxfrm((STRPTR)NULL, (STRPTR)"abcdef", 0UL)
			&& n >= 6UL && strlen(buf) == 3);
		(void)setlocale(CT_LC_ALL, (STRPTR)"C");
	}

	/*
	 * Optional system locale: setlocale("", ...) opens the prefs locale.
	 * Soft-skip if locale.library / OpenLocale unavailable.
	 */
	name = setlocale(CT_LC_TIME, (STRPTR)"");
	if (name != (STRPTR)NULL
	    && !(name[0] == 'C' && name[1] == '\0'))
	{
		tloc = time((APTR)NULL);
		tm = localtime((APTR)&tloc);
		ct_check_ptr_nonnull((STRPTR)"locale", (STRPTR)"localtime_for_fmt",
			(STRPTR)"localtime(&t)",
			(STRPTR)"Need a tm for FormatDate strftime check",
			(APTR)tm);
		if (tm != (struct tm *)NULL)
		{
			n = strftime(buf, (ULONG)sizeof(buf), (STRPTR)"%A", tm);
			ct_check_true((STRPTR)"locale", (STRPTR)"strftime_locale_A",
				(STRPTR)"strftime(\"%%A\") with system locale",
				(STRPTR)"FormatDate path must write a non-empty weekday name",
				n > 0UL && buf[0] != '\0');

			n = strftime(buf, (ULONG)sizeof(buf), (STRPTR)"%c", tm);
			ct_check_true((STRPTR)"locale", (STRPTR)"strftime_locale_c",
				(STRPTR)"strftime(\"%%c\") with system locale",
				(STRPTR)"%%c should use loc_DateTimeFormat via FormatDate",
				n > 0UL && buf[0] != '\0');
		}
		(void)setlocale(CT_LC_ALL, (STRPTR)"C");
	}
	else
	{
		ct_check_true((STRPTR)"locale", (STRPTR)"strftime_locale_skip",
			(STRPTR)"setlocale(LC_TIME, \"\")",
			(STRPTR)"No non-C system locale - skip FormatDate checks",
			1);
		(void)setlocale(CT_LC_ALL, (STRPTR)"C");
	}
}

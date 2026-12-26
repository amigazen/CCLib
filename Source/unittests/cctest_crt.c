/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 amigazen project
 */

/*
 * cctest_crt.c - CRT / support surface after SetupSTDIO
 */

#include <exec/types.h>
#include <stdio.h>
#include <proto/cclib.h>
#include <libraries/cclib.h>
#include "cctest_util.h"

extern FILE *stdin;
extern FILE *stdout;
extern FILE *stderr;
extern struct Library *CCLibBase;

static void __stdargs __saveds
ct_abort_smoke(LONG code)
{
	(void)code;
}

/* Parse one command line and compare all arguments after argv[0]. */
static LONG
ct_args_are(STRPTR line, LONG argc, STRPTR a1, STRPTR a2, STRPTR a3)
{
	task_UserData *ud;
	char **old_argv;
	char *old_lin;
	char **av;
	short old_argc;
	short old_len;
	LONG ok;

	ud = (task_UserData *)GetSTDIO();
	old_argc = ud->_argc;
	old_argv = ud->_argv;
	old_lin = ud->_arg_lin;
	old_len = ud->_arg_len;

	cli_parse((APTR)ud, (LONG)strlen(line), line);
	av = ud->_argv;
	ok = (LONG)(av != (char **)NULL && (LONG)ud->_argc == argc);
	if (ok && argc > 1L)
		ok = (LONG)(strcmp(av[1], a1) == 0);
	if (ok && argc > 2L)
		ok = (LONG)(strcmp(av[2], a2) == 0);
	if (ok && argc > 3L)
		ok = (LONG)(strcmp(av[3], a3) == 0);
	if (av != (char **)NULL && av != old_argv)
		_fre((APTR)ud, (APTR)av);

	ud->_argc = old_argc;
	ud->_argv = old_argv;
	ud->_arg_lin = old_lin;
	ud->_arg_len = old_len;
	return ok;
}

static void
ct_crt_args(void)
{
	ct_check_true((STRPTR)"crt", (STRPTR)"args_plain",
		(STRPTR)"cli_parse: one two three",
		(STRPTR)"words must be split at blanks",
		ct_args_are((STRPTR)"one two  three\n", 4L,
			(STRPTR)"one", (STRPTR)"two", (STRPTR)"three"));
	ct_check_true((STRPTR)"crt", (STRPTR)"args_quoted",
		(STRPTR)"cli_parse: \"a b\" c",
		(STRPTR)"a quoted argument must stay together, without its quotes",
		ct_args_are((STRPTR)"\"a b\" c\n", 3L,
			(STRPTR)"a b", (STRPTR)"c", (STRPTR)""));
	ct_check_true((STRPTR)"crt", (STRPTR)"args_empty",
		(STRPTR)"cli_parse: x \"\" y",
		(STRPTR)"a pair of quotes must give an empty argument",
		ct_args_are((STRPTR)"x \"\" y\n", 4L,
			(STRPTR)"x", (STRPTR)"", (STRPTR)"y"));
	ct_check_true((STRPTR)"crt", (STRPTR)"args_escape",
		(STRPTR)"cli_parse: \"say *\"hi*\"\"",
		(STRPTR)"*\" inside quotes must give a quote",
		ct_args_are((STRPTR)"\"say *\"hi*\"\"\n", 2L,
			(STRPTR)"say \"hi\"", (STRPTR)"", (STRPTR)""));
	ct_check_true((STRPTR)"crt", (STRPTR)"args_none",
		(STRPTR)"cli_parse of an empty line",
		(STRPTR)"only argv[0] must remain",
		ct_args_are((STRPTR)"\n", 1L, (STRPTR)"", (STRPTR)"",
			(STRPTR)""));
}

void
ct_suite_crt(void)
{
	APTR ud;
	APTR ud2;
	STRPTR s;

	ct_suite_begin((STRPTR)"crt", (STRPTR)"CRT, stdio, strerror, abort hooks");

	ct_check_ptr_nonnull((STRPTR)"crt", (STRPTR)"CCLibBase_open",
		(STRPTR)"CCLibBase",
		(STRPTR)"CRT must OpenLibrary(cclib.library) and leave CCLibBase set",
		(APTR)CCLibBase);

	ct_check_ptr_nonnull((STRPTR)"crt", (STRPTR)"stdin_attached",
		(STRPTR)"stdin",
		(STRPTR)"SetupSTDIO must attach a FILE* for standard input",
		(APTR)stdin);

	ct_check_ptr_nonnull((STRPTR)"crt", (STRPTR)"stdout_attached",
		(STRPTR)"stdout",
		(STRPTR)"SetupSTDIO must attach a FILE* for standard output (harness writes here)",
		(APTR)stdout);

	ct_check_ptr_nonnull((STRPTR)"crt", (STRPTR)"stderr_attached",
		(STRPTR)"stderr",
		(STRPTR)"SetupSTDIO must attach a FILE* for standard error (ErrorOutput)",
		(APTR)stderr);

	/*
	 * Even when ErrorOutput() == Output(), stderr must be a distinct
	 * FILE* so fclose(stderr) cannot tear down stdout (AC habit).
	 * Do not fclose(stderr) in this suite — it would leave the rest of
	 * CCTest / ClearSTDIO without a live stderr cookie.
	 */
	ct_check_true((STRPTR)"crt", (STRPTR)"stderr_ne_stdout",
		(STRPTR)"stderr != stdout",
		(STRPTR)"stderr must be a distinct FILE* from stdout",
		stderr != stdout);
	ct_check_long((STRPTR)"crt", (STRPTR)"stdin_fd",
		(STRPTR)"fileno(stdin)",
		(STRPTR)"standard input must be descriptor 0",
		0L, (LONG)fileno(stdin));
	ct_check_long((STRPTR)"crt", (STRPTR)"stdout_fd",
		(STRPTR)"fileno(stdout)",
		(STRPTR)"standard output must be descriptor 1",
		1L, (LONG)fileno(stdout));
	ct_check_long((STRPTR)"crt", (STRPTR)"stderr_fd",
		(STRPTR)"fileno(stderr)",
		(STRPTR)"standard error must be descriptor 2",
		2L, (LONG)fileno(stderr));

	ud = GetSTDIO();
	ct_check_ptr_nonnull((STRPTR)"crt", (STRPTR)"GetSTDIO",
		(STRPTR)"GetSTDIO()",
		(STRPTR)"GetSTDIO must return the per-task task_UserData block",
		ud);

	s = strerror(0);
	ct_check_ptr_nonnull((STRPTR)"crt", (STRPTR)"strerror_0_ptr",
		(STRPTR)"strerror(0)",
		(STRPTR)"strerror(0) must return a non-NULL message string",
		(APTR)s);
	ct_check_string((STRPTR)"crt",
		(STRPTR)"strerror_0_msg",
		(STRPTR)"strerror(0)",
		(STRPTR)"strerror(0) must map to the historic No Error string",
		(STRPTR)"No Error",
		s);

	s = strerror(1);
	ct_check_ptr_nonnull((STRPTR)"crt", (STRPTR)"strerror_1_ptr",
		(STRPTR)"strerror(1)",
		(STRPTR)"strerror(1) must return a non-NULL message for CC_ENOENT",
		(APTR)s);
	ct_check_true((STRPTR)"crt", (STRPTR)"strerror_1_nonempty",
		(STRPTR)"strlen(strerror(1)) > 0",
		(STRPTR)"strerror(1) message must be non-empty",
		s != (STRPTR)NULL && s[0] != '\0');

	s = strerror(3);
	ct_check_ptr_nonnull((STRPTR)"crt", (STRPTR)"strerror_3_ptr",
		(STRPTR)"strerror(3)",
		(STRPTR)"strerror(3) must return a non-NULL message for CC_ENOMEM",
		(APTR)s);
	ct_check_string((STRPTR)"crt",
		(STRPTR)"strerror_3_msg",
		(STRPTR)"strerror(3)",
		(STRPTR)"strerror(3) must map to the historic Not Enough Memory string",
		(STRPTR)"Not Enough Memory",
		s);

	s = strerror(5);
	ct_check_ptr_nonnull((STRPTR)"crt", (STRPTR)"strerror_5_ptr",
		(STRPTR)"strerror(5)",
		(STRPTR)"strerror(5) must return a non-NULL message for CC_EINVAL",
		(APTR)s);
	ct_check_true((STRPTR)"crt", (STRPTR)"strerror_5_nonempty",
		(STRPTR)"strlen(strerror(5)) > 0",
		(STRPTR)"strerror(5) message must be non-empty",
		s != (STRPTR)NULL && s[0] != '\0');

	s = strerror(10);
	ct_check_ptr_nonnull((STRPTR)"crt", (STRPTR)"strerror_10_ptr",
		(STRPTR)"strerror(10)",
		(STRPTR)"strerror(10) must return a non-NULL message for CC_EDOM",
		(APTR)s);
	ct_check_string((STRPTR)"crt",
		(STRPTR)"strerror_10_msg",
		(STRPTR)"strerror(10)",
		(STRPTR)"strerror(10) must map to the historic Domain Error string",
		(STRPTR)"Domain Error",
		s);

	s = strerror(999);
	ct_check_ptr_nonnull((STRPTR)"crt", (STRPTR)"strerror_unknown_ptr",
		(STRPTR)"strerror(999)",
		(STRPTR)"strerror of an out-of-range code must still return a fallback string",
		(APTR)s);
	ct_check_string((STRPTR)"crt",
		(STRPTR)"strerror_unknown_msg",
		(STRPTR)"strerror(999)",
		(STRPTR)"Out-of-range errno must map to Unknown Error",
		(STRPTR)"Unknown Error",
		s);

	SetAbortFunc((APTR)NULL);
	ct_check_true((STRPTR)"crt", (STRPTR)"SetAbortFunc_null",
		(STRPTR)"SetAbortFunc(NULL)",
		(STRPTR)"SetAbortFunc(NULL) must complete without fault",
		1);

	SetAbortFunc((APTR)ct_abort_smoke);
	ct_check_true((STRPTR)"crt", (STRPTR)"SetAbortFunc_hook",
		(STRPTR)"SetAbortFunc(ct_abort_smoke)",
		(STRPTR)"SetAbortFunc with a tiny static hook must complete without fault",
		1);

	ClearAbortFunc();
	ct_check_true((STRPTR)"crt", (STRPTR)"ClearAbortFunc",
		(STRPTR)"ClearAbortFunc()",
		(STRPTR)"ClearAbortFunc must clear the abort hook without fault",
		1);

	/*
	 * Re-arm CRT exit so Ctrl-C during later suites terminates the
	 * process (atexit + ClearSTDIO).  Leaving the hook NULL after
	 * ClearAbortFunc made break checks no-ops and usleep returned EINTR.
	 */
	ct_restore_panic_hook();

	ud2 = GetSTDIO();
	ct_check_ptr_eq((STRPTR)"crt", (STRPTR)"GetSTDIO_stable",
		(STRPTR)"GetSTDIO()",
		(STRPTR)"GetSTDIO must return the same task_UserData block across calls",
		ud, ud2);

	ct_crt_args();
}

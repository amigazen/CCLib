/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 amigazen project
 */

/*
 * cctest_path.c - getcwd / chdir / realpath
 */

#include <exec/types.h>
#include <proto/cclib.h>
#include <libraries/cclib.h>
#include <errno.h>
#include "cctest_util.h"

static void
ct_path_regress(void)
{
	char home[256];
	char here[256];
	char file[40];
	LONG fd;
	LONG rc;

	home[0] = '\0';
	(void)getcwd(home, (LONG)sizeof(home));

	strcpy(file, (STRPTR)"T:cctest_chdir_f");
	fd = creat(file, 0);
	if (fd >= 0L)
		close(fd);
	errno = 0;
	rc = chdir(file);
	ct_check_true((STRPTR)"path", (STRPTR)"chdir_file",
		(STRPTR)"chdir(file)",
		(STRPTR)"chdir to a file must fail with ENOTDIR",
		rc == -1L && errno == ENOTDIR);
	remove(file);

	errno = 0;
	rc = chdir((STRPTR)"T:cctest_no_such_dir");
	ct_check_true((STRPTR)"path", (STRPTR)"chdir_missing",
		(STRPTR)"chdir(missing)",
		(STRPTR)"chdir to a missing directory must fail with ENOENT",
		rc == -1L && errno == ENOENT);

	here[0] = '\0';
	(void)getcwd(here, (LONG)sizeof(here));
	ct_check_true((STRPTR)"path", (STRPTR)"chdir_failed_stays",
		(STRPTR)"getcwd after failed chdir",
		(STRPTR)"a failed chdir must leave the directory alone",
		strcmp(home, here) == 0);

	/* Each step frees only the lock the previous step made. */
	(void)chdir((STRPTR)"T:");
	(void)chdir((STRPTR)"LIBS:");
	(void)chdir((STRPTR)"T:");
	rc = chdir(home);
	here[0] = '\0';
	(void)getcwd(here, (LONG)sizeof(here));
	ct_check_true((STRPTR)"path", (STRPTR)"chdir_chain",
		(STRPTR)"chdir T: LIBS: T: and back",
		(STRPTR)"repeated chdir must end in the starting directory",
		rc == 0L && strcmp(home, here) == 0);
}

void
ct_suite_path(void)
{
	char buf[256];
	char resolved[256];
	char home[256];
	STRPTR p;
	LONG rc;

	ct_suite_begin((STRPTR)"path", (STRPTR)"getcwd chdir realpath");

	p = getcwd(buf, (LONG)sizeof(buf));
	ct_check_ptr_nonnull((STRPTR)"path", (STRPTR)"getcwd_ok",
		(STRPTR)"getcwd(buf, sizeof buf)",
		(STRPTR)"getcwd must return the buffer on success",
		(APTR)p);
	ct_check_true((STRPTR)"path", (STRPTR)"getcwd_nonempty",
		(STRPTR)"getcwd result",
		(STRPTR)"getcwd must write a non-empty path",
		buf[0] != '\0');

	strcpy(home, buf);

	rc = chdir((STRPTR)"T:");
	ct_check_long((STRPTR)"path", (STRPTR)"chdir_t",
		(STRPTR)"chdir(\"T:\")",
		(STRPTR)"chdir to T: must succeed",
		0, rc);

	p = getcwd(buf, (LONG)sizeof(buf));
	ct_check_ptr_nonnull((STRPTR)"path", (STRPTR)"getcwd_after_chdir",
		(STRPTR)"getcwd after chdir(T:)",
		(STRPTR)"getcwd after chdir must succeed",
		(APTR)p);

	/* Restore prior directory when we still have its path. */
	if (home[0] != '\0')
		(void)chdir(home);

	p = realpath((STRPTR)"T:", resolved);
	ct_check_ptr_nonnull((STRPTR)"path", (STRPTR)"realpath_t",
		(STRPTR)"realpath(\"T:\", resolved)",
		(STRPTR)"realpath of T: must succeed into the caller buffer",
		(APTR)p);
	ct_check_true((STRPTR)"path", (STRPTR)"realpath_nonempty",
		(STRPTR)"realpath result",
		(STRPTR)"realpath must write a non-empty absolute path",
		resolved[0] != '\0');

	{
		LONG rc2;
		char dname[48];

		strcpy(dname, (STRPTR)"T:cctest_mkdir_zz");
		(void)rmdir(dname);
		rc2 = mkdir(dname, 0755L);
		ct_check_long((STRPTR)"path", (STRPTR)"mkdir_ok",
			(STRPTR)"mkdir(T:cctest_mkdir_zz)",
			(STRPTR)"mkdir must create a directory on T:",
			0, rc2);
		rc2 = rmdir(dname);
		ct_check_long((STRPTR)"path", (STRPTR)"rmdir_ok",
			(STRPTR)"rmdir after mkdir",
			(STRPTR)"rmdir must remove the directory just created",
			0, rc2);
	}

	ct_path_regress();
}

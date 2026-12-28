/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 amigazen project
 */

/*
 * ccpanic_guard.c - writing past heap blocks, using freed ones, and running
 * out of stack
 */

#include <exec/types.h>
#include <exec/tasks.h>
#include <proto/exec.h>
#include <proto/cclib.h>
#include <libraries/cclib.h>
#include <errno.h>
#include <fcntl.h>
#include "cctest_util.h"

#define CT_G ((STRPTR)"panic_guard")

/* Run after ct_install_panic_hook(): exactly want panics, and cond. */
static void
ct_guard(STRPTR name, STRPTR what, STRPTR desc, LONG want, LONG cond)
{
	LONG ok;

	ok = (LONG)(cond && ct_panic_hits == want);
	ct_restore_panic_hook();
	ct_check_true(CT_G, name, what, desc, ok);
}

/* A block of n bytes, all of them c. */
static char *
ct_block(ULONG n, char c)
{
	char *p;
	ULONG i;

	p = (char *)malloc(n);
	if (p != (char *)NULL)
	{
		for (i = 0UL; i < n; i++)
			p[i] = c;
	}
	return p;
}

static void
ct_guard_blocks(void)
{
	char *p;
	char *q;
	char *r;
	char save;
	LONG i;

	/* One byte too many is found by free(), which leaves the block. */
	p = ct_block(10UL, 'a');
	if (p == (char *)NULL)
		return;
	save = p[10];
	p[10] = 'x';
	errno = 0;
	ct_install_panic_hook();
	free((APTR)p);
	ct_guard((STRPTR)"overrun_free", (STRPTR)"p = malloc(10); p[10] = 'x'; free(p)",
		(STRPTR)"free must report one byte written past the end",
		1L, errno == EINVAL);
	ct_install_panic_hook();
	q = (char *)realloc((APTR)p, 200UL);
	ct_guard((STRPTR)"overrun_realloc", (STRPTR)"realloc of the same block",
		(STRPTR)"realloc must report it too and return NULL",
		1L, q == (char *)NULL);
	p[10] = save;
	ct_install_panic_hook();
	free((APTR)p);
	ct_guard((STRPTR)"overrun_repaired", (STRPTR)"free after restoring p[10]",
		(STRPTR)"the reported block must still have been allocated",
		0L, 1L);

	/* In front of a block is its header. */
	p = ct_block(16UL, 'a');
	if (p != (char *)NULL)
	{
		save = p[-1];
		p[-1] = (char)(save ^ 0x55);
		ct_install_panic_hook();
		free((APTR)p);
		ct_guard((STRPTR)"underrun_free",
			(STRPTR)"p = malloc(16); change p[-1]; free(p)",
			(STRPTR)"free must report a changed byte before the block",
			1L, 1L);
		p[-1] = save;
		free((APTR)p);
	}

	/* A second free() must not hit whoever has the memory now. */
	p = ct_block(16UL, 'a');
	free((APTR)p);
	q = ct_block(16UL, 'b');
	ct_install_panic_hook();
	free((APTR)p);
	ct_guard((STRPTR)"free_stale_reuse",
		(STRPTR)"free(p); q = malloc(16); free(p)",
		(STRPTR)"the old pointer must be refused, q must be another block",
		1L, q != p && q != (char *)NULL && q[0] == 'b' && q[15] == 'b');
	ct_install_panic_hook();
	free((APTR)q);
	ct_guard((STRPTR)"free_after_stale", (STRPTR)"free(q)",
		(STRPTR)"the new block must still be valid", 0L, 1L);

	/* A write to a freed block is noticed when the block is reused. */
	p = ct_block(24UL, 'a');
	free((APTR)p);
	p[3] = 'x';
	ct_install_panic_hook();
	for (i = 0L; i < 400L; i++)
		free(malloc(24UL));
	ct_guard((STRPTR)"write_after_free",
		(STRPTR)"free(p); p[3] = 'x'; 400 times free(malloc(24))",
		(STRPTR)"the write must be reported exactly once", 1L, 1L);

	/* Both neighbours in the list are checked before unlinking. */
	p = ct_block(16UL, 'a');
	q = ct_block(16UL, 'b');
	r = ct_block(16UL, 'c');
	free((APTR)r);
	free((APTR)q);
	ct_install_panic_hook();
	free((APTR)p);
	ct_guard((STRPTR)"free_order", (STRPTR)"free in reverse order",
		(STRPTR)"valid blocks must be freed without a panic", 0L, 1L);
}

static void
ct_guard_room(void)
{
	APTR fp;
	APTR res;
	char *p;
	char *q;
	char *s;
	char out[32];
	LONG n;
	LONG i;
	LONG fd;

	p = ct_block(8UL, 'p');
	if (p == (char *)NULL)
		return;

	ct_install_panic_hook();
	(void)strcpy((STRPTR)p, (STRPTR)"12345678");
	ct_guard((STRPTR)"strcpy_room", (STRPTR)"strcpy(malloc(8), \"12345678\")",
		(STRPTR)"9 bytes must be refused and nothing copied",
		1L, p[0] == 'p');
	ct_install_panic_hook();
	(void)strcpy((STRPTR)p, (STRPTR)"1234567");
	ct_guard((STRPTR)"strcpy_fits", (STRPTR)"strcpy(malloc(8), \"1234567\")",
		(STRPTR)"8 bytes must be copied", 0L,
		p[0] == '1' && p[6] == '7' && p[7] == '\0');
	ct_install_panic_hook();
	(void)strcat((STRPTR)p, (STRPTR)"8");
	ct_guard((STRPTR)"strcat_room", (STRPTR)"strcat of one more character",
		(STRPTR)"strcat must be refused and the string unchanged",
		1L, p[7] == '\0');
	ct_install_panic_hook();
	(void)memset((APTR)p, 0, 9L);
	ct_guard((STRPTR)"memset_room", (STRPTR)"memset(malloc(8), 0, 9)",
		(STRPTR)"memset must be refused", 1L, p[0] == '1');
	ct_install_panic_hook();
	(void)memcpy((APTR)p, (APTR)out, 12L);
	ct_guard((STRPTR)"memcpy_room", (STRPTR)"memcpy(malloc(8), buf, 12)",
		(STRPTR)"memcpy must be refused", 1L, p[0] == '1');
	ct_install_panic_hook();
	(void)memcpy((APTR)out, (APTR)p, 12L);
	ct_guard((STRPTR)"memcpy_source", (STRPTR)"memcpy(buf, malloc(8), 12)",
		(STRPTR)"reading past the end must be refused", 1L, 1L);

	ct_install_panic_hook();
	n = sprintf((STRPTR)p, (STRPTR)"%s", "too long for it");
	ct_guard((STRPTR)"sprintf_room", (STRPTR)"sprintf(malloc(8), \"%s\", 15 chars)",
		(STRPTR)"sprintf must stop at the end of the block and fail",
		1L, n == -1L && p[6] == 'n' && p[7] == '\0');
	ct_install_panic_hook();
	n = snprintf((STRPTR)p, 100UL, (STRPTR)"%s", "short");
	ct_guard((STRPTR)"snprintf_size", (STRPTR)"snprintf(malloc(8), 100, \"short\")",
		(STRPTR)"a size that is too large but not used is tolerated",
		0L, n == 5L && p[4] == 't' && p[5] == '\0');
	ct_install_panic_hook();
	n = snprintf((STRPTR)p, 100UL, (STRPTR)"%s", "too long for it");
	ct_guard((STRPTR)"snprintf_room", (STRPTR)"snprintf(malloc(8), 100, 15 chars)",
		(STRPTR)"it is an error if the text needs more than the block",
		1L, n == -1L && p[7] == '\0');
	ct_install_panic_hook();
	n = snprintf((STRPTR)p, 8UL, (STRPTR)"%s", "too long for it");
	ct_guard((STRPTR)"snprintf_cut", (STRPTR)"snprintf(malloc(8), 8, 15 chars)",
		(STRPTR)"with the right size the text is only cut",
		0L, n == 15L && p[6] == 'n' && p[7] == '\0');

	ct_install_panic_hook();
	n = sscanf((STRPTR)"abcdefghij", (STRPTR)"%s", p);
	ct_guard((STRPTR)"sscanf_room", (STRPTR)"sscanf(\"abcdefghij\", \"%s\", malloc(8))",
		(STRPTR)"%s must stop at the end of the block and fail",
		1L, n == -1L && p[6] == 'g' && p[7] == '\0');
	ct_install_panic_hook();
	n = sscanf((STRPTR)"abcdefg", (STRPTR)"%s", p);
	ct_guard((STRPTR)"sscanf_fits", (STRPTR)"sscanf(\"abcdefg\", \"%s\", malloc(8))",
		(STRPTR)"7 characters and the NUL must be stored",
		0L, n == 1L && p[6] == 'g' && p[7] == '\0');

	/* No NUL inside the block. */
	for (i = 0L; i < 8L; i++)
		p[i] = 'u';
	ct_install_panic_hook();
	n = strlen((STRPTR)p);
	ct_guard((STRPTR)"strlen_no_end", (STRPTR)"strlen of 8 bytes without a NUL",
		(STRPTR)"strlen must not run into the next block", 1L, n == 0L);
	ct_install_panic_hook();
	n = strnlen((STRPTR)p, 8L);
	i = sprintf((STRPTR)out, (STRPTR)"%.8s", p);
	ct_guard((STRPTR)"strnlen_no_end", (STRPTR)"strnlen(p, 8), sprintf \"%.8s\"",
		(STRPTR)"with a limit the string needs no NUL", 0L,
		n == 8L && i == 8L && out[7] == 'u' && out[8] == '\0');
	ct_install_panic_hook();
	n = sprintf((STRPTR)out, (STRPTR)"%s", p);
	ct_guard((STRPTR)"sprintf_no_end", (STRPTR)"sprintf \"%s\" without a NUL",
		(STRPTR)"without a limit it is an error", 1L, n == -1L);

	/* memchr() may be given more than there is, if it finds something. */
	p[5] = 'v';
	ct_install_panic_hook();
	res = memchr((APTR)p, (ULONG)'v', 1000L);
	ct_guard((STRPTR)"memchr_found", (STRPTR)"memchr(malloc(8), c, 1000), c is there",
		(STRPTR)"memchr must find it", 0L, res == (APTR)(p + 5));
	ct_install_panic_hook();
	res = memchr((APTR)p, (ULONG)'w', 1000L);
	ct_guard((STRPTR)"memchr_missing", (STRPTR)"memchr(malloc(8), c, 1000), c is not there",
		(STRPTR)"memchr must report the end of the block",
		1L, res == (APTR)NULL);

	fp = tmpfile();
	if (fp != (APTR)NULL)
	{
		(void)fputs((STRPTR)"abcdefghijkl\nmnopqrstuvwx\n", fp);
		(void)fseek(fp, 0L, 0L);
		ct_install_panic_hook();
		s = (char *)fgets((STRPTR)p, 80L, fp);
		ct_guard((STRPTR)"fgets_room", (STRPTR)"fgets(malloc(8), 80, fp)",
			(STRPTR)"fgets must refuse a size larger than the block",
			1L, s == (char *)NULL);
		ct_install_panic_hook();
		n = (LONG)fread((APTR)p, 1UL, 9UL, fp);
		ct_guard((STRPTR)"fread_room", (STRPTR)"fread(malloc(8), 1, 9, fp)",
			(STRPTR)"fread must refuse a size larger than the block",
			1L, n == 0L);
		ct_install_panic_hook();
		n = fscanf(fp, (STRPTR)"%s", p);
		ct_guard((STRPTR)"fscanf_room", (STRPTR)"fscanf(fp, \"%s\", malloc(8))",
			(STRPTR)"%s must stop, and the next character stays unread",
			1L, n == -1L && p[6] == 'g' && p[7] == '\0'
			&& getc(fp) == (LONG)'h');
		(void)fclose(fp);
	}

	fd = open((STRPTR)"T:ccpanic_guard", (ULONG)(O_RDWR | O_CREAT | O_TRUNC), 0UL);
	if (fd >= 0L)
	{
		ct_install_panic_hook();
		n = write(fd, (APTR)p, 9L);
		ct_guard((STRPTR)"write_room", (STRPTR)"write(fd, malloc(8), 9)",
			(STRPTR)"write must refuse to read past the block",
			1L, n == -1L);
		(void)close(fd);
	}
	(void)remove((STRPTR)"T:ccpanic_guard");

	/* None of all this may have damaged the block itself. */
	ct_install_panic_hook();
	free((APTR)p);
	ct_guard((STRPTR)"room_intact", (STRPTR)"free of the block",
		(STRPTR)"the refused calls must not have written past the end",
		0L, 1L);

	ct_install_panic_hook();
	n = strlen((STRPTR)p);
	ct_guard((STRPTR)"strlen_freed", (STRPTR)"strlen(p) after free(p)",
		(STRPTR)"a freed block must be refused", 1L, n == 0L);
	q = ct_block(8UL, 'q');
	ct_install_panic_hook();
	(void)memcpy((APTR)q, (APTR)p, 8L);
	ct_guard((STRPTR)"memcpy_freed", (STRPTR)"memcpy(q, p, 8) after free(p)",
		(STRPTR)"a freed block must be refused as a source",
		1L, q != (char *)NULL && q[0] == 'q');
	free((APTR)q);
}

/* What an overflow leaves behind: the end of the stack is overwritten. */
static void
ct_guard_stack(void)
{
	struct Task *task;
	ULONG *low;
	LONG hits;

	task = FindTask((STRPTR)NULL);
	low = (ULONG *)(((ULONG)task->tc_SPLower + 3UL) & ~3UL);
	if (low == (ULONG *)NULL)
		return;
	ct_install_panic_hook();
	/* StackSwap() leaves this in the lowest longword; no overflow. */
	low[0] = 0xBAD1BAD3UL;
	(void)fflush((APTR)NULL);
	ct_guard((STRPTR)"stack_swapped",
		(STRPTR)"what StackSwap() writes at the end of the stack",
		(STRPTR)"no overflow must be reported",
		0L, ct_panic_hits == 0L);
	ct_install_panic_hook();
	low[1] = 0UL;
	(void)fflush((APTR)NULL);
	hits = ct_panic_hits;
	(void)fflush((APTR)NULL);
	ct_guard((STRPTR)"stack_overflow",
		(STRPTR)"overwrite the end of the stack; fflush(NULL) twice",
		(STRPTR)"the overflow must be reported, and only once",
		1L, hits == 1L);
}

void
ct_suite_panic_guard(void)
{
	ct_suite_begin(CT_G, (STRPTR)"heap guards / freed blocks / stack");
	ct_guard_blocks();
	ct_guard_room();
	ct_guard_stack();
}

/*
 * The last test, because it leaves the heap damaged: the end of the program
 * must free everything without looking at the blocks.  If that goes wrong
 * the machine crashes after the summary.
 */
void
ct_suite_panic_damage(void)
{
	char *p;
	char *q;
	char *r;
	LONG i;

	p = ct_block(40UL, 'p');
	q = ct_block(40UL, 'q');
	r = ct_block(40UL, 'r');
	if (p == (char *)NULL || q == (char *)NULL || r == (char *)NULL)
		return;
	/* The whole header of q, see cc_MemBlk. */
	for (i = 1L; i <= 6L * (LONG)sizeof(ULONG); i++)
		q[-i] = 0x55;
	ct_install_panic_hook();
	free((APTR)q);
	free((APTR)p);
	ct_guard((STRPTR)"damaged_header",
		(STRPTR)"overwrite the header of q; free(q); free(its neighbour)",
		(STRPTR)"both must be refused: nothing may be unlinked there",
		2L, 1L);
}

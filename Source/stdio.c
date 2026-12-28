/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 amigazen project
 */

/*
 * stdio.c - buffered FILE stream I/O for cclib.library
 *
 * Every LVO that takes a FILE* polls Ctrl-C first, then holds the stream
 * between cc_file_enter() and cc_file_leave().  The *_fp functions work on
 * an entered stream: they never poll Ctrl-C and never panic, because either
 * could end the task with the stream still locked.
 */

#include <exec/types.h>
#include <exec/memory.h>
#include <dos/dos.h>
#include <dos/dosextens.h>

#include <proto/exec.h>
#include <proto/dos.h>

#include "private/cc_internal.h"
#include "cclib_funcs.h"

#define CC_HASBUF   1L
#define CC_NOBUFMEM 2L

/* Parse fopen-style mode string into CC_O_* flags */
static ULONG cc_parse_fopen_mode(STRPTR mode)
{
	ULONG flags;
	char *p;
	LONG plus;

	flags = 0;
	plus = 0;
	if (mode == NULL)
		return flags;

	p = mode;
	while (*p)
	{
		if (*p == '+')
			plus = 1;
		p++;
	}

	switch (mode[0])
	{
	case 'r':
		flags = plus ? (ULONG)CC_O_RDWR : (ULONG)CC_O_RDONLY;
		break;
	case 'w':
		flags = (ULONG)(CC_O_CREAT | CC_O_TRUNC);
		flags |= plus ? (ULONG)CC_O_RDWR : (ULONG)CC_O_WRONLY;
		break;
	case 'a':
		flags = (ULONG)(CC_O_CREAT | CC_O_APPEND);
		flags |= plus ? (ULONG)CC_O_RDWR : (ULONG)CC_O_WRONLY;
		break;
	default:
		flags = (ULONG)CC_O_RDONLY;
		break;
	}
	return flags;
}

cc_FILE *
cc_file_new(cc_task_UserData *root)
{
	cc_FILE *fp;

	/* add_head clears the block. */
	fp = (cc_FILE *)add_head((APTR)&root->StreamFiles, (LONG)sizeof(cc_FILE));
	if (fp == (cc_FILE *)NULL)
	{
		cc_set_errno(CC_ENOMEM);
		return fp;
	}
	fp->_unit = -1L;
	InitSemaphore(&fp->lock);
	fp->magic = CC_FP_MAGIC;
	return fp;
}

cc_FILE *
cc_std_stream(cc_task_UserData *ud, LONG which)
{
	cc_FILE **pp;

	if (ud == (cc_task_UserData *)NULL)
		return (cc_FILE *)NULL;
	if (which == CC_STD_IN)
		pp = ud->root->stdin_p;
	else if (which == CC_STD_OUT)
		pp = ud->root->stdout_p;
	else
		pp = ud->root->stderr_p;
	return pp != (cc_FILE **)NULL ? *pp : (cc_FILE *)NULL;
}

/* Use the single-byte buffer inside the FILE. */
static void cc_unbuffered_fp(cc_FILE *fp)
{
	fp->_buff = &fp->_bytbuf;
	fp->_bp = &fp->_bytbuf;
	fp->_bend = &fp->_bytbuf;
	fp->_buflen = 1;
	fp->_flags &= ~CC_ALLBUF;
}

static void cc_getbuff_fp(cc_FILE *fp)
{
	char *buf;

	if (fp->_buff != NULL)
		return;
	buf = (char *)AllocMem(CC_STDIO_BUFSIZE, MEMF_CLEAR);
	if (buf == NULL)
	{
		cc_unbuffered_fp(fp);
		return;
	}
	fp->_buff = buf;
	fp->_bp = buf;
	fp->_bend = buf;
	fp->_buflen = (short)CC_STDIO_BUFSIZE;
	fp->_flags |= CC_ALLBUF;
}

/* Release a library-owned buffer. */
static void cc_freebuff_fp(cc_FILE *fp)
{
	if ((fp->_flags & CC_ALLBUF) && fp->_buff != NULL
	    && fp->_buff != &fp->_bytbuf)
		FreeMem(fp->_buff, (ULONG)fp->_buflen);
	fp->_flags &= ~CC_ALLBUF;
	fp->_buff = NULL;
	fp->_bp = NULL;
	fp->_bend = NULL;
	fp->_buflen = 0;
}

/* Clean input stream: seek back over unread lookahead. */
static void cc_drop_ahead_fp(cc_task_UserData *ud, cc_FILE *fp)
{
	LONG len;

	if (fp->_buff != NULL && fp->_bp < fp->_bend)
	{
		len = (LONG)(fp->_bend - fp->_bp);
		(void)cc_seek_fd(ud, fp->_unit, -len, (ULONG)CC_SEEK_CUR, (STRPTR)NULL);
		fp->_bp = fp->_buff;
		fp->_bend = fp->_buff;
	}
}

/* Dirty: write pending bytes.  Clean input: undo read-ahead. */
static LONG cc_fflush_fp(cc_task_UserData *ud, cc_FILE *fp)
{
	LONG n;
	LONG len;

	if (!(fp->_flags & CC_DIRTY))
	{
		cc_drop_ahead_fp(ud, fp);
		return 0L;
	}

	if (fp->_buff == NULL || fp->_bp <= fp->_buff)
	{
		fp->_flags &= ~CC_DIRTY;
		return 0L;
	}

	len = (LONG)(fp->_bp - fp->_buff);
	n = cc_write_fd(ud, fp->_unit, (APTR)fp->_buff, len, (STRPTR)NULL);
	fp->_bp = fp->_buff;
	fp->_bend = fp->_buff;
	fp->_flags &= ~CC_DIRTY;

	if (n != len)
	{
		fp->_flags |= CC_IOERR;
		return (LONG)CC_EOF;
	}
	return 0L;
}

LONG
cc_flush_all(cc_task_UserData *ud, LONG try)
{
	cc_task_UserData *root;
	cc_node *n;
	cc_FILE *fp;
	UWORD pass;
	LONG rc;
	LONG got;

	root = ud->root;
	rc = 0L;

	cc_lock(ud);
	root->sweep++;
	if (root->sweep == 0)
		root->sweep = 1; /* 0 marks a stream no pass has seen */
	pass = root->sweep;
	cc_unlock(ud);

	/*
	 * Writing can take long, so the session lock is not held meanwhile
	 * and the list may change.  Start over from the head each time and
	 * skip what this pass has already visited.
	 */
	for (;;)
	{
		cc_lock(ud);
		fp = (cc_FILE *)NULL;
		n = root->StreamFiles.first;
		while (n != (cc_node *)NULL)
		{
			fp = (cc_FILE *)(n + 1);
			if (fp->sweep != pass && (fp->_flags & CC_DIRTY) != 0)
				break;
			n = n->next;
		}
		if (n != (cc_node *)NULL)
		{
			fp->sweep = pass;
			fp->pins++;
		}
		cc_unlock(ud);
		if (n == (cc_node *)NULL)
			break;

		got = 1L;
		if (root->threaded)
		{
			if (try)
				got = (LONG)AttemptSemaphore(&fp->lock);
			else
				ObtainSemaphore(&fp->lock);
		}
		if (got)
		{
			if (fp->magic == CC_FP_MAGIC
			    && cc_fflush_fp(ud, fp) == (LONG)CC_EOF)
				rc = (LONG)CC_EOF;
			if (root->threaded)
				ReleaseSemaphore(&fp->lock);
		}
		cc_lock(ud);
		fp->pins--;
		cc_unlock(ud);
	}
	return rc;
}

static LONG cc_buf_has_nl(char *p, LONG n)
{
	LONG i;

	i = 0L;
	while (i < n)
	{
		if (p[i] == '\n')
			return 1L;
		i++;
	}
	return 0L;
}

/* Prepare an entered stream for output: lazy buffer + undo read-ahead. */
static void cc_prepare_write(cc_task_UserData *ud, cc_FILE *fp)
{
	if (fp->_buff == NULL)
		cc_getbuff_fp(fp);
	if (!(fp->_flags & CC_DIRTY))
		cc_drop_ahead_fp(ud, fp);
}

/* Bulk write into an entered FILE*.  Returns bytes stored (may be short). */
static ULONG cc_fwrite_bytes(cc_task_UserData *ud, cc_FILE *fp, UBYTE *src, ULONG total)
{
	ULONG done;
	ULONG remaining;
	LONG space;
	LONG chunk;
	LONG n;
	LONG tty;

	done = 0UL;
	tty = -1L;
	cc_prepare_write(ud, fp);

	while (done < total)
	{
		space = (LONG)((fp->_buff + fp->_buflen) - fp->_bp);
		if (space <= 0L)
		{
			if (cc_fflush_fp(ud, fp) == (LONG)CC_EOF)
				return done;
			space = (LONG)fp->_buflen;
		}

		remaining = total - done;
		if (fp->_bp == fp->_buff && remaining >= (ULONG)fp->_buflen)
		{
			n = cc_write_fd(ud, fp->_unit, (APTR)(src + done),
				(LONG)remaining, (STRPTR)NULL);
			if (n <= 0L)
			{
				fp->_flags |= CC_IOERR;
				return done;
			}
			done += (ULONG)n;
			fp->_flags &= ~CC_EOFBIT;
			if ((ULONG)n < remaining)
			{
				fp->_flags |= CC_IOERR;
				return done;
			}
			continue;
		}

		chunk = space;
		if ((ULONG)chunk > remaining)
			chunk = (LONG)remaining;
		CopyMem((APTR)(src + done), (APTR)fp->_bp, (ULONG)chunk);
		fp->_bp += chunk;
		done += (ULONG)chunk;
		fp->_flags |= CC_DIRTY;
		fp->_flags &= ~CC_EOFBIT;

		if (fp->_buflen <= 1)
		{
			if (cc_fflush_fp(ud, fp) == (LONG)CC_EOF)
				return done;
			continue;
		}

		if (cc_buf_has_nl((char *)(src + done - (ULONG)chunk), chunk))
		{
			if (tty < 0L)
				tty = cc_isatty_fd(ud, fp->_unit, (STRPTR)NULL);
			if (tty)
			{
				if (cc_fflush_fp(ud, fp) == (LONG)CC_EOF)
					return done;
			}
		}
	}
	return done;
}

/*
 * Refill an empty read buffer.  Returns the byte count, or 0 after marking
 * end of file or error.
 */
static LONG cc_fill_fp(cc_task_UserData *ud, cc_FILE *fp)
{
	LONG n;

	n = cc_read_fd(ud, fp->_unit, (APTR)fp->_buff, (LONG)fp->_buflen, (STRPTR)NULL);
	fp->_bp = fp->_buff;
	fp->_bend = fp->_buff;
	if (n <= 0L)
	{
		fp->_flags |= CC_EOFBIT;
		if (n < 0L)
			fp->_flags |= CC_IOERR;
		return 0L;
	}
	fp->_bend += n;
	return n;
}

/* Bulk read from an entered FILE*.  Returns bytes stored (may be short). */
static ULONG cc_fread_bytes(cc_task_UserData *ud, cc_FILE *fp, UBYTE *dst,
	ULONG total)
{
	ULONG got;
	ULONG remaining;
	LONG avail;
	LONG chunk;
	LONG n;

	got = 0UL;
	if (fp->_flags & CC_EOFBIT)
		return 0UL;

	if (fp->_flags & CC_DIRTY)
	{
		if (cc_fflush_fp(ud, fp) == (LONG)CC_EOF)
			return 0UL;
	}

	if (fp->_buff == NULL)
		cc_getbuff_fp(fp);

	while (got < total)
	{
		avail = (LONG)(fp->_bend - fp->_bp);
		if (avail > 0L)
		{
			chunk = avail;
			if ((ULONG)chunk > total - got)
				chunk = (LONG)(total - got);
			CopyMem((APTR)fp->_bp, (APTR)(dst + got), (ULONG)chunk);
			fp->_bp += chunk;
			got += (ULONG)chunk;
			continue;
		}

		remaining = total - got;
		if (remaining >= (ULONG)fp->_buflen)
		{
			n = cc_read_fd(ud, fp->_unit, (APTR)(dst + got),
				(LONG)remaining, (STRPTR)NULL);
			if (n <= 0L)
			{
				fp->_flags |= CC_EOFBIT;
				if (n < 0L)
					fp->_flags |= CC_IOERR;
				break;
			}
			got += (ULONG)n;
			continue;
		}

		if (cc_fill_fp(ud, fp) == 0L)
			break;
	}
	return got;
}

void __ASM__ __SAVE_DS__ getbuff(
	__REG__(a0, APTR stream))
{
	cc_task_UserData *ud;
	cc_FILE *fp;

	cc_check_break();
	ud = cc_get_ud();
	fp = cc_file_enter((STRPTR)"getbuff", ud, stream);
	if (fp == (cc_FILE *)NULL)
		return;
	cc_getbuff_fp(fp);
	cc_file_leave(ud, fp);
}

/* setvbuf on an entered stream; size is already within CC_VBUF_MAX. */
static LONG cc_setvbuf_fp(cc_task_UserData *ud, cc_FILE *fp, STRPTR buf,
	LONG mode, ULONG size)
{
	char *nb;

	/* Already has a real buffer, ours or the program's. */
	if (fp->_buff != NULL && fp->_buff != &fp->_bytbuf)
		return CC_HASBUF;

	(void)cc_fflush_fp(ud, fp);

	if (mode == CC_IONBF || size == 0UL)
	{
		cc_unbuffered_fp(fp);
		return 0L;
	}

	nb = (char *)buf;
	if (nb == NULL)
	{
		nb = (char *)AllocMem(size, MEMF_CLEAR);
		if (nb == NULL)
			return CC_NOBUFMEM;
		fp->_flags |= CC_ALLBUF;
	}
	else
		fp->_flags &= ~CC_ALLBUF;

	fp->_buff = nb;
	fp->_bp = nb;
	fp->_bend = nb;
	fp->_buflen = (short)size;
	return 0L;
}

LONG __ASM__ __SAVE_DS__ setvbuf(
	__REG__(a0, APTR stream),
	__REG__(a1, STRPTR buf),
	__REG__(d0, LONG mode),
	__REG__(d1, ULONG size))
{
	cc_task_UserData *ud;
	cc_FILE *fp;
	LONG rc;

	cc_check_break();
	/* Larger is allowed and works; only CC_VBUF_MAX of it is used. */
	if (size > CC_VBUF_MAX)
		size = CC_VBUF_MAX;
	if (buf != (STRPTR)NULL && mode != CC_IONBF
	    && !cc_buf_arg((STRPTR)"setvbuf", (APTR)buf, size))
		return -1L;
	ud = cc_get_ud();
	fp = cc_file_enter((STRPTR)"setvbuf", ud, stream);
	if (fp == (cc_FILE *)NULL)
		return -1L;
	rc = cc_setvbuf_fp(ud, fp, buf, mode, size);
	cc_file_leave(ud, fp);
	return rc;
}

LONG __ASM__ __SAVE_DS__ fflush(
	__REG__(a0, APTR stream))
{
	cc_task_UserData *ud;
	cc_FILE *fp;
	LONG rc;

	cc_check_break();
	ud = cc_get_ud();
	if (stream == (APTR)NULL)
	{
		/* ISO: flush every stream whose last operation was output. */
		if (ud == (cc_task_UserData *)NULL)
			return 0L;
		rc = cc_flush_all(ud, 0L);
		if (ud->late_panic)
		{
			ud->late_panic = 0;
			cc_panic((STRPTR)"fflush", (APTR)NULL,
				(STRPTR)"the descriptor of a stream was closed");
		}
		return rc;
	}

	fp = cc_file_enter((STRPTR)"fflush", ud, stream);
	if (fp == (cc_FILE *)NULL)
		return (LONG)CC_EOF;
	rc = cc_fflush_fp(ud, fp);
	cc_file_leave(ud, fp);
	return rc;
}

APTR __ASM__ __SAVE_DS__ fdopen(
	__REG__(d0, LONG fd),
	__REG__(a0, STRPTR mode))
{
	cc_task_UserData *ud;
	cc_FILE *fp;
	cc_FileDesc *desc;

	(void)mode;
	cc_check_break();

	ud = cc_get_ud();
	desc = cc_fd_enter(ud, fd, (STRPTR)"fdopen");
	if (desc == (cc_FileDesc *)NULL)
		return (APTR)NULL;

	cc_lock(ud);
	fp = cc_file_new(ud->root);
	if (fp != (cc_FILE *)NULL)
		fp->_unit = fd;
	cc_unlock(ud);
	cc_fd_leave(ud, desc);
	return (APTR)fp;
}

APTR __ASM__ __SAVE_DS__ fopen(
	__REG__(a0, STRPTR name),
	__REG__(a1, STRPTR mode))
{
	cc_task_UserData *ud;
	cc_FILE *fp;
	LONG fd;

	cc_check_break();
	ud = cc_get_ud();
	if (ud == (cc_task_UserData *)NULL || name == NULL || mode == NULL)
	{
		cc_set_errno(CC_EINVAL);
		return NULL;
	}

	fd = cc_open_fd(ud, name, cc_parse_fopen_mode(mode), -1L);
	if (fd == -1L)
		return NULL;

	cc_lock(ud);
	fp = cc_file_new(ud->root);
	if (fp != (cc_FILE *)NULL)
		fp->_unit = fd;
	cc_unlock(ud);
	if (fp == (cc_FILE *)NULL)
	{
		(void)cc_close_fd(ud, fd, (STRPTR)NULL);
		cc_set_errno(CC_ENOMEM);
	}
	return (APTR)fp;
}

/* Flush, close the descriptor and free buffer and temporary file. */
static LONG cc_detach_fp(cc_task_UserData *ud, cc_FILE *fp)
{
	LONG rc;

	rc = cc_fflush_fp(ud, fp);
	/* -1: a freopen() failed and there is nothing to close. */
	if (fp->_unit != -1L && cc_close_fd(ud, fp->_unit, (STRPTR)NULL) != 0L)
		rc = -1L;
	fp->_unit = -1L;
	cc_freebuff_fp(fp);
	if (fp->_tmpname != NULL)
	{
		if (fp->_flags & CC_TEMP)
			DeleteFile(fp->_tmpname);
		FreeMem(fp->_tmpname, 32UL);
		fp->_tmpname = NULL;
	}
	fp->_flags = 0;
	return rc;
}

/* fclose() of an entered stream.  The caller still has to leave it. */
static LONG cc_fclose_fp(cc_task_UserData *ud, cc_FILE *fp)
{
	cc_task_UserData *root;
	cc_node *node;
	ULONG *hp;
	LONG rc;

	root = ud->root;
	rc = cc_detach_fp(ud, fp);

	cc_lock(ud);
	/* Drop CRT globals so fclose(stderr) leaves a NULL, not a stale ptr. */
	if (root->stdin_p != (cc_FILE **)NULL && *root->stdin_p == fp)
		*root->stdin_p = (cc_FILE *)NULL;
	if (root->stdout_p != (cc_FILE **)NULL && *root->stdout_p == fp)
		*root->stdout_p = (cc_FILE *)NULL;
	if (root->stderr_p != (cc_FILE **)NULL && *root->stderr_p == fp)
		*root->stderr_p = (cc_FILE *)NULL;

	fp->magic = CC_FP_POISON;
	node = ((cc_node *)fp) - 1;
	(void)r_node((APTR)&root->StreamFiles, (APTR)node, (APTR)NULL);
	hp = ((ULONG *)node) - 1;
	cc_quarantine(root, (APTR)hp, *hp, &fp->pins);
	cc_unlock(ud);
	return rc;
}

void
cc_close_all(cc_task_UserData *ud)
{
	cc_task_UserData *root;
	cc_node *n;
	cc_FILE *fp;
	cc_FdSlot *slot;
	LONG i;
	LONG fd;

	root = ud->root;
	for (;;)
	{
		cc_lock(ud);
		fp = (cc_FILE *)NULL;
		n = root->StreamFiles.first;
		if (n != (cc_node *)NULL)
		{
			fp = (cc_FILE *)(n + 1);
			fp->pins++;
		}
		cc_unlock(ud);
		if (fp == (cc_FILE *)NULL)
			break;
		if (root->threaded)
			ObtainSemaphore(&fp->lock);
		if (fp->magic == CC_FP_MAGIC)
			(void)cc_fclose_fp(ud, fp);
		/* A stream whose descriptor was closed first is no news now. */
		ud->late_panic = 0;
		cc_file_leave(ud, fp);
	}

	for (i = 0L; i < CC_MAX_OPEN_FILES; i++)
	{
		cc_lock(ud);
		slot = &root->tab->slot[i];
		fd = -1L;
		if (slot->desc != (cc_FileDesc *)NULL)
			fd = (LONG)((slot->gen << 8) | (ULONG)i);
		cc_unlock(ud);
		if (fd != -1L)
			(void)cc_close_fd(ud, fd, (STRPTR)NULL);
	}
	ud->late_panic = 0;
}

APTR __ASM__ __SAVE_DS__ freopen(
	__REG__(a0, STRPTR name),
	__REG__(a1, STRPTR mode),
	__REG__(a2, APTR stream))
{
	cc_task_UserData *ud;
	cc_FILE *fp;
	APTR res;
	LONG want;
	LONG i;

	cc_check_break();
	if (name == NULL || mode == NULL)
	{
		cc_set_errno(CC_EINVAL);
		return NULL;
	}
	ud = cc_get_ud();
	fp = cc_file_enter((STRPTR)"freopen", ud, stream);
	if (fp == (cc_FILE *)NULL)
		return NULL;

	/* freopen(..., stdout) must leave the new file on descriptor 1. */
	want = -1L;
	for (i = 0L; i < CC_FD_FIRST_FREE; i++)
	{
		if (cc_std_stream(ud, i) == fp)
			want = i;
	}

	(void)cc_detach_fp(ud, fp);
	res = (APTR)NULL;
	fp->_unit = cc_open_fd(ud, name, cc_parse_fopen_mode(mode), want);
	if (fp->_unit != -1L)
		res = (APTR)fp;
	cc_file_leave(ud, fp);
	return res;
}

LONG __ASM__ __SAVE_DS__ fclose(
	__REG__(a0, APTR stream))
{
	cc_task_UserData *ud;
	cc_FILE *fp;
	LONG rc;

	cc_check_break();
	ud = cc_get_ud();
	fp = cc_file_enter((STRPTR)"fclose", ud, stream);
	if (fp == (cc_FILE *)NULL)
		return -1L;
	rc = cc_fclose_fp(ud, fp);
	cc_file_leave(ud, fp);
	return rc;
}

LONG
cc_getc_fp(cc_task_UserData *ud, cc_FILE *fp)
{
	UBYTE ch;

	if (fp->_flags & CC_EOFBIT)
		return (LONG)CC_EOF;

	if (fp->_flags & CC_DIRTY)
	{
		if (cc_fflush_fp(ud, fp) == (LONG)CC_EOF)
			return (LONG)CC_EOF;
	}

	if (fp->_buff == NULL)
		cc_getbuff_fp(fp);

	if (fp->_bp >= fp->_bend && cc_fill_fp(ud, fp) == 0L)
		return (LONG)CC_EOF;
	ch = (UBYTE)*fp->_bp;
	fp->_bp++;
	return (LONG)ch;
}

LONG
cc_putc_fp(cc_task_UserData *ud, cc_FILE *fp, LONG c)
{
	cc_prepare_write(ud, fp);

	if (fp->_bp >= fp->_buff + fp->_buflen)
	{
		if (cc_fflush_fp(ud, fp) == (LONG)CC_EOF)
			return (LONG)CC_EOF;
	}

	*fp->_bp = (char)c;
	fp->_bp++;
	fp->_flags |= CC_DIRTY;
	fp->_flags &= ~CC_EOFBIT;

	/* Unbuffered: flush every character.  Interactive: every line. */
	if (fp->_buflen <= 1
	    || ((char)c == '\n' && cc_isatty_fd(ud, fp->_unit, (STRPTR)NULL)))
	{
		if (cc_fflush_fp(ud, fp) == (LONG)CC_EOF)
			return (LONG)CC_EOF;
	}

	return c & 0xFFL;
}

LONG __ASM__ __SAVE_DS__ getc(
	__REG__(a0, APTR stream))
{
	cc_task_UserData *ud;
	cc_FILE *fp;
	LONG c;

	cc_check_break();
	ud = cc_get_ud();
	fp = cc_file_enter((STRPTR)"getc", ud, stream);
	if (fp == (cc_FILE *)NULL)
		return (LONG)CC_EOF;
	c = cc_getc_fp(ud, fp);
	cc_file_leave(ud, fp);
	return c;
}

LONG __ASM__ __SAVE_DS__ putc(
	__REG__(d0, LONG c),
	__REG__(a0, APTR stream))
{
	cc_task_UserData *ud;
	cc_FILE *fp;

	cc_check_break();
	ud = cc_get_ud();
	fp = cc_file_enter((STRPTR)"putc", ud, stream);
	if (fp == (cc_FILE *)NULL)
		return (LONG)CC_EOF;
	c = cc_putc_fp(ud, fp, c);
	cc_file_leave(ud, fp);
	return c;
}

LONG __ASM__ __SAVE_DS__ aputc(
	__REG__(d0, LONG c),
	__REG__(a0, APTR stream))
{
	/* Lattice name; same as putc. */
	return putc(c, stream);
}

LONG __ASM__ __SAVE_DS__ agetc(
	__REG__(a0, APTR stream))
{
	/* Lattice name; same as getc. */
	return getc(stream);
}

LONG __ASM__ __SAVE_DS__ getchar(void)
{
	cc_FILE *fp;

	fp = cc_std_stream(cc_get_ud(), CC_STD_IN);
	if (fp == (cc_FILE *)NULL)
		return (LONG)CC_EOF;
	return getc((APTR)fp);
}

/*
 * Push c back on an entered stream; EOF if there is no room.  Also used by
 * fscanf for the character that ended its last field.
 *
 * Prefer backing up one byte in the existing read buffer.  After fseek the
 * buffer is empty (_bp == _bend == _buff); plant the pushback as a one-byte
 * lookahead so getc returns it next.
 */
LONG
cc_ungetc_fp(cc_FILE *fp, LONG c)
{
	if (fp->_buff == NULL)
		cc_getbuff_fp(fp);

	if (fp->_bp > fp->_buff)
	{
		fp->_bp--;
		*fp->_bp = (char)c;
	}
	else if (fp->_bp == fp->_bend)
	{
		*fp->_buff = (char)c;
		fp->_bp = fp->_buff;
		fp->_bend = fp->_buff + 1;
	}
	else
	{
		/* No room before the start of a non-empty buffer */
		return (LONG)CC_EOF;
	}
	fp->_flags &= ~CC_EOFBIT;
	return c & 0xFFL;
}

LONG __ASM__ __SAVE_DS__ ungetc(
	__REG__(d0, LONG c),
	__REG__(a0, APTR stream))
{
	cc_task_UserData *ud;
	cc_FILE *fp;
	LONG rc;

	if (c == (LONG)CC_EOF)
		return (LONG)CC_EOF;

	cc_check_break();
	ud = cc_get_ud();
	fp = cc_file_enter((STRPTR)"ungetc", ud, stream);
	if (fp == (cc_FILE *)NULL)
		return (LONG)CC_EOF;

	rc = cc_ungetc_fp(fp, c);
	cc_file_leave(ud, fp);
	return rc;
}

LONG __ASM__ __SAVE_DS__ putw(
	__REG__(d0, ULONG w),
	__REG__(a0, APTR stream))
{
	cc_task_UserData *ud;
	cc_FILE *fp;
	LONG rc;

	cc_check_break();
	ud = cc_get_ud();
	fp = cc_file_enter((STRPTR)"putw", ud, stream);
	if (fp == (cc_FILE *)NULL)
		return (LONG)CC_EOF;
	rc = (LONG)(w & 0xFFFFUL);
	if (cc_putc_fp(ud, fp, rc >> 8) == (LONG)CC_EOF
	    || cc_putc_fp(ud, fp, rc & 0xFFL) == (LONG)CC_EOF)
		rc = (LONG)CC_EOF;
	cc_file_leave(ud, fp);
	return rc;
}

LONG __ASM__ __SAVE_DS__ getw(
	__REG__(a0, APTR stream))
{
	cc_task_UserData *ud;
	cc_FILE *fp;
	LONG hi;
	LONG lo;

	cc_check_break();
	ud = cc_get_ud();
	fp = cc_file_enter((STRPTR)"getw", ud, stream);
	if (fp == (cc_FILE *)NULL)
		return (LONG)CC_EOF;
	lo = (LONG)CC_EOF;
	hi = cc_getc_fp(ud, fp);
	if (hi != (LONG)CC_EOF)
		lo = cc_getc_fp(ud, fp);
	cc_file_leave(ud, fp);
	if (lo == (LONG)CC_EOF)
		return (LONG)CC_EOF;
	return (hi << 8) | lo;
}

LONG __ASM__ __SAVE_DS__ puts(
	__REG__(a0, STRPTR s))
{
	cc_task_UserData *ud;
	cc_FILE *fp;
	LONG n;
	LONG rc;

	cc_check_break();
	ud = cc_get_ud();
	fp = cc_std_stream(ud, CC_STD_OUT);
	if (fp == (cc_FILE *)NULL)
		return (LONG)CC_EOF;
	n = cc_str_len((STRPTR)"puts", s);
	if (n < 0L)
		return (LONG)CC_EOF;
	fp = cc_file_enter((STRPTR)"puts", ud, (APTR)fp);
	if (fp == (cc_FILE *)NULL)
		return (LONG)CC_EOF;

	rc = 1L;
	if (cc_fwrite_bytes(ud, fp, (UBYTE *)s, (ULONG)n) != (ULONG)n
	    || cc_putc_fp(ud, fp, (LONG)'\n') == (LONG)CC_EOF)
		rc = (LONG)CC_EOF;
	cc_file_leave(ud, fp);
	return rc;
}

LONG __ASM__ __SAVE_DS__ puterr(
	__REG__(d0, LONG c))
{
	cc_FILE *fp;

	fp = cc_std_stream(cc_get_ud(), CC_STD_ERR);
	if (fp == (cc_FILE *)NULL)
		return (LONG)CC_EOF;
	return putc(c, (APTR)fp);
}

ULONG __ASM__ __SAVE_DS__ fwrite(
	__REG__(a0, APTR ptr),
	__REG__(d0, ULONG size),
	__REG__(d1, ULONG nitems),
	__REG__(a1, APTR stream))
{
	cc_task_UserData *ud;
	cc_FILE *fp;
	ULONG total;
	ULONG wrote;
	cc_check_break();

	if (size == 0UL || nitems == 0UL)
		return 0UL;
	if (ptr == (APTR)NULL || stream == (APTR)NULL)
	{
		cc_set_errno(CC_EINVAL);
		return 0UL;
	}
	total = size * nitems;
	if (size != 0UL && total / size != nitems)
	{
		cc_set_errno(CC_EINVAL);
		return 0UL;
	}
	if (!cc_buf_mapped((STRPTR)"fwrite", ptr, total))
		return 0UL;
	ud = cc_get_ud();
	fp = cc_file_enter((STRPTR)"fwrite", ud, stream);
	if (fp == (cc_FILE *)NULL)
		return 0UL;

	wrote = cc_fwrite_bytes(ud, fp, (UBYTE *)ptr, total);
	cc_file_leave(ud, fp);
	return wrote / size;
}

ULONG __ASM__ __SAVE_DS__ fread(
	__REG__(a0, APTR ptr),
	__REG__(d0, ULONG size),
	__REG__(d1, ULONG nitems),
	__REG__(a1, APTR stream))
{
	cc_task_UserData *ud;
	cc_FILE *fp;
	ULONG total;
	ULONG got;
	cc_check_break();

	if (size == 0UL || nitems == 0UL)
		return 0UL;
	if (ptr == (APTR)NULL || stream == (APTR)NULL)
	{
		cc_set_errno(CC_EINVAL);
		return 0UL;
	}
	total = size * nitems;
	if (size != 0UL && total / size != nitems)
	{
		cc_set_errno(CC_EINVAL);
		return 0UL;
	}
	if (!cc_buf_mapped((STRPTR)"fread", ptr, total))
		return 0UL;
	ud = cc_get_ud();
	fp = cc_file_enter((STRPTR)"fread", ud, stream);
	if (fp == (cc_FILE *)NULL)
		return 0UL;

	got = cc_fread_bytes(ud, fp, (UBYTE *)ptr, total);
	cc_file_leave(ud, fp);
	return got / size;
}

/* Write a C string to an entered stream. */
static void cc_puts_fp(cc_task_UserData *ud, cc_FILE *fp, STRPTR s)
{
	ULONG n;

	n = 0UL;
	while (s[n] != '\0')
		n++;
	(void)cc_fwrite_bytes(ud, fp, (UBYTE *)s, n);
}

void __ASM__ __SAVE_DS__ perror(
	__REG__(a0, STRPTR s))
{
	cc_task_UserData *ud;
	cc_FILE *fp;
	STRPTR msg;

	cc_check_break();
	ud = cc_get_ud();
	/* First, before any call here can change errno. */
	msg = strerror(cc_get_errno());
	fp = cc_std_stream(ud, CC_STD_ERR);
	if (fp == (cc_FILE *)NULL)
		return;
	if (s != (STRPTR)NULL && !cc_str_arg((STRPTR)"perror", s))
		return;
	fp = cc_file_enter((STRPTR)"perror", ud, (APTR)fp);
	if (fp == (cc_FILE *)NULL)
		return;

	/* One lock for the whole line keeps threads' messages apart. */
	if (s != (STRPTR)NULL && s[0] != '\0')
	{
		cc_puts_fp(ud, fp, s);
		cc_puts_fp(ud, fp, (STRPTR)": ");
	}
	cc_puts_fp(ud, fp, msg);
	(void)cc_putc_fp(ud, fp, (LONG)'\n');
	cc_file_leave(ud, fp);
}

LONG __ASM__ __SAVE_DS__ fseek(
	__REG__(a0, APTR stream),
	__REG__(d0, LONG offset),
	__REG__(d1, LONG whence))
{
	cc_task_UserData *ud;
	cc_FILE *fp;
	LONG pos;

	cc_check_break();
	ud = cc_get_ud();
	fp = cc_file_enter((STRPTR)"fseek", ud, stream);
	if (fp == (cc_FILE *)NULL)
		return -1L;

	pos = -1L;
	if (cc_fflush_fp(ud, fp) != (LONG)CC_EOF)
	{
		fp->_bp = fp->_buff;
		fp->_bend = fp->_buff;
		fp->_flags &= ~(CC_EOFBIT | CC_DIRTY);
		pos = cc_seek_fd(ud, fp->_unit, offset, (ULONG)whence, (STRPTR)NULL);
	}
	cc_file_leave(ud, fp);
	return pos < 0L ? -1L : 0L;
}

LONG __ASM__ __SAVE_DS__ ftell(
	__REG__(a0, APTR stream))
{
	cc_task_UserData *ud;
	cc_FILE *fp;
	LONG pos;

	cc_check_break();
	ud = cc_get_ud();
	fp = cc_file_enter((STRPTR)"ftell", ud, stream);
	if (fp == (cc_FILE *)NULL)
		return -1L;

	pos = cc_seek_fd(ud, fp->_unit, 0L, (ULONG)CC_SEEK_CUR, (STRPTR)NULL);
	if (pos >= 0L)
	{
		if (fp->_flags & CC_DIRTY)
			pos += (LONG)(fp->_bp - fp->_buff);
		else if (fp->_buff != NULL && fp->_bp < fp->_bend)
			pos -= (LONG)(fp->_bend - fp->_bp);
	}
	cc_file_leave(ud, fp);
	return pos < 0L ? -1L : pos;
}

LONG __ASM__ __SAVE_DS__ fgetpos(
	__REG__(a0, APTR stream),
	__REG__(a1, APTR pos))
{
	LONG p;
	cc_check_break();

	if (pos == NULL)
	{
		cc_set_errno(CC_EINVAL);
		return -1L;
	}
	if (!cc_buf_mapped((STRPTR)"fgetpos", pos, sizeof(LONG)))
		return -1L;
	p = ftell(stream);
	if (p < 0L)
		return -1L;
	*(LONG *)pos = p;
	return 0L;
}

LONG __ASM__ __SAVE_DS__ fsetpos(
	__REG__(a0, APTR stream),
	__REG__(a1, APTR pos))
{
	cc_check_break();
	if (pos == NULL)
	{
		cc_set_errno(CC_EINVAL);
		return -1L;
	}
	if (!cc_buf_mapped((STRPTR)"fsetpos", pos, sizeof(LONG)))
		return -1L;
	return fseek(stream, *(LONG *)pos, CC_SEEK_SET);
}

/* fgets on an entered stream; n >= 1. */
static STRPTR cc_fgets_fp(cc_task_UserData *ud, cc_FILE *fp, STRPTR s, LONG n)
{
	STRPTR p;
	LONG left;
	LONG take;
	LONG i;

	if (fp->_flags & CC_DIRTY)
	{
		if (cc_fflush_fp(ud, fp) == (LONG)CC_EOF)
			return (STRPTR)NULL;
	}

	if (fp->_buff == NULL)
		cc_getbuff_fp(fp);

	p = s;
	left = n - 1L;
	while (left > 0L)
	{
		if (fp->_bp >= fp->_bend && cc_fill_fp(ud, fp) == 0L)
		{
			if (p == s)
				return (STRPTR)NULL;
			break;
		}

		take = (LONG)(fp->_bend - fp->_bp);
		if (take > left)
			take = left;
		i = 0L;
		while (i < take)
		{
			if (fp->_bp[i] == '\n')
			{
				take = i + 1L;
				break;
			}
			i++;
		}
		CopyMem((APTR)fp->_bp, (APTR)p, (ULONG)take);
		fp->_bp += take;
		p += take;
		left -= take;
		if (p[-1] == '\n')
			break;
	}
	*p = '\0';
	return s;
}

STRPTR __ASM__ __SAVE_DS__ fgets(
	__REG__(a0, STRPTR s),
	__REG__(d0, LONG n),
	__REG__(a1, APTR stream))
{
	cc_task_UserData *ud;
	cc_FILE *fp;
	STRPTR res;

	cc_check_break();
	if (s == (STRPTR)NULL || stream == (APTR)NULL || n <= 0L)
	{
		cc_set_errno(CC_EINVAL);
		return (STRPTR)NULL;
	}
	if (!cc_buf_mapped((STRPTR)"fgets", (APTR)s, (ULONG)n))
		return (STRPTR)NULL;
	ud = cc_get_ud();
	fp = cc_file_enter((STRPTR)"fgets", ud, stream);
	if (fp == (cc_FILE *)NULL)
		return (STRPTR)NULL;
	res = cc_fgets_fp(ud, fp, s, n);
	cc_file_leave(ud, fp);
	return res;
}

STRPTR __ASM__ __SAVE_DS__ gets(
	__REG__(a0, STRPTR s))
{
	cc_task_UserData *ud;
	cc_FILE *fp;
	STRPTR p;
	LONG c;
	LONG bad;
	ULONG room;

	cc_check_break();
	if (s == (STRPTR)NULL)
	{
		cc_set_errno(CC_EINVAL);
		return (STRPTR)NULL;
	}
	if (!cc_buf_mapped((STRPTR)"gets", (APTR)s, 1UL))
		return (STRPTR)NULL;
	room = cc_block_room((APTR)s);
	ud = cc_get_ud();
	fp = cc_std_stream(ud, CC_STD_IN);
	if (fp == (cc_FILE *)NULL)
		return (STRPTR)NULL;
	fp = cc_file_enter((STRPTR)"gets", ud, (APTR)fp);
	if (fp == (cc_FILE *)NULL)
		return (STRPTR)NULL;

	/*
	 * gets() is not told how large s is.  If it is the start of a heap
	 * block we know; for a buffer elsewhere nothing here can stop a line
	 * that is too long.  All that can be caught then is running off the
	 * end of memory; look once per 4 KB page.
	 */
	bad = 0L;
	p = s;
	for (;;)
	{
		if (p == s || ((ULONG)p & 4095UL) == 0UL)
		{
			if (!cc_addr_readable((APTR)p))
			{
				bad = 1L;
				break;
			}
		}
		c = cc_getc_fp(ud, fp);
		if (c == (LONG)CC_EOF || c == (LONG)'\n')
			break;
		if ((ULONG)(p - s) + 1UL >= room)
		{
			(void)cc_ungetc_fp(fp, c);
			bad = 2L;
			break;
		}
		*p++ = (char)c;
	}
	if (bad != 1L)
		*p = '\0';
	cc_file_leave(ud, fp);

	if (bad)
	{
		cc_set_errno(CC_EINVAL);
		cc_panic((STRPTR)"gets", (APTR)s, (STRPTR)(bad == 2L
			? "the line does not fit into this block"
			: "the buffer runs out of memory"));
		return (STRPTR)NULL;
	}
	if (c == (LONG)CC_EOF && p == s)
		return (STRPTR)NULL;
	return s;
}

LONG __ASM__ __SAVE_DS__ fputs(
	__REG__(a0, STRPTR s),
	__REG__(a1, APTR stream))
{
	cc_task_UserData *ud;
	cc_FILE *fp;
	LONG n;
	ULONG wrote;
	cc_check_break();

	if (s == (STRPTR)NULL || stream == (APTR)NULL)
	{
		cc_set_errno(CC_EINVAL);
		return (LONG)CC_EOF;
	}
	n = cc_str_len((STRPTR)"fputs", s);
	if (n < 0L)
		return (LONG)CC_EOF;
	ud = cc_get_ud();
	fp = cc_file_enter((STRPTR)"fputs", ud, stream);
	if (fp == (cc_FILE *)NULL)
		return (LONG)CC_EOF;

	wrote = cc_fwrite_bytes(ud, fp, (UBYTE *)s, (ULONG)n);
	cc_file_leave(ud, fp);
	if (wrote != (ULONG)n)
		return (LONG)CC_EOF;
	return n > 0UL ? (LONG)n : 1L;
}

/*
 * Find the last run of X's in a template.  Returns its length (0: none) and
 * its start in *first.  Done once per call: filling the run in overwrites
 * the X's, so a later attempt could not find them again.
 */
static LONG cc_find_Xs(STRPTR template, STRPTR *first)
{
	STRPTR p;
	LONG n;

	p = template;
	while (*p)
		p++;
	while (p > template && p[-1] != 'X')
		p--;
	n = 0L;
	while (p > template && p[-1] == 'X')
	{
		p--;
		n++;
	}
	*first = p;
	return n;
}

/* Overwrite the run found by cc_find_Xs() with decimal digits of seed. */
static void cc_fill_Xs(STRPTR first, LONG n, ULONG seed)
{
	while (n > 0L)
	{
		n--;
		first[n] = (char)('0' + (seed % 10UL));
		seed /= 10UL;
	}
}

/* Number of different names n digits can make, 10000 at most. */
static LONG cc_temp_tries(LONG n)
{
	LONG tries;

	tries = 1L;
	while (n > 0L && tries < 10000L)
	{
		tries *= 10L;
		n--;
	}
	return tries;
}

static ULONG cc_temp_seed(void)
{
	struct DateStamp ds;
	ULONG seed;

	DateStamp(&ds);
	seed = (ULONG)FindTask((STRPTR)NULL);
	seed ^= (ULONG)ds.ds_Days;
	seed ^= ((ULONG)ds.ds_Minute << 8);
	seed ^= (ULONG)ds.ds_Tick;
	return seed;
}

/* A file somebody else has open for writing cannot be locked, but is there. */
static LONG cc_name_taken(STRPTR name)
{
	BPTR lock;

	lock = Lock(name, ACCESS_READ);
	if (lock != (BPTR)NULL)
	{
		UnLock(lock);
		return 1L;
	}
	return IoErr() == ERROR_OBJECT_IN_USE ? 1L : 0L;
}

STRPTR __ASM__ __SAVE_DS__ mktemp(
	__REG__(a0, STRPTR template))
{
	STRPTR first;
	ULONG seed;
	LONG i;
	LONG n;
	LONG tries;
	cc_check_break();

	if (template == NULL)
		return NULL;

	n = cc_find_Xs(template, &first);
	tries = cc_temp_tries(n);
	seed = cc_temp_seed();

	for (i = 0L; i < tries; i++)
	{
		cc_fill_Xs(first, n, seed + (ULONG)i);
		if (!cc_name_taken(template))
			return template;
	}
	/* Exhausted attempts - leave a null template marker */
	template[0] = '\0';
	return template;
}

LONG __ASM__ __SAVE_DS__ mkstemp(
	__REG__(a0, STRPTR template))
{
	STRPTR first;
	ULONG seed;
	LONG i;
	LONG n;
	LONG tries;
	LONG fd;
	cc_check_break();

	if (template == (STRPTR)NULL)
	{
		cc_set_errno(CC_EINVAL);
		return -1L;
	}

	n = cc_find_Xs(template, &first);
	tries = cc_temp_tries(n);
	seed = cc_temp_seed();

	for (i = 0L; i < tries; i++)
	{
		cc_fill_Xs(first, n, seed + (ULONG)i);
		if (cc_name_taken(template))
			continue;
		/* O_CREAT|O_EXCL|O_RDWR - open() already enforces EXCL. */
		fd = open(template,
			(ULONG)(CC_O_RDWR | CC_O_CREAT | CC_O_EXCL), 0UL);
		if (fd != -1L)
			return fd;
		/*
		 * Another task was faster: next name.  Anything else (no
		 * such directory, disk full, ...) fails for every name.
		 */
		if (cc_get_errno() != CC_EEXIST)
			return -1L;
	}
	template[0] = '\0';
	cc_set_errno(CC_EEXIST);
	return -1L;
}

STRPTR __ASM__ __SAVE_DS__ tmpnam(
	__REG__(a0, STRPTR s))
{
	cc_task_UserData *ud;
	STRPTR dest;
	static char fallback[32];
	cc_check_break();

	ud = cc_get_ud();
	if (s != NULL)
		dest = s;
	else if (ud != NULL && ud->tempname != NULL)
		dest = ud->tempname;
	else
		dest = fallback;

	if (!cc_buf_arg((STRPTR)"tmpnam", (APTR)dest, 11UL))
		return (STRPTR)NULL;
	strcpy(dest, (STRPTR)"T:ccXXXXXX");
	mktemp(dest);
	if (ud != NULL)
		ud->tempname = dest;
	return dest;
}

APTR __ASM__ __SAVE_DS__ tmpfile(void)
{
	cc_FILE *fp;
	char name[32];
	char *store;
	APTR stream;
	cc_check_break();

	strcpy(name, (STRPTR)"T:ccXXXXXX");
	mktemp(name);
	if (name[0] == '\0')
		return NULL;

	stream = fopen(name, (STRPTR)"w+");
	if (stream == NULL)
		return NULL;

	fp = (cc_FILE *)stream;
	store = (char *)AllocMem(32UL, MEMF_CLEAR);
	if (store != NULL)
	{
		strcpy(store, name);
		fp->_tmpname = store;
		fp->_flags |= CC_TEMP;
	}
	return stream;
}

LONG __ASM__ __SAVE_DS__ getdelim(
	__REG__(a0, APTR lineptr),
	__REG__(a1, APTR n),
	__REG__(d0, LONG delim),
	__REG__(a2, APTR stream))
{
	cc_task_UserData *ud;
	cc_FILE *fp;
	char **lpp;
	ULONG *np;
	char *buf;
	char *nb;
	ULONG cap;
	ULONG ncap;
	ULONG len;
	LONG c;

	cc_check_break();

	lpp = (char **)lineptr;
	np = (ULONG *)n;
	if (lpp == (char **)NULL || np == (ULONG *)NULL
	    || stream == (APTR)NULL)
	{
		cc_set_errno(CC_EINVAL);
		return -1L;
	}

	buf = *lpp;
	cap = (buf == (char *)NULL) ? 0UL : *np;
	len = 0UL;
	if (!cc_buf_arg((STRPTR)"getdelim", (APTR)buf, cap))
		return -1L;
	ud = cc_get_ud();
	fp = cc_file_enter((STRPTR)"getdelim", ud, stream);
	if (fp == (cc_FILE *)NULL)
		return -1L;

	for (;;)
	{
		if (len + 2UL > cap)
		{
			/*
			 * realloc() panics if the caller's buffer did not come
			 * from malloc(), so let go of the stream for it.
			 */
			cc_file_leave(ud, fp);
			ncap = (cap == 0UL) ? 128UL : (cap * 2UL);
			if (ncap < len + 2UL)
				ncap = len + 2UL;
			nb = (char *)realloc(buf, ncap);
			if (nb == (char *)NULL)
				return -1L; /* errno from realloc */
			buf = nb;
			cap = ncap;
			*lpp = buf;
			*np = cap;
			fp = cc_file_enter((STRPTR)"getdelim", ud, stream);
			if (fp == (cc_FILE *)NULL)
				return -1L;
		}

		c = cc_getc_fp(ud, fp);
		if (c == (LONG)CC_EOF)
			break;
		buf[len] = (char)c;
		len++;
		if (c == delim)
			break;
	}
	cc_file_leave(ud, fp);

	buf[len] = '\0';
	return len == 0UL ? -1L : (LONG)len;
}

LONG __ASM__ __SAVE_DS__ getline(
	__REG__(a0, APTR lineptr),
	__REG__(a1, APTR n),
	__REG__(a2, APTR stream))
{
	return getdelim(lineptr, n, (LONG)'\n', stream);
}

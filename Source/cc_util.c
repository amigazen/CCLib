/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 amigazen project
 */

/*
 * cc_util.c - task userdata helpers and ctype classification table
 */

#include <exec/types.h>
#include <exec/tasks.h>
#include <exec/memory.h>
#include <dos/dos.h>
#include <dos/dosasl.h>
#include <libraries/configvars.h>

#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/expansion.h>

#include "private/cc_internal.h"
#include "cclib_funcs.h"

extern struct ExpansionBase *ExpansionBase; /* StartUp.c */

/* ctype bit flags - must match archive ctype.h macros (type[(X)+1] & mask) */
#define CC_U 0x01 /* upper */
#define CC_L 0x02 /* lower */
#define CC_D 0x04 /* digit */
#define CC_X 0x08 /* xdigit */
#define CC_S 0x10 /* space */
#define CC_C 0x20 /* cntrl */
#define CC_P 0x40 /* punct */

/*
 * Index style: tab[0] is EOF sentinel; tab[c+1] classifies unsigned char c.
 * SetupSTDIO may hand apps a pointer to this table as the ctype "type" array.
 * Shared library resident - READ-ONLY for all tasks (CClib.Doc section 4).
 */
UBYTE cc_ctype_tab[257] = {
	0, /* EOF / index 0 */
	0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, /*   0..7   */
	0x20, 0xB0, 0x30, 0x30, 0x30, 0x30, 0x20, 0x20, /*   8..15  */
	0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, /*  16..23  */
	0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, /*  24..31  */
	0x90, 0x40, 0x40, 0x40, 0x40, 0x40, 0x40, 0x40, /*  32..39  */
	0x40, 0x40, 0x40, 0x40, 0x40, 0x40, 0x40, 0x40, /*  40..47  */
	0x0C, 0x0C, 0x0C, 0x0C, 0x0C, 0x0C, 0x0C, 0x0C, /*  48..55  */
	0x0C, 0x0C, 0x40, 0x40, 0x40, 0x40, 0x40, 0x40, /*  56..63  */
	0x40, 0x09, 0x09, 0x09, 0x09, 0x09, 0x09, 0x01, /*  64..71  */
	0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, /*  72..79  */
	0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, /*  80..87  */
	0x01, 0x01, 0x01, 0x40, 0x40, 0x40, 0x40, 0x40, /*  88..95  */
	0x40, 0x0A, 0x0A, 0x0A, 0x0A, 0x0A, 0x0A, 0x02, /*  96..103 */
	0x02, 0x02, 0x02, 0x02, 0x02, 0x02, 0x02, 0x02, /* 104..111 */
	0x02, 0x02, 0x02, 0x02, 0x02, 0x02, 0x02, 0x02, /* 112..119 */
	0x02, 0x02, 0x02, 0x40, 0x40, 0x40, 0x40, 0x20, /* 120..127 */
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, /* 128..135 */
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, /* 136..143 */
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, /* 144..151 */
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, /* 152..159 */
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, /* 160..167 */
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, /* 168..175 */
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, /* 176..183 */
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, /* 184..191 */
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, /* 192..199 */
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, /* 200..207 */
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, /* 208..215 */
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, /* 216..223 */
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, /* 224..231 */
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, /* 232..239 */
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, /* 240..247 */
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00  /* 248..255 */
};

/* Every live session, newest first.  Changed and walked under Forbid(). */
static cc_task_UserData *cc_sessions;

void
cc_session_add(cc_task_UserData *ud)
{
	Forbid();
	ud->sess_next = cc_sessions;
	cc_sessions = ud;
	Permit();
}

void
cc_session_remove(cc_task_UserData *ud)
{
	cc_task_UserData **pp;

	Forbid();
	pp = &cc_sessions;
	while (*pp != (cc_task_UserData *)NULL)
	{
		if (*pp == ud)
		{
			*pp = ud->sess_next;
			break;
		}
		pp = &(*pp)->sess_next;
	}
	Permit();
}

LONG
cc_ud_valid(APTR p)
{
	cc_task_UserData *ud;

	if (p == (APTR)NULL || ((ULONG)p & 3UL) != 0UL || TypeOfMem(p) == 0UL)
		return 0L;
	ud = (cc_task_UserData *)p;
	return (LONG)(ud->magic == CC_UD_MAGIC && ud->self == ud);
}

cc_task_UserData *
cc_get_ud(void)
{
	struct Task *t;
	cc_task_UserData *ud;

	t = FindTask((STRPTR)NULL);
	if (t == (struct Task *)NULL)
		return (cc_task_UserData *)NULL;

	ud = (cc_task_UserData *)t->tc_UserData;
	if (cc_ud_valid((APTR)ud) && ud->parent == t)
		return ud;

	/*
	 * The application is using tc_UserData itself, or this task has no
	 * session.  A task that died without ClearSTDIO leaves its block on
	 * the list and exec may hand its address to an unrelated task, so the
	 * stack bounds must match as well.
	 */
	Forbid();
	ud = cc_sessions;
	while (ud != (cc_task_UserData *)NULL)
	{
		if (ud->parent == t
		    && ud->sp_lower == t->tc_SPLower
		    && ud->sp_upper == t->tc_SPUpper)
			break;
		ud = ud->sess_next;
	}
	Permit();
	return ud;
}

void
cc_lock(cc_task_UserData *ud)
{
	if (ud != (cc_task_UserData *)NULL && ud->root->threaded)
		ObtainSemaphore(&ud->root->lock);
}

void
cc_unlock(cc_task_UserData *ud)
{
	if (ud != (cc_task_UserData *)NULL && ud->root->threaded)
		ReleaseSemaphore(&ud->root->lock);
}

/*
 * Invoke the session abort hook for Ctrl-C (CRT exit).  Used after Wait()
 * has already cleared SIGBREAKF_CTRL_C from the task's received mask.
 * With no hook armed the signal is put back, so the break is not lost.
 */
void
cc_raise_ctrl_c(void)
{
	cc_task_UserData *ud;

	ud = cc_get_ud();
	if (ud == (cc_task_UserData *)NULL
	    || ud->abort_func == (cc_ABORT_FUNC)NULL)
	{
		SetSignal(CC_BREAK_ABORT, CC_BREAK_ABORT);
		return;
	}
	(*ud->abort_func)(20L);
}

/*
 * Shared break poll for the I/O LVOs and the CheckBreak LVO.  If abort_func
 * is armed, clears the pending bit and calls abort_func(20).  If disarmed,
 * leaves the bit set and returns it for soft handling.
 */
ULONG
cc_poll_break(void)
{
	ULONG pending;
	cc_task_UserData *ud;

	pending = SetSignal(0L, 0L) & CC_BREAK_ABORT;
	if (pending == 0UL)
		return 0UL;

	ud = cc_get_ud();
	if (ud == (cc_task_UserData *)NULL
	    || ud->abort_func == (cc_ABORT_FUNC)NULL)
		return pending;

	SetSignal(0L, pending);
	(*ud->abort_func)(20L);
	return pending;
}

/*
 * If abort_func is NULL the signal stays set, so a later SetAbortFunc still
 * sees the break.  ClearSTDIO nulls abort_func before teardown so this
 * cannot re-enter.
 */
void
cc_check_break(void)
{
	(void)cc_poll_break();
}

/*
 * Private LVO: companion-callable break poll (parm=r libcall).
 * Same policy as cc_check_break; returns pending mask bits.
 */
ULONG __ASM__ __SAVE_DS__ CheckBreak(void)
{
	return cc_poll_break();
}

/*
 * Private LVO: assert break bits on this task (tests / inject).
 * Mask is clipped to CC_BREAK_MASK.
 */
void __ASM__ __SAVE_DS__ SignalBreak(
	__REG__(d0, ULONG mask))
{
	mask &= CC_BREAK_MASK;
	if (mask != 0UL)
		SetSignal(mask, mask);
}

void cc_set_errno(LONG err)
{
	cc_task_UserData *ud;

	ud = cc_get_ud();
	if (ud && ud->errno_p)
		*ud->errno_p = err;
}

LONG
cc_errno_from_ioerr(LONG ioerr)
{
	switch (ioerr)
	{
	case ERROR_NO_FREE_STORE:
		return CC_ENOMEM;
	case ERROR_DIR_NOT_FOUND:
	case ERROR_OBJECT_NOT_FOUND:
	case ERROR_DEVICE_NOT_MOUNTED:
	case ERROR_NOT_A_DOS_DISK:
	case ERROR_NO_DISK:
		return CC_ENOENT;
	case ERROR_OBJECT_EXISTS:
		return CC_EEXIST;
	case ERROR_OBJECT_IN_USE:
		return CC_EBUSY;
	case ERROR_OBJECT_WRONG_TYPE:
		/* Open() of a directory.  Callers that wanted a directory and
		 * got a file set ENOTDIR themselves.
		 */
		return CC_EISDIR;
	case ERROR_DISK_WRITE_PROTECTED:
		return CC_EROFS;
	case ERROR_RENAME_ACROSS_DEVICES:
		return CC_EXDEV;
	case ERROR_DIRECTORY_NOT_EMPTY:
		return CC_ENOTEMPTY;
	case ERROR_DISK_FULL:
		return CC_ENOSPC;
	case ERROR_DELETE_PROTECTED:
	case ERROR_WRITE_PROTECTED:
	case ERROR_READ_PROTECTED:
		return CC_EACCES;
	case ERROR_LINE_TOO_LONG:
		return CC_ENAMETOOLONG;
	case ERROR_TOO_MANY_LEVELS:
		return CC_ELOOP;
	case ERROR_INVALID_COMPONENT_NAME:
	case ERROR_INVALID_LOCK:
	case ERROR_ACTION_NOT_KNOWN:
	case ERROR_SEEK_ERROR:
	case ERROR_BAD_NUMBER:
		return CC_EINVAL;
	case ERROR_BREAK:
		return CC_EINTR;
	default:
		break;
	}
	return CC_EIO;
}

void
cc_fail_io(LONG ioerr)
{
	cc_set_errno(cc_errno_from_ioerr(ioerr));
	SetIoErr(ioerr);
}

/*
 * Decimal LONG -> ASCII for console breadcrumbs.  buf must hold at least
 * 12 bytes (sign + 10 digits + NUL).
 */
static void
cc_fmt_long(LONG v, char *buf)
{
	ULONG u;
	char tmp[12];
	LONG i;
	LONG j;

	if (v < 0L)
	{
		buf[0] = '-';
		u = (ULONG)(-v);
		j = 1L;
	}
	else
	{
		u = (ULONG)v;
		j = 0L;
	}

	i = 0L;
	do
	{
		tmp[i] = (char)('0' + (u % 10UL));
		u /= 10UL;
		i++;
	} while (u != 0UL && i < 11L);

	while (i > 0L)
	{
		i--;
		buf[j] = tmp[i];
		j++;
	}
	buf[j] = '\0';
}

/* Raw console write - stdio may already be corrupt during panic. */
static void
cc_panic_msg(STRPTR msg)
{
	BPTR out;
	LONG n;

	if (DOSBase == (struct DosLibrary *)NULL || msg == (STRPTR)NULL)
		return;
	n = 0L;
	while (msg[n] != '\0')
		n++;
	out = Output();
	if (out != (BPTR)NULL)
		(void)Write(out, msg, n);
}

/*
 * Abnormal session teardown entry.  Prefer ud->abort_func (CRT sets this
 * to exit, which runs atexit handlers then ClearSTDIO).  Apps register
 * their own cleanup with atexit() - no separate library cleanup list.
 * If there is no hook, reap here and Exit so resources cannot leak.
 *
 * panicking is library-global: clear it before abort_func/Exit so a
 * shared library image is not left latched for the next client process.
 *
 * Status for the Shell: SetIoErr -> Result2 / WHY; Exit(code) -> RC.
 * Never SetVar("RC") / SetVar("Result2") while still inside RunCommand.
 */
void
cc_panic(LONG code)
{
	cc_task_UserData *ud;
	cc_ABORT_FUNC hook;
	char cbuf[12];
	struct Task *me;
	/* Per task: one thread's dump may sleep in Write() while another
	 * task panics, and that is not a nested panic.
	 */
	static struct Task *panicking;

	me = FindTask((STRPTR)NULL);
	if (panicking == me)
	{
		/*
		 * Nested panic: do not re-enter abort_func.  Clear the latch
		 * before Exit so the shared library stays reusable.
		 */
		panicking = (struct Task *)NULL;
		if (DOSBase != (struct DosLibrary *)NULL)
		{
			SetIoErr(ERROR_ACTION_NOT_KNOWN);
			Exit(code);
		}
		return;
	}
	panicking = me;

	/* Secondary result for WHY; primary RC comes from Exit(code). */
	if (DOSBase != (struct DosLibrary *)NULL)
		SetIoErr(ERROR_ACTION_NOT_KNOWN);

	cc_panic_msg((STRPTR)"CClib: panic - invalid capability or programming error (code ");
	cc_fmt_long(code, cbuf);
	cc_panic_msg(cbuf);
	cc_panic_msg((STRPTR)")\n");

	ud = cc_get_ud();

	hook = (cc_ABORT_FUNC)NULL;
	if (ud != (cc_task_UserData *)NULL)
	{
		hook = ud->abort_func;
		/* Stack dump is CRT-owned and must run even when abort_func
		 * is a returning test hook (CCPanic).
		 */
		if (ud->trace_dump != (void (*)(void))NULL)
			(*ud->trace_dump)();
	}

	/* Drop latch before hook: production exit() never returns. */
	if (panicking == me)
		panicking = (struct Task *)NULL;

	if (hook != (cc_ABORT_FUNC)NULL)
	{
		(*hook)(code);
		/* Production exit() does not return.  A test hook may return. */
		return;
	}

	/*
	 * CC_PANIC_HOOK with no abort_func: report already done; do not
	 * ClearSTDIO/Exit (servers / harnesses that refuse libc Exit).
	 */
	if (ud != (cc_task_UserData *)NULL && ud->panic_mode == 1)
		return;

	ClearSTDIO();
	if (DOSBase != (struct DosLibrary *)NULL)
		Exit(code);
}

LONG cc_get_errno(void)
{
	cc_task_UserData *ud;

	ud = cc_get_ud();
	if (ud && ud->errno_p)
		return *ud->errno_p;
	return 0;
}

LONG
cc_node_linked(cc_list *list, cc_node *n)
{
	cc_node *prev;

	prev = n->prev;
	if (prev == (cc_node *)NULL)
		return (LONG)(list->first == n);
	/* A freed or invented block may hold anything here. */
	if (((ULONG)prev & 1UL) != 0UL || TypeOfMem((APTR)prev) == 0UL)
		return 0L;
	return (LONG)(prev->next == n);
}

void
cc_quarantine(cc_task_UserData *root, APTR mem, ULONG size, UWORD *pins)
{
	cc_SessTab *tab;
	cc_QuarEnt *q;
	LONG tries;

	tab = root->tab;
	tries = 0L;
	while (tries < CC_QUARANTINE)
	{
		q = &tab->quar[tab->qnext];
		tab->qnext++;
		if (tab->qnext >= CC_QUARANTINE)
			tab->qnext = 0L;
		if (q->mem == (APTR)NULL
		    || q->pins == (UWORD *)NULL || *q->pins == 0)
		{
			if (q->mem != (APTR)NULL)
				FreeMem(q->mem, q->size);
			q->mem = mem;
			q->size = size;
			q->pins = pins;
			return;
		}
		tries++;
	}
	/*
	 * 64 threads are blocked inside 64 closed streams.  Give up on the
	 * grace period for this block, or on the memory if it is in use too.
	 */
	if (pins == (UWORD *)NULL || *pins == 0)
		FreeMem(mem, size);
}

/*
 * Constant-time check that data is a payload on list (add_head layout).
 * Call with the session lock held.
 */
static LONG
cc_list_has_data(cc_list *list, APTR data)
{
	cc_node *n;

	if (data == (APTR)NULL || ((ULONG)data & 1UL) != 0UL)
		return 0L;
	n = ((cc_node *)data) - 1;
	if (TypeOfMem((APTR)n) == 0UL || TypeOfMem(data) == 0UL)
		return 0L;
	return cc_node_linked(list, n);
}

cc_FILE *
cc_file_enter(cc_task_UserData *ud, APTR stream)
{
	cc_task_UserData *root;
	cc_FILE *fp;
	LONG ok;

	if (ud == (cc_task_UserData *)NULL || stream == (APTR)NULL)
	{
		cc_set_errno(CC_EINVAL);
		return (cc_FILE *)NULL;
	}
	root = ud->root;
	fp = (cc_FILE *)stream;

	cc_lock(ud);
	ok = cc_list_has_data(&root->StreamFiles, stream);
	if (ok && fp->magic != CC_FP_MAGIC)
		ok = 0L;
	if (ok)
		fp->pins++;
	cc_unlock(ud);

	if (ok && root->threaded)
	{
		ObtainSemaphore(&fp->lock);
		/* Another thread may have closed it while we waited. */
		if (fp->magic != CC_FP_MAGIC)
		{
			ReleaseSemaphore(&fp->lock);
			cc_lock(ud);
			fp->pins--;
			cc_unlock(ud);
			ok = 0L;
		}
	}
	if (!ok)
	{
		cc_set_errno(CC_EBADF);
		cc_panic(20L);
		return (cc_FILE *)NULL;
	}
	return fp;
}

void
cc_file_leave(cc_task_UserData *ud, cc_FILE *fp)
{
	if (ud->root->threaded)
		ReleaseSemaphore(&fp->lock);
	/* The block cannot be freed before this count drops. */
	cc_lock(ud);
	fp->pins--;
	cc_unlock(ud);

	if (ud->late_panic)
	{
		ud->late_panic = 0;
		cc_panic(20L);
	}
}

/*
 * Resolve a DIR* against the program's open_dirs.  NULL -> EBADF (soft).
 * Forged/stale cookies -> panic then EBADF.  A linear walk: the list is
 * singly linked and rarely longer than the depth of a directory tree.
 */
cc_DIR *
cc_dir_from_list(cc_task_UserData *ud, APTR dirp)
{
	cc_DIR *p;

	if (ud == (cc_task_UserData *)NULL)
	{
		cc_set_errno(CC_EINVAL);
		return (cc_DIR *)NULL;
	}
	if (dirp == (APTR)NULL)
	{
		cc_set_errno(CC_EBADF);
		return (cc_DIR *)NULL;
	}
	cc_lock(ud);
	p = (cc_DIR *)ud->root->open_dirs;
	while (p != (cc_DIR *)NULL && p != (cc_DIR *)dirp)
		p = p->next;
	if (p != (cc_DIR *)NULL && p->magic != CC_DIR_MAGIC)
		p = (cc_DIR *)NULL;
	cc_unlock(ud);
	if (p == (cc_DIR *)NULL)
	{
		cc_set_errno(CC_EBADF);
		cc_panic(20L);
	}
	return p;
}

/*
 * malloc user pointer -> MemBlk if that arena is on the program's RAM list.
 * Layout: [cc_MemBlk][ULONG nbytes][user...].
 *
 * Constant time.  free() unlinks a block and clears its links before the
 * memory goes back to the pool, so a second free() of the same pointer
 * finds either NULL links with another block at the head, or pool
 * bookkeeping whose "previous" does not point back here.
 */
cc_MemBlk *
cc_blk_from_malloc_ptr(cc_task_UserData *ud, APTR ptr)
{
	ULONG *hdr;
	cc_MemBlk *blk;

	if (ud == (cc_task_UserData *)NULL || ptr == (APTR)NULL
	    || ((ULONG)ptr & 3UL) != 0UL)
		return (cc_MemBlk *)NULL;

	hdr = ((ULONG *)ptr) - 1;
	blk = ((cc_MemBlk *)hdr) - 1;
	if (TypeOfMem((APTR)blk) == 0UL || TypeOfMem((APTR)hdr) == 0UL)
		return (cc_MemBlk *)NULL;
	if (!cc_node_linked(&ud->root->RAM, &blk->n))
		return (cc_MemBlk *)NULL;
	return blk;
}

LONG
cc_addr_readable(APTR p)
{
	struct ConfigDev *cd;
	ULONG a;
	ULONG base;
	LONG ok;

	if (TypeOfMem(p) != 0UL)
		return 1L;

	/*
	 * TypeOfMem() only knows memory on exec's free lists.  A string
	 * constant in a ROM module or a buffer on a graphics card is just as
	 * readable.  A PCI card whose bridge library adds no ConfigDev is
	 * still refused.
	 */
	a = (ULONG)p;
	if (a >= 0x00F00000UL && a <= 0x00FFFFFFUL)
		return 1L;
	if (a >= 0x00E00000UL && a <= 0x00E7FFFFUL)
		return 1L;
	if (ExpansionBase == (struct ExpansionBase *)NULL)
		return 0L;

	ok = 0L;
	Forbid();
	cd = FindConfigDev((struct ConfigDev *)NULL, -1L, -1L);
	while (cd != (struct ConfigDev *)NULL)
	{
		base = (ULONG)cd->cd_BoardAddr;
		if ((cd->cd_Flags & CDF_SHUTUP) == 0
		    && base != 0UL && a >= base
		    && a - base < (ULONG)cd->cd_BoardSize)
		{
			ok = 1L;
			break;
		}
		cd = FindConfigDev(cd, -1L, -1L);
	}
	Permit();
	return ok;
}

LONG
cc_str_measure(STRPTR s, ULONG max)
{
	UBYTE *p;
	ULONG n;
	ULONG room;

	p = (UBYTE *)s;
	n = 0UL;
	while (n < max)
	{
		if (!cc_addr_readable((APTR)p))
			return -1L;
		/* No memory region ends inside a 4 KB page. */
		room = 4096UL - ((ULONG)p & 4095UL);
		while (room > 0UL && n < max)
		{
			if (*p == 0)
				return (LONG)n;
			p++;
			n++;
			room--;
		}
	}
	return (LONG)n;
}

static LONG
cc_str_check(STRPTR s, ULONG max)
{
	if (s == (STRPTR)NULL)
	{
		cc_set_errno(CC_EINVAL);
		return 0L;
	}
	if (cc_str_measure(s, max) < 0L)
	{
		cc_set_errno(CC_EINVAL);
		cc_panic(20L);
		return 0L;
	}
	return 1L;
}

LONG
cc_str_mapped(STRPTR s)
{
	return cc_str_check(s, 0x7FFFFFFFUL);
}

LONG
cc_str_arg(STRPTR s)
{
	return cc_str_check(s, 0x7FFFFFFFUL);
}

LONG
cc_strn_arg(STRPTR s, ULONG n)
{
	return cc_str_check(s, n);
}

LONG
cc_buf_ok(APTR p, ULONG n)
{
	ULONG last;

	if (!cc_addr_readable(p))
		return 0L;
	if (n > 1UL)
	{
		last = (ULONG)p + (n - 1UL);
		/* A length that wraps the address space is not a buffer. */
		if (last < (ULONG)p || !cc_addr_readable((APTR)last))
			return 0L;
	}
	return 1L;
}

LONG
cc_buf_mapped(APTR p, ULONG n)
{
	if (!cc_buf_ok(p, n))
	{
		cc_set_errno(CC_EINVAL);
		cc_panic(20L);
		return 0L;
	}
	return 1L;
}

LONG
cc_buf_arg(APTR p, ULONG n)
{
	if (n == 0UL)
		return 1L;
	if (p == (APTR)NULL)
	{
		cc_set_errno(CC_EINVAL);
		return 0L;
	}
	return cc_buf_mapped(p, n);
}

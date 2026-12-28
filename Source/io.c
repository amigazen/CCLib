/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 amigazen project
 */

/*
 * io.c - low-level file I/O for cclib.library
 *
 * A descriptor is a slot number plus a generation count (cc_internal.h).
 * The table and the FileDesc objects belong to the program, so threads
 * share descriptors.  A FileDesc is pinned while dos.library works on it:
 * close() from another thread retires the descriptor at once, and the last
 * user out closes the file.
 *
 * errno comes from IoErr(), which is read before any other dos call.
 */

#include <exec/types.h>
#include <exec/memory.h>
#include <dos/dos.h>
#include <dos/dosextens.h>

#include <proto/exec.h>
#include <proto/dos.h>

#include "private/cc_internal.h"
#include "cclib_funcs.h"

/* Not LVOs — retained for ccposix extraction. */
LONG __ASM__ __SAVE_DS__ symlink(
	__REG__(a0, STRPTR target),
	__REG__(a1, STRPTR linkpath));
LONG __ASM__ __SAVE_DS__ readlink(
	__REG__(a0, STRPTR path),
	__REG__(a1, STRPTR buf),
	__REG__(d0, LONG bufsiz));

/* Convert Amiga DateStamp to seconds since 1978-01-01 */
static LONG cc_datestamp_secs(struct DateStamp *ds)
{
	LONG secs;

	secs = ds->ds_Days * 86400L;
	secs += ds->ds_Minute * 60L;
	secs += ds->ds_Tick / 50L;
	return secs;
}

/*
 * Map CC_O_* flags to a dos.library Open() mode.  Only O_CREAT may create:
 * MODE_READWRITE makes a missing file, so plain O_RDWR ("r+") must use
 * MODE_OLDFILE, which is read/write as well.
 */
static LONG cc_open_dosmode(ULONG flags)
{
	if (flags & CC_O_TRUNC)
		return MODE_NEWFILE;
	if (flags & CC_O_CREAT)
		return MODE_READWRITE; /* keeps existing contents */
	return MODE_OLDFILE;
}

/* ---- descriptor table ---------------------------------------------- */

cc_FileDesc *
cc_fd_new(cc_task_UserData *root, BPTR fh, short mode)
{
	cc_FileDesc *desc;

	desc = (cc_FileDesc *)add_head((APTR)&root->OpenFiles,
		(LONG)sizeof(cc_FileDesc));
	if (desc == (cc_FileDesc *)NULL)
		return desc;
	desc->fh = fh;
	desc->mode = mode;
	desc->refs = 0;
	desc->pins = 0;
	InitSemaphore(&desc->io_lock);
	desc->magic = CC_FD_MAGIC;
	return desc;
}

LONG
cc_fd_bind(cc_task_UserData *root, cc_FileDesc *desc, LONG want)
{
	cc_FdSlot *slot;
	LONG i;

	i = want;
	if (i < 0L || root->tab->slot[i].desc != (cc_FileDesc *)NULL)
	{
		i = CC_FD_FIRST_FREE;
		while (i < CC_MAX_OPEN_FILES
		    && root->tab->slot[i].desc != (cc_FileDesc *)NULL)
			i++;
		if (i >= CC_MAX_OPEN_FILES)
			return -1L;
	}
	slot = &root->tab->slot[i];
	slot->desc = desc;
	desc->refs++;
	return (LONG)((slot->gen << 8) | (ULONG)i);
}

/* Lock held.  Slot of a valid descriptor, or NULL. */
static cc_FdSlot *
cc_fd_slot(cc_task_UserData *root, LONG fd)
{
	cc_FdSlot *slot;

	if (fd < 0L)
		return (cc_FdSlot *)NULL;
	slot = &root->tab->slot[CC_FD_SLOT(fd)];
	if (slot->desc == (cc_FileDesc *)NULL || slot->gen != CC_FD_GEN(fd))
		return (cc_FdSlot *)NULL;
	return slot;
}

/*
 * No lock held.  Report a descriptor that did not resolve.  fn NULL: the
 * caller owns a stream, so the panic comes later, from cc_file_leave().
 */
static void
cc_fd_bad(cc_task_UserData *ud, LONG fd, STRPTR fn)
{
	cc_set_errno(CC_EBADF);
	/*
	 * -1 is what a failed open() returned.  0..2 are legal numbers in any
	 * program, also in one that Workbench started without a console.
	 */
	if (fd == -1L || (fd >= 0L && fd < CC_FD_FIRST_FREE))
		return;
	if (fn == (STRPTR)NULL)
	{
		ud->late_panic = 1;
		return;
	}
	cc_panic(fn, (APTR)NULL,
		(STRPTR)"this number is not an open descriptor");
}

/*
 * Lock held.  If nobody names or uses desc any more, take it off the list
 * and return true: the caller must cc_fd_destroy() it after unlocking.
 */
static LONG
cc_fd_retire(cc_task_UserData *root, cc_FileDesc *desc)
{
	if (desc->refs != 0 || desc->pins != 0)
		return 0L;
	desc->magic = CC_FD_POISON;
	(void)r_node((APTR)&root->OpenFiles,
		(APTR)(((cc_node *)desc) - 1), (APTR)NULL);
	return 1L;
}

/* No lock held: Close() can wait for a disk. */
static void
cc_fd_destroy(cc_FileDesc *desc)
{
	ULONG *hp;

	/* Stdio handles that wrap Input()/Output()/ErrorOutput must not Close */
	if ((desc->mode & (short)CC_O_STDIO) == 0 && desc->fh != (BPTR)NULL)
		Close(desc->fh);
	desc->fh = (BPTR)NULL;
	/* add_head layout: [ULONG size][cc_node][FileDesc] */
	hp = ((ULONG *)(((cc_node *)desc) - 1)) - 1;
	FreeMem(hp, *hp);
}

cc_FileDesc *
cc_fd_enter(cc_task_UserData *ud, LONG fd, STRPTR fn)
{
	cc_FdSlot *slot;
	cc_FileDesc *desc;

	if (ud == (cc_task_UserData *)NULL)
		return (cc_FileDesc *)NULL;
	desc = (cc_FileDesc *)NULL;
	cc_lock(ud);
	slot = cc_fd_slot(ud->root, fd);
	if (slot != (cc_FdSlot *)NULL)
	{
		desc = slot->desc;
		desc->pins++;
	}
	cc_unlock(ud);
	if (desc == (cc_FileDesc *)NULL)
		cc_fd_bad(ud, fd, fn);
	return desc;
}

void
cc_fd_leave(cc_task_UserData *ud, cc_FileDesc *desc)
{
	LONG dead;

	cc_lock(ud);
	desc->pins--;
	dead = cc_fd_retire(ud->root, desc);
	cc_unlock(ud);
	if (dead)
		cc_fd_destroy(desc);
}

/* ---- bodies shared with stdio.c ------------------------------------ */

LONG
cc_open_fd(cc_task_UserData *ud, STRPTR name, ULONG flags, LONG want)
{
	cc_FileDesc *desc;
	BPTR fh;
	BPTR lock;
	LONG err;
	LONG fd;
	LONG fail;

	/* CCLIB=open=n: does the program notice that a file is missing? */
	fail = 0L;
	cc_lock(ud);
	if (ud->root->tab->fail_open > 0L)
	{
		ud->root->tab->fail_open--;
		fail = (LONG)(ud->root->tab->fail_open == 0L);
	}
	cc_unlock(ud);
	if (fail)
	{
		cc_fail_io(ERROR_OBJECT_NOT_FOUND);
		return -1L;
	}

	/* O_EXCL with O_CREAT: fail if the object already exists */
	if ((flags & CC_O_CREAT) && (flags & CC_O_EXCL))
	{
		lock = Lock(name, ACCESS_READ);
		if (lock != (BPTR)NULL)
			UnLock(lock);
		if (lock != (BPTR)NULL || IoErr() == ERROR_OBJECT_IN_USE)
		{
			cc_set_errno(CC_EEXIST);
			return -1L;
		}
	}
	else if ((flags & CC_O_TRUNC) && !(flags & CC_O_CREAT))
	{
		/* MODE_NEWFILE would create it. */
		lock = Lock(name, ACCESS_READ);
		if (lock == (BPTR)NULL)
		{
			cc_fail_io(IoErr());
			return -1L;
		}
		UnLock(lock);
	}

	fh = Open(name, cc_open_dosmode(flags));
	if (fh == (BPTR)NULL)
	{
		cc_fail_io(IoErr());
		return -1L;
	}

	/* Initial position; write() also seeks to EOF each time. */
	if (flags & CC_O_APPEND)
		Seek(fh, 0L, OFFSET_END);

	err = CC_ENOMEM;
	fd = -1L;
	cc_lock(ud);
	desc = cc_fd_new(ud->root, fh, (short)flags);
	if (desc != (cc_FileDesc *)NULL)
	{
		fd = cc_fd_bind(ud->root, desc, want);
		if (fd == -1L)
		{
			err = CC_EMFILE;
			(void)cc_fd_retire(ud->root, desc);
		}
	}
	cc_unlock(ud);

	if (fd == -1L)
	{
		if (desc != (cc_FileDesc *)NULL)
			cc_fd_destroy(desc);
		else
			Close(fh);
		cc_set_errno(err);
	}
	return fd;
}

LONG
cc_close_fd(cc_task_UserData *ud, LONG fd, STRPTR fn)
{
	cc_FdSlot *slot;
	cc_FileDesc *desc;
	LONG dead;

	desc = (cc_FileDesc *)NULL;
	dead = 0L;
	cc_lock(ud);
	slot = cc_fd_slot(ud->root, fd);
	if (slot != (cc_FdSlot *)NULL)
	{
		desc = slot->desc;
		slot->desc = (cc_FileDesc *)NULL;
		/* The old number is dead from here on, whoever reuses the slot. */
		if (CC_FD_SLOT(fd) >= CC_FD_FIRST_FREE)
			slot->gen = (slot->gen + 1UL) & CC_FD_GEN_MASK;
		desc->refs--;
		dead = cc_fd_retire(ud->root, desc);
	}
	cc_unlock(ud);
	if (desc == (cc_FileDesc *)NULL)
	{
		cc_fd_bad(ud, fd, fn);
		return -1L;
	}
	if (dead)
		cc_fd_destroy(desc);
	return 0L;
}

LONG
cc_read_fd(cc_task_UserData *ud, LONG fd, APTR buf, LONG len, STRPTR fn)
{
	cc_FileDesc *desc;
	LONG n;
	LONG err;

	desc = cc_fd_enter(ud, fd, fn);
	if (desc == (cc_FileDesc *)NULL)
		return -1L;
	n = Read(desc->fh, buf, len);
	err = IoErr();
	cc_fd_leave(ud, desc);
	if (n < 0L)
	{
		cc_fail_io(err);
		return -1L;
	}
	return n;
}

LONG
cc_write_fd(cc_task_UserData *ud, LONG fd, APTR buf, LONG len, STRPTR fn)
{
	cc_FileDesc *desc;
	LONG n;
	LONG err;
	LONG append;

	desc = cc_fd_enter(ud, fd, fn);
	if (desc == (cc_FileDesc *)NULL)
		return -1L;

	/* POSIX O_APPEND: every write lands at the current EOF. */
	append = (LONG)((desc->mode & (short)CC_O_APPEND) != 0);
	n = 0L;
	err = 0L;
	if (append)
	{
		ObtainSemaphore(&desc->io_lock);
		if (Seek(desc->fh, 0L, OFFSET_END) < 0L)
		{
			err = IoErr();
			if (err != 0L)
				n = -1L;
		}
	}
	if (n == 0L)
	{
		n = Write(desc->fh, buf, len);
		err = IoErr();
	}
	if (append)
		ReleaseSemaphore(&desc->io_lock);
	cc_fd_leave(ud, desc);
	if (n < 0L)
	{
		cc_fail_io(err);
		return -1L;
	}
	return n;
}

LONG
cc_seek_fd(cc_task_UserData *ud, LONG fd, LONG offset, ULONG whence,
	STRPTR fn)
{
	cc_FileDesc *desc;
	LONG mode;
	LONG pos;
	LONG err;

	if (whence == (ULONG)CC_SEEK_SET)
		mode = OFFSET_BEGINNING;
	else if (whence == (ULONG)CC_SEEK_CUR)
		mode = OFFSET_CURRENT;
	else if (whence == (ULONG)CC_SEEK_END)
		mode = OFFSET_END;
	else
	{
		cc_set_errno(CC_EINVAL);
		return -1L;
	}

	desc = cc_fd_enter(ud, fd, fn);
	if (desc == (cc_FileDesc *)NULL)
		return -1L;

	/* Seek returns the previous position; ask again for the new one.  The
	 * semaphore keeps another thread's seek out from between the two.
	 */
	err = 0L;
	ObtainSemaphore(&desc->io_lock);
	pos = Seek(desc->fh, offset, mode);
	if (pos < 0L)
		err = IoErr();
	if (err == 0L)
	{
		pos = Seek(desc->fh, 0L, OFFSET_CURRENT);
		if (pos < 0L)
			err = IoErr();
	}
	ReleaseSemaphore(&desc->io_lock);
	cc_fd_leave(ud, desc);
	if (err != 0L || pos < 0L)
	{
		/* Some handlers refuse to seek without giving a reason. */
		cc_fail_io(err != 0L ? err : (LONG)ERROR_SEEK_ERROR);
		return -1L;
	}
	return pos;
}

LONG
cc_isatty_fd(cc_task_UserData *ud, LONG fd, STRPTR fn)
{
	cc_FileDesc *desc;
	LONG tty;

	desc = cc_fd_enter(ud, fd, fn);
	if (desc == (cc_FileDesc *)NULL)
		return 0L;
	/*
	 * Valid fd, not a console: return 0 without touching errno.
	 * Setting ENOTTY here used to clobber errno on every putc('\\n')
	 * to a console-backed stdout (line-buffer flush probes isatty).
	 */
	tty = IsInteractive(desc->fh) ? 1L : 0L;
	cc_fd_leave(ud, desc);
	return tty;
}

void
cc_restore_cwd(cc_task_UserData *ud)
{
	BPTR old;

	if (!ud->cwd_changed)
		return;
	ud->cwd_changed = 0L;
	old = CurrentDir(ud->cwd_orig);
	if (old == ud->cwd_ours)
		UnLock(old);
	else
		CurrentDir(old); /* the program moved on by itself */
}

/* ---- LVOs ----------------------------------------------------------- */

LONG __ASM__ __SAVE_DS__ open(
	__REG__(a0, STRPTR name),
	__REG__(d0, ULONG mode),
	__REG__(d1, ULONG perms))
{
	cc_task_UserData *ud;

	(void)perms;
	cc_check_break();

	ud = cc_get_ud();
	if (ud == (cc_task_UserData *)NULL || name == (STRPTR)NULL)
	{
		cc_set_errno(CC_EINVAL);
		return -1L;
	}
	return cc_open_fd(ud, name, mode, -1L);
}

LONG __ASM__ __SAVE_DS__ close(
	__REG__(d0, LONG fd))
{
	cc_task_UserData *ud;

	cc_check_break();
	ud = cc_get_ud();
	if (ud == (cc_task_UserData *)NULL)
		return -1L;
	return cc_close_fd(ud, fd, (STRPTR)"close");
}

LONG __ASM__ __SAVE_DS__ remove(
	__REG__(a0, STRPTR name))
{
	LONG ok;
	cc_check_break();

	if (name == NULL)
	{
		cc_set_errno(CC_EINVAL);
		return -1L;
	}

	ok = DeleteFile(name);
	if (!ok)
	{
		cc_fail_io(IoErr());
		return -1L;
	}
	return 0L;
}

LONG __ASM__ __SAVE_DS__ rename(
	__REG__(a0, STRPTR oldname),
	__REG__(a1, STRPTR newname))
{
	LONG ok;
	cc_check_break();

	if (oldname == NULL || newname == NULL)
	{
		cc_set_errno(CC_EINVAL);
		return -1L;
	}

	ok = Rename(oldname, newname);
	if (!ok)
	{
		cc_fail_io(IoErr());
		return -1L;
	}
	return 0L;
}

LONG __ASM__ __SAVE_DS__ read(
	__REG__(d0, LONG fd),
	__REG__(a0, APTR buf),
	__REG__(d1, LONG len))
{
	cc_check_break();

	if (buf == NULL || len < 0L)
	{
		cc_set_errno(CC_EINVAL);
		return -1L;
	}
	if (!cc_buf_arg((STRPTR)"read", buf, (ULONG)len))
		return -1L;
	return cc_read_fd(cc_get_ud(), fd, buf, len, (STRPTR)"read");
}

LONG __ASM__ __SAVE_DS__ write(
	__REG__(d0, LONG fd),
	__REG__(a0, APTR buf),
	__REG__(d1, LONG len))
{
	cc_check_break();

	if (buf == NULL || len < 0L)
	{
		cc_set_errno(CC_EINVAL);
		return -1L;
	}
	if (!cc_buf_arg((STRPTR)"write", buf, (ULONG)len))
		return -1L;
	return cc_write_fd(cc_get_ud(), fd, buf, len, (STRPTR)"write");
}

LONG __ASM__ __SAVE_DS__ creat(
	__REG__(a0, STRPTR name),
	__REG__(d0, ULONG perms))
{
	cc_check_break();
	return open(name, (ULONG)(CC_O_WRONLY | CC_O_CREAT | CC_O_TRUNC), perms);
}

LONG __ASM__ __SAVE_DS__ lseek(
	__REG__(d0, LONG fd),
	__REG__(d1, LONG offset),
	__REG__(d2, ULONG whence))
{
	cc_check_break();
	return cc_seek_fd(cc_get_ud(), fd, offset, whence, (STRPTR)"lseek");
}

LONG __ASM__ __SAVE_DS__ isatty(
	__REG__(d0, LONG fd))
{
	cc_check_break();
	return cc_isatty_fd(cc_get_ud(), fd, (STRPTR)"isatty");
}

LONG __ASM__ __SAVE_DS__ access(
	__REG__(a0, STRPTR name),
	__REG__(d0, LONG mode))
{
	BPTR lock;
	struct FileInfoBlock *fib;
	LONG ok;
	LONG err;
	ULONG prot;
	cc_check_break();

	if (name == NULL)
	{
		cc_set_errno(CC_EINVAL);
		return -1L;
	}

	lock = Lock(name, ACCESS_READ);
	if (lock == NULL)
	{
		cc_fail_io(IoErr());
		return -1L;
	}

	/* mode 0 = existence only */
	if (mode == 0L)
	{
		UnLock(lock);
		return 0L;
	}

	fib = (struct FileInfoBlock *)AllocMem(sizeof(struct FileInfoBlock), MEMF_CLEAR);
	if (fib == NULL)
	{
		UnLock(lock);
		cc_set_errno(CC_ENOMEM);
		return -1L;
	}

	ok = Examine(lock, fib);
	err = IoErr();
	prot = (ULONG)fib->fib_Protection;
	FreeMem(fib, sizeof(struct FileInfoBlock));
	UnLock(lock);

	if (!ok)
	{
		cc_fail_io(err);
		return -1L;
	}

	/* Classic R_OK=4 W_OK=2 X_OK=1 - Amiga protection bits are inverted */
	if ((mode & 4L) && (prot & FIBF_READ))
	{
		cc_set_errno(CC_EACCES);
		return -1L;
	}
	if ((mode & 2L) && (prot & FIBF_WRITE))
	{
		cc_set_errno(CC_EACCES);
		return -1L;
	}
	if ((mode & 1L) && (prot & FIBF_EXECUTE))
	{
		cc_set_errno(CC_EACCES);
		return -1L;
	}
	return 0L;
}

/* Fill cc_stat from an examined FileInfoBlock; full=TRUE fills extended fields */
static void cc_stat_from_fib(struct FileInfoBlock *fib, cc_stat *st, LONG full)
{
	st->st_attr = (UWORD)(fib->fib_Protection &
		(FIBF_DELETE | FIBF_EXECUTE | FIBF_WRITE | FIBF_READ | FIBF_ARCHIVE));
	st->st_mtime = cc_datestamp_secs(&fib->fib_Date);
	st->st_size = fib->fib_Size;

	if (full)
	{
		/* dos.library: positive is a directory, negative a file. */
		if (fib->fib_DirEntryType > 0)
			st->st_mode = (UWORD)CC_S_IFDIR;
		else
			st->st_mode = (UWORD)CC_S_IFREG;

		st->st_nlink = 1;
		st->st_atime = st->st_mtime;
		st->st_ctime = st->st_mtime;
	}
	else
	{
		st->st_mode = 0;
		st->st_nlink = 0;
		st->st_atime = 0;
		st->st_ctime = 0;
	}
}

/* Fill cc_stat from a locked name; full=TRUE also fills extended fields */
static LONG cc_fill_stat(STRPTR name, cc_stat *st, LONG full)
{
	BPTR lock;
	struct FileInfoBlock *fib;
	LONG ok;
	LONG err;

	lock = Lock(name, ACCESS_READ);
	if (lock == NULL)
	{
		cc_fail_io(IoErr());
		return -1L;
	}

	fib = (struct FileInfoBlock *)AllocMem(sizeof(struct FileInfoBlock), MEMF_CLEAR);
	if (fib == NULL)
	{
		UnLock(lock);
		cc_set_errno(CC_ENOMEM);
		return -1L;
	}

	ok = Examine(lock, fib);
	err = IoErr();
	UnLock(lock);
	if (!ok)
	{
		FreeMem(fib, sizeof(struct FileInfoBlock));
		cc_fail_io(err);
		return -1L;
	}

	cc_stat_from_fib(fib, st, full);
	FreeMem(fib, sizeof(struct FileInfoBlock));
	return 0L;
}

LONG __ASM__ __SAVE_DS__ stat(
	__REG__(a0, STRPTR name),
	__REG__(a1, APTR buf))
{
	cc_check_break();
	if (name == NULL || buf == NULL)
	{
		cc_set_errno(CC_EINVAL);
		return -1L;
	}
	if (!cc_buf_arg((STRPTR)"stat", buf, sizeof(cc_stat)))
		return -1L;
	return cc_fill_stat(name, (cc_stat *)buf, 0L);
}

LONG __ASM__ __SAVE_DS__ stat_(
	__REG__(a0, STRPTR name),
	__REG__(a1, APTR buf))
{
	cc_check_break();
	if (name == NULL || buf == NULL)
	{
		cc_set_errno(CC_EINVAL);
		return -1L;
	}
	if (!cc_buf_arg((STRPTR)"stat_", buf, sizeof(cc_stat)))
		return -1L;
	return cc_fill_stat(name, (cc_stat *)buf, 1L);
}

STRPTR __ASM__ __SAVE_DS__ getcwd(
	__REG__(a0, STRPTR buf),
	__REG__(d0, LONG size))
{
	struct Process *pr;
	BPTR lock;
	STRPTR out;
	LONG alloced;
	LONG err;
	cc_check_break();

	if (size < 0L)
	{
		cc_set_errno(CC_EINVAL);
		return (STRPTR)NULL;
	}

	alloced = 0;
	out = buf;
	if (out == (STRPTR)NULL)
	{
		if (size == 0L)
			size = CC_PATH_MAX;
		out = (STRPTR)malloc((ULONG)size);
		if (out == (STRPTR)NULL)
		{
			cc_set_errno(CC_ENOMEM);
			return (STRPTR)NULL;
		}
		alloced = 1;
	}
	if (size == 0L)
	{
		cc_set_errno(CC_EINVAL);
		if (alloced)
			free(out);
		return (STRPTR)NULL;
	}

	if (!cc_buf_arg((STRPTR)"getcwd", (APTR)out, (ULONG)size))
		return (STRPTR)NULL;

	pr = (struct Process *)FindTask((STRPTR)NULL);
	lock = pr->pr_CurrentDir;
	if (!NameFromLock(lock, out, size))
	{
		err = IoErr();
		cc_fail_io(err);
		if (err == ERROR_LINE_TOO_LONG)
			cc_set_errno(CC_ERANGE); /* POSIX: buffer too small */
		if (alloced)
			free(out);
		return (STRPTR)NULL;
	}
	return out;
}

/*
 * The lock a program starts with belongs to the Shell or to Workbench, which
 * use it again after the program ends, so it is remembered and never
 * unlocked.  ClearSTDIO puts it back: a program changes its own directory,
 * not that of the Shell it was started from.
 */
LONG __ASM__ __SAVE_DS__ chdir(
	__REG__(a0, STRPTR path))
{
	cc_task_UserData *ud;
	struct FileInfoBlock *fib;
	BPTR lock;
	BPTR old;
	LONG ok;
	LONG isdir;
	LONG err;

	cc_check_break();

	ud = cc_get_ud();
	if (ud == (cc_task_UserData *)NULL || path == (STRPTR)NULL)
	{
		cc_set_errno(CC_EINVAL);
		return -1L;
	}

	lock = Lock(path, ACCESS_READ);
	if (lock == (BPTR)NULL)
	{
		cc_fail_io(IoErr());
		return -1L;
	}

	/* CurrentDir() accepts the lock of a file without complaint. */
	fib = (struct FileInfoBlock *)AllocMem(
		sizeof(struct FileInfoBlock), MEMF_CLEAR);
	if (fib == (struct FileInfoBlock *)NULL)
	{
		UnLock(lock);
		cc_set_errno(CC_ENOMEM);
		return -1L;
	}
	ok = Examine(lock, fib);
	err = IoErr();
	isdir = (LONG)(fib->fib_DirEntryType > 0);
	FreeMem(fib, sizeof(struct FileInfoBlock));
	if (!ok || !isdir)
	{
		UnLock(lock);
		if (!ok)
			cc_fail_io(err);
		else
			cc_set_errno(CC_ENOTDIR);
		return -1L;
	}

	old = CurrentDir(lock);
	if (!ud->cwd_changed)
	{
		ud->cwd_orig = old;
		ud->cwd_changed = 1L;
	}
	else if (old == ud->cwd_ours)
		UnLock(old);
	/* else: the program called CurrentDir() itself; old is its lock. */
	ud->cwd_ours = lock;
	return 0L;
}

STRPTR __ASM__ __SAVE_DS__ realpath(
	__REG__(a0, STRPTR path),
	__REG__(a1, STRPTR resolved))
{
	BPTR lock;
	STRPTR out;
	LONG alloced;
	LONG err;
	LONG size;
	ULONG room;
	cc_check_break();

	if (path == (STRPTR)NULL)
	{
		cc_set_errno(CC_EINVAL);
		return (STRPTR)NULL;
	}

	alloced = 0;
	out = resolved;
	if (out == (STRPTR)NULL)
	{
		out = (STRPTR)malloc((ULONG)CC_PATH_MAX);
		if (out == (STRPTR)NULL)
		{
			cc_set_errno(CC_ENOMEM);
			return (STRPTR)NULL;
		}
		alloced = 1;
	}
	else if (!cc_buf_arg((STRPTR)"realpath", (APTR)out, 1UL))
		return (STRPTR)NULL;

	/* A heap block may be smaller than PATH_MAX, if the name fits. */
	size = CC_PATH_MAX;
	room = cc_block_room((APTR)out);
	if (room < (ULONG)size)
		size = (LONG)room;

	lock = Lock(path, ACCESS_READ);
	if (lock == NULL)
	{
		cc_fail_io(IoErr());
		if (alloced)
			free(out);
		return (STRPTR)NULL;
	}

	if (!NameFromLock(lock, out, size))
	{
		err = IoErr();
		UnLock(lock);
		cc_fail_io(err);
		if (alloced)
			free(out);
		else if (err == ERROR_LINE_TOO_LONG && size < CC_PATH_MAX)
			cc_panic((STRPTR)"realpath", (APTR)out,
				(STRPTR)"the name does not fit into this block");
		return (STRPTR)NULL;
	}
	UnLock(lock);
	return out;
}

LONG __ASM__ __SAVE_DS__ mkdir(
	__REG__(a0, STRPTR path),
	__REG__(d0, LONG mode))
{
	BPTR lock;
	cc_check_break();

	(void)mode; /* Amiga CreateDir has no POSIX mode bits */

	if (path == (STRPTR)NULL)
	{
		cc_set_errno(CC_EINVAL);
		return -1L;
	}

	lock = CreateDir(path);
	if (lock == NULL)
	{
		cc_fail_io(IoErr());
		return -1L;
	}
	UnLock(lock);
	return 0L;
}

LONG __ASM__ __SAVE_DS__ rmdir(
	__REG__(a0, STRPTR path))
{
	BPTR lock;
	struct FileInfoBlock *fib;
	LONG ok;
	LONG err;
	LONG isdir;
	cc_check_break();

	if (path == (STRPTR)NULL)
	{
		cc_set_errno(CC_EINVAL);
		return -1L;
	}

	lock = Lock(path, ACCESS_READ);
	if (lock == NULL)
	{
		cc_fail_io(IoErr());
		return -1L;
	}

	fib = (struct FileInfoBlock *)AllocMem(
		sizeof(struct FileInfoBlock), MEMF_CLEAR);
	if (fib == (struct FileInfoBlock *)NULL)
	{
		UnLock(lock);
		cc_set_errno(CC_ENOMEM);
		return -1L;
	}

	ok = Examine(lock, fib);
	err = IoErr();
	UnLock(lock);
	isdir = (LONG)(fib->fib_DirEntryType > 0);
	FreeMem(fib, sizeof(struct FileInfoBlock));
	if (!ok)
	{
		cc_fail_io(err);
		return -1L;
	}
	if (!isdir)
	{
		cc_set_errno(CC_ENOTDIR);
		return -1L;
	}

	if (!DeleteFile(path))
	{
		cc_fail_io(IoErr());
		return -1L;
	}
	return 0L;
}

LONG __ASM__ __SAVE_DS__ chmod(
	__REG__(a0, STRPTR path),
	__REG__(d0, LONG mode))
{
	ULONG prot;
	cc_check_break();

	if (path == (STRPTR)NULL)
	{
		cc_set_errno(CC_EINVAL);
		return -1L;
	}

	/*
	 * Map low 9 Unix permission bits onto inverted Amiga FIBF_* flags.
	 * Owner rwx -> absence of FIBF_READ/WRITE/EXECUTE.
	 */
	prot = 0UL;
	if ((mode & 0400L) == 0L)
		prot |= (ULONG)FIBF_READ;
	if ((mode & 0200L) == 0L)
		prot |= (ULONG)FIBF_WRITE;
	if ((mode & 0100L) == 0L)
		prot |= (ULONG)FIBF_EXECUTE;

	if (!SetProtection(path, (LONG)prot))
	{
		cc_fail_io(IoErr());
		return -1L;
	}
	return 0L;
}

LONG __ASM__ __SAVE_DS__ utime(
	__REG__(a0, STRPTR path),
	__REG__(a1, APTR times))
{
	struct DateStamp ds;
	LONG *tp;
	LONG secs;
	cc_check_break();

	if (path == (STRPTR)NULL)
	{
		cc_set_errno(CC_EINVAL);
		return -1L;
	}

	/* struct utimbuf { long actime; long modtime; } - Amiga epoch seconds. */
	if (times == (APTR)NULL)
	{
		DateStamp(&ds);
	}
	else
	{
		tp = (LONG *)times;
		secs = tp[1]; /* modtime */
		if (secs < 0L)
			secs = 0L;
		ds.ds_Days = secs / 86400L;
		secs = secs % 86400L;
		ds.ds_Minute = secs / 60L;
		ds.ds_Tick = (secs % 60L) * 50L;
	}

	if (!SetFileDate(path, &ds))
	{
		cc_fail_io(IoErr());
		return -1L;
	}
	return 0L;
}

LONG __ASM__ __SAVE_DS__ fstat(
	__REG__(d0, LONG fd),
	__REG__(a0, APTR buf))
{
	cc_task_UserData *ud;
	cc_FileDesc *desc;
	struct FileInfoBlock *fib;
	LONG ok;
	LONG err;
	cc_check_break();

	if (buf == (APTR)NULL)
	{
		cc_set_errno(CC_EINVAL);
		return -1L;
	}

	if (!cc_buf_arg((STRPTR)"fstat", buf, sizeof(cc_stat)))
		return -1L;
	fib = (struct FileInfoBlock *)AllocMem(sizeof(struct FileInfoBlock), MEMF_CLEAR);
	if (fib == (struct FileInfoBlock *)NULL)
	{
		cc_set_errno(CC_ENOMEM);
		return -1L;
	}

	ud = cc_get_ud();
	desc = cc_fd_enter(ud, fd, (STRPTR)NULL);
	if (desc == (cc_FileDesc *)NULL)
	{
		FreeMem(fib, sizeof(struct FileInfoBlock));
		if (ud != (cc_task_UserData *)NULL && ud->late_panic)
		{
			ud->late_panic = 0;
			cc_panic((STRPTR)"fstat", (APTR)NULL,
				(STRPTR)"this number is not an open descriptor");
		}
		return -1L;
	}

	ok = ExamineFH(desc->fh, fib);
	err = IoErr();
	cc_fd_leave(ud, desc);
	if (!ok)
	{
		FreeMem(fib, sizeof(struct FileInfoBlock));
		cc_fail_io(err);
		return -1L;
	}

	/* Match historic stat_() fullness for fd-based queries. */
	cc_stat_from_fib(fib, (cc_stat *)buf, 1L);
	FreeMem(fib, sizeof(struct FileInfoBlock));
	return 0L;
}

/* Softlink bodies kept for future ccposix.lib; not in FuncTab. */
LONG __ASM__ __SAVE_DS__ symlink(
	__REG__(a0, STRPTR target),
	__REG__(a1, STRPTR linkpath))
{
	cc_check_break();
	if (target == (STRPTR)NULL || linkpath == (STRPTR)NULL)
	{
		cc_set_errno(CC_EINVAL);
		return -1L;
	}

	/* soft != 0: dest is a pointer to the link text (dos MakeLink). */
	if (!MakeLink(linkpath, (LONG)target, 1L))
	{
		cc_fail_io(IoErr());
		return -1L;
	}
	return 0L;
}

LONG __ASM__ __SAVE_DS__ readlink(
	__REG__(a0, STRPTR path),
	__REG__(a1, STRPTR buf),
	__REG__(d0, LONG bufsiz))
{
	struct DevProc *dp;
	STRPTR namepart;
	LONG ok;
	LONG len;
	LONG err;
	cc_check_break();

	if (path == (STRPTR)NULL || buf == (STRPTR)NULL || bufsiz <= 0L)
	{
		cc_set_errno(CC_EINVAL);
		return -1L;
	}

	if (!cc_buf_arg((STRPTR)"readlink", (APTR)buf, (ULONG)bufsiz))
		return -1L;

	dp = GetDeviceProc(path, (struct DevProc *)NULL);
	if (dp == (struct DevProc *)NULL)
	{
		cc_fail_io(IoErr());
		return -1L;
	}

	namepart = FilePart(path);
	ok = ReadLink(dp->dvp_Port, dp->dvp_Lock, namepart, buf, (ULONG)bufsiz);
	err = IoErr();
	FreeDeviceProc(dp);
	if (!ok)
	{
		cc_fail_io(err);
		return -1L;
	}

	len = 0L;
	while (len < bufsiz && buf[len] != '\0')
		len++;
	return len;
}

/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 amigazen project
 */

/*
 * support.c - stdio setup, argv parsing, and strerror for cclib.library
 *
 * SetSTDIO attaches cc_task_UserData to the current task.  SetupSTDIO
 * wires application globals, parses CLI/WB args, and opens stdin/out/err.
 *
 * One root session per program.  A thread created by ccpthread.lib finds
 * its creator's session planted in tc_UserData, and SetSTDIO makes it a
 * member of that program instead of starting a new one.
 */

#include <exec/types.h>
#include <exec/tasks.h>
#include <exec/memory.h>
#include <dos/dos.h>
#include <dos/dosextens.h>
#include <dos/var.h>
#include <workbench/workbench.h>
#include <workbench/startup.h>

#include <proto/exec.h>
#include <proto/dos.h>

#include "private/cc_internal.h"
#include "cclib_funcs.h"

#include <proto/icon.h>

/*
 * Opened by the first wb_parse and shared by every program from then on;
 * closed at library expunge.
 */
struct Library *IconBase;

static void cc_list_init(cc_list *l)
{
	l->first = (cc_node *)NULL;
	l->last = (cc_node *)NULL;
	l->length = 0;
}

/* True if c is a CLI whitespace separator. */
static int cc_is_space(char c)
{
	if (c == ' ' || c == '\t' || c == '\n' || c == '\r')
		return 1;
	return 0;
}

/*
 * Attach a dos BPTR to one of descriptors 0..2 and make a FILE for it.
 * mode should include CC_O_STDIO for CLI Input/Output/ErrorOutput.  If
 * share is non-NULL, use that FileDesc (same BPTR, Close once when its last
 * descriptor goes) so stdout and stderr stay distinct descriptors and
 * distinct FILE* when ErrorOutput() equals Output().
 */
static cc_FILE *cc_make_std_stream(
	cc_task_UserData *ud,
	BPTR fh,
	short mode,
	LONG want,
	cc_FileDesc *share)
{
	cc_task_UserData *root;
	cc_FileDesc *desc;
	cc_FILE *fp;
	LONG fd;
	LONG busy;

	if (fh == (BPTR)NULL)
		return (cc_FILE *)NULL;
	root = ud->root;

	/* A second SetupSTDIO replaces what the first one attached. */
	cc_lock(ud);
	busy = (LONG)(root->tab->slot[want].desc != (cc_FileDesc *)NULL);
	cc_unlock(ud);
	if (busy)
		(void)cc_close_fd(ud, want, (STRPTR)NULL);

	cc_lock(ud);
	fp = cc_file_new(root);
	desc = share;
	if (fp != (cc_FILE *)NULL && desc == (cc_FileDesc *)NULL)
		desc = cc_fd_new(root, fh, mode);
	if (fp != (cc_FILE *)NULL && desc != (cc_FileDesc *)NULL)
	{
		/* The slot was emptied above, so this is exactly want. */
		fd = cc_fd_bind(root, desc, want);
		fp->_unit = fd;
	}
	cc_unlock(ud);
	/* Without a descriptor every call on the stream fails with EBADF. */
	return fp;
}

/* FileDesc behind a standard descriptor, for BPTR sharing. */
static cc_FileDesc *cc_std_desc(cc_task_UserData *ud, cc_FILE *fp)
{
	if (fp == (cc_FILE *)NULL || fp->_unit < 0L)
		return (cc_FileDesc *)NULL;
	return ud->root->tab->slot[CC_FD_SLOT(fp->_unit)].desc;
}

/*
 * Settings for finding bugs, from the variable CCLIB (local or global):
 *   leaks      report at the end what was not freed or is damaged
 *   malloc=n   the nth allocation of the program fails
 *   open=n     the nth file it opens cannot be opened
 * in any order, separated by spaces or commas.  Anything else is ignored.
 */
static void cc_debug_init(cc_task_UserData *root, struct Task *task)
{
	static char *names[] = { "leaks", "malloc=", "open=" };
	struct Process *pr;
	char buf[80];
	char *p;
	char *w;
	APTR win;
	LONG ioerr;
	LONG got;
	LONG i;
	LONG n;

	if (task->tc_Node.ln_Type != NT_PROCESS
	    || DOSBase == (struct DosLibrary *)NULL
	    || ((struct Library *)DOSBase)->lib_Version < 36)
		return;

	/* ENV: may not be assigned; nobody wants a requester about that. */
	pr = (struct Process *)task;
	ioerr = IoErr();
	win = pr->pr_WindowPtr;
	pr->pr_WindowPtr = (APTR)-1L;
	got = GetVar((STRPTR)"CCLIB", (STRPTR)buf, (LONG)sizeof(buf), 0L);
	pr->pr_WindowPtr = win;
	SetIoErr(ioerr);
	if (got <= 0L)
		return;

	p = buf;
	while (*p != '\0')
	{
		if (cc_is_space(*p) || *p == ',')
		{
			p++;
			continue;
		}
		for (i = 0L; i < 3L; i++)
		{
			w = names[i];
			n = 0L;
			while (w[n] != '\0' && (p[n] | 0x20) == (w[n] | 0x20))
				n++;
			if (w[n] != '\0')
				continue;
			p += n;
			n = 0L;
			while (*p >= '0' && *p <= '9' && n < 100000000L)
			{
				n = n * 10L + (LONG)(*p - '0');
				p++;
			}
			if (i == 0L)
				root->tab->debug_leaks = 1L;
			else if (i == 1L)
				root->tab->fail_malloc = n;
			else
				root->tab->fail_open = n;
			break;
		}
		while (*p != '\0' && *p != ',' && !cc_is_space(*p))
			p++;
	}
}

LONG __ASM__ __SAVE_DS__ SetSTDIO(void)
{
	struct Task *task;
	cc_task_UserData *ud;
	cc_task_UserData *root;
	APTR old;

	task = FindTask((STRPTR)NULL);
	if (task == (struct Task *)NULL)
		return 0;

	/*
	 * A valid session that belongs to another task was planted by
	 * pthread_create: join that program.  Our own session here means the
	 * program was started by RunCommand from inside another cclib program;
	 * that is a new program, and old_ud restores the outer one.
	 */
	old = task->tc_UserData;
	root = (cc_task_UserData *)NULL;
	if (cc_ud_valid(old) && ((cc_task_UserData *)old)->parent != task)
		root = ((cc_task_UserData *)old)->root;

	ud = (cc_task_UserData *)AllocMem(sizeof(cc_task_UserData), MEMF_CLEAR | MEMF_PUBLIC);
	if (ud == (cc_task_UserData *)NULL)
		return 0;

	if (root == (cc_task_UserData *)NULL)
	{
		if (!cc_heap_open(ud))
		{
			FreeMem(ud, sizeof(cc_task_UserData));
			return 0;
		}
		InitSemaphore(&ud->lock);
		ud->root = ud;
		ud->users = 1L;
		ud->old_ud = old;
	}
	else
	{
		ud->root = root;
		ud->old_ud = (APTR)NULL;
		/*
		 * From here on the program's locks are real.  Its other tasks
		 * cannot be inside the library with the no-op version: either
		 * threads exist already and this is set, or the only other
		 * task is waiting in pthread_create for us.
		 */
		Forbid();
		root->users++;
		root->threaded = 1L;
		Permit();
	}
	cc_locale_init(ud);

	ud->magic = CC_UD_MAGIC;
	ud->self = ud;
	ud->sp_lower = task->tc_SPLower;
	ud->sp_upper = task->tc_SPUpper;
	ud->parent = task;

	cc_list_init(&ud->RAM);
	cc_list_init(&ud->OpenFiles);
	cc_list_init(&ud->StreamFiles);
	cc_list_init(&ud->Children);

	ud->base.s.ptr = &ud->base;
	ud->base.s.size = 0;
	ud->allocp = &ud->base;
	ud->lastfree.ptr = (APTR)NULL;
	ud->lastfree.size = 0;

	ud->blocksize = (LONG *)NULL;
	ud->errno_p = (int *)NULL;
	ud->abort_func = (cc_ABORT_FUNC)NULL;
	ud->wbmsg = (APTR)NULL;
	ud->_argc = 0;
	ud->_arg_len = 0;
	ud->_argv = (char **)NULL;
	ud->_arg_lin = (char *)NULL;
	ud->scanpoint = (char *)NULL;
	ud->tempname = (char *)NULL;
	ud->scnlast = 0;
	ud->start = 0;
	ud->scdir_mem = (APTR)NULL;
	ud->getenv_mem = (APTR)NULL;
	ud->exeport = (struct MsgPort *)NULL;
	ud->mathbase = (APTR)NULL;
	ud->stdin_p = (cc_FILE **)NULL;
	ud->stdout_p = (cc_FILE **)NULL;
	ud->stderr_p = (cc_FILE **)NULL;
	ud->scnfp = (APTR)NULL;
	ud->rand_seed = 1UL;
	ud->open_dirs = (APTR)NULL;
	ud->thr_ctx = (APTR)NULL;
	ud->thr_teardown = (void __stdargs (*)(APTR))NULL;
	ud->clearing = 0;
	ud->panic_mode = 0; /* CC_PANIC_ABORT */
	ud->panic_pad = 0;
	ud->ext = CC_UD_EXT;
	cc_stack_mark(ud, task);

	cc_session_add(ud);
	task->tc_UserData = (APTR)ud;
	if (ud->root == ud)
		cc_debug_init(ud, task);
	return 1;
}

APTR __ASM__ __SAVE_DS__ GetSTDIO(void)
{
	return (APTR)cc_get_ud();
}

void __ASM__ __SAVE_DS__ SetAbortFunc(
	__REG__(a0, APTR abortfunc))
{
	cc_task_UserData *ud;

	ud = cc_get_ud();
	if (ud == (cc_task_UserData *)NULL)
		return;
	ud->abort_func = (cc_ABORT_FUNC)abortfunc;
}

void __ASM__ __SAVE_DS__ ClearAbortFunc(void)
{
	cc_task_UserData *ud;

	ud = cc_get_ud();
	if (ud == (cc_task_UserData *)NULL)
		return;
	ud->abort_func = (cc_ABORT_FUNC)NULL;
}

LONG __ASM__ __SAVE_DS__ SetPanicMode(
	__REG__(d0, LONG mode))
{
	cc_task_UserData *ud;
	LONG prev;

	ud = cc_get_ud();
	if (ud == (cc_task_UserData *)NULL)
		return 0L;
	prev = (LONG)ud->panic_mode;
	if (mode == 1L)
		ud->panic_mode = 1; /* CC_PANIC_HOOK */
	else
		ud->panic_mode = 0; /* CC_PANIC_ABORT */
	return prev;
}

LONG __ASM__ __SAVE_DS__ GetPanicMode(void)
{
	cc_task_UserData *ud;

	ud = cc_get_ud();
	if (ud == (cc_task_UserData *)NULL)
		return 0L;
	return (LONG)ud->panic_mode;
}

/*
 * Close every stream and descriptor of the program.  Flushes dirty buffers
 * and deletes tmpfile paths.  CLI Input/Output handles (CC_O_STDIO) are not
 * passed to dos Close().
 */
void __ASM__ __SAVE_DS__ closeall(void)
{
	cc_task_UserData *ud;

	ud = cc_get_ud();
	if (ud == (cc_task_UserData *)NULL)
		return;
	cc_close_all(ud);
}

/* Give back everything the program shares.  No other task is left. */
static void cc_free_root(cc_task_UserData *ud)
{
	cc_task_UserData *root;
	cc_DIR *d;
	cc_QuarEnt *q;
	LONG i;

	root = ud->root;
	/*
	 * Drain open DIR list without closedir LVO: a failed closedir
	 * (forged/stale) would leave open_dirs unchanged and spin forever.
	 */
	while (root->open_dirs != (APTR)NULL)
	{
		d = (cc_DIR *)root->open_dirs;
		root->open_dirs = (APTR)d->next;
		if (d->fib != (struct FileInfoBlock *)NULL)
			FreeMem(d->fib, sizeof(struct FileInfoBlock));
		if (d->lock != NULL)
			UnLock(d->lock);
		d->magic = CC_DIR_POISON;
		FreeMem(d, sizeof(cc_DIR));
	}

	/*
	 * The report comes behind everything the program has printed, but
	 * while its console is still open.
	 */
	if (root->tab->debug_leaks)
	{
		(void)cc_flush_all(ud, 1L);
		cc_heap_report(root);
	}
	cc_close_all(ud);
	cc_heap_close(root);

	for (i = 0L; i < CC_QUARANTINE; i++)
	{
		q = &root->tab->quar[i];
		if (q->mem != (APTR)NULL)
			FreeMem(q->mem, q->size);
	}
	FreeMem(root->tab, sizeof(cc_SessTab));
	root->tab = (cc_SessTab *)NULL;
}

void __ASM__ __SAVE_DS__ ClearSTDIO(void)
{
	struct Task *task;
	cc_task_UserData *ud;
	cc_task_UserData *root;
	LONG last;

	/*
	 * Run pthread teardown while abort_func is still armed so a bad
	 * destructor can still panic/abort; disarm before anything shared is
	 * touched.
	 */
	ud = cc_get_ud();
	if (ud == (cc_task_UserData *)NULL)
		return;
	task = ud->parent;
	root = ud->root;

	if (ud->clearing)
		return;
	ud->clearing = 1;

	/*
	 * Static ccpthread session hook.  Require both slots: a lone non-NULL
	 * teardown after a partial library rebuild would jump into garbage.
	 */
	if (ud->thr_ctx != (APTR)NULL &&
	    ud->thr_teardown != (void __stdargs (*)(APTR))NULL)
	{
		(*ud->thr_teardown)(ud->thr_ctx);
		ud->thr_teardown = (void __stdargs (*)(APTR))NULL;
		ud->thr_ctx = (APTR)NULL;
	}

	ud->abort_func = (cc_ABORT_FUNC)NULL;

	/*
	 * This task's own things first.  atexit handlers are CRT-owned and
	 * must already have run.
	 */
	scdir_clean();
	(void)kill_children();
	if (ud->getenv_mem != (APTR)NULL)
	{
		FreeMem(ud->getenv_mem, CC_GETENV_BUFLEN);
		ud->getenv_mem = (APTR)NULL;
	}
	if (ud->exeport != (struct MsgPort *)NULL)
	{
		DeleteMsgPort(ud->exeport);
		ud->exeport = (struct MsgPort *)NULL;
	}
	cc_restore_cwd(ud);

	/*
	 * If main ends while detached threads still run, write out what is
	 * buffered but leave the shared part to the last of them.  The
	 * pointers into the program's own variables are dropped: that memory
	 * goes away with the program.  This happens before we give up our
	 * claim on the root, because afterwards the root may be gone.
	 */
	Forbid();
	last = (LONG)(root->users == 1L);
	Permit();
	if (!last && ud == root)
	{
		(void)cc_flush_all(ud, 1L);
		root->stdin_p = (cc_FILE **)NULL;
		root->stdout_p = (cc_FILE **)NULL;
		root->stderr_p = (cc_FILE **)NULL;
		root->errno_p = (int *)NULL;
		root->blocksize = (LONG *)NULL;
		root->trace_dump = (void (*)(void))NULL;
		root->trace_addr = (void __stdargs (*)(APTR))NULL;
	}

	/* Drop locale before FreeMem(ud); no-op while locale stays "C". */
	cc_locale_clear(ud);

	/*
	 * When the root leaves before its threads, the last of them frees the
	 * root's block, possibly right after this Permit().  So everything that
	 * still needs ud is done before.  The last user keeps its session a
	 * little longer: cc_free_root works through the library's own calls.
	 */
	Forbid();
	root->users--;
	last = (LONG)(root->users == 0L);
	if (!last)
	{
		/* Leave the slot alone if the application changed it. */
		if (task->tc_UserData == (APTR)ud)
			task->tc_UserData = ud->old_ud;
		cc_session_remove(ud);
	}
	Permit();
	if (last)
	{
		cc_free_root(ud);
		if (task->tc_UserData == (APTR)ud)
			task->tc_UserData = ud->old_ud;
		cc_session_remove(ud);
	}

	if (last && root != ud)
	{
		root->magic = 0UL;
		FreeMem(root, sizeof(cc_task_UserData));
	}
	if (ud != root || last)
	{
		ud->magic = 0UL;
		FreeMem(ud, sizeof(cc_task_UserData));
	}
	/* Next session starts with clearing=0 in its own block. */
}

/*
 * Copy the next CLI argument to dst (NULL: only measure) and return the
 * position after it, or NULL when none is left.  *len gets its length.
 *
 * Quoting follows ReadArgs(): an argument that starts with " runs to the
 * closing " and may contain spaces or be empty.  Inside quotes * escapes:
 * *" is a quote, ** an asterisk, *N a newline, *E an escape.  Quotes later
 * in a word, and asterisks outside quotes (patterns), are ordinary.
 */
static STRPTR cc_next_arg(STRPTR p, STRPTR lim, char *dst, LONG *len)
{
	LONG n;
	char c;

	while (p < lim && cc_is_space((char)*p))
		p++;
	if (p >= lim)
		return (STRPTR)NULL;

	n = 0L;
	if (*p != '"')
	{
		while (p < lim && !cc_is_space((char)*p))
		{
			if (dst != (char *)NULL)
				dst[n] = (char)*p;
			n++;
			p++;
		}
		*len = n;
		return p;
	}

	p++;
	/* An unterminated quote ends with the command line. */
	while (p < lim && *p != '"' && *p != '\n')
	{
		c = (char)*p;
		if (c == '*' && p + 1 < lim && p[1] != '\n')
		{
			p++;
			c = (char)*p;
			if (c == 'N' || c == 'n')
				c = '\n';
			else if (c == 'E' || c == 'e')
				c = (char)27;
		}
		if (dst != (char *)NULL)
			dst[n] = c;
		n++;
		p++;
	}
	if (p < lim && *p == '"')
		p++;
	*len = n;
	return p;
}

void __ASM__ __SAVE_DS__ cli_parse(
	__REG__(a0, APTR ud),
	__REG__(d0, LONG alen),
	__REG__(a1, STRPTR aptr))
{
	cc_task_UserData *u;
	struct Process *pr;
	struct CommandLineInterface *cli;
	UBYTE *bname;
	STRPTR p;
	STRPTR lim;
	LONG namelen;
	LONG i;
	LONG argc;
	LONG len;
	LONG text;
	LONG need;
	char *store;
	char **argv;
	char *dst;
	LONG argi;

	u = (cc_task_UserData *)ud;
	if (u == (cc_task_UserData *)NULL)
		return;

	u->_argc = 0;
	u->_argv = (char **)NULL;
	u->_arg_lin = (char *)NULL;
	u->_arg_len = (short)alen;

	/* Count with the same scanner that splits, so they cannot disagree. */
	argc = 1; /* argv[0] = command name */
	text = 1L;
	lim = aptr;
	if (aptr != (STRPTR)NULL && alen > 0)
		lim = aptr + alen;
	p = aptr;
	while (p != (STRPTR)NULL)
	{
		p = cc_next_arg(p, lim, (char *)NULL, &len);
		if (p != (STRPTR)NULL)
		{
			argc++;
			text += len + 1L;
		}
	}

	/* Resolve argv[0] from the CLI command name BSTR when possible. */
	namelen = 0;
	bname = (UBYTE *)NULL;
	pr = (struct Process *)FindTask((STRPTR)NULL);
	if (pr != (struct Process *)NULL && pr->pr_CLI != (BPTR)NULL) {
		cli = (struct CommandLineInterface *)BADDR(pr->pr_CLI);
		if (cli != (struct CommandLineInterface *)NULL
		    && cli->cli_CommandName != (BPTR)NULL) {
			bname = (UBYTE *)BADDR(cli->cli_CommandName);
			namelen = (LONG)bname[0];
		}
	}
	if (namelen <= 0) {
		namelen = 0;
	}

	need = (LONG)((ULONG)(argc + 1) * sizeof(char *))
	    + namelen + 1 + text;

	store = (char *)cc_heap_get(u, (ULONG)need, CC_BLK_OWN);
	if (store == (char *)NULL)
		return;

	argv = (char **)store;
	dst = store + (ULONG)(argc + 1) * sizeof(char *);

	/* argv[0] */
	argv[0] = dst;
	if (bname != (UBYTE *)NULL && namelen > 0) {
		i = 0;
		while (i < namelen) {
			dst[i] = (char)bname[i + 1];
			i++;
		}
		dst[namelen] = '\0';
		dst += namelen + 1;
	} else {
		dst[0] = '\0';
		dst++;
	}

	argi = 1;
	u->_arg_lin = dst;
	p = aptr;
	while (p != (STRPTR)NULL && argi < argc)
	{
		p = cc_next_arg(p, lim, dst, &len);
		if (p == (STRPTR)NULL)
			break;
		dst[len] = '\0';
		argv[argi] = dst;
		argi++;
		dst += len + 1L;
	}

	argv[argi] = (char *)NULL;
	u->_argc = (short)argi;
	u->_argv = argv;
}

LONG __ASM__ __SAVE_DS__ wb_parse(
	__REG__(a0, APTR ud),
	__REG__(a1, APTR wbm))
{
	cc_task_UserData *u;
	struct WBStartup *wb;
	struct WBArg *arg;
	struct DiskObject *dobj;
	struct Library *lib;
	STRPTR window;
	BPTR olddir;
	BPTR fh;
	LONG ok;

	u = (cc_task_UserData *)ud;
	wb = (struct WBStartup *)wbm;
	ok = 0;

	if (u == (cc_task_UserData *)NULL || wb == (struct WBStartup *)NULL)
		return 0;
	if (wb->sm_NumArgs < 1 || wb->sm_ArgList == (struct WBArg *)NULL)
		return 0;

	arg = &wb->sm_ArgList[0];
	u->wbmsg = (APTR)wb;

	/* Build argv from WB arg list (argv[0] = tool name). */
	{
		LONG argc;
		LONG i;
		LONG need;
		char *store;
		char **argv;
		char *dst;
		LONG nlen;
		char *nm;

		argc = (LONG)wb->sm_NumArgs;
		if (argc < 1)
			argc = 1;

		need = (LONG)((ULONG)(argc + 1) * sizeof(char *));
		i = 0;
		while (i < argc) {
			nm = wb->sm_ArgList[i].wa_Name;
			nlen = 0;
			if (nm != (char *)NULL) {
				while (nm[nlen] != '\0')
					nlen++;
			}
			need += nlen + 1;
			i++;
		}

		store = (char *)cc_heap_get(u, (ULONG)need, CC_BLK_OWN);
		if (store != (char *)NULL) {
			argv = (char **)store;
			dst = store + (ULONG)(argc + 1) * sizeof(char *);
			i = 0;
			while (i < argc) {
				nm = wb->sm_ArgList[i].wa_Name;
				argv[i] = dst;
				if (nm != (char *)NULL) {
					nlen = 0;
					while (nm[nlen] != '\0') {
						dst[nlen] = nm[nlen];
						nlen++;
					}
					dst[nlen] = '\0';
					dst += nlen + 1;
				} else {
					*dst = '\0';
					dst++;
				}
				i++;
			}
			argv[argc] = (char *)NULL;
			u->_argc = (short)argc;
			u->_argv = argv;
		}
	}

	if (IconBase == (struct Library *)NULL)
	{
		/* Two programs may be here at once: one base is published and
		 * the other opener closes its own copy again.
		 */
		lib = OpenLibrary((STRPTR)"icon.library", 0L);
		if (lib == (struct Library *)NULL)
			return 0;
		Forbid();
		if (IconBase == (struct Library *)NULL)
		{
			IconBase = lib;
			lib = (struct Library *)NULL;
		}
		Permit();
		if (lib != (struct Library *)NULL)
			CloseLibrary(lib);
	}

	olddir = (BPTR)NULL;
	if (arg->wa_Lock != (BPTR)NULL)
		olddir = CurrentDir(arg->wa_Lock);

	dobj = GetDiskObject(arg->wa_Name);

	if (olddir != (BPTR)NULL)
		CurrentDir(olddir);

	if (dobj == (struct DiskObject *)NULL)
		return 0;

	window = FindToolType(dobj->do_ToolTypes, (STRPTR)"WINDOW");
	if (window != (STRPTR)NULL) {
		fh = Open(window, MODE_NEWFILE);
		if (fh != (BPTR)NULL) {
			SelectInput(fh);
			SelectOutput(fh);
			ok = 1;
		}
	}

	FreeDiskObject(dobj);
	return ok;
}

LONG __ASM__ __SAVE_DS__ SetupSTDIO(
	__REG__(a0, APTR stdin_p),
	__REG__(a1, APTR stdout_p),
	__REG__(a2, APTR stderr_p),
	__REG__(a3, APTR errno_p),
	__REG__(a4, APTR blocksize_p),
	__REG__(a5, APTR type_p),
	__REG__(d0, APTR mathbase),
	__REG__(d1, LONG alen),
	__REG__(d2, STRPTR aptr),
	__REG__(d3, APTR wbm),
	__REG__(d4, APTR exitfunc))
{
	cc_task_UserData *ud;
	cc_task_UserData *root;
	BPTR in_fh;
	BPTR out_fh;
	BPTR err_fh;
	cc_FILE *fp_in;
	cc_FILE *fp_out;
	cc_FILE *fp_err;
	cc_FileDesc *fd_in;
	cc_FileDesc *fd_out;
	short stdio_bit;
	LONG have_io;

	ud = cc_get_ud();
	if (ud == (cc_task_UserData *)NULL) {
		if (!SetSTDIO())
			return 0;
		ud = cc_get_ud();
		if (ud == (cc_task_UserData *)NULL)
			return 0;
	}

	root = ud->root;
	ud->stdin_p = (cc_FILE **)stdin_p;
	ud->stdout_p = (cc_FILE **)stdout_p;
	ud->stderr_p = (cc_FILE **)stderr_p;
	ud->errno_p = (int *)errno_p;
	ud->blocksize = (LONG *)blocksize_p;
	ud->mathbase = mathbase;
	ud->abort_func = (cc_ABORT_FUNC)exitfunc;
	ud->wbmsg = wbm;

	if (type_p != (APTR)NULL)
		*((char **)type_p) = (char *)cc_ctype_tab;

	if (ud->errno_p != (int *)NULL)
		*ud->errno_p = 0;

	if (root != ud)
	{
		/*
		 * A thread.  The program's arguments and streams exist
		 * already; hand out the same ones.
		 */
		ud->_argc = root->_argc;
		ud->_argv = root->_argv;
		ud->_arg_lin = root->_arg_lin;
		ud->_arg_len = root->_arg_len;
		if (stdin_p != (APTR)NULL)
			*((cc_FILE **)stdin_p) = cc_std_stream(ud, CC_STD_IN);
		if (stdout_p != (APTR)NULL)
			*((cc_FILE **)stdout_p) = cc_std_stream(ud, CC_STD_OUT);
		if (stderr_p != (APTR)NULL)
			*((cc_FILE **)stderr_p) = cc_std_stream(ud, CC_STD_ERR);
		return 1;
	}

	have_io = 1;
	if (wbm != (APTR)NULL) {
		/*
		 * wb_parse returns 0 when there is no WINDOW= tooltype.  The CRT
		 * may already have SelectInput/Output of __stdiowin.  Attach those
		 * handles.  Skip stdio only when Workbench left both unset.
		 */
		(void)wb_parse(ud, wbm);
		if (Input() == (BPTR)NULL && Output() == (BPTR)NULL)
			have_io = 0;
	} else {
		cli_parse(ud, alen, aptr);
	}

	if (stdin_p != (APTR)NULL)
		*((cc_FILE **)stdin_p) = (cc_FILE *)NULL;
	if (stdout_p != (APTR)NULL)
		*((cc_FILE **)stdout_p) = (cc_FILE *)NULL;
	if (stderr_p != (APTR)NULL)
		*((cc_FILE **)stderr_p) = (cc_FILE *)NULL;

	if (!have_io)
		return 1;

	in_fh = Input();
	out_fh = Output();
	err_fh = out_fh;
	/*
	 * stderr from dos.library ErrorOutput() (V37+).  Autodoc: when the
	 * process error stream is unset, ErrorOutput() returns Output().
	 * Always wrap as a distinct FILE* (share FileDesc when BPTRs match)
	 * so fclose(stderr) cannot destroy stdout — AC / hosted-C habit.
	 * See https://developer.amigaos3.net/autodocs/dos.library/ErrorOutput.html
	 */
	if (DOSBase != (struct DosLibrary *)NULL
	    && ((struct Library *)DOSBase)->lib_Version >= 37) {
		err_fh = ErrorOutput();
		if (err_fh == (BPTR)NULL)
			err_fh = out_fh;
	}

	/*
	 * CLI Input/Output/ErrorOutput must not be Closed.  A WINDOW opened by
	 * wb_parse was SelectInput/Output'd and should be Closed later.
	 */
	if (wbm != (APTR)NULL)
		stdio_bit = 0;
	else
		stdio_bit = (short)CC_O_STDIO;

	fp_in = (cc_FILE *)NULL;
	fp_out = (cc_FILE *)NULL;
	fp_err = (cc_FILE *)NULL;
	fd_in = (cc_FileDesc *)NULL;
	fd_out = (cc_FileDesc *)NULL;

	if (in_fh != (BPTR)NULL) {
		fp_in = cc_make_std_stream(ud, in_fh, (short)(CC_O_RDONLY | stdio_bit),
			0L, (cc_FileDesc *)NULL);
		if (fp_in != (cc_FILE *)NULL) {
			fd_in = cc_std_desc(ud, fp_in);
			if (stdin_p != (APTR)NULL)
				*((cc_FILE **)stdin_p) = fp_in;
		}
	}

	if (out_fh != (BPTR)NULL) {
		if (out_fh == in_fh && fd_in != (cc_FileDesc *)NULL) {
			fp_out = cc_make_std_stream(ud, out_fh, (short)(CC_O_WRONLY | stdio_bit),
				1L, fd_in);
		} else {
			fp_out = cc_make_std_stream(ud, out_fh, (short)(CC_O_WRONLY | stdio_bit),
				1L, (cc_FileDesc *)NULL);
		}
		if (fp_out != (cc_FILE *)NULL) {
			fd_out = cc_std_desc(ud, fp_out);
			if (stdout_p != (APTR)NULL)
				*((cc_FILE **)stdout_p) = fp_out;
		}
	}

	if (err_fh != (BPTR)NULL) {
		if (err_fh == out_fh && fd_out != (cc_FileDesc *)NULL) {
			fp_err = cc_make_std_stream(ud, err_fh, (short)(CC_O_WRONLY | stdio_bit),
				2L, fd_out);
		} else if (err_fh == in_fh && fd_in != (cc_FileDesc *)NULL) {
			fp_err = cc_make_std_stream(ud, err_fh, (short)(CC_O_WRONLY | stdio_bit),
				2L, fd_in);
		} else {
			fp_err = cc_make_std_stream(ud, err_fh, (short)(CC_O_WRONLY | stdio_bit),
				2L, (cc_FileDesc *)NULL);
		}
		if (fp_err != (cc_FILE *)NULL && stderr_p != (APTR)NULL)
			*((cc_FILE **)stderr_p) = fp_err;
	}

	return 1;
}

STRPTR __ASM__ __SAVE_DS__ strerror(
	__REG__(d0, LONG err))
{
	/* Indexed by the CC_E* values in cc_internal.h. */
	static char *msgs[] = {
		"No Error",
		"File Not Found",
		"Bad File Handle",
		"Not Enough Memory",
		"File Exists",
		"Invalid Function Number",
		"Too Many Files Opened",
		"Not A Console Device",
		"Invalid Access Code",
		"Result Too Large",
		"Domain Error",
		"Interrupted System Call",
		"Object In Use",
		"Resource Temporarily Unavailable",
		"No Such Thread",
		"Deadlock Avoided",
		"Timed Out",
		"Function Not Implemented",
		"Operation Not Permitted",
		"Value Too Large",
		"Illegal Byte Sequence",
		"Disk Full",
		"Not A Directory",
		"Is A Directory",
		"Directory Not Empty",
		"Rename Across Devices",
		"Disk Write Protected",
		"Input/Output Error",
		"Name Too Long",
		"Too Many Levels Of Links",
		"No Such Device"
	};
	static char unknown[] = "Unknown Error";

	if (err < 0 || err >= (LONG)(sizeof(msgs) / sizeof(msgs[0])))
		return (STRPTR)unknown;
	return (STRPTR)msgs[err];
}

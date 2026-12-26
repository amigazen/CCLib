/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 amigazen project
 */

/*
 * pthread.c - create / join / detach / exit / self
 *
 * Process model follows unix.lib.  CClib-only deltas: each worker joins its
 * creator's session (one heap and one set of files per program), thr_ctx
 * hangs on the session block, and main gets a cc_Thread on first use.
 *
 * No signal is kept per thread.  A task has 16 to give away, and one
 * allocated by the creator could be neither freed nor waited for by another
 * task, so pthread_join allocates its own for as long as it waits.
 */

#include <exec/types.h>
#include <exec/memory.h>
#include <exec/semaphores.h>
#include <exec/tasks.h>
#include <dos/dos.h>
#include <dos/dosextens.h>
#include <dos/dostags.h>
#include <utility/tagitem.h>

#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/cclib.h>
#include <libraries/cclib.h>
#include <errno.h>
#include <string.h>

#include <private/cc_internal.h>
#include <private/cc_break.h>
#include "cc_pthread.h"

/* pthread_startup.asm — reload A4 after SetupSTDIO (arg in A4). */
void __stdargs cc_geta4(void);

/* Defined below; cancel check may pthread_exit. */
void pthread_exit(void *retval);

/*
 * CRT (crt/cc_crt.c): atexit handlers, ClearSTDIO, CloseLibrary, end of the
 * process.  Not taken from <stdlib.h>, which does not say __stdargs.
 */
extern void __stdargs __saveds exit(LONG code);

struct List cc_thr_list;
pthread_t cc_thr_next_id = 1;
static LONG cc_thr_inited;

/*
 * Main inside pthread_exit, waiting for the last thread to end, and the
 * signal it allocated for that (-1: none free, it polls).  Under Forbid().
 */
static struct Task *cc_thr_leaver;
static BYTE cc_thr_leave_sig = -1;

/* Global TLS key table (unix.lib2 tls_keys). */
typedef struct
{
	void (*destructor)(void *);
	LONG used;
} cc_TLSKey;

static cc_TLSKey cc_tls_keys[PTHREAD_KEYS_MAX];
static struct SignalSemaphore cc_tls_sem;
static LONG cc_tls_inited;

static void
cc_thr_init_cancel(cc_Thread *tp)
{
	tp->cancel_state = PTHREAD_CANCEL_ENABLE;
	tp->cancel_type = PTHREAD_CANCEL_DEFERRED;
	tp->cancel_sm = CC_THR_RUNNING;
}

void
cc_thr_cancel_check(cc_Thread *tp)
{
	LONG now;

	if (tp == (cc_Thread *)NULL)
		return;
	if (tp->cancel_state != PTHREAD_CANCEL_ENABLE)
		return;

	now = 0L;
	Forbid();
	if (tp->cancel_sm == CC_THR_CANCEL_REQUESTED)
	{
		tp->cancel_sm = CC_THR_CANCELED;
		now = 1L;
	}
	Permit();
	if (now)
		pthread_exit(PTHREAD_CANCELED);
}

void
cc_thr_run_tls_dtors(cc_Thread *tp)
{
	int i;
	void *val;
	void (*dtor)(void *);

	if (tp == (cc_Thread *)NULL)
		return;

	/*
	 * Near-BSS destructors need A4 (library ClearSTDIO leaves A4 as
	 * the library base).  Idempotent: cleared slots are skipped.
	 */
	cc_geta4();

	for (i = 0; i < PTHREAD_KEYS_MAX; i++)
	{
		val = tp->tls_values[i];
		if (val == (void *)NULL)
			continue;
		dtor = (void (*)(void *))NULL;
		if (cc_tls_inited)
		{
			ObtainSemaphore(&cc_tls_sem);
			if (cc_tls_keys[i].used)
				dtor = cc_tls_keys[i].destructor;
			ReleaseSemaphore(&cc_tls_sem);
		}
		tp->tls_values[i] = (void *)NULL;
		if (dtor != (void (*)(void *))NULL)
			(*dtor)(val);
	}
}

/*
 * Poll break mask via private CheckBreak LVO (same policy as library
 * cc_check_break).  Do not call cc_check_break by name from this static
 * lib — it is not an LVO; parm=r would emit @cc_check_break and SLINK fails.
 */
void
cc_thr_check_break(void)
{
	(void)CheckBreak();
}

/*
 * Wait for sigmask, but always wake on Ctrl-C so the session abort hook can
 * force an exit (join / cond / sem must not ignore breaks).
 */
void
cc_thr_wait_or_break(ULONG sigmask)
{
	ULONG got;
	ULONG watch;

	watch = CC_BREAK_ABORT;
	for (;;)
	{
		got = Wait(sigmask | watch);
		if ((got & watch) != 0UL)
		{
			/*
			 * Wait already cleared the bit from the task mask.
			 * Re-assert so CheckBreak sees it and runs abort_func.
			 */
			SignalBreak(watch);
			(void)CheckBreak();
			/*
			 * Still here: the hook returned (tests), or none is
			 * armed and the bit stays pending.  In that case stop
			 * watching it, or Wait would return at once for ever.
			 */
			if ((SetSignal(0UL, 0UL) & watch) != 0UL)
				watch = 0UL;
		}
		/* Not "else": both may arrive together. */
		if ((got & sigmask) != 0UL)
			return;
	}
}

/*
 * __saveds so A4 is valid for near-BSS before the app start routine runs.
 * Not __stdargs: under parm=r the stored start pointer is @fn.
 */
static void * __saveds
cc_thr_invoke(void *(*fn)(void *), void *arg)
{
	if (fn == (void *(*)(void *))NULL)
		return (void *)NULL;
	return (*fn)(arg);
}

/*
 * Under Forbid().  A task that ends (Ctrl-C, panic, cancel) inside
 * pthread_join must not leave its address behind: the thread would signal a
 * dead task, and nobody else could join it.  The same goes for main when it
 * is waiting in pthread_exit.
 */
static void
cc_thr_drop_claims(struct Task *me)
{
	cc_Thread *tp;
	struct Node *n;

	if (cc_thr_leaver == me)
		cc_thr_leaver = (struct Task *)NULL;

	n = cc_thr_list.lh_Head;
	while (n->ln_Succ != (struct Node *)NULL)
	{
		tp = (cc_Thread *)n;
		if (tp->joiner == me)
		{
			tp->joiner = (struct Task *)NULL;
			tp->join_sig = -1;
		}
		n = n->ln_Succ;
	}
}

/*
 * Last act of a worker, after ClearSTDIO: publish the result, wake the
 * joiner, or free the block of a detached thread.
 *
 * Returns in Forbid() on purpose.  Once the joiner knows, main may exit and
 * the program be unloaded, while this task still has instructions of it to
 * run.  Forbid() ends by itself when the task does.
 */
static void
cc_thr_finish(cc_Thread *tp, void *result)
{
	struct Task *me;

	me = FindTask((STRPTR)NULL);
	Forbid();
	/* A library older than the join support restores what we planted. */
	me->tc_UserData = (APTR)NULL;
	cc_thr_drop_claims(me);
	tp->result = result;
	tp->finished = 1;
	tp->child = (struct Process *)NULL;
	if (tp->detached)
	{
		Remove(&tp->node);
		tp->magic = 0UL;
		FreeMem(tp, sizeof(cc_Thread));
	}
	else if (tp->joiner != (struct Task *)NULL && tp->join_sig >= 0)
		Signal(tp->joiner, 1UL << tp->join_sig);
	/* Main looks for itself whether this was the last one. */
	if (cc_thr_leaver != (struct Task *)NULL && cc_thr_leave_sig >= 0)
		Signal(cc_thr_leaver, 1UL << cc_thr_leave_sig);
}

/* Abort hook of a worker: Ctrl-C or panic.  Called with the library's A4. */
static void __stdargs __saveds
cc_thr_abort(LONG code)
{
	cc_Thread *tp;

	(void)code;

	/*
	 * Wake joiners before RemTask so main does not hang in
	 * pthread_join / atexit.
	 */
	tp = cc_thr_current();
	cc_geta4();
	ClearSTDIO();
	cc_geta4();
	if (tp != (cc_Thread *)NULL && !tp->is_main)
		cc_thr_finish(tp, PTHREAD_CANCELED);
	RemTask((struct Task *)NULL);
}

void __stdargs __saveds
cc_thr_session_teardown(APTR ctx)
{
	cc_Thread *tp;
	cc_Thread *other;
	cc_WaitUndo *undo;
	struct Node *n;
	struct Node *next;

	tp = (cc_Thread *)ctx;
	if (tp == (cc_Thread *)NULL || tp->magic != CC_THR_MAGIC)
		return;

	/*
	 * Killed inside a wait: leave the queue before anything else, while
	 * the stack that holds the entry still exists.  Innermost first.
	 */
	while ((undo = tp->undo) != (cc_WaitUndo *)NULL)
	{
		tp->undo = undo->prev;
		(*undo->fn)(undo->arg);
	}

	cc_thr_run_tls_dtors(tp);
	if (!tp->is_main)
		return; /* cc_thr_finish does the rest */

	/*
	 * Main ends: nobody will join any more.  Free what has finished and
	 * let the threads that still run free themselves.
	 */
	Forbid();
	cc_thr_drop_claims((struct Task *)tp->child);
	n = cc_thr_list.lh_Head;
	while (n->ln_Succ != (struct Node *)NULL)
	{
		next = n->ln_Succ;
		other = (cc_Thread *)n;
		if (other->joiner == (struct Task *)NULL)
		{
			if (other == tp || other->finished)
			{
				Remove(n);
				other->magic = 0UL;
				FreeMem(other, sizeof(cc_Thread));
			}
			else
				other->detached = 1;
		}
		n = next;
	}
	Permit();
}

void
cc_thr_newlist(struct List *list)
{
	if (list == (struct List *)NULL)
		return;
	list->lh_Head = (struct Node *)&list->lh_Tail;
	list->lh_Tail = (struct Node *)NULL;
	list->lh_TailPred = (struct Node *)list;
}

int
cc_thr_ensure_list(void)
{
	if (cc_thr_inited)
		return 0;
	cc_thr_newlist(&cc_thr_list);
	InitSemaphore(&cc_tls_sem);
	memset((APTR)cc_tls_keys, 0, sizeof(cc_tls_keys));
	cc_tls_inited = 1;
	cc_thr_next_id = 1;
	cc_thr_inited = 1;
	return 0;
}

cc_Thread *
cc_thr_find(pthread_t id)
{
	cc_Thread *tp;
	struct Node *n;

	if (!cc_thr_inited)
		return (cc_Thread *)NULL;
	n = cc_thr_list.lh_Head;
	while (n->ln_Succ != (struct Node *)NULL)
	{
		tp = (cc_Thread *)n;
		if (tp->magic == CC_THR_MAGIC && tp->id == id)
			return tp;
		n = n->ln_Succ;
	}
	return (cc_Thread *)NULL;
}

/* Under Forbid(). */
static void
cc_thr_enlist(cc_Thread *tp)
{
	tp->id = cc_thr_next_id++;
	AddTail(&cc_thr_list, &tp->node);
}

cc_Thread *
cc_thr_current(void)
{
	cc_task_UserData *ud;
	cc_Thread *tp;

	ud = (cc_task_UserData *)GetSTDIO();
	if (ud != (cc_task_UserData *)NULL && ud->thr_ctx != (APTR)NULL)
	{
		tp = (cc_Thread *)ud->thr_ctx;
		if (tp->magic == CC_THR_MAGIC)
			return tp;
	}
	return (cc_Thread *)NULL;
}

static cc_Thread *
cc_thr_ensure_main(void)
{
	cc_task_UserData *ud;
	cc_Thread *tp;

	ud = (cc_task_UserData *)GetSTDIO();
	if (ud == (cc_task_UserData *)NULL)
		return (cc_Thread *)NULL;
	if (ud->thr_ctx != (APTR)NULL)
		return (cc_Thread *)ud->thr_ctx;

	if (cc_thr_ensure_list() != 0)
		return (cc_Thread *)NULL;

	tp = (cc_Thread *)AllocMem(sizeof(cc_Thread), MEMF_CLEAR | MEMF_PUBLIC);
	if (tp == (cc_Thread *)NULL)
		return (cc_Thread *)NULL;

	tp->magic = CC_THR_MAGIC;
	tp->is_main = 1;
	tp->child = (struct Process *)FindTask((STRPTR)NULL);
	tp->join_sig = -1;
	cc_thr_init_cancel(tp);

	Forbid();
	cc_thr_enlist(tp);
	Permit();

	ud->thr_ctx = (APTR)tp;
	ud->thr_teardown = cc_thr_session_teardown;
	return tp;
}

/* Release the creator.  hs is gone once Permit() lets it run. */
static void
cc_thr_report(cc_ThrStart *hs, LONG ok)
{
	Forbid();
	hs->ok = ok;
	hs->started = 1;
	Signal(hs->creator, SIGF_SINGLE);
	Permit();
}

/*
 * unix.lib2 ThreadEntry: Wait(MsgPort), read tc_UserData, run start.
 *
 * CClib: join the creator's session.  Its block is planted in tc_UserData
 * for SetSTDIO, which recognises a session that belongs to another task.
 * The creator is held in pthread_create until that is done, so its session
 * cannot disappear meanwhile.
 */
void __stdargs __saveds
cc_thread_entry(void)
{
	cc_Thread *tp;
	cc_ThrStart *hs;
	cc_task_UserData *ud;
	struct Process *proc;
	void *rv;

	proc = (struct Process *)FindTask((STRPTR)NULL);

	/* Wait for the creator's Signal after tc_UserData = pair. */
	Wait(1UL << proc->pr_MsgPort.mp_SigBit);

	tp = (cc_Thread *)proc->pr_Task.tc_UserData;
	if (tp == (cc_Thread *)NULL || tp->magic != CC_THR_MAGIC)
		return;
	hs = tp->hs;
	proc->pr_Task.tc_UserData = hs->creator_ud;

	/*
	 * Stream pointers and errno on the ThreadPair, so the CRT globals of
	 * the program are not overwritten.  SetSTDIO is called by itself, so
	 * that SetupSTDIO of an older library does not take the creator's
	 * session for ours.
	 *
	 * Install abort only after thr_ctx is set: cc_thr_abort needs it to
	 * find the pair and wake a joiner.
	 */
	if (!SetSTDIO())
	{
		proc->pr_Task.tc_UserData = (APTR)NULL;
		cc_geta4();
		Forbid(); /* see cc_thr_finish */
		cc_thr_report(hs, 0L);
		return;
	}
	cc_geta4();
	if (!SetupSTDIO(
		(FILE **)&tp->fp_stdin, (FILE **)&tp->fp_stdout,
		(FILE **)&tp->fp_stderr,
		&tp->thr_errno, (LONG *)NULL, (char **)NULL,
		(APTR)NULL, 0L, (char *)NULL, (APTR)NULL,
		(APTR)NULL))
	{
		cc_geta4();
		ClearSTDIO();
		proc->pr_Task.tc_UserData = (APTR)NULL;
		cc_geta4();
		Forbid();
		cc_thr_report(hs, 0L);
		return;
	}

	/*
	 * SetupSTDIO's libcall passes blocksize in A4; restore near-data base
	 * before touching app BSS.
	 */
	cc_geta4();

	ud = (cc_task_UserData *)GetSTDIO();
	cc_geta4();
	if (ud != (cc_task_UserData *)NULL)
	{
		ud->thr_ctx = (APTR)tp;
		ud->thr_teardown = cc_thr_session_teardown;
	}
	SetAbortFunc((APTR)cc_thr_abort);
	cc_geta4();
	cc_thr_report(hs, 1L);

	/*
	 * Library LVOs do not preserve A4.  Invoke via __saveds trampoline
	 * so near-BSS (mutexes, flags) is reachable in the start routine.
	 */
	cc_thr_cancel_check(tp);
	rv = cc_thr_invoke(tp->start, tp->arg);

	/*
	 * TLS destructors need app A4; run before ClearSTDIO (which is a
	 * library LVO).  thr_teardown will no-op once slots are cleared.
	 */
	cc_geta4();
	cc_thr_run_tls_dtors(tp);

	ClearSTDIO();
	cc_geta4();
	cc_thr_finish(tp, rv);
}

int
pthread_attr_init(pthread_attr_t *attr)
{
	if (attr == (pthread_attr_t *)NULL)
		return EINVAL;
	attr->detachstate = PTHREAD_CREATE_JOINABLE;
	attr->stacksize = (ULONG)PTHREAD_STACK_MIN;
	return 0;
}

int
pthread_attr_destroy(pthread_attr_t *attr)
{
	if (attr == (pthread_attr_t *)NULL)
		return EINVAL;
	return 0;
}

int
pthread_attr_setdetachstate(pthread_attr_t *attr, int state)
{
	if (attr == (pthread_attr_t *)NULL)
		return EINVAL;
	if (state != PTHREAD_CREATE_JOINABLE && state != PTHREAD_CREATE_DETACHED)
		return EINVAL;
	attr->detachstate = state;
	return 0;
}

int
pthread_attr_getdetachstate(const pthread_attr_t *attr, int *state)
{
	if (attr == (const pthread_attr_t *)NULL || state == (int *)NULL)
		return EINVAL;
	*state = attr->detachstate;
	return 0;
}

int
pthread_attr_setstacksize(pthread_attr_t *attr, size_t stacksize)
{
	if (attr == (pthread_attr_t *)NULL)
		return EINVAL;
	if (stacksize < (size_t)PTHREAD_STACK_MIN)
		return EINVAL;
	attr->stacksize = (ULONG)stacksize;
	return 0;
}

int
pthread_attr_getstacksize(const pthread_attr_t *attr, size_t *stacksize)
{
	if (attr == (const pthread_attr_t *)NULL || stacksize == (size_t *)NULL)
		return EINVAL;
	*stacksize = (size_t)attr->stacksize;
	return 0;
}

int
pthread_create(pthread_t *thread, const pthread_attr_t *attr,
	void *(*start_routine)(void *), void *arg)
{
	cc_Thread *tp;
	struct Process *child;
	ULONG stack;
	LONG detached;
	pthread_t id;
	cc_ThrStart hs;
	char name[32];
	struct TagItem tags[12];
	LONG ti;
	BPTR in_fh;
	BPTR out_fh;

	if (thread == (pthread_t *)NULL || start_routine == (void *(*)(void *))NULL)
		return EINVAL;
	if (GetSTDIO() == (APTR)NULL)
		return EAGAIN;
	if (cc_thr_ensure_list() != 0)
		return EAGAIN;
	/* Main needs its teardown hook, which frees what is never joined.  A
	 * worker has a cc_Thread already.
	 */
	if (cc_thr_ensure_main() == (cc_Thread *)NULL)
		return EAGAIN;

	stack = (ULONG)PTHREAD_STACK_MIN;
	detached = 0;
	if (attr != (const pthread_attr_t *)NULL)
	{
		stack = attr->stacksize;
		if (stack < (ULONG)PTHREAD_STACK_MIN)
			stack = (ULONG)PTHREAD_STACK_MIN;
		detached = (attr->detachstate == PTHREAD_CREATE_DETACHED) ? 1L : 0L;
	}

	tp = (cc_Thread *)AllocMem(sizeof(cc_Thread), MEMF_CLEAR | MEMF_PUBLIC);
	if (tp == (cc_Thread *)NULL)
		return EAGAIN;

	hs.creator = FindTask((STRPTR)NULL);
	hs.creator_ud = GetSTDIO();
	hs.started = 0;
	hs.ok = 0;

	tp->magic = CC_THR_MAGIC;
	tp->hs = &hs;
	tp->join_sig = -1;
	tp->start = start_routine;
	tp->arg = arg;
	tp->detached = detached;
	cc_thr_init_cancel(tp);

	Forbid();
	cc_thr_enlist(tp);
	id = tp->id;
	Permit();

	strcpy(name, (STRPTR)"CCPthread");

	/*
	 * Inherit parent console (unix.lib2 leaves NIL:; CClib workers need
	 * a real Output for printf / breadcrumbs).  Do not close on exit.
	 */
	in_fh = Input();
	out_fh = Output();
	ti = 0;
	tags[ti].ti_Tag = NP_Name;
	tags[ti].ti_Data = (ULONG)name;
	ti++;
	tags[ti].ti_Tag = NP_Entry;
	tags[ti].ti_Data = (ULONG)cc_pthread_startup;
	ti++;
	tags[ti].ti_Tag = NP_StackSize;
	tags[ti].ti_Data = stack;
	ti++;
	tags[ti].ti_Tag = NP_Priority;
	tags[ti].ti_Data = 0UL;
	ti++;
	tags[ti].ti_Tag = NP_Input;
	tags[ti].ti_Data = (ULONG)in_fh;
	ti++;
	tags[ti].ti_Tag = NP_CloseInput;
	tags[ti].ti_Data = FALSE;
	ti++;
	tags[ti].ti_Tag = NP_Output;
	tags[ti].ti_Data = (ULONG)out_fh;
	ti++;
	tags[ti].ti_Tag = NP_CloseOutput;
	tags[ti].ti_Data = FALSE;
	ti++;
	/* Match Output so ErrorOutput() is defined without a second BPTR. */
	tags[ti].ti_Tag = NP_Error;
	tags[ti].ti_Data = (ULONG)out_fh;
	ti++;
	tags[ti].ti_Tag = NP_CloseError;
	tags[ti].ti_Data = FALSE;
	ti++;
	tags[ti].ti_Tag = TAG_DONE;
	tags[ti].ti_Data = 0UL;

	/* Visible to the new thread before it starts, as POSIX asks. */
	*thread = id;

	child = CreateNewProc(tags);
	if (child != (struct Process *)NULL)
	{
		tp->child = child;
		child->pr_Task.tc_UserData = (APTR)tp;
		SetSignal(0UL, SIGF_SINGLE);
		Signal((struct Task *)child,
			1UL << child->pr_MsgPort.mp_SigBit);
		/*
		 * tp may be freed as soon as the child runs; only hs is safe.
		 * SIGF_SINGLE also serves semaphores, hence the loop.
		 */
		while (!hs.started)
			Wait(SIGF_SINGLE);
		SetSignal(0UL, SIGF_SINGLE);
		if (hs.ok)
			return 0;
	}

	/* No process, or it could not join the session and has ended. */
	Forbid();
	Remove(&tp->node);
	Permit();
	tp->magic = 0UL;
	FreeMem(tp, sizeof(cc_Thread));
	return EAGAIN;
}

int
pthread_join(pthread_t thread, void **retval)
{
	cc_Thread *tp;
	struct Task *me;
	void *result;
	BYTE sig;
	int err;

	me = FindTask((STRPTR)NULL);
	sig = AllocSignal(-1L);

	err = 0;
	Forbid();
	tp = cc_thr_find(thread);
	if (tp == (cc_Thread *)NULL)
		err = ESRCH;
	else if (tp->is_main || tp->child == (struct Process *)me)
		err = EDEADLK;
	else if (tp->detached)
		err = EINVAL;
	else if (tp->joiner != (struct Task *)NULL && tp->joiner != me)
		err = EINVAL; /* another thread is joining it */
	else
	{
		/* From here on only this task may free tp. */
		tp->joiner = me;
		tp->join_sig = sig;
	}
	Permit();

	if (err != 0)
	{
		if (sig >= 0)
			FreeSignal(sig);
		return err;
	}

	while (!tp->finished)
	{
		if (sig >= 0)
			cc_thr_wait_or_break(1UL << sig);
		else
		{
			/* All 16 signals of this task are in use. */
			cc_thr_check_break();
			Delay(1L);
		}
	}

	Forbid();
	result = tp->result;
	Remove(&tp->node);
	Permit();
	tp->magic = 0UL;
	FreeMem(tp, sizeof(cc_Thread));
	if (sig >= 0)
		FreeSignal(sig);

	if (retval != (void **)NULL)
		*retval = result;
	return 0;
}

int
pthread_detach(pthread_t thread)
{
	cc_Thread *tp;
	int err;

	err = 0;
	Forbid();
	tp = cc_thr_find(thread);
	if (tp == (cc_Thread *)NULL)
		err = ESRCH;
	else if (tp->is_main || tp->detached
	    || tp->joiner != (struct Task *)NULL)
		err = EINVAL;
	else if (tp->finished)
	{
		Remove(&tp->node);
		tp->magic = 0UL;
		FreeMem(tp, sizeof(cc_Thread));
	}
	else
		tp->detached = 1;
	Permit();
	return err;
}

/* 1 while any thread besides main has not finished. */
static LONG
cc_thr_workers_run(void)
{
	cc_Thread *tp;
	struct Node *n;
	LONG run;

	run = 0L;
	Forbid();
	n = cc_thr_list.lh_Head;
	while (n->ln_Succ != (struct Node *)NULL && !run)
	{
		tp = (cc_Thread *)n;
		if (!tp->is_main && !tp->finished)
			run = 1L;
		n = n->ln_Succ;
	}
	Permit();
	return run;
}

/*
 * Main has called pthread_exit.  The threads run code that AmigaDOS unloads
 * when main's process ends, so main stays until the last one has finished.
 * That includes detached threads, which take themselves off the list, and
 * threads that other threads create meanwhile: they are on the list before
 * their creator can finish.
 */
static void
cc_thr_wait_workers(void)
{
	BYTE sig;

	sig = AllocSignal(-1L);
	Forbid();
	cc_thr_leave_sig = sig;
	cc_thr_leaver = FindTask((STRPTR)NULL);
	Permit();

	while (cc_thr_workers_run())
	{
		if (sig >= 0)
			cc_thr_wait_or_break(1UL << sig);
		else
		{
			/* All 16 signals of this task are in use. */
			cc_thr_check_break();
			Delay(1L);
		}
	}

	Forbid();
	cc_thr_leaver = (struct Task *)NULL;
	Permit();
	if (sig >= 0)
		FreeSignal(sig);
}

/*
 * A worker ends its own process.  Main ends the program, but as POSIX asks
 * only after all other threads, and then like exit(0): retval has no taker,
 * because main cannot be joined.
 */
void
pthread_exit(void *retval)
{
	cc_Thread *tp;

	tp = cc_thr_current();
	/* TLS destructors may lock mutexes, which are cancel points. */
	if (tp != (cc_Thread *)NULL)
		tp->cancel_state = PTHREAD_CANCEL_DISABLE;
	if (tp != (cc_Thread *)NULL && !tp->is_main)
	{
		cc_geta4();
		cc_thr_run_tls_dtors(tp);
		ClearSTDIO();
		cc_geta4();
		cc_thr_finish(tp, retval);
		RemTask((struct Task *)NULL);
	}

	/* Without a cc_Thread no thread was ever created. */
	if (tp != (cc_Thread *)NULL)
	{
		cc_geta4();
		cc_thr_run_tls_dtors(tp);
		cc_thr_wait_workers();
	}
	exit(0L);
}

pthread_t
pthread_self(void)
{
	cc_Thread *tp;

	tp = cc_thr_current();
	if (tp == (cc_Thread *)NULL)
		tp = cc_thr_ensure_main();
	if (tp == (cc_Thread *)NULL)
		return (pthread_t)0;
	return tp->id;
}

int
pthread_equal(pthread_t t1, pthread_t t2)
{
	return (t1 == t2) ? 1 : 0;
}

int
pthread_key_create(pthread_key_t *key, void (*destructor)(void *))
{
	int i;

	if (key == (pthread_key_t *)NULL)
		return EINVAL;
	if (cc_thr_ensure_list() != 0)
		return EAGAIN;

	ObtainSemaphore(&cc_tls_sem);
	for (i = 0; i < PTHREAD_KEYS_MAX; i++)
	{
		if (!cc_tls_keys[i].used)
		{
			cc_tls_keys[i].used = 1;
			cc_tls_keys[i].destructor = destructor;
			*key = (pthread_key_t)i;
			ReleaseSemaphore(&cc_tls_sem);
			return 0;
		}
	}
	ReleaseSemaphore(&cc_tls_sem);
	return EAGAIN;
}

int
pthread_key_delete(pthread_key_t key)
{
	if (key >= (pthread_key_t)PTHREAD_KEYS_MAX)
		return EINVAL;
	if (!cc_tls_inited)
		return EINVAL;

	ObtainSemaphore(&cc_tls_sem);
	if (!cc_tls_keys[key].used)
	{
		ReleaseSemaphore(&cc_tls_sem);
		return EINVAL;
	}
	cc_tls_keys[key].used = 0;
	cc_tls_keys[key].destructor = (void (*)(void *))NULL;
	ReleaseSemaphore(&cc_tls_sem);
	return 0;
}

int
pthread_setspecific(pthread_key_t key, const void *value)
{
	cc_Thread *tp;

	if (key >= (pthread_key_t)PTHREAD_KEYS_MAX)
		return EINVAL;
	tp = cc_thr_current();
	if (tp == (cc_Thread *)NULL)
		tp = cc_thr_ensure_main();
	if (tp == (cc_Thread *)NULL)
		return EINVAL;
	tp->tls_values[key] = (void *)value;
	return 0;
}

void *
pthread_getspecific(pthread_key_t key)
{
	cc_Thread *tp;

	if (key >= (pthread_key_t)PTHREAD_KEYS_MAX)
		return (void *)NULL;
	tp = cc_thr_current();
	if (tp == (cc_Thread *)NULL)
		return (void *)NULL;
	return tp->tls_values[key];
}

int
pthread_cancel(pthread_t thread)
{
	cc_Thread *tp;
	int err;

	err = 0;
	Forbid();
	tp = cc_thr_find(thread);
	if (tp == (cc_Thread *)NULL)
		err = ESRCH;
	else if (tp->cancel_sm == CC_THR_RUNNING)
		tp->cancel_sm = CC_THR_CANCEL_REQUESTED;
	Permit();
	return err;
}

void
pthread_testcancel(void)
{
	cc_Thread *tp;

	tp = cc_thr_current();
	if (tp == (cc_Thread *)NULL)
		return;
	cc_thr_cancel_check(tp);
}

int
pthread_setcancelstate(int state, int *oldstate)
{
	cc_Thread *tp;

	if (state != PTHREAD_CANCEL_ENABLE && state != PTHREAD_CANCEL_DISABLE)
		return EINVAL;
	tp = cc_thr_current();
	if (tp == (cc_Thread *)NULL)
		tp = cc_thr_ensure_main();
	if (tp == (cc_Thread *)NULL)
		return EINVAL;
	if (oldstate != (int *)NULL)
		*oldstate = tp->cancel_state;
	tp->cancel_state = state;
	return 0;
}

int
pthread_setcanceltype(int type, int *oldtype)
{
	cc_Thread *tp;

	if (type != PTHREAD_CANCEL_DEFERRED
	    && type != PTHREAD_CANCEL_ASYNCHRONOUS)
		return EINVAL;
	tp = cc_thr_current();
	if (tp == (cc_Thread *)NULL)
		tp = cc_thr_ensure_main();
	if (tp == (cc_Thread *)NULL)
		return EINVAL;
	if (oldtype != (int *)NULL)
		*oldtype = tp->cancel_type;
	/*
	 * ASYNCHRONOUS stored but not honoured — cooperative deferred
	 * only (unix.lib2 same practical model).
	 */
	tp->cancel_type = type;
	return 0;
}


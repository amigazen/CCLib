/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 amigazen project
 */

#ifndef CC_PTHREAD_H
#define CC_PTHREAD_H 1

/*
 * Private thread control block for static ccpthread.lib.
 * Same ThreadPair model as unix.lib2, except that the pair lives on
 * cc_task_UserData.thr_ctx; tc_UserData holds the session.
 *
 * The thread list and every field another task may change (finished,
 * detached, joiner, cancel_sm) are only touched under Forbid().  A detached
 * thread frees its own block, so a pointer found in the list is good until
 * the matching Permit() and no longer.
 */

#include <exec/types.h>
#include <exec/lists.h>
#include <exec/semaphores.h>
#include <exec/tasks.h>
#include <dos/dos.h>
#include <dos/dosextens.h>
#include <pthread.h>

#define CC_THR_MAGIC 0x43435448UL /* 'CCTH' */

/* Cooperative cancel state machine (unix.lib2). */
typedef enum
{
	CC_THR_RUNNING = 0,
	CC_THR_CANCEL_REQUESTED = 1,
	CC_THR_CANCELED = 2
} cc_thr_cancel_sm_t;

/*
 * Handshake of pthread_create.  On the creator's stack, not in cc_Thread: a
 * short detached thread may be gone before the creator runs again.
 */
typedef struct
{
	struct Task *creator;
	APTR creator_ud;     /* session the new thread joins */
	LONG started;
	LONG ok;
} cc_ThrStart;

/*
 * What to put right if the task ends inside a blocking wait (Ctrl-C or
 * panic: the abort hook does not return).  The record is on the stack of
 * the waiting function and linked to cc_Thread.undo for as long as another
 * thread could find traces of this task, e.g. its entry in a queue.
 *
 * Only the task itself touches its list, so it needs no lock.  Link and
 * unlink with the macros, while the queue is locked: SAS/C may test for
 * Ctrl-C on entry to any function, so none may be called in between.
 */
typedef struct cc_WaitUndo
{
	struct cc_WaitUndo *prev;
	void (*fn)(void *);
	void *arg;
} cc_WaitUndo;

#define CC_UNDO_PUSH(tp, u, func, data) \
	do { \
		(u)->fn = (func); \
		(u)->arg = (void *)(data); \
		if ((tp) != (cc_Thread *)NULL) \
		{ \
			(u)->prev = (tp)->undo; \
			(tp)->undo = (u); \
		} \
	} while (0)

#define CC_UNDO_POP(tp, u) \
	do { \
		if ((tp) != (cc_Thread *)NULL) \
			(tp)->undo = (u)->prev; \
	} while (0)

typedef struct cc_Thread
{
	struct Node node;
	ULONG magic;
	pthread_t id;
	struct Process *child;
	cc_ThrStart *hs;     /* valid until hs->started is set */
	/*
	 * Task inside pthread_join and the signal it allocated for itself.
	 * -1: it had none free and polls.
	 */
	struct Task *joiner;
	BYTE join_sig;
	void *(*start)(void *); /* registerized under parm=r */
	void *arg;
	void *result;
	LONG finished;
	LONG detached;
	LONG is_main;
	int thr_errno;
	/* Per-worker stdio slots — do not overwrite CRT globals (parent). */
	FILE *fp_stdin;
	FILE *fp_stdout;
	FILE *fp_stderr;
	/* TLS values (unix.lib2 tp_TLSValues). */
	void *tls_values[PTHREAD_KEYS_MAX];
	/* Cooperative cancel (unix.lib2). */
	int cancel_state;
	int cancel_type;
	cc_thr_cancel_sm_t cancel_sm;
	cc_WaitUndo *undo;   /* innermost blocking wait, or NULL */
} cc_Thread;

extern struct List cc_thr_list;
extern pthread_t cc_thr_next_id;

/* Asm NP_Entry (pthread_startup.asm); __stdargs => _cc_pthread_startup. */
void __stdargs cc_pthread_startup(void);
/* C body after asm A4 setup; __saveds like unix.lib2 ThreadEntry. */
void __stdargs __saveds cc_thread_entry(void);

/* Call and use the result under Forbid(). */
cc_Thread *cc_thr_find(pthread_t id);
cc_Thread *cc_thr_current(void);
int cc_thr_ensure_list(void);
void __stdargs __saveds cc_thr_session_teardown(APTR ctx);
void cc_thr_run_tls_dtors(cc_Thread *tp);
void cc_thr_cancel_check(cc_Thread *tp);
/* Local wrapper: private CheckBreak LVO (see <private/cc_break.h>). */
void cc_thr_check_break(void);
/* Wait(sigmask | Ctrl-C); break -> SignalBreak + CheckBreak. */
void cc_thr_wait_or_break(ULONG sigmask);

/*
 * NewList is amiga.lib (stackargs).  Under parm=r with no prototype the
 * compiler emits @NewList and jumps into the weeds — use this instead.
 */
void cc_thr_newlist(struct List *list);

/* Shared timed-wait helper (timer.device). Returns 0 wake, ETIMEDOUT, else err. */
int cc_thr_wait_timeout(ULONG sigmask, const struct timespec *abstime);

#endif /* CC_PTHREAD_H */

/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 amigazen project
 */

/*
 * psem.c - unnamed POSIX semaphores (Exec SignalSemaphore + waiter list)
 */

#include <exec/types.h>
#include <exec/lists.h>
#include <exec/semaphores.h>
#include <exec/tasks.h>
#include <dos/dos.h>
#include <dos/dosextens.h>

#include <proto/exec.h>
#include <proto/cclib.h>
#include <errno.h>
#include <time.h>
#include <semaphore.h>

#include "cc_pthread.h"

#define CC_SEM_MAGIC 0x4353454DUL /* 'CSEM' */

typedef struct
{
	struct Node node;
	struct Task *task;
	ULONG sigmask;
	sem_t *sem;
	cc_WaitUndo undo;
} cc_SemWaiter;

/*
 * The waiting task is about to end.  If a post had already picked it, the
 * count is still there, but whoever comes next was not told.
 */
static void
cc_sem_undo(void *arg)
{
	cc_SemWaiter *w;
	cc_SemWaiter *next;
	sem_t *sem;

	w = (cc_SemWaiter *)arg;
	sem = w->sem;
	ObtainSemaphore(&sem->lock);
	if (w->node.ln_Succ != (struct Node *)NULL)
		Remove(&w->node);
	else if (sem->value > 0L)
	{
		next = (cc_SemWaiter *)RemHead(&sem->waiters);
		if (next != (cc_SemWaiter *)NULL)
		{
			next->node.ln_Succ = (struct Node *)NULL;
			next->node.ln_Pred = (struct Node *)NULL;
			Signal(next->task, next->sigmask);
		}
	}
	ReleaseSemaphore(&sem->lock);
}

int
sem_init(sem_t *sem, int pshared, unsigned int value)
{
	if (sem == (sem_t *)NULL || value > SEM_VALUE_MAX)
	{
		errno = EINVAL;
		return -1;
	}
	if (pshared != 0)
	{
		errno = ENOSYS;
		return -1;
	}
	InitSemaphore(&sem->lock);
	cc_thr_newlist(&sem->waiters);
	sem->magic = CC_SEM_MAGIC;
	sem->value = (LONG)value;
	return 0;
}

int
sem_destroy(sem_t *sem)
{
	if (sem == (sem_t *)NULL || sem->magic != CC_SEM_MAGIC)
	{
		errno = EINVAL;
		return -1;
	}
	ObtainSemaphore(&sem->lock);
	if (sem->waiters.lh_Head->ln_Succ != (struct Node *)NULL)
	{
		ReleaseSemaphore(&sem->lock);
		errno = EBUSY;
		return -1;
	}
	sem->magic = 0UL;
	ReleaseSemaphore(&sem->lock);
	return 0;
}

int
sem_trywait(sem_t *sem)
{
	if (sem == (sem_t *)NULL || sem->magic != CC_SEM_MAGIC)
	{
		errno = EINVAL;
		return -1;
	}
	ObtainSemaphore(&sem->lock);
	if (sem->value > 0L)
	{
		sem->value--;
		ReleaseSemaphore(&sem->lock);
		return 0;
	}
	ReleaseSemaphore(&sem->lock);
	errno = EAGAIN;
	return -1;
}

/*
 * Body of sem_wait and sem_timedwait; abstime NULL waits without limit.
 *
 * Being woken is only a hint: before this task runs, sem_trywait or a new
 * sem_wait may have taken the count.  So the count decides, not the signal,
 * and the task queues again if there is none.  It then goes to the head, as
 * it has waited longest.
 */
static int
cc_sem_wait_until(sem_t *sem, const struct timespec *abstime)
{
	cc_SemWaiter w;
	cc_Thread *tp;
	ULONG mask;
	int err;
	int again;
	BYTE sig;

	if (sem == (sem_t *)NULL || sem->magic != CC_SEM_MAGIC)
	{
		errno = EINVAL;
		return -1;
	}

	sig = AllocSignal(-1L);
	if (sig < 0)
	{
		errno = EAGAIN;
		return -1;
	}
	mask = 1UL << sig;
	w.task = FindTask((STRPTR)NULL);
	w.sigmask = mask;
	w.sem = sem;
	tp = cc_thr_current();
	err = 0;
	again = 0;

	ObtainSemaphore(&sem->lock);
	for (;;)
	{
		/*
		 * Before err: a post may have picked this task just as its
		 * time ran out, and would be lost if the count was left.
		 */
		if (sem->value > 0L)
		{
			sem->value--;
			err = 0;
			break;
		}
		if (err != 0)
			break;

		w.node.ln_Succ = (struct Node *)NULL;
		w.node.ln_Pred = (struct Node *)NULL;
		if (again)
			AddHead(&sem->waiters, &w.node);
		else
			AddTail(&sem->waiters, &w.node);
		again = 1;
		CC_UNDO_PUSH(tp, &w.undo, cc_sem_undo, &w);
		ReleaseSemaphore(&sem->lock);

		if (abstime == (const struct timespec *)NULL)
			cc_thr_wait_or_break(mask);
		else
			err = cc_thr_wait_timeout(mask, abstime);

		ObtainSemaphore(&sem->lock);
		/* sem_post has cleared the links if it took us off. */
		if (w.node.ln_Succ != (struct Node *)NULL)
			Remove(&w.node);
		CC_UNDO_POP(tp, &w.undo);
	}
	ReleaseSemaphore(&sem->lock);
	FreeSignal(sig);
	if (err != 0)
	{
		errno = err;
		return -1;
	}
	return 0;
}

int
sem_wait(sem_t *sem)
{
	return cc_sem_wait_until(sem, (const struct timespec *)NULL);
}

int
sem_timedwait(sem_t *sem, const struct timespec *abstime)
{
	return cc_sem_wait_until(sem, abstime);
}

int
sem_post(sem_t *sem)
{
	cc_SemWaiter *w;

	if (sem == (sem_t *)NULL || sem->magic != CC_SEM_MAGIC)
	{
		errno = EINVAL;
		return -1;
	}
	ObtainSemaphore(&sem->lock);
	if (sem->value >= (LONG)SEM_VALUE_MAX)
	{
		ReleaseSemaphore(&sem->lock);
		errno = EOVERFLOW;
		return -1;
	}
	sem->value++;
	w = (cc_SemWaiter *)RemHead(&sem->waiters);
	if (w != (cc_SemWaiter *)NULL)
	{
		w->node.ln_Succ = (struct Node *)NULL;
		w->node.ln_Pred = (struct Node *)NULL;
		Signal(w->task, w->sigmask);
	}
	ReleaseSemaphore(&sem->lock);
	return 0;
}

int
sem_getvalue(sem_t *sem, int *sval)
{
	if (sem == (sem_t *)NULL || sem->magic != CC_SEM_MAGIC
	    || sval == (int *)NULL)
	{
		errno = EINVAL;
		return -1;
	}
	ObtainSemaphore(&sem->lock);
	*sval = (int)sem->value;
	ReleaseSemaphore(&sem->lock);
	return 0;
}

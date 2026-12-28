/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 amigazen project
 */

/*
 * heap.c - memory allocation LVOs for cclib.library
 *
 * Every block, from malloc() as well as from _alloc():
 *   [cc_MemBlk][user bytes...][guard]
 * and the program gets the address of the user bytes, which is a multiple
 * of 8.  Block and guard are described in cc_internal.h, the checks are
 * cc_blk_check() in cc_util.c.  A block that fails them is reported and
 * stays allocated: nothing is done with a header that cannot be trusted.
 *
 * Backing store is exec CreatePool / AllocPooled / FreePooled
 * (NDK 3.2R4) on root->heap_pool from SetSTDIO.
 *
 * The heap belongs to the program, not to the task: every function here
 * works on ud->root under cc_lock(), so a block allocated by one thread may
 * be used, resized or freed by another, also after the first has ended.
 */

#include <exec/types.h>
#include <exec/tasks.h>
#include <exec/memory.h>

#include <proto/exec.h>

#include "private/cc_internal.h"
#include "cclib_funcs.h"

/* Round byte count up to a multiple of 8 (historic malloc_size). */
static ULONG cc_round8(ULONG n)
{
	return (n + 7UL) & ~7UL;
}

/*
 * Largest request.  _alloc takes a signed size, and a block needs header,
 * guard and rounding on top; anything above this can never be satisfied
 * and must not be allowed to wrap round to a small number.
 */
#define CC_HEAP_MAX 0x7FFFFF00UL

/* Link a MemBlk at the head of root->RAM.  Lock held. */
static void cc_ram_link(cc_task_UserData *ud, cc_MemBlk *blk)
{
	cc_node *n;

	n = &blk->n;
	n->prev = (cc_node *)NULL;
	n->next = ud->RAM.first;
	if (ud->RAM.first != (cc_node *)NULL)
		ud->RAM.first->prev = n;
	else
		ud->RAM.last = n;
	ud->RAM.first = n;
	ud->RAM.length++;
}

/* Unlink a MemBlk from root->RAM.  Lock held. */
static void cc_ram_unlink(cc_task_UserData *ud, cc_MemBlk *blk)
{
	cc_node *n;

	n = &blk->n;
	if (n->prev != (cc_node *)NULL)
		n->prev->next = n->next;
	else
		ud->RAM.first = n->next;
	if (n->next != (cc_node *)NULL)
		n->next->prev = n->prev;
	else
		ud->RAM.last = n->prev;
	ud->RAM.length--;
	n->prev = (cc_node *)NULL;
	n->next = (cc_node *)NULL;
}

/* Reset K&R heap headers after all arenas are gone. */
static void cc_heap_reset(cc_task_UserData *ud)
{
	ud->base.s.ptr = &ud->base;
	ud->base.s.size = 0;
	ud->allocp = &ud->base;
	ud->lastfree.ptr = (APTR)NULL;
	ud->lastfree.size = 0;
}

/* Size of a whole block for user bytes. */
static ULONG cc_blk_total(ULONG user)
{
	return (ULONG)sizeof(cc_MemBlk) + cc_round8(user + CC_GUARD_MIN);
}

/* A number no other heap has had for a long time. */
static ULONG cc_heap_new_id(void)
{
	static ULONG last;
	ULONG id;

	Forbid();
	last = (last + 1UL) & CC_BLK_ID;
	if (last == 0UL)
		last = 1UL;
	id = last;
	Permit();
	return id;
}

LONG cc_heap_open(cc_task_UserData *root)
{
	cc_SessTab *tab;
	ULONG max;

	/* Per-program malloc pool (NDK 3.2R4 CreatePool). */
	root->heap_pool = CreatePool(MEMF_ANY, CC_HEAP_PUDDLE, CC_HEAP_THRESH);
	if (root->heap_pool == (APTR)NULL)
		return 0L;
	tab = (cc_SessTab *)AllocMem(sizeof(cc_SessTab),
		MEMF_CLEAR | MEMF_PUBLIC);
	if (tab == (cc_SessTab *)NULL)
	{
		DeletePool(root->heap_pool);
		root->heap_pool = (APTR)NULL;
		return 0L;
	}
	/* Hold back little on a small machine. */
	max = AvailMem(MEMF_ANY) / 32UL;
	if (max < CC_HOLD_MIN)
		max = CC_HOLD_MIN;
	if (max > CC_HOLD_MAX)
		max = CC_HOLD_MAX;
	tab->hold_max = max;
	tab->heap_id = cc_heap_new_id();
	root->tab = tab;
	return 1L;
}

/* Nothing is allocated any more.  Lock held, or no other task left. */
static void cc_heap_forget(cc_task_UserData *root)
{
	root->RAM.first = (cc_node *)NULL;
	root->RAM.last = (cc_node *)NULL;
	root->RAM.length = 0;
	root->tab->hold_first = 0L;
	root->tab->hold_count = 0L;
	root->tab->hold_bytes = 0UL;
}

void cc_heap_close(cc_task_UserData *root)
{
	if (root->heap_pool != (APTR)NULL)
		DeletePool(root->heap_pool);
	root->heap_pool = (APTR)NULL;
	cc_heap_forget(root);
	cc_heap_reset(root);
}

/* True if a held back block still looks as cc_hold_add() left it. */
static LONG cc_hold_intact(cc_task_UserData *root, cc_HoldEnt *e)
{
	ULONG *p;
	ULONG n;

	if (e->blk->tag
	    != ((ULONG)e->blk ^ (CC_BLK_FREED | root->tab->heap_id)))
		return 0L;
	p = (ULONG *)(e->blk + 1);
	n = (e->size - (ULONG)sizeof(cc_MemBlk)) / sizeof(ULONG);
	while (n > 0UL)
	{
		if (*p != CC_HOLD_FILL)
			return 0L;
		p++;
		n--;
	}
	return 1L;
}

/*
 * Give the block that has waited longest to the pool.  Its address and size
 * come from our own table, so whatever was written into it does no harm
 * here; the user address is returned in that case, for the panic after the
 * lock is gone, otherwise NULL.  Lock held.
 */
static APTR cc_hold_drop(cc_task_UserData *root)
{
	cc_SessTab *tab;
	cc_HoldEnt *e;
	APTR bad;

	tab = root->tab;
	e = &tab->hold[tab->hold_first];
	bad = (APTR)NULL;
	if (!cc_hold_intact(root, e))
		bad = (APTR)(e->blk + 1);
	/* The pool may hand the memory out again: no tag may be left in it. */
	e->blk->tag = 0UL;
	FreePooled(root->heap_pool, e->blk, e->size);
	tab->hold_bytes -= e->size;
	tab->hold_count--;
	tab->hold_first = (tab->hold_first + 1L) % CC_HOLD_BLOCKS;
	return bad;
}

/* Take a block that is no longer linked.  Result as for cc_hold_drop(). */
static APTR cc_hold_add(cc_task_UserData *root, cc_MemBlk *blk)
{
	cc_SessTab *tab;
	cc_HoldEnt *e;
	ULONG *p;
	ULONG total;
	ULONG n;
	APTR bad;
	APTR one;

	tab = root->tab;
	total = (ULONG)blk->size;
	bad = (APTR)NULL;
	if (total > tab->hold_max / 4UL)
	{
		/* One large block would push out all the others. */
		blk->tag = 0UL;
		FreePooled(root->heap_pool, blk, total);
		return bad;
	}
	while (tab->hold_count >= CC_HOLD_BLOCKS
	    || (tab->hold_count > 0L
		&& tab->hold_bytes + total > tab->hold_max))
	{
		one = cc_hold_drop(root);
		if (one != (APTR)NULL)
			bad = one;
	}

	p = (ULONG *)(blk + 1);
	n = (total - (ULONG)sizeof(cc_MemBlk)) / sizeof(ULONG);
	while (n > 0UL)
	{
		*p++ = CC_HOLD_FILL;
		n--;
	}
	blk->tag = (ULONG)blk ^ (CC_BLK_FREED | tab->heap_id);
	e = &tab->hold[(tab->hold_first + tab->hold_count) % CC_HOLD_BLOCKS];
	e->blk = blk;
	e->size = total;
	tab->hold_count++;
	tab->hold_bytes += total;
	return bad;
}

/* Lock not held. */
static void cc_hold_report(STRPTR fn, APTR bad)
{
	if (bad == (APTR)NULL)
		return;
	cc_set_errno(CC_EINVAL);
	cc_panic(fn, bad,
		(STRPTR)"the program wrote to a block after freeing it");
}

APTR cc_heap_get(cc_task_UserData *ud, ULONG user, APTR caller)
{
	cc_task_UserData *root;
	cc_SessTab *tab;
	cc_MemBlk *blk;
	ULONG total;
	APTR bad;
	APTR one;
	LONG fail;

	root = ud->root;
	tab = root->tab;
	if (tab == (cc_SessTab *)NULL || user > CC_HEAP_MAX)
		return (APTR)NULL;
	cc_stack_check(ud);

	total = cc_blk_total(user);
	bad = (APTR)NULL;
	blk = (cc_MemBlk *)NULL;
	fail = 0L;
	cc_lock(root);
	if (tab->fail_malloc > 0L && caller != CC_BLK_OWN)
	{
		tab->fail_malloc--;
		fail = (LONG)(tab->fail_malloc == 0L);
	}
	/* _freall() may not have got a new pool. */
	if (root->heap_pool == (APTR)NULL)
		root->heap_pool = CreatePool(MEMF_ANY, CC_HEAP_PUDDLE,
			CC_HEAP_THRESH);
	if (!fail && root->heap_pool != (APTR)NULL)
	{
		blk = (cc_MemBlk *)AllocPooled(root->heap_pool, total);
		if (blk == (cc_MemBlk *)NULL && tab->hold_count > 0L)
		{
			/* The program needs the memory more than we do. */
			while (tab->hold_count > 0L)
			{
				one = cc_hold_drop(root);
				if (one != (APTR)NULL)
					bad = one;
			}
			blk = (cc_MemBlk *)AllocPooled(root->heap_pool, total);
		}
	}
	if (blk != (cc_MemBlk *)NULL)
	{
		blk->size = (LONG)total;
		blk->user = user;
		blk->caller = caller;
		cc_blk_seal(root, blk);
		cc_ram_link(root, blk);
	}
	cc_unlock(root);
	cc_hold_report((STRPTR)"malloc", bad);

	if (blk == (cc_MemBlk *)NULL)
		return (APTR)NULL;
	return (APTR)(blk + 1);
}

void cc_heap_free(STRPTR fn, cc_task_UserData *ud, APTR ptr)
{
	cc_task_UserData *root;
	cc_MemBlk *blk;
	APTR bad;
	LONG state;

	root = ud->root;
	if (root->tab == (cc_SessTab *)NULL)
		return;
	cc_stack_check(ud);

	/* Check, unlink and release under one lock: of two threads freeing
	 * the same block, exactly one succeeds.
	 */
	bad = (APTR)NULL;
	cc_lock(root);
	if (root->lastfree.ptr == ptr && root->lastfree.size == 0UL)
	{
		/*
		 * A be_free donation handed out by heap_alloc is not on RAM.
		 * Drop the marker. Do not FreePooled static storage.
		 */
		root->lastfree.ptr = (APTR)NULL;
		state = CC_BLK_OK;
	}
	else
	{
		state = cc_blk_check(root, ptr, &blk);
		if (state == CC_BLK_OK)
		{
			cc_ram_unlink(root, blk);
			bad = cc_hold_add(root, blk);
		}
	}
	cc_unlock(root);

	cc_blk_report(fn, ptr, state);
	cc_hold_report(fn, bad);
}

/* Lines of the leak report; a leak in a loop must not fill the disk. */
#define CC_REPORT_MAX 20L

/* One line of the report, and where the block came from if known. */
static void
cc_report_blk(cc_task_UserData *root, cc_MemBlk *blk, STRPTR what)
{
	cc_say((STRPTR)"  ");
	cc_say_hex((ULONG)(blk + 1));
	cc_say((STRPTR)", ");
	cc_say_num(blk->user);
	cc_say((STRPTR)" bytes: ");
	cc_say(what);
	if (blk->caller == (APTR)NULL || blk->caller == CC_BLK_OWN)
	{
		cc_say((STRPTR)"\n");
		return;
	}
	cc_say((STRPTR)", allocated by\n    ");
	if (root->trace_addr != (void __stdargs (*)(APTR))NULL)
		(*root->trace_addr)(blk->caller);
	else
	{
		cc_say_hex((ULONG)blk->caller);
		cc_say((STRPTR)"\n");
	}
}

void cc_heap_report(cc_task_UserData *root)
{
	cc_SessTab *tab;
	cc_MemBlk *blk;
	cc_MemBlk *ok;
	cc_HoldEnt *e;
	cc_node *n;
	LONG state;
	LONG i;
	LONG lines;
	ULONG count;
	ULONG bytes;

	tab = root->tab;
	if (tab == (cc_SessTab *)NULL)
		return;
	cc_say((STRPTR)"CClib: heap at the end of the program\n");

	/* Oldest first.  Each block is checked before its link is used. */
	count = 0UL;
	bytes = 0UL;
	lines = 0L;
	n = root->RAM.last;
	while (n != (cc_node *)NULL)
	{
		blk = (cc_MemBlk *)n;
		state = cc_blk_check(root, (APTR)(blk + 1), &ok);
		if (state != CC_BLK_OK && state != CC_BLK_OVERRUN)
		{
			cc_say((STRPTR)"  the header at ");
			cc_say_hex((ULONG)blk);
			cc_say((STRPTR)
				" is overwritten, later blocks are not known\n");
			break;
		}
		if (state == CC_BLK_OVERRUN)
			cc_report_blk(root, blk,
				(STRPTR)"written past the end");
		else if (blk->caller != CC_BLK_OWN)
		{
			if (lines < CC_REPORT_MAX)
				cc_report_blk(root, blk, (STRPTR)"not freed");
			lines++;
		}
		if (blk->caller != CC_BLK_OWN)
		{
			count++;
			bytes += blk->user;
		}
		n = n->prev;
	}
	if (lines > CC_REPORT_MAX)
	{
		cc_say((STRPTR)"  and ");
		cc_say_num((ULONG)(lines - CC_REPORT_MAX));
		cc_say((STRPTR)" more\n");
	}

	for (i = 0L; i < tab->hold_count; i++)
	{
		e = &tab->hold[(tab->hold_first + i) % CC_HOLD_BLOCKS];
		if (!cc_hold_intact(root, e))
		{
			cc_say((STRPTR)"  ");
			cc_say_hex((ULONG)(e->blk + 1));
			cc_say((STRPTR)": written to after it was freed\n");
		}
	}

	cc_say((STRPTR)"  ");
	cc_say_num(count);
	cc_say((STRPTR)" blocks with ");
	cc_say_num(bytes);
	cc_say((STRPTR)" bytes were not freed\n");
}

/*
 * Lowest-level allocator, with the session as an argument.  Its blocks are
 * the same as those of malloc().  flags is retained for ABI: MEMF_CLEAR is
 * applied with memset (longword stores, CopyMemQuick doubling), because
 * AllocPooled has no clear flag.
 */
APTR __ASM__ __SAVE_DS__ _alloc(
	__REG__(a0, APTR ud),
	__REG__(d0, LONG size),
	__REG__(d1, LONG flags))
{
	APTR p;

	if (ud == (APTR)NULL || size <= 0)
		return (APTR)NULL;
	p = cc_heap_get((cc_task_UserData *)ud, (ULONG)size, (APTR)NULL);
	if (p != (APTR)NULL && (flags & (LONG)MEMF_CLEAR) != 0)
		(void)memset(p, 0UL, size);
	return p;
}

/* Free a block previously returned by _alloc / sbrk. */
void __ASM__ __SAVE_DS__ _fre(
	__REG__(a0, APTR ud),
	__REG__(a1, APTR ptr))
{
	if (ud == (APTR)NULL || ptr == (APTR)NULL)
		return;
	cc_heap_free((STRPTR)"_fre", (cc_task_UserData *)ud, ptr);
}

/*
 * Free every block of the program at once.  The pool is replaced as a whole
 * and the blocks are not looked at, see cc_heap_close().  The heap gets a
 * new number, so an old pointer is not mistaken for a new block.
 */
void __ASM__ __SAVE_DS__ _freall(
	__REG__(a0, APTR ud))
{
	cc_task_UserData *root;

	if (ud == (APTR)NULL)
		return;
	root = ((cc_task_UserData *)ud)->root;
	if (root->tab == (cc_SessTab *)NULL)
		return;

	cc_lock(root);
	if (root->heap_pool != (APTR)NULL)
		DeletePool(root->heap_pool);
	/* Without a new pool the next malloc() tries again. */
	root->heap_pool = CreatePool(MEMF_ANY, CC_HEAP_PUDDLE, CC_HEAP_THRESH);
	root->tab->heap_id = cc_heap_new_id();
	cc_heap_forget(root);
	cc_unlock(root);
}

/*
 * Historic sbrk: allocate via _alloc(MEMF_ANY). Failure returns (APTR)-1.
 */
APTR __ASM__ __SAVE_DS__ sbrk(
	__REG__(d0, LONG incr))
{
	cc_task_UserData *ud;
	APTR p;

	ud = cc_get_ud();
	if (ud == (cc_task_UserData *)NULL || incr <= 0)
		return (APTR)-1L;

	p = _alloc(ud, incr, (LONG)MEMF_ANY);
	if (p == (APTR)NULL)
		return (APTR)-1L;
	return p;
}

/*
 * Heap manager entry used by historic malloc path.  Prefer a be_free
 * donation on lastfree when it is large enough; otherwise malloc.
 */
APTR __ASM__ __SAVE_DS__ cc_heap_alloc_from(
	__REG__(d0, ULONG size),
	__REG__(a1, APTR caller))
{
	cc_task_UserData *ud;
	cc_task_UserData *root;
	ULONG need;
	APTR p;
	ULONG *hdr;

	ud = cc_get_ud();
	if (ud == (cc_task_UserData *)NULL || size > CC_HEAP_MAX)
		return cc_malloc_from(size, caller);
	root = ud->root;
	need = cc_round8(size);

	/*
	 * A fresh donation has a non-zero size. size 0 with a non-NULL
	 * pointer is the user address already handed out; free() drops it.
	 */
	p = (APTR)NULL;
	cc_lock(ud);
	if (root->lastfree.ptr != (APTR)NULL
	    && root->lastfree.size >= need + (ULONG)sizeof(ULONG)) {
		hdr = (ULONG *)root->lastfree.ptr;
		*hdr = need;
		p = (APTR)(hdr + 1);
		root->lastfree.ptr = p;
		root->lastfree.size = 0;
	}
	cc_unlock(ud);
	if (p != (APTR)NULL)
		return p;

	return cc_malloc_from(size, caller);
}

/*
 * The library's vectors for the functions that allocate are small stubs in
 * cc_heap_lvo.asm.  They pass their return address, the place in the program
 * that wants the memory, to the ..._from() function.  The functions with the
 * plain names are for calls from inside the library.
 */
APTR __ASM__ __SAVE_DS__ heap_alloc(
	__REG__(d0, ULONG size))
{
	return cc_heap_alloc_from(size, (APTR)NULL);
}

void __ASM__ __SAVE_DS__ heap_free(
	__REG__(a0, APTR ptr))
{
	free(ptr);
}

APTR __ASM__ __SAVE_DS__ cc_malloc_from(
	__REG__(d0, ULONG size),
	__REG__(a1, APTR caller))
{
	cc_task_UserData *ud;
	APTR p;

	ud = cc_get_ud();
	if (ud == (cc_task_UserData *)NULL)
		return (APTR)NULL;
	p = cc_heap_get(ud, size, caller);
	if (p == (APTR)NULL)
		cc_set_errno(CC_ENOMEM);
	return p;
}

APTR __ASM__ __SAVE_DS__ malloc(
	__REG__(d0, ULONG size))
{
	return cc_malloc_from(size, (APTR)NULL);
}

APTR __ASM__ __SAVE_DS__ cc_calloc_from(
	__REG__(d0, ULONG nelem),
	__REG__(d1, ULONG elsize),
	__REG__(a1, APTR caller))
{
	APTR p;
	ULONG total;

	/*
	 * Reject a wrapping product. A short malloc would hand the caller
	 * a buffer smaller than nelem * elsize.
	 */
	if (nelem != 0UL && elsize > (~0UL / nelem))
	{
		cc_set_errno(CC_ENOMEM);
		return (APTR)NULL;
	}
	total = nelem * elsize;
	p = cc_malloc_from(total, caller);
	if (p == (APTR)NULL)
		return (APTR)NULL;

	/*
	 * Pool AllocPooled does not take MEMF_CLEAR. Zero through memset:
	 * longword stores, then CopyMemQuick doubling for large blocks.
	 * BltClear stays out of this path; the session pool is MEMF_ANY.
	 */
	if (total > 0UL)
		(void)memset(p, 0UL, (LONG)total);
	return p;
}

APTR __ASM__ __SAVE_DS__ calloc(
	__REG__(d0, ULONG nelem),
	__REG__(d1, ULONG elsize))
{
	return cc_calloc_from(nelem, elsize, (APTR)NULL);
}

/*
 * Size of a live malloc or donated block for the program, and the block, or
 * NULL for a donation.  Takes the lock itself, never panics; the result is
 * one of the CC_BLK_ values.
 */
static LONG
cc_ptr_info(cc_task_UserData *ud, APTR ptr, ULONG *size, cc_MemBlk **blk)
{
	cc_task_UserData *root;
	LONG state;

	root = ud->root;
	*blk = (cc_MemBlk *)NULL;
	*size = 0UL;
	if (root->tab == (cc_SessTab *)NULL)
		return CC_BLK_UNKNOWN;
	cc_lock(ud);
	if (root->lastfree.ptr == ptr && root->lastfree.size == 0UL)
	{
		*size = ((ULONG *)ptr)[-1];
		state = CC_BLK_OK;
	}
	else
	{
		state = cc_blk_check(root, ptr, blk);
		if (state == CC_BLK_OK)
			*size = (*blk)->user;
	}
	cc_unlock(ud);
	return state;
}

APTR __ASM__ __SAVE_DS__ cc_realloc_from(
	__REG__(a0, APTR ptr),
	__REG__(d0, ULONG size),
	__REG__(a1, APTR caller))
{
	cc_task_UserData *ud;
	cc_MemBlk *blk;
	APTR np;
	ULONG oldsz;
	ULONG ncopy;
	ULONG need;
	LONG state;

	if (ptr == (APTR)NULL)
		return cc_malloc_from(size, caller);

	ud = cc_get_ud();
	if (ud == (cc_task_UserData *)NULL)
		return (APTR)NULL;

	if (size == 0) {
		cc_heap_free((STRPTR)"realloc", ud, ptr);
		return (APTR)NULL;
	}

	state = cc_ptr_info(ud, ptr, &oldsz, &blk);
	if (state != CC_BLK_OK)
	{
		cc_blk_report((STRPTR)"realloc", ptr, state);
		return (APTR)NULL;
	}

	/*
	 * Stay where we are if there is room and at least half of it is used.
	 * Growing by a few bytes at a time then does not copy every time.
	 */
	if (blk != (cc_MemBlk *)NULL && size <= CC_HEAP_MAX)
	{
		need = cc_blk_total(size);
		if (need <= (ULONG)blk->size && (ULONG)blk->size - need <= need)
		{
			cc_lock(ud);
			blk->user = size;
			blk->caller = caller;
			cc_blk_seal(ud->root, blk);
			cc_unlock(ud);
			return ptr;
		}
	}

	np = cc_malloc_from(size, caller);
	if (np == (APTR)NULL)
		return (APTR)NULL;

	ncopy = oldsz;
	if (ncopy > size)
		ncopy = size;

	if (ncopy > 0)
		CopyMem(ptr, np, ncopy);

	cc_heap_free((STRPTR)"realloc", ud, ptr);
	return np;
}

APTR __ASM__ __SAVE_DS__ realloc(
	__REG__(a0, APTR ptr),
	__REG__(d0, ULONG size))
{
	return cc_realloc_from(ptr, size, (APTR)NULL);
}

/* realloc() for an array; the product must not wrap. */
APTR __ASM__ __SAVE_DS__ cc_reallocarray_from(
	__REG__(a0, APTR ptr),
	__REG__(d0, ULONG nelem),
	__REG__(d1, ULONG elsize),
	__REG__(a1, APTR caller))
{
	if (nelem != 0UL && elsize > (~0UL / nelem))
	{
		cc_set_errno(CC_ENOMEM);
		return (APTR)NULL;
	}
	return cc_realloc_from(ptr, nelem * elsize, caller);
}

APTR __ASM__ __SAVE_DS__ reallocarray(
	__REG__(a0, APTR ptr),
	__REG__(d0, ULONG nelem),
	__REG__(d1, ULONG elsize))
{
	return cc_reallocarray_from(ptr, nelem, elsize, (APTR)NULL);
}

void __ASM__ __SAVE_DS__ free(
	__REG__(a0, APTR ptr))
{
	cc_task_UserData *ud;

	if (ptr == (APTR)NULL)
		return;
	ud = cc_get_ud();
	if (ud == (cc_task_UserData *)NULL)
		return;
	cc_heap_free((STRPTR)"free", ud, ptr);
}

/*
 * Historic be_free donated static memory to the heap free list.
 * Record the block on lastfree so a later heap_alloc of fitting size
 * can reuse it once. heap_alloc then stores the user pointer with
 * size 0; free drops that marker and does not FreePooled it.
 */
void __ASM__ __SAVE_DS__ be_free(
	__REG__(a0, APTR ptr),
	__REG__(d0, ULONG size))
{
	cc_task_UserData *ud;

	ud = cc_get_ud();
	/* Round down: rounding up would lend out bytes past the donation. */
	size &= ~7UL;
	if (ud == (cc_task_UserData *)NULL || ptr == (APTR)NULL || size == 0)
		return;

	cc_lock(ud);
	ud->root->lastfree.ptr = ptr;
	ud->root->lastfree.size = size;
	cc_unlock(ud);
}

/* The size asked for: the bytes behind it are the guard. */
ULONG __ASM__ __SAVE_DS__ malloc_size(
	__REG__(a0, APTR ptr))
{
	cc_task_UserData *ud;
	cc_MemBlk *blk;
	ULONG size;
	LONG state;

	if (ptr == (APTR)NULL)
		return 0;

	ud = cc_get_ud();
	if (ud == (cc_task_UserData *)NULL)
		return 0;
	state = cc_ptr_info(ud, ptr, &size, &blk);
	if (state != CC_BLK_OK)
	{
		cc_blk_report((STRPTR)"malloc_size", ptr, state);
		return 0;
	}
	return size;
}

/*
 * Close every stream and free all memory of the program.  It may go on
 * allocating afterwards.  ClearSTDIO does not come here: it uses
 * cc_heap_close().
 */
void __ASM__ __SAVE_DS__ freeall(void)
{
	cc_task_UserData *ud;

	ud = cc_get_ud();
	if (ud == (cc_task_UserData *)NULL)
		return;

	cc_close_all(ud);
	_freall(ud);
	cc_lock(ud);
	cc_heap_reset(ud->root);
	cc_unlock(ud);
}

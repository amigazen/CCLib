/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 amigazen project
 */

/*
 * heap.c - memory allocation LVOs for cclib.library
 *
 * Layout for malloc-family blocks:
 *   [cc_MemBlk][ULONG nbytes][user bytes...]
 * _alloc returns the address after cc_MemBlk.  malloc stores the
 * requested (8-rounded) size in the ULONG and returns the address
 * after that header.
 *
 * Backing store is exec CreatePool / AllocPooled / FreePooled
 * (NDK 3.2R4) on root->heap_pool from SetSTDIO.
 *
 * The heap belongs to the program, not to the task: every function here
 * works on ud->root under cc_lock(), so a block allocated by one thread may
 * be used, resized or freed by another, also after the first has ended.
 */

#include <exec/types.h>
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
 * Largest request.  _alloc takes a signed size, and a block needs its two
 * headers and rounding on top; anything above this can never be satisfied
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

/*
 * Lowest-level allocator: AllocPooled(size + sizeof(MemBlk)) from the
 * session pool, bookkeep on ud->RAM, return payload after MemBlk.
 * flags is retained for ABI. MEMF_CLEAR is applied with memset
 * (longword stores, CopyMemQuick doubling). AllocPooled has no clear flag.
 */
APTR __ASM__ __SAVE_DS__ _alloc(
	__REG__(a0, APTR ud),
	__REG__(d0, LONG size),
	__REG__(d1, LONG flags))
{
	cc_task_UserData *u;
	cc_MemBlk *blk;
	ULONG total;

	u = (cc_task_UserData *)ud;
	if (u == (cc_task_UserData *)NULL || size <= 0
	    || (ULONG)size > CC_HEAP_MAX)
		return (APTR)NULL;
	u = u->root;
	if (u->heap_pool == (APTR)NULL)
		return (APTR)NULL;

	total = (ULONG)size + (ULONG)sizeof(cc_MemBlk);
	cc_lock(u);
	blk = (cc_MemBlk *)AllocPooled(u->heap_pool, total);
	if (blk != (cc_MemBlk *)NULL)
	{
		blk->size = (LONG)total;
		cc_ram_link(u, blk);
	}
	cc_unlock(u);
	if (blk == (cc_MemBlk *)NULL)
		return (APTR)NULL;

	if ((flags & (LONG)MEMF_CLEAR) != 0)
		(void)memset((APTR)(blk + 1), 0UL, size);

	return (APTR)(blk + 1);
}

/*
 * True when blk is the header of a node currently linked on root->RAM.
 * Lock held.  Do not read blk->size until this returns true.
 */
static LONG
cc_ram_has(cc_task_UserData *root, cc_MemBlk *blk)
{
	if (((ULONG)blk & 3UL) != 0UL || TypeOfMem((APTR)blk) == 0UL)
		return 0L;
	return cc_node_linked(&root->RAM, &blk->n);
}

/* Free a block previously returned by _alloc / sbrk. */
void __ASM__ __SAVE_DS__ _fre(
	__REG__(a0, APTR ud),
	__REG__(a1, APTR ptr))
{
	cc_task_UserData *u;
	cc_MemBlk *blk;
	LONG total;

	u = (cc_task_UserData *)ud;
	if (u == (cc_task_UserData *)NULL || ptr == (APTR)NULL)
		return;
	u = u->root;
	if (u->heap_pool == (APTR)NULL)
		return;

	blk = ((cc_MemBlk *)ptr) - 1;
	cc_lock(u);
	if (!cc_ram_has(u, blk))
	{
		cc_unlock(u);
		cc_set_errno(CC_EINVAL);
		cc_panic(20L);
		return;
	}
	total = blk->size;
	cc_ram_unlink(u, blk);
	FreePooled(u->heap_pool, blk, (ULONG)total);
	cc_unlock(u);
}

/* Free every MemBlk on root->RAM via FreePooled. Does not DeletePool. */
void __ASM__ __SAVE_DS__ _freall(
	__REG__(a0, APTR ud))
{
	cc_task_UserData *u;
	cc_node *n;
	cc_node *next;
	cc_MemBlk *blk;
	LONG total;

	u = (cc_task_UserData *)ud;
	if (u == (cc_task_UserData *)NULL)
		return;
	u = u->root;

	cc_lock(u);
	n = u->RAM.first;
	while (n != (cc_node *)NULL) {
		next = n->next;
		blk = (cc_MemBlk *)n;
		total = blk->size;
		if (u->heap_pool != (APTR)NULL)
			FreePooled(u->heap_pool, blk, (ULONG)total);
		n = next;
	}
	u->RAM.first = (cc_node *)NULL;
	u->RAM.last = (cc_node *)NULL;
	u->RAM.length = 0;
	cc_unlock(u);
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
APTR __ASM__ __SAVE_DS__ heap_alloc(
	__REG__(d0, ULONG size))
{
	cc_task_UserData *ud;
	cc_task_UserData *root;
	ULONG need;
	APTR p;
	ULONG *hdr;

	ud = cc_get_ud();
	if (ud == (cc_task_UserData *)NULL || size > CC_HEAP_MAX)
		return malloc(size);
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

	return malloc(size);
}

void __ASM__ __SAVE_DS__ heap_free(
	__REG__(a0, APTR ptr))
{
	free(ptr);
}

APTR __ASM__ __SAVE_DS__ malloc(
	__REG__(d0, ULONG size))
{
	cc_task_UserData *ud;
	APTR raw;
	ULONG need;
	ULONG *hdr;

	ud = cc_get_ud();
	if (ud == (cc_task_UserData *)NULL)
		return (APTR)NULL;
	/* Before rounding: malloc(-1) would round to 0 and "succeed". */
	if (size > CC_HEAP_MAX - 16UL) {
		cc_set_errno(CC_ENOMEM);
		return (APTR)NULL;
	}

	need = cc_round8(size);
	raw = _alloc(ud, (LONG)(need + (ULONG)sizeof(ULONG)), (LONG)MEMF_ANY);
	if (raw == (APTR)NULL) {
		cc_set_errno(CC_ENOMEM);
		return (APTR)NULL;
	}

	hdr = (ULONG *)raw;
	*hdr = need;
	return (APTR)(hdr + 1);
}

APTR __ASM__ __SAVE_DS__ calloc(
	__REG__(d0, ULONG nelem),
	__REG__(d1, ULONG elsize))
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
	p = malloc(total);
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

/*
 * Usable size of a live malloc or donated block.  Returns 0 and leaves
 * *size alone when ptr is neither.  *raw is the _fre argument, or NULL for
 * a donation.  Takes the lock itself; never panics.
 */
static LONG
cc_ptr_info(cc_task_UserData *ud, APTR ptr, ULONG *size, APTR *raw)
{
	cc_task_UserData *root;
	ULONG *hdr;
	LONG ok;

	root = ud->root;
	hdr = ((ULONG *)ptr) - 1;
	ok = 0L;
	cc_lock(ud);
	if (root->lastfree.ptr == ptr && root->lastfree.size == 0UL)
	{
		*size = *hdr;
		*raw = (APTR)NULL;
		ok = 1L;
	}
	else if (cc_blk_from_malloc_ptr(ud, ptr) != (cc_MemBlk *)NULL)
	{
		*size = *hdr;
		*raw = (APTR)hdr;
		ok = 1L;
	}
	cc_unlock(ud);
	return ok;
}

APTR __ASM__ __SAVE_DS__ realloc(
	__REG__(a0, APTR ptr),
	__REG__(d0, ULONG size))
{
	cc_task_UserData *ud;
	APTR np;
	APTR raw;
	ULONG oldsz;
	ULONG ncopy;

	if (ptr == (APTR)NULL)
		return malloc(size);

	if (size == 0) {
		free(ptr);
		return (APTR)NULL;
	}

	ud = cc_get_ud();
	if (ud == (cc_task_UserData *)NULL)
		return (APTR)NULL;
	if (!cc_ptr_info(ud, ptr, &oldsz, &raw))
	{
		cc_set_errno(CC_EINVAL);
		cc_panic(20L);
		return (APTR)NULL;
	}
	np = malloc(size);
	if (np == (APTR)NULL)
		return (APTR)NULL;

	ncopy = oldsz;
	if (ncopy > size)
		ncopy = size;

	if (ncopy > 0)
		CopyMem(ptr, np, ncopy);

	free(ptr);
	return np;
}

void __ASM__ __SAVE_DS__ free(
	__REG__(a0, APTR ptr))
{
	cc_task_UserData *ud;
	cc_task_UserData *root;
	cc_MemBlk *blk;
	LONG ok;

	if (ptr == (APTR)NULL)
		return;

	ud = cc_get_ud();
	if (ud == (cc_task_UserData *)NULL)
		return;
	root = ud->root;

	/* Check, unlink and release under one lock: of two threads freeing
	 * the same block, exactly one succeeds.
	 */
	ok = 0L;
	cc_lock(ud);
	blk = cc_blk_from_malloc_ptr(ud, ptr);
	if (blk != (cc_MemBlk *)NULL)
	{
		cc_ram_unlink(root, blk);
		FreePooled(root->heap_pool, blk, (ULONG)blk->size);
		ok = 1L;
	}
	else if (root->lastfree.ptr == ptr && root->lastfree.size == 0UL)
	{
		/*
		 * A be_free donation handed out by heap_alloc is not on RAM.
		 * Drop the marker. Do not FreePooled static storage.
		 */
		root->lastfree.ptr = (APTR)NULL;
		ok = 1L;
	}
	cc_unlock(ud);

	if (!ok)
	{
		cc_set_errno(CC_EINVAL);
		cc_panic(20L);
	}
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

ULONG __ASM__ __SAVE_DS__ malloc_size(
	__REG__(a0, APTR ptr))
{
	cc_task_UserData *ud;
	ULONG size;
	APTR raw;

	if (ptr == (APTR)NULL)
		return 0;

	ud = cc_get_ud();
	if (ud == (cc_task_UserData *)NULL)
		return 0;
	if (!cc_ptr_info(ud, ptr, &size, &raw))
	{
		cc_set_errno(CC_EINVAL);
		cc_panic(20L);
		return 0;
	}
	return size;
}

/*
 * Close every stream and return all malloc arenas of the program to its
 * pool.  Called with streams already closed it is a no-op on empty lists.
 * DeletePool happens in ClearSTDIO.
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
